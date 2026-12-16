// SPDX-License-Identifier: GPL-3.0-or-later
#include "../main/Source/TrackOrder.h"

#include <algorithm>
#include <cassert>
#include <set>

int main() {
    TrackOrder order;
    order.seed = 12345;

    assert(nextTrackIndex(order, 0, 0, true, true, false, RepeatMode::Off) == -1);
    assert(nextTrackIndex(order, 3, 0, true, true, false, RepeatMode::Off) == 1);
    assert(nextTrackIndex(order, 3, 2, true, true, false, RepeatMode::Off) == -1);
    assert(nextTrackIndex(order, 3, 2, true, true, false, RepeatMode::All) == 0);
    assert(nextTrackIndex(order, 3, 1, true, true, false, RepeatMode::One) == 1);
    assert(nextTrackIndex(order, 3, 2, true, false, false, RepeatMode::Off) == 0);
    assert(nextTrackIndex(order, 3, 0, false, false, false, RepeatMode::Off) == 2);
    assert(nextTrackIndex(order, 3, 2, false, false, false, RepeatMode::Off) == 1);

    // Shuffle visits every track once, then stops without repeat.
    std::set<int32_t> visited {1};
    int32_t current = 1;
    for (int i = 0; i < 4; i++) {
        current = nextTrackIndex(order, 5, current, true, true, true, RepeatMode::Off);
        assert(current >= 0 && current < 5);
        assert(visited.insert(current).second);
    }
    assert(visited.size() == 5);
    assert(nextTrackIndex(order, 5, current, true, true, true, RepeatMode::Off) == -1);

    // Repeat all reshuffles and never repeats the track that just played.
    for (int i = 0; i < 50; i++) {
        const int32_t next = nextTrackIndex(order, 5, current, true, true, true, RepeatMode::All);
        assert(next >= 0 && next < 5 && next != current);
        current = next;
    }

    // Previous goes back through the shuffled order.
    const int32_t first = nextTrackIndex(order, 5, 0, true, false, true, RepeatMode::Off);
    assert(nextTrackIndex(order, 5, first, false, false, true, RepeatMode::Off) == 0);

    // A single track repeats with repeat all and keeps shuffle valid.
    assert(nextTrackIndex(order, 1, 0, true, true, true, RepeatMode::All) == 0);
    assert(nextTrackIndex(order, 1, 0, true, true, true, RepeatMode::Off) == -1);

    // A new queue of the same size plays all its tracks, wherever the previous one was left.
    TrackOrder replaced;
    replaced.seed = 12345;
    current = 0;
    for (int i = 0; i < 3; i++) current = nextTrackIndex(replaced, 5, current, true, true, true, RepeatMode::Off);
    replaced.reset();
    visited = {current};
    for (int i = 0; i < 4; i++) {
        current = nextTrackIndex(replaced, 5, current, true, true, true, RepeatMode::Off);
        assert(current >= 0 && current < 5);
        assert(visited.insert(current).second);
    }
    assert(visited.size() == 5);
    return 0;
}
