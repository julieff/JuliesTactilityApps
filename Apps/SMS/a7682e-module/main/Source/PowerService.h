// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "PowerSettings.h"

#include <climits>
#include <cstdint>

namespace a7682e_power {

template<typename State>
bool radioAvailable(const State& state) {
    return state.powerOn.load() && state.powerRequested.load();
}

template<typename State>
bool pauseQueuedWork(const State& state, bool resultPending) {
    return !radioAvailable(state) && !resultPending;
}

// The caller holds the control lock.
template<typename State>
bool request(State& state, bool enabled) {
    if (!state.powerSettingReady.load()) return false;
    state.powerRequested.store(enabled);
    ++state.powerRequestGeneration;
    state.powerSettingPending.store(true);
    return true;
}

template<typename State, typename Operations>
void service(State& state, Operations& ops) {
    if (!state.powerBaselineReady) {
        const auto error = ops.establishOff();
        if (error != 0) {
            state.powerError.store(error);
            ops.reportBaselineFailure(error);
            return;
        }
        state.powerBaselineReady = true;
        state.powerError.store(0);
    }

    if (!state.powerSettingReady.load()) {
        Settings saved;
        if (ops.load(saved) == LoadResult::Error) {
            state.powerSettingFailed.store(true);
            ops.reportLoadFailure();
            return;
        }
        state.savedPowerGeneration = saved.generation;
        state.powerRequested.store(saved.enabled);
        state.powerSettingFailed.store(false);
        state.powerSettingReady.store(true);
    }

    if (state.powerSettingPending.load()) {
        ops.lock();
        const bool requested = state.powerRequested.load();
        const uint32_t generation = state.powerRequestGeneration;
        ops.unlock();
        const bool saved = state.savedPowerGeneration != ULLONG_MAX &&
                           ops.save(requested, state.savedPowerGeneration + 1);
        ops.lock();
        if (saved) {
            ++state.savedPowerGeneration;
            if (generation == state.powerRequestGeneration) state.powerSettingPending.store(false);
            state.powerSettingFailed.store(false);
        } else {
            state.powerSettingFailed.store(true);
            ops.reportSaveFailure();
        }
        ops.unlock();
    }

    const bool desired = state.powerRequested.load();
    if (desired != state.powerOn.load()) {
        state.powerChanging.store(true);
        const auto error = desired ? ops.powerOn() : ops.powerOff();
        state.powerError.store(error);
        if (error == 0) state.powerOn.store(desired);
        else {
            state.powerOn.store(false);
            state.powerBaselineReady = false;
            ops.reportPowerFailure(desired, error);
        }
        state.powerChanging.store(false);
    }
}

} // namespace a7682e_power
