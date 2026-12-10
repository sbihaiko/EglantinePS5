// SPDX-License-Identifier: GPL-3.0-or-later
// The swap store's writer thread (src/swap_writer.h; EDEN_SWAP_WRITER in
// src/guest_memory_service.inc): one append is a data write and then an index write, and the block
// the slot gave up goes back only after both (issue #11, AC 2 and AC 3). A reader of a queued slot
// waits for its data write. Built and run by tools/build-headless-host.sh; it needs no part of Eden.
#include "swap_writer.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>
#include <mutex>

namespace {
using EdenSwapWriter::Job;
using EdenSwapWriter::Writer;

enum Op : int { Data = 1, Index = 2, Release = 3, Failed = 4 };
struct Event {
    unsigned job;
    Op op;
    bool ok;
};
// The writer's callbacks record what happened, in order. A job is named by its data offset (a
// thousand apart) and its release (the job's number + 1): the writer's callbacks have no other
// place to say which job they are for.
struct Recorder {
    std::mutex mutex;
    std::vector<Event> log;
    std::atomic<int> fail{0};    // 1: the next data write fails; 2: the next index write fails
    std::atomic<int> gate_job{-1}; // the data write of this job waits for gate
    std::atomic<bool> gate{false};
    std::atomic<int> blocked{-1}; // (set by the writer: the job held at the gate)

    void Add(unsigned job, Op op, bool ok) {
        const std::lock_guard lock{mutex};
        log.push_back({job, op, ok});
    }
    std::vector<Event> Copy() {
        const std::lock_guard lock{mutex};
        return log;
    }
    void Clear() {
        const std::lock_guard lock{mutex};
        log.clear();
    }
};
unsigned JobOf(std::uint64_t offset) { return static_cast<unsigned>(offset / 1000); }

bool OnWrite(void* context, const void* from, std::size_t size, std::uint64_t offset, bool index) {
    auto& rec = *static_cast<Recorder*>(context);
    (void)from;
    (void)size;
    const unsigned job = JobOf(offset);
    if (!index && static_cast<int>(job) == rec.gate_job.load()) {
        rec.blocked.store(static_cast<int>(job));
        while (!rec.gate.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!index && rec.fail.load() == 1) {
        rec.fail.store(0);
        rec.Add(job, Data, false);
        return false;
    }
    if (index && rec.fail.load() == 2) {
        rec.fail.store(0);
        rec.Add(job, Index, false);
        return false;
    }
    rec.Add(job, index ? Index : Data, true);
    return true;
}
void OnRelease(void* context, const Job& job) {
    static_cast<Recorder*>(context)->Add(static_cast<unsigned>(job.release) - 1, Release, true);
}
void OnFailed(void* context, const Job& job) {
    static_cast<Recorder*>(context)->Add(JobOf(job.data_offset), Failed, false);
}

int failures = 0;
void Check(bool value, const char* what) {
    if (value) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}
void Case(const char* name) { std::printf("case: %s\n", name); }
// The place of the job's event of `op`, or -1.
int Find(const std::vector<Event>& log, unsigned job, Op op) {
    for (std::size_t i = 0; i < log.size(); ++i)
        if (log[i].job == job && log[i].op == op) return static_cast<int>(i);
    return -1;
}
bool Has(const std::vector<Event>& log, unsigned job, Op op) { return Find(log, job, op) >= 0; }
// Fills one job: its writes named by its place in the log, its release the job's number + 1.
void Fill(Job* job, unsigned number, std::int64_t release) {
    job->first = number;
    job->count = 1;
    job->data_offset = std::uint64_t{number} * 1000;
    job->data_size = 4096;
    job->index_offset = std::uint64_t{number} * 1000 + 1;
    job->index_size = 8;
    job->release = release;
}
std::unique_ptr<Writer> Make(Recorder& rec, std::size_t capacity = 2) {
    return std::make_unique<Writer>(capacity, OnWrite, OnRelease, OnFailed, &rec);
}

// A slot's data write comes before its index write, and its block goes back only after both.
void CheckOrder() {
    Case("CheckOrder");
    Recorder rec;
    auto writer = Make(rec);
    Job* one = writer->Claim();
    Job* two = writer->Claim();
    Check(one != nullptr && two != nullptr, "order: two jobs are free");
    if (one == nullptr || two == nullptr) return;
    Fill(one, 1, 2);
    Fill(two, 2, 3);
    writer->Publish(one);
    writer->Publish(two);
    writer->Drain();
    const auto log = rec.Copy();
    for (const unsigned job : {1u, 2u}) {
        const int data = Find(log, job, Data);
        const int index = Find(log, job, Index);
        const int release = Find(log, job, Release);
        Check(data >= 0 && index >= 0 && release >= 0, "order: the job's three events are there");
        Check(data < index, "order: the data write comes before the index write");
        Check(index < release, "order: the release comes after both writes");
        Check(data >= 0 && log[static_cast<std::size_t>(data)].ok && index >= 0 && log[static_cast<std::size_t>(index)].ok,
              "order: both writes succeeded");
    }
    Check(!Has(log, 1, Failed) && !Has(log, 2, Failed), "order: no write failed");
}

// The writer writes the appends in the order they were published, not the ring's: a later append's
// index entry never reaches index.bin before an earlier append's data write (issue #11, AC 3). A
// crash between the two then leaves index.bin no longer than the data the store has.
void CheckPublishOrder() {
    Case("CheckPublishOrder");
    Recorder rec;
    auto writer = Make(rec);
    Job* later = writer->Claim();   // the ring's first free place
    Job* earlier = writer->Claim();
    Check(later != nullptr && earlier != nullptr, "publish order: two jobs are free");
    if (later == nullptr || earlier == nullptr) return;
    Check(later->index < earlier->index, "publish order: the later append has the lower ring index");
    Fill(later, 2, -1);
    Fill(earlier, 1, -1);
    writer->Publish(earlier);
    writer->Publish(later);
    writer->Drain();
    const auto log = rec.Copy();
    Check(Has(log, 1, Data) && Has(log, 1, Index) && Has(log, 2, Data) && Has(log, 2, Index),
          "publish order: both appends wrote their data and their index");
    Check(Find(log, 1, Data) < Find(log, 2, Data), "publish order: the earlier append's data write comes first");
    Check(Find(log, 1, Data) < Find(log, 2, Index),
          "publish order: the later append's index write waits for the earlier append's data write");
}

// A job with nothing to release does not release.
void CheckNoRelease() {
    Case("CheckNoRelease");
    Recorder rec;
    auto writer = Make(rec);
    Job* job = writer->Claim();
    Check(job != nullptr, "no release: a job is free");
    if (job == nullptr) return;
    Fill(job, 1, -1);
    writer->Publish(job);
    writer->Drain();
    const auto log = rec.Copy();
    Check(!Has(log, 0, Release) && !Has(log, 1, Release) && !Has(log, 2, Release), "no release: no block went back");
    Check(Has(log, 1, Data) && Has(log, 1, Index), "no release: both writes are there");
}

// A data write that fails stops the index write, and nothing is released.
void CheckDataFailure() {
    Case("CheckDataFailure");
    Recorder rec;
    rec.fail.store(1);
    auto writer = Make(rec);
    Job* job = writer->Claim();
    Check(job != nullptr, "data failure: a job is free");
    if (job == nullptr) return;
    Fill(job, 0, 1);
    writer->Publish(job);
    writer->Drain();
    const auto log = rec.Copy();
    Check(Has(log, 0, Data) && !log[static_cast<std::size_t>(Find(log, 0, Data))].ok, "data failure: the data write failed");
    Check(!Has(log, 0, Index), "data failure: no index write follows a failed data write");
    Check(!Has(log, 0, Release), "data failure: no block goes back");
    Check(Has(log, 0, Failed), "data failure: the slot is given back to its caller");
}

// An index write that fails releases nothing.
void CheckIndexFailure() {
    Case("CheckIndexFailure");
    Recorder rec;
    rec.fail.store(2);
    auto writer = Make(rec);
    Job* job = writer->Claim();
    Check(job != nullptr, "index failure: a job is free");
    if (job == nullptr) return;
    Fill(job, 0, 1);
    writer->Publish(job);
    writer->Drain();
    const auto log = rec.Copy();
    Check(Has(log, 0, Data) && Has(log, 0, Index), "index failure: both writes were tried");
    Check(!Has(log, 0, Release), "index failure: no block goes back");
    Check(Has(log, 0, Failed), "index failure: the slot is given back to its caller");
}

// A reader of a queued slot waits for its data write, and no longer.
void CheckReaderWaits() {
    Case("CheckReaderWaits");
    Recorder rec;
    rec.gate_job.store(0);
    auto writer = Make(rec);
    Job* job = writer->Claim();
    Check(job != nullptr, "reader: a job is free");
    if (job == nullptr) return;
    Fill(job, 0, -1);
    writer->Publish(job);
    std::atomic<bool> returned{false};
    std::atomic<bool> waited{false};
    std::thread reader{[&] {
        waited.store(writer->WaitData(0, 5000));
        returned.store(true);
    }};
    for (int i = 0; i < 200 && rec.blocked.load() < 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    Check(rec.blocked.load() == 0, "reader: the data write is held at the gate");
    Check(!returned.load(), "reader: it does not return before the data write is done");
    rec.gate.store(true);
    reader.join();
    Check(returned.load() && waited.load(), "reader: it returns once the data write is done");
    writer->Drain();
}

// A caller that writes an index entry itself (a synchronous append, or a batch) waits for every
// queued append below its slot: the index entry of a later slot never passes the data write of an
// older one (AC 3). A job at or above the caller's slot does not hold it.
void CheckWaitBelow() {
    Case("CheckWaitBelow");
    Recorder rec;
    rec.gate_job.store(1); // the queued job's data write is held
    auto writer = Make(rec);
    Job* queued = writer->Claim();
    Check(queued != nullptr, "wait below: a job is free");
    if (queued == nullptr) return;
    Fill(queued, 1, -1); // store slot 1
    writer->Publish(queued);
    std::atomic<bool> returned{false};
    std::atomic<bool> waited{false};
    std::thread below{[&] {
        waited.store(writer->WaitBelow(2, 5000)); // a later append's slot
        returned.store(true);
    }};
    for (int i = 0; i < 200 && rec.blocked.load() < 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    Check(rec.blocked.load() == 1, "wait below: the queued data write is held at the gate");
    Check(!returned.load(), "wait below: the caller does not pass a queued data write below it");
    rec.gate.store(true);
    below.join();
    Check(returned.load() && waited.load(), "wait below: the caller passes once the data write is done");
    Check(writer->WaitBelow(1, 0), "wait below: a job at the caller's slot does not hold it");
    writer->Drain();
}

// A full ring is not handed out twice, and a stopped writer hands out nothing.
void CheckStop() {
    Case("CheckStop");
    Recorder rec;
    auto writer = Make(rec, 1);
    Job* job = writer->Claim();
    Check(job != nullptr, "stop: the only job is free");
    if (job == nullptr) return;
    Fill(job, 0, -1);
    writer->Publish(job);
    writer->Drain();
    writer->Stop();
    Check(writer->Claim() == nullptr, "stop: a stopped writer hands out no job");
}

// The writer thread does its work while the caller is elsewhere: publishing does not wait for it.
void CheckPublishDoesNotWait() {
    Case("CheckPublishDoesNotWait");
    Recorder rec;
    rec.gate_job.store(0);
    auto writer = Make(rec);
    Job* one = writer->Claim();
    Check(one != nullptr, "publish: a job is free");
    if (one == nullptr) return;
    Fill(one, 0, -1);
    const auto start = std::chrono::steady_clock::now();
    writer->Publish(one);
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    Check(took.count() < 50, "publish: it returns while the write is still held");
    rec.gate.store(true);
    writer->Drain();
}
} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("checks: publish, order, publish order, no release, data failure, index failure, reader, wait below, stop\n");
    CheckPublishDoesNotWait();
    CheckOrder();
    CheckPublishOrder();
    CheckNoRelease();
    CheckDataFailure();
    CheckIndexFailure();
    CheckReaderWaits();
    CheckWaitBelow();
    CheckStop();
    if (failures != 0) {
        std::printf("swap writer: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("swap writer PASS: the data write before the index write, the block after both\n");
    return 0;
}
