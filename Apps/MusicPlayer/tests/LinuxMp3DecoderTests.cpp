// SPDX-License-Identifier: GPL-3.0-or-later
#include "../main/Source/LinuxMp3Decoder.h"
#include "../main/Source/Mp3Frame.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdio>

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    FILE* file = fopen(argv[1], "rb");
    if (file == nullptr) return 1;

    mp3dec_t decoder {};
    mp3dec_init(&decoder);
    void* workspace = std::malloc(mp3dec_scratch_size());
    if (workspace == nullptr) {
        fclose(file);
        return 1;
    }
    std::array<uint8_t, MAX_MP3_FRAME_SIZE> input {};
    std::array<mp3d_sample_t, MINIMP3_MAX_SAMPLES_PER_FRAME> output {};
    std::array<mp3d_sample_t, MINIMP3_MAX_SAMPLES_PER_FRAME> expected {};
    mp3dec_frame_info_t info {};
    size_t length = 0;
    long offset = 0;
    Mp3FrameHistory history {};
    long warmupOffset = 0;
    long targetOffset = 0;
    int expectedSamples = 0;
    int expectedChannels = 0;
    for (size_t frame = 0; frame <= 80; ++frame) {
        Mp3FrameRead read;
        do {
            read = mp3ReadFrame(file, input, &length, &offset);
        } while (read == Mp3FrameRead::Continue);
        if (read != Mp3FrameRead::Frame) {
            std::free(workspace);
            fclose(file);
            return 1;
        }
        if (frame == 80) {
            warmupOffset = history.warmupOffset();
            targetOffset = offset;
        }
        history.add(offset);
        const int samples = linuxMp3DecodeFrame(
            &decoder, input.data(), length, output.data(), &info, workspace);
        if (samples < 0) {
            std::free(workspace);
            fclose(file);
            return 1;
        }
        if (frame == 80) {
            if (samples <= 0) {
                std::free(workspace);
                fclose(file);
                return 1;
            }
            expectedSamples = samples;
            expectedChannels = info.channels;
            expected = output;
        }
    }
    if (expectedSamples <= 0 || expectedChannels <= 0 ||
        !std::any_of(expected.begin(), expected.begin() + expectedSamples * expectedChannels,
                     [](mp3d_sample_t sample) { return sample != 0; })) {
        std::free(workspace);
        fclose(file);
        return 1;
    }

    const int seekResult = fseek(file, warmupOffset, SEEK_SET);
    if (seekResult != 0) {
        std::free(workspace);
        fclose(file);
        return 1;
    }
    mp3dec_init(&decoder);
    size_t warmed = 0;
    do {
        Mp3FrameRead read;
        do {
            read = mp3ReadFrame(file, input, &length, &offset);
        } while (read == Mp3FrameRead::Continue);
        if (read != Mp3FrameRead::Frame) {
            std::free(workspace);
            fclose(file);
            return 1;
        }
        const int samples = linuxMp3DecodeFrame(
            &decoder, input.data(), length, output.data(), &info, workspace);
        if (samples < 0) {
            std::free(workspace);
            fclose(file);
            return 1;
        }
        if (offset < targetOffset) {
            ++warmed;
        } else {
            if (offset != targetOffset || samples != expectedSamples ||
                info.channels != expectedChannels ||
                !std::equal(output.begin(), output.begin() + samples * info.channels, expected.begin())) {
                std::free(workspace);
                fclose(file);
                return 1;
            }
        }
    } while (offset < targetOffset);
    if (warmed != MP3_WARMUP_FRAMES) {
        std::free(workspace);
        fclose(file);
        return 1;
    }
    fclose(file);

    const uint8_t invalid[] = {0, 1, 2, 3};
    const int invalidResult = linuxMp3DecodeFrame(
        &decoder, invalid, sizeof(invalid), output.data(), &info, workspace);
    if (invalidResult != -1) {
        std::free(workspace);
        return 1;
    }
    input.fill(0xff);
    input[1] = 0xfb;
    input[2] = 0x90;
    input[3] = 0;
    mp3dec_init(&decoder);
    const int malformedResult = linuxMp3DecodeFrame(
        &decoder, input.data(), mp3FrameSize(input.data()), output.data(), &info, workspace);
    std::free(workspace);
    return malformedResult == -1 ? 0 : 1;
}
