#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

constexpr size_t MAX_MP3_FRAME_SIZE = 2048;
constexpr size_t MP3_SYNC_SCAN_LIMIT = 256;
// MP3 frames may depend on compressed data in preceding frames (the bit reservoir).
constexpr size_t MP3_WARMUP_FRAMES = 40;
enum class Mp3FrameRead { Frame, Continue, End, Error, Unsupported };

struct Mp3FrameHistory {
    std::array<long, MP3_WARMUP_FRAMES> offsets {};
    size_t count = 0;
    size_t next = 0;

    void add(long offset) {
        offsets[next] = offset;
        next = (next + 1) % offsets.size();
        if (count < offsets.size()) ++count;
    }

    long warmupOffset() const {
        return offsets[count == offsets.size() ? next : 0];
    }
};

inline size_t mp3FrameSize(const uint8_t* header) {
    if (header[0] != 0xff || (header[1] & 0xe0) != 0xe0) return 0;
    const unsigned version = (header[1] >> 3) & 3;
    const unsigned layer = (header[1] >> 1) & 3;
    const unsigned bitrateIndex = header[2] >> 4;
    const unsigned rateIndex = (header[2] >> 2) & 3;
    if (version == 1 || layer != 1 || bitrateIndex == 0 || bitrateIndex == 15 || rateIndex == 3) return 0;
    static constexpr unsigned rates[] = {44100, 48000, 32000};
    static constexpr unsigned mpeg1Bitrates[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    static constexpr unsigned mpeg2Bitrates[] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
    const unsigned sampleRate = rates[rateIndex] / (version == 3 ? 1 : version == 2 ? 2 : 4);
    const unsigned bitrate = version == 3 ? mpeg1Bitrates[bitrateIndex] : mpeg2Bitrates[bitrateIndex];
    return (version == 3 ? 144000 : 72000) * bitrate / sampleRate + ((header[2] >> 1) & 1);
}

inline Mp3FrameRead mp3ReadFrame(FILE* file, std::array<uint8_t, MAX_MP3_FRAME_SIZE>& buffer,
                                 size_t* length, long* offset) {
    size_t scanned = 0;
    for (;;) {
        const long start = ftell(file);
        if (start < 0) return Mp3FrameRead::Error;
        const size_t count = fread(buffer.data(), 1, 4, file);
        if (count < 4) return ferror(file) ? Mp3FrameRead::Error : Mp3FrameRead::End;
        if (start == 0 && memcmp(buffer.data(), "ID3", 3) == 0) {
            uint8_t tag[6];
            if (fread(tag, 1, sizeof(tag), file) != sizeof(tag)) return Mp3FrameRead::Error;
            if ((tag[2] | tag[3] | tag[4] | tag[5]) & 0x80) return Mp3FrameRead::Error;
            const long size = (static_cast<long>(tag[2]) << 21) | (static_cast<long>(tag[3]) << 14) |
                              (static_cast<long>(tag[4]) << 7) | tag[5];
            const long footer = buffer[3] == 4 && (tag[1] & 0x10) ? 10 : 0;
            if (fseek(file, 10 + size + footer, SEEK_SET) != 0) return Mp3FrameRead::Error;
            continue;
        }
        if (buffer[0] == 0xff && (buffer[1] & 0xe6) == 0xe2 &&
            ((buffer[1] >> 3) & 3) != 1 && (buffer[2] >> 4) == 0 && ((buffer[2] >> 2) & 3) != 3) {
            return Mp3FrameRead::Unsupported;
        }
        const size_t frameSize = mp3FrameSize(buffer.data());
        if (frameSize >= 4 && frameSize <= buffer.size()) {
            if (fread(buffer.data() + 4, 1, frameSize - 4, file) != frameSize - 4) return Mp3FrameRead::Error;
            *offset = start;
            *length = frameSize;
            return Mp3FrameRead::Frame;
        }
        if (fseek(file, start + 1, SEEK_SET) != 0) return Mp3FrameRead::Error;
        if (++scanned == MP3_SYNC_SCAN_LIMIT) return Mp3FrameRead::Continue;
    }
}
