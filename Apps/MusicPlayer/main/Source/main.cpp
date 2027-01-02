// SPDX-License-Identifier: GPL-3.0-or-later
#include "MusicPlayer.h"

#include <app/event.h>
#include <app/scheduler.h>

#include <lvgl/lvgl.h>
#include <lvgl_window_manager/window_manager.h>

#include <tactility/check.h>
#include <tactility/concurrent/task_event_group.h>
#include <tactility/log.h>

#include <algorithm>

extern "C" {

int main(int argc, char* argv[]) {
    AppL10nScope l10n("tactility.musicplayer");
    MusicPlayerContext context {};
    context.appInstanceId = app_scheduler_current_app_id();

    musicPlayerLoadResumeState(&context);
    if (context.resumeEnabled.load() && !context.resume.path.empty()) {
        const size_t separator = context.resume.path.find_last_of('/');
        if (separator != std::string::npos) {
            musicPlayerScanFolder(&context, context.resume.path.substr(0, separator), context.resume.path);
            const auto found = std::find_if(context.tracks.begin(), context.tracks.end(), [&context](const MusicTrack& track) {
                return track.path == context.resume.path;
            });
            if (found != context.tracks.end()) {
                context.selectedTrackIndex = static_cast<int32_t>(found - context.tracks.begin());
                context.playbackQueue = context.tracks;
                context.currentTrackIndex.store(context.selectedTrackIndex);
                context.currentTimeSeconds.store(static_cast<uint32_t>(context.resume.positionMillis / 1000));
                context.totalTimeSeconds.store(found->durationSeconds);
            } else {
                LOG_W(MUSIC_PLAYER_TAG, "Saved track is unavailable");
                musicPlayerScanFolder(&context, "/sdcard");
            }
        } else {
            musicPlayerScanFolder(&context, "/sdcard");
        }
    } else {
        musicPlayerScanFolder(&context, musicPlayerGetFolderPath(&context));
    }

    if (!musicPlayerStartTask(&context)) {
        LOG_E(MUSIC_PLAYER_TAG, "Could not start playback task");
        std::lock_guard lock(context.statusMutex);
        context.statusText = tr("Could not start playback task");
    }
    if (!musicPlayerStartScanTask(&context)) {
        LOG_E(MUSIC_PLAYER_TAG, "Could not start folder scan task");
        std::lock_guard lock(context.statusMutex);
        context.statusText = tr("Could not start folder scan task");
    }
    TaskEventGroup eventGroup {};
    task_event_group_construct(&eventGroup);
    context.appEventGroup = &eventGroup;
    AppEventSubscription subscription {};
    check(app_event_subscribe(&subscription, &eventGroup) == ERROR_NONE);

    // Without a window the app has no way to close, so it ends
    bool shouldClose = window_manager_open(context.appInstanceId, &eventGroup, &context.window, nullptr) != ERROR_NONE;
    while (!shouldClose) {
        task_event_group_wait_any(&eventGroup, nullptr, portMAX_DELAY);
        WindowContent content {};
        if (window_manager_begin(context.window, &content)) {
            if (content.is_new) musicPlayerOpenWidgets(content.root, &context);
            window_manager_end(context.window);
        }
        AppEvent event {};
        while (app_event_poll(&subscription, &event) == ERROR_NONE) {
            if (event.type == APP_EVENT_RESULT) {
                musicPlayerHandleFolderPickerResult(&context, event.result.launch_id, event.result.result);
            } else if (event.type == APP_EVENT_CLOSE) {
                shouldClose = true;
                break;
            }
        }
    }

    lvgl_lock();
    context.folderPickerClosing = true;
    lvgl_unlock();
    while (!musicPlayerStopFolderPicker(&context)) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    window_manager_close(context.window);
    // A folder scan can have started its timer while the window had no widgets
    lvgl_lock();
    musicPlayerDestroyWidgets(&context);
    lvgl_unlock();
    context.shutdown.store(true);
    musicPlayerRequestStop(&context);
    while (context.task.load() != nullptr || context.scanTaskRunning.load()) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    check(app_event_unsubscribe(&subscription) == ERROR_NONE);
    task_event_group_destruct(&eventGroup);
    return 0;
}

}
