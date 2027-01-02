// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <AppLocalisation.h>
#include <app/instance.h>
#include <app/stream.h>
#include <tactility/concurrent/task_event_group.h>
#include <tactility/freertos/task.h>
#include <lvgl/lvgl.h>
#include <lvgl_window_manager/window_manager.h>

#include "TrackOrder.h"

constexpr auto* MUSIC_PLAYER_TAG = "MusicPlayer";

struct MusicTrack {
    std::string path;
    std::string title;
    std::string artist;
    std::string album;
    uint32_t durationSeconds = 0;
};

enum class MusicPlaybackState : uint8_t {
    Idle,
    Opening,
    Playing,
    Paused,
};

enum class MusicPlayerView : uint8_t {
    Library,
    Player,
    Settings,
};

struct MusicBrowserEntry {
    std::string name;
    std::string path;
    bool isDirectory = false;
};

struct MusicResumeState {
    std::string path;
    int64_t positionMillis = 0;
    int64_t warmupOffset = 0;
    int64_t targetOffset = 0;
    int64_t fileSize = 0;
    int64_t modifiedTime = 0;
};

struct MusicPlayerContext {
    AppInstanceId appInstanceId = 0;
    // Guard picker state with the LVGL lock; do not hold it during teardown.
    AppInstanceId folderPickerInstanceId = 0;
    bool folderPickerStreamSubscribed = false;
    bool folderPickerClosing = false;
    TaskEventGroup* appEventGroup = nullptr;
    AppStream folderPickerStream {};
    std::array<uint8_t, 1024> folderPickerBuffer {};
    WindowId window = 0;
    lv_obj_t* root = nullptr;
    MusicPlayerView view = MusicPlayerView::Library;
    MusicPlayerView returnView = MusicPlayerView::Library;
    lv_timer_t* viewTimer = nullptr;
    lv_timer_t* folderTimer = nullptr;
    std::mutex folderScanMutex;
    std::string pendingFolderPath;
    uint32_t folderScanGeneration = 0;
    std::atomic<bool> folderScanRequested{false};
    std::atomic<bool> folderScanCompleted{false};

    std::mutex tracksMutex;
    std::vector<MusicTrack> tracks;
    std::vector<MusicTrack> playbackQueue;
    TrackOrder shuffleOrder;
    std::vector<MusicBrowserEntry> browserEntries;
    int32_t selectedTrackIndex = -1;

    std::mutex outputMutex;
    std::vector<std::string> outputNames;
    std::string selectedOutputName;

    std::mutex controlMutex;
    bool startPending = false;
    int32_t requestedTrackIndex = -1;
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> shuffleEnabled{false};
    std::atomic<RepeatMode> repeatMode{RepeatMode::Off};
    std::atomic<bool> pauseRequested{false};
    std::atomic<bool> shutdown{false};
    std::atomic<MusicPlaybackState> playbackState{MusicPlaybackState::Idle};
    std::atomic<int32_t> currentTrackIndex{-1};
    std::atomic<uint32_t> currentTimeSeconds{0};
    std::atomic<uint32_t> totalTimeSeconds{0};
    std::atomic<TaskHandle_t> task{nullptr};
    std::atomic<bool> scanTaskRunning{false};
    std::atomic<bool> resumeEnabled{false};
    std::atomic<bool> resumeSettingsDirty{false};
    MusicResumeState resume;

    std::mutex statusMutex;
    std::string statusText = tr("Ready");

    std::string folderPath = "/sdcard";
    uint8_t volumePercent = 80;
    bool updatingVolumeSlider = false;

    lv_obj_t* browserPathLabel = nullptr;
    lv_obj_t* browserList = nullptr;
    lv_obj_t* miniTitleLabel = nullptr;
    lv_obj_t* miniArtistLabel = nullptr;
    lv_obj_t* miniPlayButtonLabel = nullptr;
    lv_obj_t* outputDropdown = nullptr;
    lv_obj_t* stopButton = nullptr;
    lv_obj_t* volumeSlider = nullptr;
    lv_obj_t* volumeLabel = nullptr;
    lv_obj_t* trackTitleLabel = nullptr;
    lv_obj_t* trackArtistLabel = nullptr;
    lv_obj_t* trackAlbumLabel = nullptr;
    lv_obj_t* playbackStatusLabel = nullptr;
    lv_obj_t* progressBar = nullptr;
    lv_obj_t* progressLabel = nullptr;
    lv_obj_t* playButtonLabel = nullptr;
    lv_obj_t* shuffleButton = nullptr;
    lv_obj_t* repeatButton = nullptr;
    lv_obj_t* repeatLabel = nullptr;
    lv_timer_t* refreshTimer = nullptr;
};

/** Builds the current view in a new window. Requires the LVGL lock. */
void musicPlayerOpenWidgets(lv_obj_t* root, MusicPlayerContext* context);
/** Deletes the timers and forgets the widgets. Requires the LVGL lock. */
void musicPlayerDestroyWidgets(MusicPlayerContext* context);
void musicPlayerTaskEntry(void* param);
bool musicPlayerStartTask(MusicPlayerContext* context);
void musicPlayerLoadResumeState(MusicPlayerContext* context);
bool musicPlayerStartScanTask(MusicPlayerContext* context);
void musicPlayerScanFolder(MusicPlayerContext* context, const std::string& path, const std::string& pinnedTrackPath = {});
std::string musicPlayerGetFolderPath(MusicPlayerContext* context);
void musicPlayerHandleFolderPickerResult(MusicPlayerContext* context, AppInstanceId instanceId, int32_t result);
bool musicPlayerStopFolderPicker(MusicPlayerContext* context);
void musicPlayerRequestStart(MusicPlayerContext* context, int32_t trackIndex);
void musicPlayerRequestStartWithQueue(MusicPlayerContext* context, std::vector<MusicTrack> queue, int32_t trackIndex);
void musicPlayerRequestQueueStart(MusicPlayerContext* context, int32_t trackIndex);
void musicPlayerRequestStop(MusicPlayerContext* context);
int32_t musicPlayerNextIndex(MusicPlayerContext* context, int32_t current, bool forward, bool automatic);
