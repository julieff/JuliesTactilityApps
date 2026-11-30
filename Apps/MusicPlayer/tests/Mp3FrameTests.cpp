#include "../main/Source/Mp3Frame.h"

#include <cassert>
#include <vector>

int main() {
    const uint8_t mpeg1[] = {0xff, 0xfb, 0x90, 0x00};
    const uint8_t mpeg1Padded[] = {0xff, 0xfb, 0x92, 0x00};
    const uint8_t mpeg2[] = {0xff, 0xf3, 0x80, 0x00};
    const uint8_t mpeg25[] = {0xff, 0xe3, 0x88, 0x00};
    const uint8_t invalid[] = {0xff, 0xfb, 0xf0, 0x00};
    const uint8_t freeFormat[] = {0xff, 0xfb, 0x00, 0x00};
    assert(mp3FrameSize(mpeg1) == 417);
    assert(mp3FrameSize(mpeg1Padded) == 418);
    assert(mp3FrameSize(mpeg2) == 208);
    assert(mp3FrameSize(mpeg25) == 576);
    assert(mp3FrameSize(invalid) == 0);
    assert(mp3FrameSize(freeFormat) == 0);

    FILE* file = tmpfile();
    assert(file != nullptr);
    const uint8_t tag[] = {'I', 'D', '3', 4, 0, 0x10, 0, 0, 0, 0};
    assert(fwrite(tag, 1, sizeof(tag), file) == sizeof(tag));
    const uint8_t footer[10] = {};
    assert(fwrite(footer, 1, sizeof(footer), file) == sizeof(footer));
    std::vector<uint8_t> frame(mp3FrameSize(mpeg1));
    memcpy(frame.data(), mpeg1, sizeof(mpeg1));
    assert(fwrite(frame.data(), 1, frame.size(), file) == frame.size());
    const uint8_t gap[] = {0, 1, 2};
    assert(fwrite(gap, 1, sizeof(gap), file) == sizeof(gap));
    assert(fwrite(frame.data(), 1, frame.size(), file) == frame.size());
    rewind(file);

    std::array<uint8_t, MAX_MP3_FRAME_SIZE> buffer {};
    size_t length = 0;
    long offset = 0;
    assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::Frame);
    assert(offset == 20 && length == frame.size());
    const long target = ftell(file);
    assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::Frame);
    assert(offset == target + static_cast<long>(sizeof(gap)));
    assert(fseek(file, 20, SEEK_SET) == 0);
    assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::Frame);
    assert(offset == 20);
    assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::Frame);
    assert(offset >= target);
    assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::End);
    fclose(file);

    file = tmpfile();
    assert(file != nullptr);
    assert(fwrite(mpeg1, 1, sizeof(mpeg1), file) == sizeof(mpeg1));
    rewind(file);
    assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::Error);
    fclose(file);

    file = tmpfile();
    assert(file != nullptr);
    assert(fwrite(freeFormat, 1, sizeof(freeFormat), file) == sizeof(freeFormat));
    rewind(file);
    assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::Unsupported);
    fclose(file);

    file = tmpfile();
    assert(file != nullptr);
    std::vector<uint8_t> longGap(MP3_SYNC_SCAN_LIMIT * 2 + 3, 0);
    assert(fwrite(longGap.data(), 1, longGap.size(), file) == longGap.size());
    assert(fwrite(frame.data(), 1, frame.size(), file) == frame.size());
    rewind(file);
    assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::Continue);
    assert(ftell(file) == static_cast<long>(MP3_SYNC_SCAN_LIMIT));
    assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::Continue);
    assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::Frame);
    assert(offset == static_cast<long>(longGap.size()));
    fclose(file);

    file = tmpfile();
    assert(file != nullptr);
    for (size_t i = 0; i < 1000; ++i) {
        assert(fwrite(frame.data(), 1, frame.size(), file) == frame.size());
    }
    rewind(file);
    Mp3FrameHistory history {};
    for (size_t i = 0; i < 900; ++i) {
        assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::Frame);
        history.add(offset);
    }
    const long savedTarget = ftell(file);
    assert(fseek(file, history.warmupOffset(), SEEK_SET) == 0);
    size_t warmupCount = 0;
    do {
        assert(mp3ReadFrame(file, buffer, &length, &offset) == Mp3FrameRead::Frame);
        if (offset < savedTarget) ++warmupCount;
    } while (offset < savedTarget);
    assert(warmupCount == MP3_WARMUP_FRAMES);
    assert(offset == savedTarget);
    fclose(file);
}
