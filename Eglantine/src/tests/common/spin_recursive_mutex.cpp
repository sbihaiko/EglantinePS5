// SPDX-FileCopyrightText: Copyright 2026 Lichii Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/spin_recursive_mutex.h"

namespace {

using Common::SpinRecursiveMutex;

} // Anonymous namespace

TEST_CASE("SpinRecursiveMutex lets its owner re-enter and keeps the lock", "[spin_mutex]") {
    SpinRecursiveMutex mutex;

    REQUIRE_FALSE(mutex.HeldByCurrentThread());
    REQUIRE(mutex.try_lock());
    REQUIRE(mutex.HeldByCurrentThread());
    // A second acquisition on the owner is a re-entry, not a wait.
    REQUIRE(mutex.try_lock());
    mutex.lock();
    mutex.lock();

    // Another thread cannot take a lock its owner still holds.
    std::atomic<bool> other_took{true};
    std::thread other{[&] { other_took.store(mutex.try_lock()); }};
    other.join();
    REQUIRE_FALSE(other_took.load());

    // Three unlocks leave one recursion level held.
    mutex.unlock();
    mutex.unlock();
    mutex.unlock();
    REQUIRE(mutex.HeldByCurrentThread());

    std::atomic<bool> other_took_again{true};
    std::thread again{[&] { other_took_again.store(mutex.try_lock()); }};
    again.join();
    REQUIRE_FALSE(other_took_again.load());

    // The last unlock frees the mutex for another thread.
    mutex.unlock();
    REQUIRE_FALSE(mutex.HeldByCurrentThread());
    std::atomic<bool> reacquired{false};
    std::thread last{[&] {
        reacquired.store(mutex.try_lock());
        if (reacquired.load()) {
            mutex.unlock();
        }
    }};
    last.join();
    REQUIRE(reacquired.load());
}

TEST_CASE("SpinRecursiveMutex hands a contended lock to its sleeping waiter", "[spin_mutex]") {
    SpinRecursiveMutex mutex;
    std::mutex gate_mutex;
    std::condition_variable gate;
    bool acquired{false};
    std::atomic<bool> held_by_waiter{false};
    std::atomic<bool> release{false};

    mutex.lock();
    const std::uint64_t wakes_before = Common::g_spin_wake_count.load(std::memory_order_relaxed);

    std::thread waiter{[&] {
        mutex.lock();
        held_by_waiter.store(mutex.HeldByCurrentThread(), std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock{gate_mutex};
            acquired = true;
        }
        gate.notify_one();
        // Hold the lock until the main thread has checked the wake, so no later unlock can run.
        while (!release.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        mutex.unlock();
    }};

    // The sleeper count rises only after the waiter has left the spin loop and armed its sleep,
    // so the unlock below cannot be taken by the spin path.
    while (mutex.SleeperCount() == 0) {
        std::this_thread::yield();
    }
    REQUIRE(mutex.SleeperCount() == 1u);
    REQUIRE_FALSE(held_by_waiter.load(std::memory_order_acquire));

    mutex.unlock();

    bool observed{false};
    {
        std::unique_lock<std::mutex> lock{gate_mutex};
        observed = gate.wait_for(lock, std::chrono::seconds(5), [&] { return acquired; });
    }
    bool single_wake{false};
    bool waiter_held{false};
    if (observed) {
        // The waiter still holds the lock, so this one wake can only be the unlock above.
        single_wake =
            Common::g_spin_wake_count.load(std::memory_order_relaxed) == wakes_before + 1u;
        waiter_held = held_by_waiter.load(std::memory_order_acquire);
        release.store(true, std::memory_order_release);
        waiter.join();
    } else {
        // A missing wake is the defect under test: detach so the harness reports it instead of
        // hanging on a thread that never returns.
        waiter.detach();
    }
    REQUIRE(observed);
    REQUIRE(waiter_held);
    REQUIRE(single_wake);
    REQUIRE_FALSE(mutex.HeldByCurrentThread());
}

TEST_CASE("SpinRecursiveMutex wakes exactly one of two sleepers on unlock", "[spin_mutex]") {
    SpinRecursiveMutex mutex;
    std::atomic<int> acquisitions{0};
    std::atomic<bool> release{false};

    // The main thread holds the lock while both workers leave the spin loop and sleep.
    mutex.lock();

    const auto worker = [&] {
        mutex.lock();
        acquisitions.fetch_add(1);
        while (!release.load(std::memory_order_relaxed)) {
            std::this_thread::yield();
        }
        mutex.unlock();
    };
    std::thread first{worker};
    std::thread second{worker};

    while (mutex.SleeperCount() < 2) {
        std::this_thread::yield();
    }
    REQUIRE(mutex.SleeperCount() == 2u);

    const std::uint64_t wakes_before = Common::g_spin_wake_count.load(std::memory_order_relaxed);
    mutex.unlock(); // notify_one, not notify_all, must wake exactly one sleeper.

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (acquisitions.load() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    const bool woke_one = acquisitions.load() != 0;
    bool single_wake{false};
    bool one_left_asleep{false};
    if (woke_one) {
        // The woken worker holds the lock until `release`, so no other wake can have run.
        single_wake =
            Common::g_spin_wake_count.load(std::memory_order_relaxed) == wakes_before + 1u;
        one_left_asleep = mutex.SleeperCount() == 1u;
        release.store(true, std::memory_order_relaxed);
        first.join();
        second.join();
    } else {
        // A missing wake is the defect under test: detach so the harness reports it instead of
        // hanging on threads that never return.
        first.detach();
        second.detach();
    }
    REQUIRE(woke_one);
    REQUIRE(single_wake);
    REQUIRE(one_left_asleep);
    REQUIRE(acquisitions.load() == 2);
    REQUIRE_FALSE(mutex.HeldByCurrentThread());
}

TEST_CASE("SpinRecursiveMutex try_lock claims a free lock that still counts sleepers",
          "[spin_mutex]") {
    SpinRecursiveMutex mutex;
    // Two waiters are asleep and the lock is free, so the state word holds the sleeper bits only.
    // A fast path that asks for state == 0 refuses this free lock and fails where lock() succeeds.
    mutex.SeedSleepersForTest(2u);
    REQUIRE(mutex.try_lock());
    REQUIRE(mutex.HeldByCurrentThread());
    // The claim leaves both sleepers counted: their wake still belongs to this lock.
    REQUIRE(mutex.SleeperCount() == 2u);
    mutex.unlock();
    REQUIRE_FALSE(mutex.HeldByCurrentThread());
    REQUIRE(mutex.SleeperCount() == 2u);
}

TEST_CASE("SpinRecursiveMutex serialises re-entrant critical sections", "[spin_mutex]") {
    SpinRecursiveMutex mutex;
    std::atomic<int> inside{0};
    std::atomic<int> overlaps{0};
    std::atomic<long long> counter{0};
    constexpr int threads = 4;
    constexpr int iterations = 2000;

    std::vector<std::thread> workers;
    workers.reserve(threads);
    for (int thread = 0; thread < threads; ++thread) {
        workers.emplace_back([&] {
            for (int iteration = 0; iteration < iterations; ++iteration) {
                mutex.lock();
                mutex.lock();
                if (inside.fetch_add(1) != 0) {
                    overlaps.fetch_add(1);
                }
                const long long value = counter.load();
                counter.store(value + 1);
                inside.fetch_sub(1);
                mutex.unlock();
                mutex.unlock();
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }

    REQUIRE(overlaps.load() == 0);
    REQUIRE(counter.load() == static_cast<long long>(threads) * iterations);
    REQUIRE_FALSE(mutex.HeldByCurrentThread());
    REQUIRE(mutex.try_lock());
    mutex.unlock();
}
