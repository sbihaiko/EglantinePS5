// SPDX-License-Identifier: GPL-3.0-or-later
// The swap store's writer thread (src/guest_memory_service.inc, "Swap"; EDEN_SWAP_WRITER).
//
// A job is one append to the store: `count` units at `first`. The writer thread writes the data,
// then the index entry of each unit; the block the slot gave up goes back only after both writes
// (issue #11, AC 2). The index write never comes first, so a crash between the two leaves an index
// entry that names no data only if the data write finished, which the store's format already
// ignores (AC 3). A reader of a slot that is still queued waits for its data write.
//
// The jobs are written in the order they were published, which is the store's own order: the ring
// reuses a place as soon as its job is done, so the place says nothing about the order. A job
// carries its publish_seq, and the writer always takes the oldest one queued. An index write
// therefore never reaches the storage before the data write of every earlier append, and a crash
// leaves index.bin no longer than the data the store has (AC 3).
//
// This file holds the thread and its queue, not the store: the caller gives the write, release and
// failure functions, and keeps the job's data (the job carries the bytes' addresses and offsets).
#ifndef EDEN_SWAP_WRITER_H
#define EDEN_SWAP_WRITER_H

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace EdenSwapWriter {

// One append, and what follows it. The caller fills everything but `state` before Publish.
struct Job {
    std::uint32_t first = 0;       // the store's first slot of the append
    std::uint32_t count = 0;       // how many slots it holds
    const void* bytes = nullptr;   // count * the store's slot size, at data_offset of store.bin
    std::size_t data_size = 0;
    std::uint64_t data_offset = 0;
    const void* hashes = nullptr;  // count hashes, at index_offset of index.bin
    std::size_t index_size = 0;
    std::uint64_t index_offset = 0;
    std::int64_t release = -1;     // a block to give back after both writes (-1: nothing)
    bool keep = false;             // the block may be kept for a later unpack instead of given back
    std::size_t index = 0;         // the job's place in the ring, for the caller's side tables
    // The order the jobs were published in (Publish sets it, under the same mutex as the ring): the
    // writer takes the oldest queued job first, which is the store's own order.
    std::uint64_t publish_seq = 0;
    // The writer's own, and a reader's: 0 free, 5 claimed (the caller is filling it), 1 queued (the
    // data is not written yet), 2 data written, 3 both written, 4 a write failed. Everything above
    // is written before state leaves 5 for 1, and read only then, so those reads need no lock. In
    // state 5 the fields are the caller's: a reader skips the job until it is published.
    std::atomic<unsigned> state{0};
};

// A write of `size` bytes at `offset`; `index`: index.bin rather than store.bin.
using WriteFn = bool (*)(void* context, const void* from, std::size_t size, std::uint64_t offset, bool index);
// The block a slot gave up goes back to the pool, or is kept for a later unpack.
using ReleaseFn = void (*)(void* context, const Job& job);
// A job's write failed: its slot goes back to its caller as it was.
using FailedFn = void (*)(void* context, const Job& job);

class Writer {
public:
    // `capacity` jobs at most in flight; the thread starts here.
    Writer(std::size_t capacity, WriteFn write, ReleaseFn release, FailedFn failed, void* context)
        : capacity_(capacity), write_(write), release_(release), failed_(failed), context_(context),
          jobs_(std::make_unique<Job[]>(capacity)) {
        for (std::size_t i = 0; i < capacity_; ++i) jobs_[i].index = i;
        thread_ = std::thread([this] { Run(); });
    }
    ~Writer() { Stop(); }
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    // A free job; waits for the writer to finish one when all are busy. Null once stopped. The
    // caller fills the job and then publishes it. `waited_ns`: how long this call waited.
    Job* Claim(std::uint64_t* waited_ns = nullptr) {
        const auto start = std::chrono::steady_clock::now();
        std::unique_lock lock{mutex_};
        ready_.wait(lock, [this] { return stopped_ || busy_ < capacity_; });
        if (stopped_) return nullptr;
        for (std::size_t i = 0; i < capacity_; ++i) {
            Job& job = jobs_[i];
            if (job.state.load(std::memory_order_relaxed) != 0) continue;
            job.state.store(5, std::memory_order_relaxed); // claimed: no other claim takes it
            ++busy_;
            if (waited_ns != nullptr)
                *waited_ns = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - start).count());
            return &job;
        }
        return nullptr; // (unreachable: busy_ counts the jobs that are taken)
    }
    // The job is filled: the writer may take it. It does not wait for the writes here.
    void Publish(Job* job) {
        {
            const std::lock_guard lock{mutex_};
            job->publish_seq = ++publish_seq_;
            ++queued_;
            job->state.store(1, std::memory_order_release);
        }
        ready_.notify_all();
    }
    // True once the data write of every job covering `store_slot` is done: what a reader of a
    // queued slot needs. False when a job covering it failed, or after `tries` milliseconds. A
    // fault handler calls it: it takes no lock.
    bool WaitData(std::uint32_t store_slot, unsigned tries) const {
        for (unsigned attempt = 0;; ++attempt) {
            bool pending = false;
            for (std::size_t i = 0; i < capacity_; ++i) {
                const Job& job = jobs_[i];
                const unsigned state = job.state.load(std::memory_order_acquire);
                // 0: free. 5: claimed, and `first`/`count` are still the caller's to fill: the job
                // names no slot of the store yet, and reading the fields would race with the fill.
                if (state == 0 || state == 5) continue;
                if (store_slot < job.first || store_slot - job.first >= job.count) continue;
                if (state == 4) return false;
                if (state == 1) pending = true;
            }
            if (!pending) return true;
            if (attempt >= tries) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    // True once the data write of every job appended before `store_slot` is done: a caller that
    // writes index.bin itself must not name `store_slot` while a lower slot's data is still
    // queued, or a crash leaves the index ahead of the store (AC 3). False when one of them
    // failed, or after `tries` milliseconds.
    bool WaitBelow(std::uint32_t store_slot, unsigned tries) const {
        for (unsigned attempt = 0;; ++attempt) {
            bool pending = false;
            for (std::size_t i = 0; i < capacity_; ++i) {
                const Job& job = jobs_[i];
                const unsigned state = job.state.load(std::memory_order_acquire);
                if (state == 0 || state == 5) continue; // (no published place yet, as in WaitData)
                if (job.first >= store_slot) continue;
                if (state == 4) return false;
                if (state == 1) pending = true;
            }
            if (!pending) return true;
            if (attempt >= tries) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    // Waits until the writer has no job in flight or queued.
    void Drain() {
        std::unique_lock lock{mutex_};
        idle_.wait(lock, [this] { return busy_ == 0; });
    }
    // Drains, then stops the thread and joins it.
    void Stop() {
        {
            std::unique_lock lock{mutex_};
            idle_.wait(lock, [this] { return busy_ == 0; });
            stopped_ = true;
        }
        ready_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

private:
    void Run() {
        std::unique_lock lock{mutex_};
        for (;;) {
            ready_.wait(lock, [this] { return stopped_ || queued_ != 0; });
            if (queued_ == 0) return; // stopped, and nothing left
            Job* job = nullptr;
            for (std::size_t i = 0; i < capacity_; ++i) {
                Job& queued = jobs_[i];
                if (queued.state.load(std::memory_order_relaxed) != 1) continue;
                if (job == nullptr || queued.publish_seq < job->publish_seq) job = &queued;
            }
            if (job == nullptr) continue; // (a claim that was not published yet)
            --queued_;
            lock.unlock();
            Write(*job);
            lock.lock();
            --busy_;
            job->state.store(0, std::memory_order_release);
            idle_.notify_all();   // (a drain)
            ready_.notify_all();  // (a claim waiting for a free job)
        }
    }
    void Write(Job& job) {
        const bool data = write_(context_, job.bytes, job.data_size, job.data_offset, false);
        if (data) job.state.store(2, std::memory_order_release);
        const bool index = data && write_(context_, job.hashes, job.index_size, job.index_offset, true);
        if (!(data && index)) {
            job.state.store(4, std::memory_order_release);
            if (failed_ != nullptr) failed_(context_, job);
            return;
        }
        job.state.store(3, std::memory_order_release);
        // AC 2: the block goes back only when both writes are done.
        if (job.release >= 0 && release_ != nullptr) release_(context_, job);
    }

    const std::size_t capacity_;
    const WriteFn write_;
    const ReleaseFn release_;
    const FailedFn failed_;
    void* const context_;
    const std::unique_ptr<Job[]> jobs_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable ready_; // a job is free, or there is work, or the writer stopped
    std::condition_variable idle_;  // no job is in flight
    std::size_t busy_ = 0;          // claimed, not yet finished
    std::size_t queued_ = 0;        // published, not yet taken by the writer
    std::uint64_t publish_seq_ = 0; // the last publish_seq handed out (the mutex's)
    bool stopped_ = false;
};

} // namespace EdenSwapWriter

#endif // EDEN_SWAP_WRITER_H
