// Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
// Standalone geometry prototypes for a millisecond, stealable timer wheel.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <mutex>
#include <stdexcept>

using Tick = std::uint64_t;
constexpr Tick never = std::numeric_limits<Tick>::max();

struct Timer {
    Timer *previous = nullptr;
    Timer *next = nullptr;
    unsigned bucket = 0;
    bool armed = false;
    Tick deadline = 0;
    std::uint64_t generation = 0;
    unsigned fires = 0;
};

// The archived BEAM near/far geometry groups 512 pointer slots per count.
// Two groups may be cut short by the requested interval or a ring wrap.
struct Beam {
    static constexpr unsigned width = 16384;
    static constexpr unsigned levels = 2;
    static constexpr bool caches_next = true;
    static constexpr unsigned shift(unsigned level) {
        return level == 0 ? 0 : 13;
    }
    static constexpr Tick promotion(unsigned level) {
        return level == 0 ? 0 : 8192;
    }
    std::array<unsigned, width * levels / 512> occupied{};
    std::array<unsigned, levels> populated{};

    void changed(unsigned bucket, bool present) {
        if (present) {
            ++occupied[bucket / 512];
            ++populated[bucket / width];
        } else {
            --occupied[bucket / 512];
            --populated[bucket / width];
        }
    }

    unsigned first(const Timer *const *slots, unsigned base, unsigned start) const {
        if (!populated[base / width])
            return width;
        for (unsigned remaining = width; remaining;) {
            unsigned count = std::min(512 - start % 512, remaining);
            if (occupied[(base + start) / 512]) {
                for (unsigned i = 0; i < count; ++i)
                    if (slots[base + start + i])
                        return start + i;
            }
            remaining -= count;
            start = (start + count) % width;
        }
        return width;
    }
};

template <unsigned Bits, unsigned Levels> struct Hierarchy {
    static constexpr unsigned width = 1u << Bits;
    static constexpr unsigned levels = Levels;
    static constexpr bool caches_next = false;
    static constexpr unsigned shift(unsigned level) {
        return level * Bits;
    }
    static constexpr Tick promotion(unsigned) {
        return 0;
    }
    std::array<std::uint64_t, width * levels / 64> occupied{};
    std::array<std::uint64_t, levels> groups{};

    void changed(unsigned bucket, bool present) {
        auto &word = occupied[bucket / 64];
        auto &summary = groups[bucket / width];
        const auto bit = UINT64_C(1) << (bucket % 64);
        const auto group = UINT64_C(1) << ((bucket % width) / 64);
        if (present) {
            word |= bit;
            summary |= group;
        } else {
            word &= ~bit;
            if (!word)
                summary &= ~group;
        }
    }

    unsigned first(const Timer *const *, unsigned base, unsigned start) const {
        unsigned word = start / 64;
        auto same = occupied[(base / 64) + word] & (~UINT64_C(0) << (start % 64));
        if (same)
            return word * 64 + std::countr_zero(same);
        auto summary = groups[base / width];
        if (!summary)
            return width;
        auto after = summary & (~UINT64_C(0) << (word + 1));
        word = std::countr_zero(after ? after : summary);
        return word * 64 + std::countr_zero(occupied[(base / 64) + word]);
    }
};

// The same lock, intrusive wait record, generation protocol and advancement
// budget are used by every geometry. Callbacks only publish a wake, and may
// not call the wheel while its lock is held.
template <class Shape> class Wheel {
    static constexpr unsigned width = Shape::width;
    static constexpr unsigned levels = Shape::levels;
    std::array<Timer *, width * levels> slots{};
    Shape index{};
    std::mutex lock;
    Tick cursor = 0;
    Tick cached = never;
    bool cache_valid = true;
    int draining = -1;

    static unsigned bucket_at(unsigned level, Tick tick) {
        return level * width + static_cast<unsigned>((tick >> Shape::shift(level)) % width);
    }

    Tick insert(Timer &timer) {
        auto delta = timer.deadline - cursor;
        unsigned level = 0;
        while (level + 1 < levels && delta >= (Tick(width) << Shape::shift(level)))
            ++level;
        auto shift = Shape::shift(level);
        Tick visit = ((timer.deadline >> shift) << shift) - Shape::promotion(level);
        unsigned bucket = bucket_at(level, visit);
        auto &head = slots[bucket];
        if (!head)
            index.changed(bucket, true);
        timer.bucket = bucket;
        timer.previous = nullptr;
        timer.next = head;
        if (head)
            head->previous = &timer;
        head = &timer;
        return visit;
    }

    void unlink(Timer &timer) {
        if (timer.previous)
            timer.previous->next = timer.next;
        else
            slots[timer.bucket] = timer.next;
        if (timer.next)
            timer.next->previous = timer.previous;
        if (!slots[timer.bucket])
            index.changed(timer.bucket, false);
    }

    Tick next_locked() {
        if (draining >= 0)
            return cursor;
        if constexpr (Shape::caches_next)
            if (cache_valid)
                return cached;
        Tick best = never;
        for (unsigned level = 0; level < levels; ++level) {
            auto shift = Shape::shift(level);
            Tick start = (cursor >> shift) + 1;
            unsigned first = static_cast<unsigned>(start % width);
            unsigned slot = index.first(slots.data(), level * width, first);
            if (slot != width) {
                auto distance = (slot + width - first) % width;
                best = std::min(best, (start + distance) << shift);
            }
        }
        if constexpr (Shape::caches_next) {
            cached = best;
            cache_valid = true;
        }
        return best;
    }

  public:
    // All candidates share the archive's smaller far-wheel horizon.
    static constexpr Tick horizon = Tick(8192) * 16384 - 1;

    void arm(Timer &timer, Tick deadline) {
        std::lock_guard guard(lock);
        if (timer.armed || deadline <= cursor || deadline - cursor > horizon)
            throw std::logic_error("invalid timer registration");
        timer.deadline = deadline;
        timer.armed = true;
        ++timer.generation;
        Tick visit = insert(timer);
        if constexpr (Shape::caches_next)
            if (cache_valid)
                cached = std::min(cached, visit);
    }

    bool cancel(Timer &timer, std::uint64_t generation) {
        std::lock_guard guard(lock);
        if (!timer.armed || timer.generation != generation)
            return false;
        if constexpr (Shape::caches_next) {
            unsigned level = timer.bucket / width;
            unsigned shift = Shape::shift(level);
            if (((timer.deadline >> shift) << shift) - Shape::promotion(level) == cached)
                cache_valid = false;
        }
        unlink(timer);
        timer.armed = false;
        return true;
    }

    Tick next_wake() {
        std::lock_guard guard(lock);
        return next_locked();
    }

    template <class Notify> bool advance(Tick target, Notify &&notify) {
        std::lock_guard guard(lock);
        if (target < cursor)
            throw std::logic_error("clock went backwards");
        unsigned budget = 128;
        for (;;) {
            if (draining < 0) {
                Tick next = next_locked();
                if (next > target) {
                    cursor = target;
                    return true;
                }
                cursor = next;
                if constexpr (Shape::caches_next)
                    cache_valid = false;
                draining = levels - 1;
            }
            auto level = static_cast<unsigned>(draining);
            auto stride = Tick(1) << Shape::shift(level);
            if (cursor % stride == 0) {
                unsigned bucket = bucket_at(level, cursor);
                while (Timer *timer = slots[bucket]) {
                    if (!budget)
                        return false;
                    --budget;
                    unlink(*timer);
                    if (timer->deadline == cursor) {
                        timer->armed = false;
                        ++timer->fires;
                        notify(*timer, cursor);
                    } else {
                        insert(*timer);
                    }
                }
            }
            --draining;
        }
    }
};
