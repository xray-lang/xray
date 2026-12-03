// Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
#include "wheel.hpp"

#include <atomic>
#include <chrono>
#include <iterator>
#include <cstdio>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::milliseconds;
using Nanoseconds = std::chrono::nanoseconds;

static void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}

static double elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::nano>(Clock::now() - start).count();
}

// Do not rely on a particular standard library's uniform distribution mapping.
static unsigned delay(std::mt19937 &random, unsigned limit) {
    return 1 + random() % limit;
}

template <class Queue> static void verify() {
    auto wheel = std::make_unique<Queue>();
    // Reuse a wait record after cancelling it. A late cancellation carrying
    // its old generation must leave the new timer armed.
    Timer reused;
    wheel->arm(reused, 7);
    auto stale = reused.generation;
    require(wheel->cancel(reused, stale), "cancellation missed an armed timer");
    wheel->arm(reused, 20);
    require(!wheel->cancel(reused, stale), "obsolete cancellation claimed a new wait");
    auto observe = [](Timer &timer, Tick now) {
        require(timer.deadline == now && timer.fires == 1, "early or repeated delivery");
    };
    while (!wheel->advance(20, observe)) {
    }
    require(reused.fires == 1 && !wheel->cancel(reused, reused.generation),
            "fired wait still armed");

    constexpr unsigned count = 7000;
    std::vector<Timer> timers(count);
    std::vector<bool> cancelled(count);
    std::mt19937 random(4601);
    constexpr Tick boundaries[] = {63,   64,   65,   255,  256,   257,   1023,  1024,  1025,   4095,
                                   4096, 8191, 8192, 8193, 16383, 16384, 16385, 65536, 1048576};
    for (unsigned i = 0; i < count; ++i) {
        Tick distance = i < std::size(boundaries) ? boundaries[i] : delay(random, 80000);
        // Exercise a deadline denser than the per-advance budget.
        if (i > count / 2)
            distance = 8192;
        wheel->arm(timers[i], 20 + distance);
        if (i % 13 == 0) {
            cancelled[i] = true;
            require(wheel->cancel(timers[i], timers[i].generation), "live cancellation failed");
        }
    }
    Tick target = 20 + 1048576;
    unsigned turns = 0;
    while (!wheel->advance(target, observe))
        ++turns;
    require(turns > 0 && wheel->next_wake() == never, "bounded drain did not finish");
    for (unsigned i = 0; i < count; ++i)
        require(timers[i].fires == (cancelled[i] ? 0u : 1u), "missing or cancelled delivery");
}

// A timer racing a remote cancellation has exactly one winning outcome.
template <class Queue> static void verify_racing_cancels() {
    auto wheel = std::make_unique<Queue>();
    std::vector<Timer> timers(4096);
    std::vector<bool> claimed(timers.size(), false);
    for (auto &timer : timers)
        wheel->arm(timer, 8192);
    std::atomic<bool> ready{false};
    std::thread canceller([&] {
        ready.store(true, std::memory_order_release);
        for (std::size_t i = 0; i < timers.size(); i += 2)
            claimed[i] = wheel->cancel(timers[i], timers[i].generation);
    });
    while (!ready.load(std::memory_order_acquire))
        std::this_thread::yield();
    while (!wheel->advance(8192, [](Timer &, Tick) {})) {
    }
    canceller.join();
    for (std::size_t i = 0; i < timers.size(); ++i)
        require(timers[i].fires == (claimed[i] ? 0u : 1u),
                "remote cancellation and delivery disagree");
    require(wheel->next_wake() == never, "race left a pending wake");
}

// Compare wheel publication against an independent table of absolute times
// across cancellations, rearming, ring wraps and multi-level cascades.
template <class Queue> static void verify_interleaved() {
    auto wheel = std::make_unique<Queue>();
    std::array<Timer, 64> timers{};
    std::array<Tick, 64> expected{};
    expected.fill(never);
    Tick time = 800000;
    std::mt19937 random(97891);
    auto observe = [&](Timer &timer, Tick tick) {
        auto position = static_cast<std::size_t>(&timer - timers.data());
        require(expected.at(position) == tick, "unexpected delivery in mixed trace");
        expected[position] = never;
    };
    while (!wheel->advance(time, observe)) {
    }
    auto compare = [&] {
        auto first = *std::min_element(expected.begin(), expected.end());
        Tick wake = wheel->next_wake();
        if (first == never)
            require(wake == never, "nonempty wheel with no live wait");
        else
            require(wake > time && wake <= first, "maintenance wake skipped an earlier deadline");
    };
    for (unsigned step = 0; step < 1500; ++step) {
        auto index = random() % timers.size();
        auto &timer = timers[index];
        if (expected[index] != never) {
            require(wheel->cancel(timer, timer.generation), "live wait not removed");
            expected[index] = never;
        }
        if (step % 7) {
            expected[index] = time + delay(random, step % 2 ? 1200 : 2000000);
            wheel->arm(timer, expected[index]);
        }
        compare();
        time += step % 19 ? delay(random, 125) : 150000;
        while (!wheel->advance(time, observe)) {
        }
        for (Tick pending : expected)
            require(pending > time, "missed a due timer");
        compare();
    }
}

template <class Queue> static double set_cancel(unsigned count) {
    auto wheel = std::make_unique<Queue>();
    Timer timer;
    auto start = Clock::now();
    for (unsigned i = 0; i < count; ++i) {
        wheel->arm(timer, 1000 + i % 5000);
        require(wheel->cancel(timer, timer.generation), "failed to stop timer");
    }
    double ns = elapsed(start);
    require(timer.generation == count && timer.fires == 0 && wheel->next_wake() == never,
            "unexpected set and cancel result");
    return ns / count;
}

template <class Queue> static double expire_random(unsigned count) {
    auto wheel = std::make_unique<Queue>();
    std::vector<Timer> timers(count);
    std::vector<unsigned> delays(count);
    std::mt19937 random(4601);
    for (auto &value : delays)
        value = delay(random, 1000);
    auto start = Clock::now();
    for (unsigned i = 0; i < count; ++i)
        wheel->arm(timers[i], delays[i]);
    Tick fired = 0;
    auto publish = [&](Timer &timer, Tick tick) {
        require(timer.deadline == tick, "incorrect expiry tick");
        ++fired;
    };
    while (!wheel->advance(1000, publish)) {
    }
    double ns = elapsed(start);
    require(fired == count, "short expiry workload");
    for (const auto &timer : timers)
        require(timer.fires == 1, "timer fire count mismatch");
    return ns / count;
}

struct QueryTimes {
    double unchanged;
    double after_cancel;
};

template <class Queue> static QueryTimes next_wake(unsigned count) {
    auto wheel = std::make_unique<Queue>();
    Timer survivor, first;
    // The first deadline is common to all layouts, the rest of the queue
    // spans the near and far indices.
    wheel->arm(survivor, 60);
    std::vector<Timer> other(1000);
    std::mt19937 random(4601);
    for (auto &timer : other)
        wheel->arm(timer, 1001 + delay(random, 80000));
    require(wheel->next_wake() == 60, "wrong first wake");
    auto start = Clock::now();
    Tick sum = 0;
    for (unsigned i = 0; i < count; ++i)
        sum += wheel->next_wake();
    double unchanged = elapsed(start) / count;
    require(sum == Tick(60) * count, "cached deadline mismatch");
    double total = 0;
    for (unsigned i = 0; i < count; ++i) {
        wheel->arm(first, 1 + i % 57);
        require(wheel->next_wake() == first.deadline, "new first wake missing");
        require(wheel->cancel(first, first.generation), "failed to remove first wake");
        start = Clock::now();
        Tick wake = wheel->next_wake();
        total += elapsed(start);
        require(wake == 60, "wrong wake after earliest cancellation");
    }
    return {unchanged, total / count};
}

template <class Service> static void service_with_busy_owner(Service service) {
    std::atomic<bool> ready{false};
    std::atomic<bool> start{false};
    std::atomic<bool> done{false};
    Clock::time_point epoch;
    std::exception_ptr failed;
    std::thread helper([&] {
        ready.store(true, std::memory_order_release);
        while (!start.load(std::memory_order_acquire))
            std::this_thread::yield();
        try {
            service(epoch);
        } catch (...) {
            failed = std::current_exception();
        }
        done.store(true, std::memory_order_release);
    });
    while (!ready.load(std::memory_order_acquire))
        std::this_thread::yield();
    epoch = Clock::now();
    start.store(true, std::memory_order_release);
    std::uint64_t work = 1;
    while (!done.load(std::memory_order_acquire)) {
        for (unsigned i = 0; i < 256; ++i)
            work = std::rotl(work + i, 17) ^ UINT64_C(0xa0761d6478bd642f);
    }
    // Consuming the recurrence keeps the owner computing through the sample.
    static volatile std::uint64_t sink;
    sink = work;
    (void) sink;
    helper.join();
    if (failed)
        std::rethrow_exception(failed);
}

static double p99(std::vector<std::int64_t> &lateness) {
    std::sort(lateness.begin(), lateness.end());
    require(lateness.front() >= 0, "timer fired before its deadline");
    return static_cast<double>(lateness[lateness.size() - 1 - lateness.size() / 100]);
}

// All tasks are armed before a common epoch. An idle worker services the
// owner's wheel and publishes each wake timestamp while the owner computes.
template <class Queue> static double busy_owner(unsigned count, unsigned span) {
    auto wheel = std::make_unique<Queue>();
    std::vector<Timer> timers(count);
    std::mt19937 random(4601);
    for (auto &timer : timers)
        wheel->arm(timer, delay(random, span));
    std::vector<std::int64_t> lateness(count);
    service_with_busy_owner([&](Clock::time_point epoch) {
        unsigned fired = 0;
        while (fired < count) {
            Tick wake = wheel->next_wake();
            require(wake != never && wake <= span, "pending timers have no wake");
            std::this_thread::sleep_until(epoch + Milliseconds(wake));
            auto now = std::chrono::duration_cast<Milliseconds>(Clock::now() - epoch).count();
            auto publish = [&](Timer &timer, Tick tick) {
                require(tick == timer.deadline && fired < count, "invalid stolen expiry");
                auto overdue = Clock::now() - (epoch + Milliseconds(tick));
                lateness[fired++] = std::chrono::duration_cast<Nanoseconds>(overdue).count();
            };
            while (!wheel->advance(static_cast<Tick>(now), publish)) {
            }
        }
    });
    for (auto &timer : timers)
        require(timer.fires == 1, "stolen timer was lost or duplicated");
    return p99(lateness);
}

// Same two threads, owner load, deadlines and wake timestamp collection. A
// pre-sorted deadline array shows the host's scheduling jitter independently.
static double busy_owner_clock_control(unsigned count, unsigned span) {
    std::vector<unsigned> deadlines(count);
    std::mt19937 random(4601);
    for (auto &value : deadlines)
        value = delay(random, span);
    std::sort(deadlines.begin(), deadlines.end());
    std::vector<std::int64_t> lateness(count);
    service_with_busy_owner([&](Clock::time_point epoch) {
        for (unsigned i = 0; i < count; ++i) {
            auto due = epoch + Milliseconds(deadlines[i]);
            if (!i || deadlines[i] != deadlines[i - 1])
                std::this_thread::sleep_until(due);
            lateness[i] = std::chrono::duration_cast<Nanoseconds>(Clock::now() - due).count();
        }
    });
    return p99(lateness);
}

template <class Shape> static void sample(bool quick) {
    using Queue = Wheel<Shape>;
    verify<Queue>();
    verify_interleaved<Queue>();
    verify_racing_cancels<Queue>();
    auto stop = set_cancel<Queue>(quick ? 1000 : 1000000);
    auto expire = expire_random<Queue>(quick ? 1000 : 100000);
    auto query = next_wake<Queue>(quick ? 100 : 10000);
    auto p99 = busy_owner<Queue>(quick ? 200 : 10000, quick ? 10 : 1000);
    std::printf("{\"set_cancel_ns\":%.6f,\"all_expire_ns_per_timer\":%.6f,"
                "\"next_cached_ns\":%.6f,\"next_after_cancel_ns\":%.6f,"
                "\"busy_owner_p99_ns\":%.0f,\"worker_bytes\":%zu,\"wait_record_bytes\":%zu}\n",
                stop, expire, query.unchanged, query.after_cancel, p99, sizeof(Queue),
                sizeof(Timer));
}

int main(int argc, char **argv) {
    try {
        require(argc == 2 || (argc == 3 && std::string(argv[2]) == "--quick"),
                "usage: benchmark beam|64|256|1024|clock [--quick]");
        std::string which(argv[1]);
        if (which == "beam")
            sample<Beam>(argc == 3);
        else if (which == "64")
            sample<Hierarchy<6, 6>>(argc == 3);
        else if (which == "256")
            sample<Hierarchy<8, 4>>(argc == 3);
        else if (which == "1024")
            sample<Hierarchy<10, 3>>(argc == 3);
        else if (which == "clock") {
            auto latency = busy_owner_clock_control(argc == 3 ? 200 : 10000, argc == 3 ? 10 : 1000);
            std::printf("{\"busy_owner_p99_ns\":%.0f}\n", latency);
        } else
            throw std::invalid_argument("unknown timer geometry");
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
