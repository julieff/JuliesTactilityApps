#include "../main/Source/LinuxMp3Decoder.h"
#include "../main/Source/Mp3Frame.h"

#include <algorithm>
#include <array>
#include <cassert>

int main(int argc, char** argv) {
    assert(argc == 2);
    FILE* file = fopen(argv[1], "rb");
    assert(file != nullptr);

    mp3dec_t decoder {};
    mp3dec_init(&decoder);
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
        assert(read == Mp3FrameRead::Frame);
        if (frame == 80) {
            warmupOffset = history.warmupOffset();
            targetOffset = offset;
        }
        history.add(offset);
        const int samples = linuxMp3DecodeFrame(&decoder, input.data(), length, output.data(), &info);
        assert(samples >= 0);
        if (frame == 80) {
            assert(samples > 0);
            expectedSamples = samples;
            expectedChannels = info.channels;
            expected = output;
        }
    }
    assert(std::any_of(expected.begin(), expected.begin() + expectedSamples * expectedChannels,
                       [](mp3d_sample_t sample) { return sample != 0; }));

    assert(fseek(file, warmupOffset, SEEK_SET) == 0);
    mp3dec_init(&decoder);
    size_t warmed = 0;
    do {
        assert(mp3ReadFrame(file, input, &length, &offset) == Mp3FrameRead::Frame);
        const int samples = linuxMp3DecodeFrame(&decoder, input.data(), length, output.data(), &info);
        assert(samples >= 0);
        if (offset < targetOffset) {
            ++warmed;
        } else {
            assert(offset == targetOffset && samples == expectedSamples && info.channels == expectedChannels);
            assert(std::equal(output.begin(), output.begin() + samples * info.channels, expected.begin()));
        }
    } while (offset < targetOffset);
    assert(warmed == MP3_WARMUP_FRAMES);
    fclose(file);

    const uint8_t invalid[] = {0, 1, 2, 3};
    assert(linuxMp3DecodeFrame(&decoder, invalid, sizeof(invalid), output.data(), &info) == -1);
    input.fill(0xff);
    input[1] = 0xfb;
    input[2] = 0x90;
    input[3] = 0;
    mp3dec_init(&decoder);
    assert(linuxMp3DecodeFrame(&decoder, input.data(), mp3FrameSize(input.data()), output.data(), &info) == -1);
}
