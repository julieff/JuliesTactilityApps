// SPDX-License-Identifier: GPL-3.0-or-later
#include "MusicPlayer.h"

#include <app/event.h>
#include <app/manager.h>
#include <app/start.h>

#include <lvgl/fonts.h>
#include <lvgl/grid_navigation.h>
#include <lvgl/theme.h>
#include <lvgl/widgets/card.h>
#include <lvgl/widgets/text_button.h>
#include <lvgl/widgets/toolbar.h>
#include <lvgl_window_manager/window_manager.h>

#include <tactility/device.h>
#include <tactility/drivers/audio_codec.h>
#include <tactility/drivers/audio_stream.h>
#include <tactility/log.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <unistd.h>

namespace {

constexpr uint32_t UI_REFRESH_PERIOD_MS = 250;

struct OutputScan {
    std::vector<std::string> names;
};

void onClosePressed(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    app_event_emit_close(context->appInstanceId);
}

void showView(MusicPlayerContext* context, MusicPlayerView view);
void renderTrackList(MusicPlayerContext* context);
void updateTrackInfo(MusicPlayerContext* context);
void scheduleFolderScan(MusicPlayerContext* context, const std::string& path);

void onSettingsPressed(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    context->returnView = context->view;
    showView(context, MusicPlayerView::Settings);
}

void onBackPressed(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    showView(context, context->view == MusicPlayerView::Settings ? context->returnView : MusicPlayerView::Library);
}

void setStatus(MusicPlayerContext* context, const std::string& status) {
    std::lock_guard lock(context->statusMutex);
    context->statusText = status;
}

bool scanOutputDevice(Device* device, void* userData) {
    auto* outputs = static_cast<OutputScan*>(userData);
    if (!device_is_ready(device) || device->name == nullptr) {
        return true;
    }

    bool outputSupported = false;
    if (audio_stream_is_supported(device, AUDIO_CODEC_DIR_OUTPUT, &outputSupported) == ERROR_NONE &&
        outputSupported) {
        outputs->names.emplace_back(device->name);
    }
    return true;
}

void refreshOutputDevices(MusicPlayerContext* context) {
    OutputScan scan;
    device_for_each_of_type(&AUDIO_STREAM_TYPE, &scan, scanOutputDevice);
    std::sort(scan.names.begin(), scan.names.end());

    std::lock_guard lock(context->outputMutex);
    context->outputNames = std::move(scan.names);
    if (std::find(context->outputNames.begin(), context->outputNames.end(), context->selectedOutputName) ==
        context->outputNames.end()) {
        context->selectedOutputName = context->outputNames.empty() ? "" : context->outputNames.front();
    }
}

void setVolumeSliderFromDevice(MusicPlayerContext* context) {
    if (context->volumeSlider == nullptr) {
        return;
    }

    std::string outputName;
    {
        std::lock_guard lock(context->outputMutex);
        outputName = context->selectedOutputName;
    }
    if (outputName.empty()) {
        return;
    }

    Device* device = nullptr;
    if (device_get_by_name(outputName.c_str(), &device) != ERROR_NONE || device == nullptr) {
        setStatus(context, tr("Audio output is unavailable"));
        return;
    }
    float volume = 0.0f;
    const error_t error = audio_stream_get_volume(device, AUDIO_CODEC_DIR_OUTPUT, &volume);
    device_put(device);
    if (error != ERROR_NONE) {
        setStatus(context, tr("Volume control unavailable"));
        return;
    }

    context->volumePercent = static_cast<uint8_t>(std::max(0.0f, std::min(volume, 100.0f)));
    context->updatingVolumeSlider = true;
    lv_slider_set_value(context->volumeSlider, context->volumePercent, LV_ANIM_OFF);
    context->updatingVolumeSlider = false;
    if (context->volumeLabel != nullptr) {
        lv_label_set_text_fmt(context->volumeLabel, "%u%%", context->volumePercent);
    }
}

void onOutputChanged(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    const uint32_t selected = lv_dropdown_get_selected(context->outputDropdown);
    {
        std::lock_guard lock(context->outputMutex);
        if (selected < context->outputNames.size()) {
            context->selectedOutputName = context->outputNames[selected];
        } else {
            context->selectedOutputName.clear();
        }
    }
    setVolumeSliderFromDevice(context);
}

void onStopPressed(lv_event_t* event) {
    musicPlayerRequestStop(static_cast<MusicPlayerContext*>(lv_event_get_user_data(event)));
}

void onVolumeChanged(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    if (context->updatingVolumeSlider) {
        return;
    }
    context->volumePercent = static_cast<uint8_t>(lv_slider_get_value(context->volumeSlider));
    if (context->volumeLabel != nullptr) {
        lv_label_set_text_fmt(context->volumeLabel, "%u%%", context->volumePercent);
    }

    std::string outputName;
    {
        std::lock_guard lock(context->outputMutex);
        outputName = context->selectedOutputName;
    }
    if (outputName.empty()) {
        setStatus(context, tr("Select an audio output"));
        return;
    }

    Device* device = nullptr;
    if (device_get_by_name(outputName.c_str(), &device) != ERROR_NONE || device == nullptr) {
        setStatus(context, tr("Audio output is unavailable"));
        return;
    }
    const error_t error = audio_stream_set_volume(device, AUDIO_CODEC_DIR_OUTPUT, context->volumePercent);
    device_put(device);
    if (error != ERROR_NONE) {
        LOG_W(MUSIC_PLAYER_TAG, "Could not set output volume: %d", error);
        setStatus(context, tr("Volume control unavailable"));
    }
}

void onResumeChanged(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    context->resumeEnabled.store(lv_obj_has_state(lv_event_get_target_obj(event), LV_STATE_CHECKED));
    context->resumeSettingsDirty.store(true);
}

bool copyTrack(MusicPlayerContext* context, int32_t index, MusicTrack* track) {
    std::lock_guard lock(context->tracksMutex);
    if (index < 0 || static_cast<size_t>(index) >= context->tracks.size()) {
        return false;
    }
    *track = context->tracks[static_cast<size_t>(index)];
    return true;
}

int32_t getSelectedTrackIndex(MusicPlayerContext* context) {
    std::lock_guard lock(context->tracksMutex);
    return context->selectedTrackIndex;
}

size_t getTrackCount(MusicPlayerContext* context) {
    std::lock_guard lock(context->tracksMutex);
    return context->tracks.size();
}

size_t getPlaybackQueueCount(MusicPlayerContext* context) {
    std::lock_guard lock(context->tracksMutex);
    return context->playbackQueue.size();
}

void formatTime(uint32_t seconds, char* output, size_t outputSize) {
    snprintf(output, outputSize, "%u:%02u", static_cast<unsigned>(seconds / 60),
             static_cast<unsigned>(seconds % 60));
}

void updateTrackInfo(MusicPlayerContext* context) {
    if (context->trackTitleLabel == nullptr && context->miniTitleLabel == nullptr) {
        return;
    }
    MusicTrack track;
    const int32_t playbackIndex = context->currentTrackIndex.load();
    bool hasTrack = false;
    if (playbackIndex >= 0) {
        std::lock_guard lock(context->tracksMutex);
        if (static_cast<size_t>(playbackIndex) < context->playbackQueue.size()) {
            track = context->playbackQueue[static_cast<size_t>(playbackIndex)];
            hasTrack = true;
        }
    } else {
        hasTrack = copyTrack(context, getSelectedTrackIndex(context), &track);
    }
    if (!hasTrack) {
        if (context->trackTitleLabel != nullptr) {
            lv_label_set_text(context->trackTitleLabel, tr("No track selected"));
            lv_label_set_text(context->trackArtistLabel, "");
            lv_label_set_text(context->trackAlbumLabel, "");
        }
        if (context->miniTitleLabel != nullptr) {
            lv_label_set_text(context->miniTitleLabel, tr("Nothing playing"));
            lv_label_set_text(context->miniArtistLabel, "");
        }
        return;
    }
    if (context->trackTitleLabel != nullptr) {
        lv_label_set_text(context->trackTitleLabel, track.title.c_str());
        lv_label_set_text(context->trackArtistLabel, track.artist.empty() ? tr("Unknown artist") : track.artist.c_str());
        lv_label_set_text(context->trackAlbumLabel, track.album.empty() ? " " : track.album.c_str());
    }
    if (context->miniTitleLabel != nullptr) {
        lv_label_set_text(context->miniTitleLabel, track.title.c_str());
        lv_label_set_text(context->miniArtistLabel, track.artist.empty() ? " " : track.artist.c_str());
    }
}

void onFolderTimer(lv_timer_t* timer) {
    auto* context = static_cast<MusicPlayerContext*>(lv_timer_get_user_data(timer));
    if (!context->folderScanCompleted.exchange(false)) {
        return;
    }
    lv_timer_delete(timer);
    context->folderTimer = nullptr;
    renderTrackList(context);
    updateTrackInfo(context);
}

void scheduleFolderScan(MusicPlayerContext* context, const std::string& path) {
    {
        std::lock_guard lock(context->folderScanMutex);
        context->pendingFolderPath = path;
        ++context->folderScanGeneration;
        context->folderScanCompleted.store(false);
        setStatus(context, tr("Scanning..."));
        context->folderScanRequested.store(true);
    }
    if (context->folderTimer == nullptr) {
        context->folderTimer = lv_timer_create(onFolderTimer, 100, context);
    }
}

void onBrowserEntryClicked(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    auto* row = lv_event_get_target_obj(event);
    auto* selectedEntry = static_cast<MusicBrowserEntry*>(lv_obj_get_user_data(row));
    if (selectedEntry == nullptr) {
        return;
    }

    MusicBrowserEntry entry;
    int32_t trackIndex = -1;
    std::vector<MusicTrack> queue;
    {
        std::lock_guard lock(context->tracksMutex);
        const auto found = std::find_if(context->browserEntries.begin(), context->browserEntries.end(),
                                        [selectedEntry](const MusicBrowserEntry& candidate) {
                                            return &candidate == selectedEntry;
                                        });
        if (found == context->browserEntries.end()) {
            return;
        }
        entry = *found;
        if (!entry.isDirectory) {
            for (size_t i = 0; i < context->tracks.size(); i++) {
                if (context->tracks[i].path == entry.path) {
                    trackIndex = static_cast<int32_t>(i);
                    context->selectedTrackIndex = trackIndex;
                    queue = context->tracks;
                    break;
                }
            }
        }
    }
    if (entry.isDirectory) {
        scheduleFolderScan(context, entry.path);
    } else if (trackIndex >= 0) {
        musicPlayerRequestStartWithQueue(context, std::move(queue), trackIndex);
        updateTrackInfo(context);
    }
}

void renderTrackList(MusicPlayerContext* context) {
    std::lock_guard folderLock(context->folderScanMutex);
    const std::string folderPath = context->folderPath;
    if (context->browserList == nullptr) {
        return;
    }
    lv_obj_clean(context->browserList);

    std::lock_guard lock(context->tracksMutex);
    if (context->browserPathLabel != nullptr) {
        lv_label_set_text(context->browserPathLabel, folderPath.c_str());
    }
    if (context->browserEntries.empty()) {
        auto* emptyLabel = lv_label_create(context->browserList);
        lv_label_set_text(emptyLabel, tr("No folders or supported audio files"));
        return;
    }

    for (MusicBrowserEntry& entry : context->browserEntries) {
        auto* row = lv_button_create(context->browserList);
        lv_obj_set_width(row, LV_PCT(100));
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_radius(row, 0, LV_STATE_DEFAULT);
        lv_obj_set_style_border_width(row, 0, LV_STATE_DEFAULT);
        lv_obj_set_user_data(row, &entry);
        lv_obj_add_event_cb(row, onBrowserEntryClicked, LV_EVENT_CLICKED, context);

        auto* label = lv_label_create(row);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
        lv_label_set_text_fmt(label, "%s  %s", entry.isDirectory ? LV_SYMBOL_DIRECTORY : LV_SYMBOL_FILE,
                              entry.name.c_str());
    }
}

void onChooseFolderPressed(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    if (context->folderPickerClosing || context->folderPickerInstanceId != 0 || context->appEventGroup == nullptr) {
        return;
    }

    // Older SDK bundles omit FileSelection.h, so start the same system picker via app/start.h.
    const std::string initialPathArgument = "--path=" + musicPlayerGetFolderPath(context);
    const std::string maxBytesArgument = "--max-bytes=" + std::to_string(context->folderPickerBuffer.size());
    const char* arguments[] = {
        "--folder",
        "--no-files",
        initialPathArgument.c_str(),
        maxBytesArgument.c_str(),
    };

    AppStartContext startContext {};
    AppInstanceId pickerInstanceId = 0;
    error_t startResult = app_start_context_from_id("tactility.fileselection", &startContext);
    if (startResult == ERROR_NONE) {
        AppStreamBinding binding = {
            .producer_fd = STDOUT_FILENO,
            .stream = &context->folderPickerStream,
            .buffer = context->folderPickerBuffer.data(),
            .buffer_capacity = context->folderPickerBuffer.size(),
            .event_group = context->appEventGroup,
            .window_size = {},
            .alias_fd = -1,
        };
        app_start_context_set_arguments_ext(&startContext, 4, arguments);
        app_start_context_set_streams(&startContext, &binding, 1);
        app_start_context_set_parent(&startContext, context->appInstanceId);
        startResult = app_start_with_context(&startContext, &pickerInstanceId);
    }
    if (startResult != ERROR_NONE) {
        LOG_E(MUSIC_PLAYER_TAG, "Could not start folder picker: %d", startResult);
        setStatus(context, tr("Could not open folder picker"));
        updateTrackInfo(context);
    } else if (pickerInstanceId == 0) {
        LOG_E(MUSIC_PLAYER_TAG, "Folder picker started without an instance id");
        setStatus(context, tr("Could not open folder picker"));
        updateTrackInfo(context);
    } else {
        context->folderPickerStreamSubscribed = true;
        context->folderPickerInstanceId = pickerInstanceId;
    }
}

void selectAndPlay(MusicPlayerContext* context, int32_t index) {
    const size_t count = getTrackCount(context);
    if (count == 0) {
        return;
    }
    index = (index + static_cast<int32_t>(count)) % static_cast<int32_t>(count);
    {
        std::lock_guard lock(context->tracksMutex);
        context->selectedTrackIndex = index;
    }
    updateTrackInfo(context);
    musicPlayerRequestStart(context, index);
}

bool isPlayIconPaused(const MusicPlayerContext* context, MusicPlaybackState state) {
    return !(state == MusicPlaybackState::Playing || state == MusicPlaybackState::Opening) ||
           context->pauseRequested.load();
}

void updatePlayIcons(MusicPlayerContext* context, MusicPlaybackState state) {
    const char* symbol = isPlayIconPaused(context, state) ? LV_SYMBOL_PLAY : LV_SYMBOL_PAUSE;
    if (context->playButtonLabel != nullptr) lv_label_set_text(context->playButtonLabel, symbol);
    if (context->miniPlayButtonLabel != nullptr) lv_label_set_text(context->miniPlayButtonLabel, symbol);
}

void updateModeButtons(MusicPlayerContext* context) {
    if (context->shuffleButton != nullptr) {
        lv_obj_set_state(context->shuffleButton, LV_STATE_CHECKED, context->shuffleEnabled.load());
    }
    if (context->repeatButton != nullptr) {
        const RepeatMode mode = context->repeatMode.load();
        lv_obj_set_state(context->repeatButton, LV_STATE_CHECKED, mode != RepeatMode::Off);
        lv_label_set_text(context->repeatLabel, mode == RepeatMode::One ? LV_SYMBOL_LOOP " 1" : LV_SYMBOL_LOOP);
    }
}

void onShufflePressed(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    context->shuffleEnabled.store(!context->shuffleEnabled.load());
    updateModeButtons(context);
}

void onRepeatPressed(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    const RepeatMode mode = context->repeatMode.load();
    context->repeatMode.store(mode == RepeatMode::Off ? RepeatMode::All
                              : mode == RepeatMode::All ? RepeatMode::One : RepeatMode::Off);
    updateModeButtons(context);
}

void onPlayPressed(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    const MusicPlaybackState state = context->playbackState.load();
    if (state == MusicPlaybackState::Playing || state == MusicPlaybackState::Opening) {
        context->pauseRequested.store(true);
        updatePlayIcons(context, state);
    } else if (state == MusicPlaybackState::Paused) {
        context->pauseRequested.store(false);
        updatePlayIcons(context, state);
    } else {
        const int32_t currentTrack = context->currentTrackIndex.load();
        if (currentTrack >= 0 && static_cast<size_t>(currentTrack) < getPlaybackQueueCount(context)) {
            musicPlayerRequestQueueStart(context, currentTrack);
        } else {
            musicPlayerRequestStart(context, getSelectedTrackIndex(context));
        }
    }
}

void onPreviousPressed(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    const int32_t current = context->currentTrackIndex.load();
    const size_t queueCount = getPlaybackQueueCount(context);
    if (current >= 0 && queueCount > 0) {
        musicPlayerRequestQueueStart(context, musicPlayerNextIndex(context, current, false, false));
        return;
    }
    const int32_t selected = getSelectedTrackIndex(context);
    if (selected >= 0) {
        selectAndPlay(context, selected - 1);
    }
}

void onNextPressed(lv_event_t* event) {
    auto* context = static_cast<MusicPlayerContext*>(lv_event_get_user_data(event));
    const int32_t current = context->currentTrackIndex.load();
    const size_t queueCount = getPlaybackQueueCount(context);
    if (current >= 0 && queueCount > 0) {
        musicPlayerRequestQueueStart(context, musicPlayerNextIndex(context, current, true, false));
        return;
    }
    const int32_t selected = getSelectedTrackIndex(context);
    if (selected >= 0) {
        selectAndPlay(context, selected + 1);
    }
}

lv_obj_t* createCard(lv_obj_t* parent) {
    auto* card = lvgl_card_create(parent);
    lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(card, false);
    return card;
}

lv_obj_t* createRow(lv_obj_t* parent) {
    auto* row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(row, LV_DPX(8), LV_STATE_DEFAULT);
    lv_obj_set_scrollable(row, false);
    return row;
}

void setButtonText(lv_obj_t* button, const char* text) {
    auto* label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_center(label);
}

void buildView(MusicPlayerContext* context);

void onViewTimer(lv_timer_t* timer) {
    auto* context = static_cast<MusicPlayerContext*>(lv_timer_get_user_data(timer));
    context->viewTimer = nullptr;
    buildView(context);
}

void showView(MusicPlayerContext* context, MusicPlayerView view) {
    context->view = view;
    if (context->viewTimer == nullptr) {
        context->viewTimer = lv_timer_create(onViewTimer, 0, context);
        lv_timer_set_repeat_count(context->viewTimer, 1);
    }
}

void createSettingsWidgets(lv_obj_t* parent, MusicPlayerContext* context, lv_coord_t padding) {
    auto* toolbar = window_manager_toolbar_create(parent, context->appInstanceId, tr("Music Player Settings"));
    lvgl_toolbar_set_nav_action(toolbar, LV_SYMBOL_LEFT, onBackPressed, context);

    auto* content = lv_obj_create(parent);
    lv_obj_set_width(content, LV_PCT(100));
    lv_obj_set_flex_grow(content, 1);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(content, padding, LV_STATE_DEFAULT);
    lv_obj_set_style_pad_gap(content, padding, LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(content, 0, LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, LV_STATE_DEFAULT);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);

    auto* playbackCard = createCard(content);
    auto* resumeRow = createRow(playbackCard);
    auto* resumeLabel = lv_label_create(resumeRow);
    lv_label_set_text(resumeLabel, tr("Resume playback"));
    lv_obj_set_flex_grow(resumeLabel, 1);
    auto* resumeSwitch = lv_switch_create(resumeRow);
    lv_obj_set_state(resumeSwitch, LV_STATE_CHECKED, context->resumeEnabled.load());
    lv_obj_add_event_cb(resumeSwitch, onResumeChanged, LV_EVENT_VALUE_CHANGED, context);

    auto* outputCard = createCard(content);
    auto* outputTitle = lv_label_create(outputCard);
    lv_label_set_text(outputTitle, tr("Audio output"));
    context->outputDropdown = lv_dropdown_create(outputCard);
    lv_obj_set_width(context->outputDropdown, LV_PCT(100));

    std::string outputOptions;
    uint32_t selectedOutputIndex = 0;
    {
        std::lock_guard lock(context->outputMutex);
        for (size_t i = 0; i < context->outputNames.size(); i++) {
            if (i > 0) {
                outputOptions.push_back('\n');
            }
            outputOptions += context->outputNames[i];
            if (context->outputNames[i] == context->selectedOutputName) {
                selectedOutputIndex = static_cast<uint32_t>(i);
            }
        }
    }
    lv_dropdown_set_options(context->outputDropdown, outputOptions.empty() ? tr("No output device") : outputOptions.c_str());
    lv_dropdown_set_selected(context->outputDropdown, selectedOutputIndex);
    lv_obj_set_state(context->outputDropdown, LV_STATE_DISABLED, outputOptions.empty());
    lv_obj_add_event_cb(context->outputDropdown, onOutputChanged, LV_EVENT_VALUE_CHANGED, context);

    context->stopButton = lv_button_create(outputCard);
    setButtonText(context->stopButton, (std::string(LV_SYMBOL_STOP " ") + tr("Stop playback")).c_str());
    lv_obj_add_event_cb(context->stopButton, onStopPressed, LV_EVENT_CLICKED, context);

    auto* volumeRow = createRow(outputCard);
    auto* volumeTitle = lv_label_create(volumeRow);
    lv_label_set_text(volumeTitle, tr("Volume"));
    context->volumeSlider = lv_slider_create(volumeRow);
    lv_slider_set_range(context->volumeSlider, 0, 100);
    lv_slider_set_value(context->volumeSlider, context->volumePercent, LV_ANIM_OFF);
    lv_obj_set_flex_grow(context->volumeSlider, 1);
    lv_obj_add_event_cb(context->volumeSlider, onVolumeChanged, LV_EVENT_VALUE_CHANGED, context);
    context->volumeLabel = lv_label_create(volumeRow);
    lv_obj_set_width(context->volumeLabel, LV_SIZE_CONTENT);
    lv_label_set_text_fmt(context->volumeLabel, "%u%%", context->volumePercent);
    setVolumeSliderFromDevice(context);
}

void onMiniPlayerClicked(lv_event_t* event) {
    showView(static_cast<MusicPlayerContext*>(lv_event_get_user_data(event)), MusicPlayerView::Player);
}

void createMiniPlayer(lv_obj_t* parent, MusicPlayerContext* context) {
    auto* miniPlayer = lv_obj_create(parent);
    lv_obj_set_width(miniPlayer, LV_PCT(100));
    lv_obj_set_height(miniPlayer, LV_DPX(60));
    lv_obj_set_flex_flow(miniPlayer, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(miniPlayer, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(miniPlayer, LV_DPX(6), LV_STATE_DEFAULT);
    lv_obj_set_style_pad_gap(miniPlayer, LV_DPX(8), LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(miniPlayer, lv_color_make(25, 100, 190), LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(miniPlayer, LV_OPA_COVER, LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(miniPlayer, 0, LV_STATE_DEFAULT);
    lv_obj_set_scrollable(miniPlayer, false);
    lv_obj_add_flag(miniPlayer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(miniPlayer, onMiniPlayerClicked, LV_EVENT_CLICKED, context);

    auto* metadata = lv_obj_create(miniPlayer);
    lv_obj_remove_style_all(metadata);
    lv_obj_set_flex_grow(metadata, 1);
    lv_obj_set_height(metadata, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(metadata, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(metadata, false);
    lv_obj_remove_flag(metadata, LV_OBJ_FLAG_CLICKABLE);
    context->miniTitleLabel = lv_label_create(metadata);
    lv_obj_set_width(context->miniTitleLabel, LV_PCT(100));
    lv_label_set_long_mode(context->miniTitleLabel, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_color(context->miniTitleLabel, lv_color_white(), LV_STATE_DEFAULT);
    context->miniArtistLabel = lv_label_create(metadata);
    lv_obj_set_width(context->miniArtistLabel, LV_PCT(100));
    lv_label_set_long_mode(context->miniArtistLabel, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_color(context->miniArtistLabel, lv_color_white(), LV_STATE_DEFAULT);

    auto* playButton = lv_button_create(miniPlayer);
    lv_obj_set_size(playButton, LV_DPX(38), LV_DPX(42));
    lv_obj_set_style_bg_color(playButton, lv_color_black(), LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(playButton, LV_OPA_COVER, LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(playButton, lv_color_white(), LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(playButton, LV_DPX(2), LV_STATE_DEFAULT);
    context->miniPlayButtonLabel = lv_label_create(playButton);
    lv_label_set_text(context->miniPlayButtonLabel, LV_SYMBOL_PLAY);
    lv_obj_set_style_text_color(context->miniPlayButtonLabel, lv_color_white(), LV_STATE_DEFAULT);
    lv_obj_center(context->miniPlayButtonLabel);
    lv_obj_add_event_cb(playButton, onPlayPressed, LV_EVENT_CLICKED, context);

    auto* nextButton = lv_button_create(miniPlayer);
    lv_obj_set_size(nextButton, LV_DPX(38), LV_DPX(42));
    lv_obj_set_style_bg_color(nextButton, lv_color_black(), LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(nextButton, LV_OPA_COVER, LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(nextButton, lv_color_white(), LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(nextButton, LV_DPX(2), LV_STATE_DEFAULT);
    auto* nextLabel = lv_label_create(nextButton);
    lv_label_set_text(nextLabel, LV_SYMBOL_NEXT);
    lv_obj_set_style_text_color(nextLabel, lv_color_white(), LV_STATE_DEFAULT);
    lv_obj_center(nextLabel);
    lv_obj_add_event_cb(nextButton, onNextPressed, LV_EVENT_CLICKED, context);
}

void createLibraryWidgets(lv_obj_t* parent, MusicPlayerContext* context, lv_coord_t padding) {
    auto* toolbar = window_manager_toolbar_create(parent, context->appInstanceId, tr("Music Player"));
    lvgl_toolbar_set_nav_action(toolbar, LV_SYMBOL_CLOSE, onClosePressed, context);
    lvgl_toolbar_add_text_button_action(toolbar, LV_SYMBOL_SETTINGS, onSettingsPressed, context);

    auto* content = lv_obj_create(parent);
    lv_obj_set_width(content, LV_PCT(100));
    lv_obj_set_flex_grow(content, 1);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(content, padding, LV_STATE_DEFAULT);
    lv_obj_set_style_pad_gap(content, padding, LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(content, 0, LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, LV_STATE_DEFAULT);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);

    auto* pathRow = createRow(content);
    context->browserPathLabel = lv_label_create(pathRow);
    lv_obj_set_flex_grow(context->browserPathLabel, 1);
    lv_label_set_long_mode(context->browserPathLabel, LV_LABEL_LONG_MODE_DOTS);
    const std::string folderPath = musicPlayerGetFolderPath(context);
    lv_label_set_text(context->browserPathLabel, folderPath.c_str());
    auto* folderButton = lv_button_create(pathRow);
    setButtonText(folderButton, LV_SYMBOL_FILE);
    lv_obj_add_event_cb(folderButton, onChooseFolderPressed, LV_EVENT_CLICKED, context);

    context->browserList = lv_obj_create(content);
    lv_obj_remove_style_all(context->browserList);
    lv_obj_set_width(context->browserList, LV_PCT(100));
    lv_obj_set_flex_grow(context->browserList, 1);
    lv_obj_set_flex_flow(context->browserList, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_gap(context->browserList, LV_DPX(2), LV_STATE_DEFAULT);
    lv_obj_set_scroll_dir(context->browserList, LV_DIR_VER);
    renderTrackList(context);

    createMiniPlayer(parent, context);
}

void createWidgetsImpl(lv_obj_t* parent, MusicPlayerContext* context) {
    const lv_coord_t padding = lvgl_get_ui_density() == LVGL_UI_DENSITY_COMPACT ? 6 : 10;

    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(parent, false);
    lv_obj_clean(parent);

    if (context->view == MusicPlayerView::Settings) {
        createSettingsWidgets(parent, context, padding);
        return;
    }
    if (context->view == MusicPlayerView::Library) {
        createLibraryWidgets(parent, context, padding);
        return;
    }

    auto* toolbar = window_manager_toolbar_create(parent, context->appInstanceId, tr("Now Playing"));
    lvgl_toolbar_set_nav_action(toolbar, LV_SYMBOL_LEFT, onBackPressed, context);
    lvgl_toolbar_add_text_button_action(toolbar, LV_SYMBOL_SETTINGS, onSettingsPressed, context);

    auto* content = lv_obj_create(parent);
    lv_obj_set_width(content, LV_PCT(100));
    lv_obj_set_flex_grow(content, 1);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(content, padding, LV_STATE_DEFAULT);
    lv_obj_set_style_pad_gap(content, padding, LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(content, 0, LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, LV_STATE_DEFAULT);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);

    auto* playerCard = createCard(content);
    lv_obj_set_flex_grow(playerCard, 1);
    lv_obj_set_flex_align(playerCard, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    context->trackTitleLabel = lv_label_create(playerCard);
    lv_obj_set_width(context->trackTitleLabel, LV_PCT(100));
    lv_obj_set_style_text_font(context->trackTitleLabel, lvgl_get_text_font(FONT_SIZE_LARGE), LV_STATE_DEFAULT);
    lv_obj_set_style_text_align(context->trackTitleLabel, LV_TEXT_ALIGN_CENTER, LV_STATE_DEFAULT);
    lv_label_set_long_mode(context->trackTitleLabel, LV_LABEL_LONG_MODE_DOTS);
    context->trackArtistLabel = lv_label_create(playerCard);
    lv_obj_set_width(context->trackArtistLabel, LV_PCT(100));
    lv_obj_set_style_text_align(context->trackArtistLabel, LV_TEXT_ALIGN_CENTER, LV_STATE_DEFAULT);
    context->trackAlbumLabel = lv_label_create(playerCard);
    lv_obj_set_width(context->trackAlbumLabel, LV_PCT(100));
    lv_obj_set_style_text_align(context->trackAlbumLabel, LV_TEXT_ALIGN_CENTER, LV_STATE_DEFAULT);

    context->progressBar = lv_bar_create(playerCard);
    lv_obj_set_width(context->progressBar, LV_PCT(100));
    lv_bar_set_range(context->progressBar, 0, 100);
    lv_bar_set_value(context->progressBar, 0, LV_ANIM_OFF);
    context->progressLabel = lv_label_create(playerCard);
    lv_obj_set_width(context->progressLabel, LV_PCT(100));
    lv_label_set_text(context->progressLabel, "0:00 / --:--");
    context->playbackStatusLabel = lv_label_create(playerCard);
    lv_obj_set_width(context->playbackStatusLabel, LV_PCT(100));

    auto* controls = createRow(playerCard);
    lv_obj_set_flex_align(controls, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    auto* previousButton = lv_button_create(controls);
    lv_obj_set_size(previousButton, LV_DPX(52), LV_DPX(44));
    setButtonText(previousButton, LV_SYMBOL_PREV);
    lv_obj_add_event_cb(previousButton, onPreviousPressed, LV_EVENT_CLICKED, context);
    auto* playButton = lv_button_create(controls);
    lv_obj_set_size(playButton, LV_DPX(52), LV_DPX(44));
    context->playButtonLabel = lv_label_create(playButton);
    lv_label_set_text(context->playButtonLabel, LV_SYMBOL_PLAY);
    lv_obj_center(context->playButtonLabel);
    lv_obj_add_event_cb(playButton, onPlayPressed, LV_EVENT_CLICKED, context);
    auto* nextButton = lv_button_create(controls);
    lv_obj_set_size(nextButton, LV_DPX(52), LV_DPX(44));
    setButtonText(nextButton, LV_SYMBOL_NEXT);
    lv_obj_add_event_cb(nextButton, onNextPressed, LV_EVENT_CLICKED, context);
    lvgl_grid_navigation_add(controls);

    auto* modes = createRow(playerCard);
    lv_obj_set_flex_align(modes, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    context->shuffleButton = lv_button_create(modes);
    lv_obj_set_size(context->shuffleButton, LV_DPX(38), LV_DPX(32));
    setButtonText(context->shuffleButton, LV_SYMBOL_SHUFFLE);
    lv_obj_add_event_cb(context->shuffleButton, onShufflePressed, LV_EVENT_CLICKED, context);
    context->repeatButton = lv_button_create(modes);
    lv_obj_set_size(context->repeatButton, LV_DPX(38), LV_DPX(32));
    context->repeatLabel = lv_label_create(context->repeatButton);
    lv_obj_center(context->repeatLabel);
    lv_obj_add_event_cb(context->repeatButton, onRepeatPressed, LV_EVENT_CLICKED, context);
    lvgl_grid_navigation_add(modes);
    updateModeButtons(context);

    updatePlayIcons(context, context->playbackState.load());
    updateTrackInfo(context);
    setVolumeSliderFromDevice(context);
}

void onRefreshTimer(lv_timer_t* timer) {
    auto* context = static_cast<MusicPlayerContext*>(lv_timer_get_user_data(timer));
    if (context == nullptr) {
        return;
    }

    if (context->folderScanCompleted.exchange(false)) {
        if (context->folderTimer != nullptr) {
            lv_timer_delete(context->folderTimer);
            context->folderTimer = nullptr;
        }
        renderTrackList(context);
    }

    const MusicPlaybackState state = context->playbackState.load();
    updateTrackInfo(context);

    updatePlayIcons(context, state);

    const uint32_t current = context->currentTimeSeconds.load();
    const uint32_t total = context->totalTimeSeconds.load();
    if (context->progressLabel != nullptr) {
        char currentText[16];
        char totalText[16];
        char text[48];
        formatTime(current, currentText, sizeof(currentText));
        if (total == 0) {
            snprintf(totalText, sizeof(totalText), "--:--");
        } else {
            formatTime(total, totalText, sizeof(totalText));
        }
        snprintf(text, sizeof(text), "%s / %s", currentText, totalText);
        lv_label_set_text(context->progressLabel, text);
    }
    if (context->progressBar != nullptr) {
        const int32_t percent = total == 0 ? 0 : std::min<int32_t>(100, static_cast<int32_t>(current * 100 / total));
        lv_bar_set_value(context->progressBar, percent, LV_ANIM_OFF);
    }

    if (context->playbackStatusLabel != nullptr) {
        std::string status;
        {
            std::lock_guard lock(context->statusMutex);
            status = context->statusText;
        }
        if (state == MusicPlaybackState::Paused) {
            status = tr("Paused");
        } else if (state == MusicPlaybackState::Playing) {
            status = tr("Playing");
        } else if (state == MusicPlaybackState::Opening) {
            status = tr("Opening track");
        }
        lv_label_set_text(context->playbackStatusLabel, status.c_str());
    }
    const bool active = state == MusicPlaybackState::Opening || state == MusicPlaybackState::Playing ||
                        state == MusicPlaybackState::Paused;
    if (context->stopButton != nullptr) {
        lv_obj_set_state(context->stopButton, LV_STATE_DISABLED, !active);
    }
    if (context->outputDropdown != nullptr) {
        bool noOutput = false;
        {
            std::lock_guard lock(context->outputMutex);
            noOutput = context->selectedOutputName.empty();
        }
        lv_obj_set_state(context->outputDropdown, LV_STATE_DISABLED, active || noOutput);
    }
}

void clearWidgetPointers(MusicPlayerContext* context) {
    context->browserPathLabel = nullptr;
    context->browserList = nullptr;
    context->miniTitleLabel = nullptr;
    context->miniArtistLabel = nullptr;
    context->miniPlayButtonLabel = nullptr;
    context->outputDropdown = nullptr;
    context->stopButton = nullptr;
    context->volumeSlider = nullptr;
    context->volumeLabel = nullptr;
    context->trackTitleLabel = nullptr;
    context->trackArtistLabel = nullptr;
    context->trackAlbumLabel = nullptr;
    context->playbackStatusLabel = nullptr;
    context->progressBar = nullptr;
    context->progressLabel = nullptr;
    context->playButtonLabel = nullptr;
    context->shuffleButton = nullptr;
    context->repeatButton = nullptr;
    context->repeatLabel = nullptr;
}

void buildView(MusicPlayerContext* context) {
    if (context->refreshTimer != nullptr) {
        lv_timer_delete(context->refreshTimer);
        context->refreshTimer = nullptr;
    }
    clearWidgetPointers(context);
    refreshOutputDevices(context);
    createWidgetsImpl(context->root, context);
    context->refreshTimer = lv_timer_create(onRefreshTimer, UI_REFRESH_PERIOD_MS, context);
    onRefreshTimer(context->refreshTimer);
}

void onRootDeleted(lv_event_t* event) {
    musicPlayerDestroyWidgets(static_cast<MusicPlayerContext*>(lv_event_get_user_data(event)));
}

} // namespace

void musicPlayerOpenWidgets(lv_obj_t* root, MusicPlayerContext* context) {
    context->root = root;
    lv_obj_add_event_cb(root, onRootDeleted, LV_EVENT_DELETE, context);
    buildView(context);
}

void musicPlayerDestroyWidgets(MusicPlayerContext* context) {
    if (context->refreshTimer != nullptr) {
        lv_timer_delete(context->refreshTimer);
        context->refreshTimer = nullptr;
    }
    if (context->viewTimer != nullptr) {
        lv_timer_delete(context->viewTimer);
        context->viewTimer = nullptr;
    }
    if (context->folderTimer != nullptr) {
        lv_timer_delete(context->folderTimer);
        context->folderTimer = nullptr;
    }
    clearWidgetPointers(context);
}

void musicPlayerHandleFolderPickerResult(MusicPlayerContext* context, AppInstanceId instanceId, int32_t result) {
    lvgl_lock();
    const bool isPicker = instanceId != 0 && instanceId == context->folderPickerInstanceId;
    lvgl_unlock();
    if (!isPicker) {
        return;
    }

    std::array<char, sizeof(context->folderPickerBuffer)> selectedPath {};
    const size_t pathLength = result == 0
        ? app_stream_read(&context->folderPickerStream, selectedPath.data(), selectedPath.size())
        : 0;
    if (!musicPlayerStopFolderPicker(context)) {
        setStatus(context, tr("Folder picker cleanup failed"));
        lvgl_lock();
        updateTrackInfo(context);
        lvgl_unlock();
        return;
    }

    if (result == 1) {
        return;
    }
    if (result != 0 || pathLength == 0) {
        LOG_E(MUSIC_PLAYER_TAG, "Folder picker failed or returned an empty path (result %d)", result);
        setStatus(context, tr("Folder selection failed"));
        lvgl_lock();
        updateTrackInfo(context);
        lvgl_unlock();
        return;
    }

    musicPlayerRequestStop(context);
    lvgl_lock();
    scheduleFolderScan(context, std::string(selectedPath.data(), pathLength));
    lvgl_unlock();
}

bool musicPlayerStopFolderPicker(MusicPlayerContext* context) {
    lvgl_lock();
    const AppInstanceId pickerInstanceId = context->folderPickerInstanceId;
    const bool subscribed = context->folderPickerStreamSubscribed;
    lvgl_unlock();
    if (pickerInstanceId == 0) {
        return true;
    }

    if (subscribed) {
        const error_t streamResult = app_stream_unsubscribe(&context->folderPickerStream);
        if (streamResult != ERROR_NONE) {
            LOG_E(MUSIC_PLAYER_TAG, "Could not unsubscribe folder picker stream: %d", streamResult);
            return false;
        }
        lvgl_lock();
        context->folderPickerStreamSubscribed = false;
        lvgl_unlock();
    }

    const error_t stopResult = app_manager_stop(pickerInstanceId);
    if (stopResult != ERROR_NONE) {
        LOG_E(MUSIC_PLAYER_TAG, "Could not stop folder picker: %d", stopResult);
        return false;
    }

    lvgl_lock();
    context->folderPickerInstanceId = 0;
    lvgl_unlock();
    return true;
}
