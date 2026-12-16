// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#if __has_include(<tactility/std/vector.hpp>)
#include <tactility/std/vector.hpp>
using TrackIndexVector = tt::std::vector<int32_t>;
#else
using TrackIndexVector = std::vector<int32_t>;
#endif

enum class RepeatMode : uint8_t { Off, All, One };

struct TrackOrder {
    TrackIndexVector order;
    size_t cursor = 0;
    uint32_t seed = 1;

    void reset() {
        order.clear();
        cursor = 0;
    }

    uint32_t random() {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return seed;
    }

    // Shuffles all tracks, with the first one at the front.
    void rebuild(size_t count, int32_t first) {
        order.resize(count);
        for (size_t i = 0; i < count; i++) order[i] = static_cast<int32_t>(i);
        for (size_t i = count; i > 1; i--) std::swap(order[i - 1], order[random() % i]);
        for (size_t i = 0; i < count; i++) {
            if (order[i] == first) {
                std::swap(order[0], order[i]);
                break;
            }
        }
        cursor = 0;
    }
};

// Returns the track to play after `current`, or -1 when playback ends. Automatic advance stops at the end
// unless repeat is on. Next and previous buttons always wrap.
inline int32_t nextTrackIndex(TrackOrder& shuffle, size_t count, int32_t current, bool forward, bool automatic,
                              bool shuffleOn, RepeatMode repeat) {
    if (count == 0 || current < 0 || static_cast<size_t>(current) >= count) return -1;
    if (automatic && repeat == RepeatMode::One) return current;
    const bool wrap = !automatic || repeat == RepeatMode::All;

    if (!shuffleOn) {
        const int64_t next = static_cast<int64_t>(current) + (forward ? 1 : -1);
        if (next >= 0 && static_cast<size_t>(next) < count) return static_cast<int32_t>(next);
        if (!wrap) return -1;
        return forward ? 0 : static_cast<int32_t>(count - 1);
    }

    if (shuffle.order.size() != count || shuffle.cursor >= count || shuffle.order[shuffle.cursor] != current) {
        shuffle.rebuild(count, current);
    }
    if (forward) {
        if (shuffle.cursor + 1 < count) return shuffle.order[++shuffle.cursor];
        if (!wrap) return -1;
        shuffle.rebuild(count, current);
        if (count > 1) shuffle.cursor = 1;
        return shuffle.order[shuffle.cursor];
    }
    if (shuffle.cursor > 0) return shuffle.order[--shuffle.cursor];
    if (!wrap) return -1;
    shuffle.cursor = count - 1;
    return shuffle.order[shuffle.cursor];
}
