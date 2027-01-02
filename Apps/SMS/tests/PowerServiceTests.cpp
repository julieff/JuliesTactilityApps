// SPDX-License-Identifier: GPL-3.0-or-later
#include "PowerService.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <functional>

struct State {
    std::atomic<bool> powerSettingReady { false };
    std::atomic<bool> powerRequested { false };
    std::atomic<bool> powerOn { false };
    std::atomic<bool> powerChanging { false };
    std::atomic<bool> powerSettingPending { false };
    std::atomic<bool> powerSettingFailed { false };
    std::atomic<int> powerError { 0 };
    uint32_t powerRequestGeneration = 0;
    unsigned long long savedPowerGeneration = 0;
    bool powerBaselineReady = false;
};

struct Operations {
    a7682e_power::Settings saved {};
    a7682e_power::LoadResult loadResult = a7682e_power::LoadResult::Ready;
    bool saveFails = false;
    int baselineError = 0;
    int onError = 0;
    int offError = 0;
    unsigned onCalls = 0;
    unsigned offCalls = 0;
    unsigned loadFailures = 0;
    unsigned saveFailures = 0;
    unsigned powerFailures = 0;
    bool locked = false;
    std::function<void()> duringSave;
    std::function<void()> duringOn;

    void lock() { assert(!locked); locked = true; }
    void unlock() { assert(locked); locked = false; }
    int establishOff() { return baselineError; }
    a7682e_power::LoadResult load(a7682e_power::Settings& out) {
        out = saved;
        return loadResult;
    }
    bool save(bool enabled, unsigned long long generation) {
        assert(!locked);
        if (duringSave) duringSave();
        if (saveFails) return false;
        saved = { enabled, generation };
        loadResult = a7682e_power::LoadResult::Ready;
        return true;
    }
    int powerOn() {
        ++onCalls;
        if (duringOn) duringOn();
        return onError;
    }
    int powerOff() { ++offCalls; return offError; }
    void reportBaselineFailure(int) { ++powerFailures; }
    void reportLoadFailure() { ++loadFailures; }
    void reportSaveFailure() { ++saveFailures; }
    void reportPowerFailure(bool, int) { ++powerFailures; }
};

static void request(State& state, Operations& ops, bool enabled) {
    ops.lock();
    assert(a7682e_power::request(state, enabled));
    ops.unlock();
}

static void testPowerAndRestart() {
    State state;
    Operations ops;
    ops.saved = { false, 1 };
    assert(!a7682e_power::request(state, true));
    a7682e_power::service(state, ops);
    assert(state.powerSettingReady && !state.powerOn && ops.onCalls == 0);
    assert(a7682e_power::pauseQueuedWork(state, false));
    assert(!a7682e_power::pauseQueuedWork(state, true));

    request(state, ops, true);
    a7682e_power::service(state, ops);
    assert(state.powerOn && !state.powerSettingPending && ops.saved.enabled && ops.onCalls == 1);
    assert(a7682e_power::radioAvailable(state));
    request(state, ops, false);
    assert(!a7682e_power::radioAvailable(state));
    a7682e_power::service(state, ops);
    assert(!state.powerOn && !ops.saved.enabled && ops.offCalls == 1);

    State rebooted;
    a7682e_power::service(rebooted, ops);
    assert(rebooted.powerSettingReady && !rebooted.powerOn && ops.onCalls == 1);
}

static void testStorageFailuresAndRapidChanges() {
    State state;
    Operations ops;
    ops.loadResult = a7682e_power::LoadResult::Error;
    a7682e_power::service(state, ops);
    assert(state.powerSettingFailed && !state.powerSettingReady && !state.powerOn && ops.loadFailures == 1);
    ops.loadResult = a7682e_power::LoadResult::Missing;
    a7682e_power::service(state, ops);
    assert(state.powerOn && state.powerSettingReady && !state.powerSettingFailed);

    request(state, ops, false);
    ops.saveFails = true;
    a7682e_power::service(state, ops);
    assert(!state.powerOn && state.powerSettingPending && state.powerSettingFailed && ops.saveFailures == 1);
    ops.saveFails = false;
    a7682e_power::service(state, ops);
    assert(!state.powerSettingPending && !state.powerSettingFailed && !ops.saved.enabled);

    request(state, ops, true);
    ops.duringSave = [&] { request(state, ops, false); };
    a7682e_power::service(state, ops);
    assert(state.powerSettingPending && !state.powerRequested && !state.powerOn && ops.saved.enabled);
    ops.duringSave = {};
    a7682e_power::service(state, ops);
    assert(!state.powerSettingPending && !ops.saved.enabled && !state.powerOn);
}

static void testHardwareFailures() {
    State state;
    Operations ops;
    ops.baselineError = 7;
    a7682e_power::service(state, ops);
    assert(state.powerError == 7 && !state.powerSettingReady && ops.onCalls == 0);
    ops.baselineError = 0;
    ops.onError = 8;
    a7682e_power::service(state, ops);
    assert(state.powerError == 8 && !state.powerOn && !state.powerBaselineReady);
    ops.onError = 0;
    a7682e_power::service(state, ops);
    assert(state.powerOn && state.powerError == 0);
    request(state, ops, false);
    ops.offError = 9;
    a7682e_power::service(state, ops);
    assert(!state.powerOn && state.powerError == 9 && !state.powerBaselineReady);
    ops.offError = 0;
    a7682e_power::service(state, ops);
    assert(!state.powerOn && state.powerError == 0 && state.powerBaselineReady);
}

static void testPowerOffDuringStartup() {
    State state;
    Operations ops;
    ops.saved.enabled = false;
    a7682e_power::service(state, ops);
    request(state, ops, true);
    ops.duringOn = [&] { request(state, ops, false); };
    a7682e_power::service(state, ops);
    assert(state.powerOn && !state.powerRequested && state.powerSettingPending);
    assert(a7682e_power::pauseQueuedWork(state, false));
    assert(!a7682e_power::pauseQueuedWork(state, true));
    ops.duringOn = {};
    a7682e_power::service(state, ops);
    assert(!state.powerOn && !state.powerRequested && !state.powerSettingPending && !ops.saved.enabled);
}

int main() {
    testPowerAndRestart();
    testStorageFailuresAndRapidChanges();
    testHardwareFailures();
    testPowerOffDuringStartup();
}
