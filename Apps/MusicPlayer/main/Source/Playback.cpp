// SPDX-License-Identifier: GPL-3.0-or-later
#include "MusicPlayer.h"
#include "Mp3Frame.h"

#include <app/paths.h>
#include <tactility/device.h>
#include <tactility/drivers/audio_codec.h>
#include <tactility/drivers/audio_stream.h>
#include <tactility/log.h>
#include <tactility/memory.h>
#include <tactility/preferences.h>

#ifdef ESP_PLATFORM
#include <tactility/esp_audio_simple_dec.h>
#else
#include "LinuxMp3Decoder.h"
#endif

#include <array>
#include <climits>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <utility>

namespace {

constexpr size_t INITIAL_OUTPUT_BUFFER_SIZE = 32768;
constexpr size_t MAX_OUTPUT_BUFFER_SIZE = 4 * 1024 * 1024;
constexpr uint32_t CHECKPOINT_INTERVAL_SECONDS = 15;
constexpr uint16_t PLAYBACK_TASK_STACK_BYTES = 8192;
constexpr uint8_t PLAYBACK_TASK_PRIORITY = 8;
constexpr char PLAYBACK_TASK_NAME[] = "music-player";

struct PcmFormat {
    uint32_t sampleRate = 0;
    uint8_t channels = 0;
    uint8_t bitsPerSample = 0;
};

void setStatus(MusicPlayerContext* context, const std::string& status) {
    std::lock_guard lock(context->statusMutex);
    context->statusText = status;
}

Preferences* openResumePreferences() {
    char path[256];
    const error_t error = app_paths_get_user_data_path("tactility.musicplayer", "playback.properties", path, sizeof(path));
    if (error != ERROR_NONE) {
        LOG_E(MUSIC_PLAYER_TAG, "Cannot resolve playback settings path: %d", error);
        return nullptr;
    }
    Preferences* preferences = preferences_open(path);
    if (preferences == nullptr) LOG_E(MUSIC_PLAYER_TAG, "Cannot open playback settings");
    return preferences;
}

void saveResumeState(MusicPlayerContext* context, const MusicResumeState* current, bool force) {
    const bool dirty = context->resumeSettingsDirty.exchange(false);
    const bool enabled = context->resumeEnabled.load();
    if (!enabled && !dirty) return;
    if (enabled && current != nullptr) {
        if (!force && !dirty && current->path == context->resume.path &&
            current->positionMillis >= context->resume.positionMillis &&
            current->positionMillis - context->resume.positionMillis < CHECKPOINT_INTERVAL_SECONDS * 1000) {
            return;
        }
        context->resume = *current;
    } else if (!enabled) {
        context->resume = {};
    } else if (!force && !dirty) {
        return;
    }

    Preferences* preferences = openResumePreferences();
    if (preferences == nullptr) {
        context->resumeSettingsDirty.store(true);
        setStatus(context, tr("Cannot save playback settings"));
        return;
    }
    preferences_put_bool(preferences, "resume_enabled", enabled);
    preferences_put_string(preferences, "track", context->resume.path.c_str());
    preferences_put_int64(preferences, "position_ms", context->resume.positionMillis);
    preferences_put_int64(preferences, "warmup_offset", context->resume.warmupOffset);
    preferences_put_int64(preferences, "target_offset", context->resume.targetOffset);
    preferences_put_int64(preferences, "file_size", context->resume.fileSize);
    preferences_put_int64(preferences, "modified_time", context->resume.modifiedTime);
    preferences_close(preferences);
}

bool getTrack(MusicPlayerContext* context, int32_t index, MusicTrack* output) {
    std::lock_guard lock(context->tracksMutex);
    if (index < 0 || static_cast<size_t>(index) >= context->playbackQueue.size()) return false;
    *output = context->playbackQueue[static_cast<size_t>(index)];
    return true;
}

bool shouldStop(const MusicPlayerContext* context) {
    return context->shutdown.load() || context->stopRequested.load();
}

bool waitWhilePaused(MusicPlayerContext* context, const MusicResumeState& checkpoint) {
    bool saved = false;
    while (context->pauseRequested.load() && !shouldStop(context)) {
        context->playbackState.store(MusicPlaybackState::Paused);
        saveResumeState(context, &checkpoint, !saved);
        saved = true;
        vTaskDelay(pdMS_TO_TICKS(40));
    }
    if (!shouldStop(context)) context->playbackState.store(MusicPlaybackState::Playing);
    return !shouldStop(context);
}

bool writeDecoded(AudioStreamHandle stream, const uint8_t* data, size_t length, MusicPlayerContext* context,
                  const MusicResumeState& checkpoint, uint32_t byteRate, uint64_t* bytesPlayed) {
    size_t offset = 0;
    uint8_t consecutiveTimeouts = 0;
    while (offset < length && waitWhilePaused(context, checkpoint)) {
        size_t bytesWritten = 0;
        const error_t error = audio_stream_write(stream, data + offset, length - offset, &bytesWritten, pdMS_TO_TICKS(250));
        if (error == ERROR_TIMEOUT) {
            if (++consecutiveTimeouts >= 20) {
                LOG_E(MUSIC_PLAYER_TAG, "Audio output kept timing out");
                setStatus(context, tr("Audio output timed out"));
                return false;
            }
            continue;
        }
        if (error != ERROR_NONE || bytesWritten == 0) {
            LOG_E(MUSIC_PLAYER_TAG, "Audio output write failed: %d", error);
            setStatus(context, tr("Audio output write failed"));
            return false;
        }
        consecutiveTimeouts = 0;
        offset += bytesWritten;
        *bytesPlayed += bytesWritten;
        context->currentTimeSeconds.store(static_cast<uint32_t>(*bytesPlayed / byteRate));
    }
    return offset == length;
}

bool playDecoded(MusicPlayerContext* context, Device* outputDevice, AudioStreamHandle* stream,
                 const uint8_t* decoded, size_t decodedSize, uint32_t sampleRate, uint8_t channels,
                 uint8_t bitsPerSample, const MusicResumeState& checkpoint, uint32_t* byteRate,
                 uint64_t* bytesPlayed, PcmFormat* activeFormat) {
    if (sampleRate == 0 || channels == 0 || bitsPerSample == 0 || bitsPerSample % 8 != 0) {
        LOG_E(MUSIC_PLAYER_TAG, "Invalid MP3 output format");
        setStatus(context, tr("Could not read MP3 format"));
        return false;
    }
    if (*stream == nullptr) {
        AudioStreamConfig config {};
        config.sample_rate = sampleRate;
        config.bits_per_sample = bitsPerSample;
        config.channels = channels;
        const error_t error = audio_stream_open_output(outputDevice, &config, stream);
        if (error != ERROR_NONE) {
            LOG_E(MUSIC_PLAYER_TAG, "Audio output open failed: %d", error);
            setStatus(context, tr("Cannot open audio output"));
            return false;
        }
        *byteRate = sampleRate * channels * (bitsPerSample / 8);
        const uint32_t sampleSize = channels * (bitsPerSample / 8);
        *bytesPlayed = static_cast<uint64_t>(checkpoint.positionMillis) * *byteRate / 1000;
        *bytesPlayed -= *bytesPlayed % sampleSize;
        activeFormat->sampleRate = sampleRate;
        activeFormat->channels = channels;
        activeFormat->bitsPerSample = bitsPerSample;
    } else if (activeFormat->sampleRate != sampleRate || activeFormat->channels != channels ||
               activeFormat->bitsPerSample != bitsPerSample) {
        LOG_E(MUSIC_PLAYER_TAG, "MP3 output format changed during playback");
        setStatus(context, tr("MP3 format changed during playback"));
        return false;
    }
    return *byteRate != 0 && writeDecoded(*stream, decoded, decodedSize, context, checkpoint, *byteRate, bytesPlayed);
}

bool playTrack(MusicPlayerContext* context, const MusicTrack& track) {
    FILE* file = fopen(track.path.c_str(), "rb");
    if (file == nullptr) {
        LOG_E(MUSIC_PLAYER_TAG, "Cannot open %s", track.path.c_str());
        setStatus(context, tr("Cannot open track"));
        return false;
    }
    struct stat fileInfo {};
    if (stat(track.path.c_str(), &fileInfo) != 0) {
        LOG_E(MUSIC_PLAYER_TAG, "Cannot stat %s", track.path.c_str());
        setStatus(context, tr("Cannot read track information"));
        fclose(file);
        return false;
    }

    MusicResumeState checkpoint {};
    checkpoint.path = track.path;
    checkpoint.fileSize = fileInfo.st_size;
    checkpoint.modifiedTime = fileInfo.st_mtime;
    if (context->resumeEnabled.load() && context->resume.path == track.path) {
        const MusicResumeState& saved = context->resume;
        if (saved.fileSize != fileInfo.st_size || saved.modifiedTime != fileInfo.st_mtime ||
            saved.warmupOffset < 0 || saved.targetOffset < saved.warmupOffset ||
            saved.targetOffset > fileInfo.st_size || saved.warmupOffset > LONG_MAX) {
            LOG_W(MUSIC_PLAYER_TAG, "Saved position is invalid for %s; starting over", track.path.c_str());
            setStatus(context, tr("Saved position invalid; starting over"));
            saveResumeState(context, &checkpoint, true);
        } else {
            checkpoint = saved;
            if (fseek(file, static_cast<long>(checkpoint.warmupOffset), SEEK_SET) != 0) {
                LOG_E(MUSIC_PLAYER_TAG, "Cannot seek %s to saved position", track.path.c_str());
                setStatus(context, tr("Cannot seek track"));
                fclose(file);
                return false;
            }
        }
    }
    const int64_t resumeTarget = checkpoint.targetOffset;
    context->currentTimeSeconds.store(static_cast<uint32_t>(checkpoint.positionMillis / 1000));

    std::string outputName;
    {
        std::lock_guard lock(context->outputMutex);
        outputName = context->selectedOutputName;
    }
    if (outputName.empty()) {
        fclose(file);
        setStatus(context, tr("Select an audio output"));
        return false;
    }
    Device* outputDevice = nullptr;
    if (device_get_by_name(outputName.c_str(), &outputDevice) != ERROR_NONE || outputDevice == nullptr) {
        fclose(file);
        setStatus(context, tr("Audio output is unavailable"));
        return false;
    }

#ifdef ESP_PLATFORM
    esp_audio_simple_dec_cfg_t decoderConfig {};
    decoderConfig.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    decoderConfig.use_frame_dec = true;
    esp_audio_simple_dec_handle_t decoder = nullptr;
    const esp_audio_err_t decoderError = esp_audio_simple_dec_open(&decoderConfig, &decoder);
    if (decoderError != ESP_AUDIO_ERR_OK || decoder == nullptr) {
        LOG_E(MUSIC_PLAYER_TAG, "MP3 decoder open failed: %d", decoderError);
        setStatus(context, tr("MP3 decoder unavailable"));
        device_put(outputDevice);
        fclose(file);
        return false;
    }
#else
    auto* decoder = static_cast<mp3dec_t*>(memory_alloc(sizeof(mp3dec_t)));
    if (decoder == nullptr) {
        LOG_E(MUSIC_PLAYER_TAG, "Could not allocate MP3 decoder");
        setStatus(context, tr("Out of memory"));
        device_put(outputDevice);
        fclose(file);
        return false;
    }
    mp3dec_init(decoder);
    void* decoderWorkspace = memory_alloc(mp3dec_scratch_size());
    if (decoderWorkspace == nullptr) {
        LOG_E(MUSIC_PLAYER_TAG, "Could not allocate MP3 decoder workspace");
        setStatus(context, tr("Out of memory"));
        memory_free(decoder);
        device_put(outputDevice);
        fclose(file);
        return false;
    }
#endif
    size_t decodedSize = INITIAL_OUTPUT_BUFFER_SIZE;
    uint8_t* decoded = static_cast<uint8_t*>(memory_alloc(decodedSize));
    if (decoded == nullptr) {
        setStatus(context, tr("Out of memory"));
        LOG_E(MUSIC_PLAYER_TAG, "Could not allocate MP3 decode output");
#ifdef ESP_PLATFORM
        esp_audio_simple_dec_close(decoder);
#else
        memory_free(decoder);
        memory_free(decoderWorkspace);
#endif
        device_put(outputDevice);
        fclose(file);
        return false;
    }

    std::array<uint8_t, MAX_MP3_FRAME_SIZE> input {};
    Mp3FrameHistory history {};
    uint64_t bytesPlayed = 0;
    uint32_t byteRate = 0;
    AudioStreamHandle stream = nullptr;
    PcmFormat activeFormat {};
    bool success = true;
    bool reachedTarget = resumeTarget == 0;
    bool foundFrame = false;
    setStatus(context, tr("Playing"));
    saveResumeState(context, &checkpoint, true);

    while (!shouldStop(context)) {
        if (!waitWhilePaused(context, checkpoint)) break;
        saveResumeState(context, &checkpoint, false);
        size_t inputLength = 0;
        long frameOffset = 0;
        const Mp3FrameRead read = mp3ReadFrame(file, input, &inputLength, &frameOffset);
        if (read == Mp3FrameRead::Continue) continue;
        if (read != Mp3FrameRead::Frame) {
            if (read == Mp3FrameRead::Unsupported) {
                LOG_E(MUSIC_PLAYER_TAG, "Free-format MP3 is unsupported");
                setStatus(context, tr("Free-format MP3 unsupported"));
                success = false;
            } else if (read == Mp3FrameRead::Error || (!foundFrame && resumeTarget == 0)) {
                LOG_E(MUSIC_PLAYER_TAG, "MP3 frame read failed for %s", track.path.c_str());
                setStatus(context, tr("MP3 frame read failed"));
                success = false;
            }
            break;
        }
        foundFrame = true;
        if (frameOffset >= resumeTarget) reachedTarget = true;
        history.add(frameOffset);

        bool wroteFrame = false;
#ifdef ESP_PLATFORM
        esp_audio_simple_dec_raw_t raw {};
        raw.buffer = input.data();
        raw.len = static_cast<uint32_t>(inputLength);
        while (raw.len > 0 && !shouldStop(context)) {
            esp_audio_simple_dec_out_t frame {};
            frame.buffer = decoded;
            frame.len = static_cast<uint32_t>(decodedSize);
            raw.consumed = 0;
            const esp_audio_err_t result = esp_audio_simple_dec_process(decoder, &raw, &frame);
            if (result == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH && frame.needed_size > decodedSize &&
                frame.needed_size <= MAX_OUTPUT_BUFFER_SIZE && raw.consumed == 0) {
                uint8_t* resized = static_cast<uint8_t*>(memory_realloc(decoded, frame.needed_size));
                if (resized == nullptr) {
                    LOG_E(MUSIC_PLAYER_TAG, "Could not resize MP3 decode output");
                    setStatus(context, tr("Out of memory"));
                    success = false;
                    break;
                }
                decoded = resized;
                decodedSize = frame.needed_size;
                continue;
            }
            if (result == ESP_AUDIO_ERR_FAIL && !reachedTarget) {
                LOG_W(MUSIC_PLAYER_TAG, "MP3 decoder warm-up skipped a frame");
                break;
            }
            if ((result != ESP_AUDIO_ERR_OK && result != ESP_AUDIO_ERR_CONTINUE && result != ESP_AUDIO_ERR_DATA_LACK) ||
                raw.consumed > raw.len || frame.decoded_size > decodedSize) {
                LOG_E(MUSIC_PLAYER_TAG, "MP3 decode failed: %d", result);
                setStatus(context, tr("MP3 decode failed"));
                success = false;
                break;
            }
            if (frame.decoded_size > 0 && reachedTarget) {
                esp_audio_simple_dec_info_t info {};
                if (esp_audio_simple_dec_get_info(decoder, &info) != ESP_AUDIO_ERR_OK || info.sample_rate == 0 ||
                    info.channel == 0 || info.bits_per_sample == 0) {
                    setStatus(context, tr("Could not read MP3 format"));
                    success = false;
                    break;
                }
                if (!playDecoded(context, outputDevice, &stream, decoded, frame.decoded_size, info.sample_rate,
                                 info.channel, info.bits_per_sample, checkpoint, &byteRate, &bytesPlayed,
                                 &activeFormat)) {
                    success = false;
                    break;
                }
                wroteFrame = true;
            }
            if (raw.consumed == 0) {
                if (result == ESP_AUDIO_ERR_DATA_LACK && !reachedTarget) break;
                LOG_E(MUSIC_PLAYER_TAG, "MP3 decoder did not consume a frame");
                setStatus(context, tr("MP3 decode stalled"));
                success = false;
                break;
            }
            raw.buffer += raw.consumed;
            raw.len -= raw.consumed;
        }
#else
        mp3dec_frame_info_t info {};
        const int samples = linuxMp3DecodeFrame(decoder, input.data(), inputLength,
                                                reinterpret_cast<mp3d_sample_t*>(decoded), &info,
                                                decoderWorkspace);
        if (samples < 0) {
            LOG_E(MUSIC_PLAYER_TAG, "MP3 decode failed");
            setStatus(context, tr("MP3 decode failed"));
            success = false;
        } else if (samples > 0 && reachedTarget) {
            const size_t decodedBytes = static_cast<size_t>(samples) * info.channels * sizeof(mp3d_sample_t);
            if (!playDecoded(context, outputDevice, &stream, decoded, decodedBytes, info.hz,
                             static_cast<uint8_t>(info.channels), 16, checkpoint, &byteRate, &bytesPlayed,
                             &activeFormat)) {
                success = false;
            } else {
                wroteFrame = true;
            }
        }
#endif
        if (!success || shouldStop(context)) break;
        if (!wroteFrame) continue;
        const long nextOffset = ftell(file);
        if (nextOffset < 0) {
            setStatus(context, tr("Cannot read MP3 position"));
            success = false;
            break;
        }
        checkpoint.warmupOffset = history.warmupOffset();
        checkpoint.targetOffset = nextOffset;
        checkpoint.positionMillis = static_cast<int64_t>(bytesPlayed * 1000 / byteRate);
        saveResumeState(context, &checkpoint, false);
    }

#ifndef ESP_PLATFORM
    if (success && !shouldStop(context) && stream == nullptr && (resumeTarget == 0 || reachedTarget)) {
        LOG_E(MUSIC_PLAYER_TAG, "MP3 contains no decodable audio");
        setStatus(context, tr("MP3 decode failed"));
        success = false;
    }
#endif
    if (success && !shouldStop(context)) {
        context->resume = {};
        saveResumeState(context, nullptr, true);
    } else {
        saveResumeState(context, &checkpoint, true);
    }
    if (stream != nullptr) {
        const error_t error = audio_stream_close(stream);
        if (error != ERROR_NONE) LOG_W(MUSIC_PLAYER_TAG, "Audio output close failed: %d", error);
    }
#ifdef ESP_PLATFORM
    esp_audio_simple_dec_close(decoder);
#else
    memory_free(decoder);
    memory_free(decoderWorkspace);
#endif
    memory_free(decoded);
    device_put(outputDevice);
    fclose(file);
    return success && !shouldStop(context);
}

void consumePendingStart(MusicPlayerContext* context, int32_t* trackIndex) {
    std::lock_guard lock(context->controlMutex);
    if (context->startPending) {
        *trackIndex = context->requestedTrackIndex;
        context->requestedTrackIndex = -1;
        context->startPending = false;
    }
}

} // namespace

void musicPlayerLoadResumeState(MusicPlayerContext* context) {
    Preferences* preferences = openResumePreferences();
    if (preferences == nullptr) {
        setStatus(context, tr("Cannot load playback settings"));
        return;
    }
    bool enabled = false;
    preferences_opt_bool(preferences, "resume_enabled", &enabled);
    context->resumeEnabled.store(enabled);
    if (enabled) {
        char path[1024] = {};
        int64_t milliseconds = 0;
        MusicResumeState state {};
        const error_t error = preferences_opt_string(preferences, "track", path, sizeof(path));
        if (error == ERROR_NONE && path[0] != '\0' &&
            preferences_opt_int64(preferences, "position_ms", &milliseconds) && milliseconds >= 0 &&
            milliseconds / 1000 <= UINT32_MAX &&
            preferences_opt_int64(preferences, "warmup_offset", &state.warmupOffset) &&
            preferences_opt_int64(preferences, "target_offset", &state.targetOffset) &&
            preferences_opt_int64(preferences, "file_size", &state.fileSize) &&
            preferences_opt_int64(preferences, "modified_time", &state.modifiedTime)) {
            state.path = path;
            state.positionMillis = milliseconds;
            context->resume = std::move(state);
        } else if (error != ERROR_NOT_FOUND && (error != ERROR_NONE || path[0] != '\0')) {
            LOG_W(MUSIC_PLAYER_TAG, "Invalid saved playback position: %d", error);
        }
    }
    preferences_close(preferences);
}

void musicPlayerRequestStart(MusicPlayerContext* context, int32_t trackIndex) {
    {
        std::lock_guard lock(context->tracksMutex);
        if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= context->tracks.size()) return;
        context->playbackQueue = context->tracks;
        context->shuffleOrder.reset();
    }
    musicPlayerRequestQueueStart(context, trackIndex);
}

void musicPlayerRequestStartWithQueue(MusicPlayerContext* context, std::vector<MusicTrack> queue, int32_t trackIndex) {
    if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= queue.size()) return;
    {
        std::lock_guard lock(context->tracksMutex);
        context->playbackQueue = std::move(queue);
        context->shuffleOrder.reset();
    }
    musicPlayerRequestQueueStart(context, trackIndex);
}

void musicPlayerRequestQueueStart(MusicPlayerContext* context, int32_t trackIndex) {
    {
        std::lock_guard lock(context->tracksMutex);
        if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= context->playbackQueue.size()) return;
    }
    {
        std::lock_guard lock(context->controlMutex);
        context->requestedTrackIndex = trackIndex;
        context->startPending = true;
    }
    context->pauseRequested.store(false);
    context->stopRequested.store(true);
}

int32_t musicPlayerNextIndex(MusicPlayerContext* context, int32_t current, bool forward, bool automatic) {
    std::lock_guard lock(context->tracksMutex);
    if (context->shuffleOrder.seed == 1) context->shuffleOrder.seed = xTaskGetTickCount() | 1;
    return nextTrackIndex(context->shuffleOrder, context->playbackQueue.size(), current, forward, automatic,
                          context->shuffleEnabled.load(), context->repeatMode.load());
}

void musicPlayerRequestStop(MusicPlayerContext* context) {
    {
        std::lock_guard lock(context->controlMutex);
        context->startPending = false;
        context->requestedTrackIndex = -1;
    }
    context->pauseRequested.store(false);
    context->stopRequested.store(true);
}

void musicPlayerTaskEntry(void* param) {
    auto* context = static_cast<MusicPlayerContext*>(param);
    while (!context->shutdown.load()) {
        saveResumeState(context, nullptr, false);
        int32_t requestedIndex = -1;
        consumePendingStart(context, &requestedIndex);
        if (requestedIndex < 0) {
            vTaskDelay(pdMS_TO_TICKS(30));
            continue;
        }
        MusicTrack track;
        if (!getTrack(context, requestedIndex, &track)) {
            context->playbackState.store(MusicPlaybackState::Idle);
            setStatus(context, tr("Track is no longer available"));
            continue;
        }
        context->stopRequested.store(false);
        context->pauseRequested.store(false);
        context->currentTrackIndex.store(requestedIndex);
        context->currentTimeSeconds.store(0);
        context->totalTimeSeconds.store(track.durationSeconds);
        context->playbackState.store(MusicPlaybackState::Opening);
        const bool finishedNormally = playTrack(context, track);
        context->playbackState.store(MusicPlaybackState::Idle);
        if (finishedNormally) {
            context->currentTimeSeconds.store(track.durationSeconds);
        } else if (context->stopRequested.load() && !context->resumeEnabled.load()) {
            context->currentTimeSeconds.store(0);
        }
        if (finishedNormally && !context->stopRequested.load() && !context->shutdown.load()) {
            const int32_t nextIndex = musicPlayerNextIndex(context, requestedIndex, true, true);
            if (nextIndex >= 0) musicPlayerRequestQueueStart(context, nextIndex);
            else setStatus(context, tr("Finished"));
        } else if (context->stopRequested.load() && !context->shutdown.load()) {
            setStatus(context, tr("Stopped"));
        }
    }
    saveResumeState(context, nullptr, false);
    context->playbackState.store(MusicPlaybackState::Idle);
    context->task.store(nullptr);
    vTaskDelete(nullptr);
}

bool musicPlayerStartTask(MusicPlayerContext* context) {
    TaskHandle_t task = nullptr;
    // The simulator deadlocks when an app creates a task with a higher priority than its own
    if (xTaskCreate(musicPlayerTaskEntry, PLAYBACK_TASK_NAME, PLAYBACK_TASK_STACK_BYTES, context,
                    uxTaskPriorityGet(nullptr), &task) != pdPASS) return false;
    vTaskPrioritySet(task, PLAYBACK_TASK_PRIORITY);
    context->task.store(task);
    return true;
}
