// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

constexpr size_t MAX_MP3_FRAME_SIZE = 2048;
constexpr size_t MP3_SYNC_SCAN_LIMIT = 256;
constexpr size_t MP3_DURATION_SCAN_LIMIT = 64 * 1024;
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

inline unsigned mp3SampleRate(const uint8_t* header) {
    static constexpr unsigned rates[] = {44100, 48000, 32000};
    const unsigned version = (header[1] >> 3) & 3;
    return rates[(header[2] >> 2) & 3] / (version == 3 ? 1 : version == 2 ? 2 : 4);
}

inline unsigned mp3BitrateKbps(const uint8_t* header) {
    static constexpr unsigned mpeg1Bitrates[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    static constexpr unsigned mpeg2Bitrates[] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
    const unsigned bitrateIndex = header[2] >> 4;
    return ((header[1] >> 3) & 3) == 3 ? mpeg1Bitrates[bitrateIndex] : mpeg2Bitrates[bitrateIndex];
}

inline size_t mp3FrameSize(const uint8_t* header) {
    if (header[0] != 0xff || (header[1] & 0xe0) != 0xe0) return 0;
    const unsigned version = (header[1] >> 3) & 3;
    const unsigned layer = (header[1] >> 1) & 3;
    const unsigned bitrateIndex = header[2] >> 4;
    const unsigned rateIndex = (header[2] >> 2) & 3;
    if (version == 1 || layer != 1 || bitrateIndex == 0 || bitrateIndex == 15 || rateIndex == 3) return 0;
    return (version == 3 ? 144000 : 72000) * mp3BitrateKbps(header) / mp3SampleRate(header) + ((header[2] >> 1) & 1);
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

inline uint32_t mp3ReadBigEndian32(const uint8_t* data) {
    return (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) | data[3];
}

// Uses the frame count of a Xing, Info or VBRI header, else the bitrate of the first frame. Returns 0 when unknown.
inline uint32_t mp3DurationSeconds(FILE* file, std::array<uint8_t, MAX_MP3_FRAME_SIZE>& buffer) {
    if (fseek(file, 0, SEEK_END) != 0) return 0;
    const long fileSize = ftell(file);
    if (fileSize <= 0 || fseek(file, 0, SEEK_SET) != 0) return 0;

    size_t length = 0;
    long offset = 0;
    Mp3FrameRead read = Mp3FrameRead::Continue;
    for (size_t scanned = 0; read == Mp3FrameRead::Continue; scanned += MP3_SYNC_SCAN_LIMIT) {
        if (scanned > MP3_DURATION_SCAN_LIMIT) return 0;
        read = mp3ReadFrame(file, buffer, &length, &offset);
    }
    if (read != Mp3FrameRead::Frame) return 0;

    const uint8_t* header = buffer.data();
    const bool mpeg1 = ((header[1] >> 3) & 3) == 3;
    const bool mono = (header[3] >> 6) == 3;
    const uint64_t sampleRate = mp3SampleRate(header);
    const uint64_t samplesPerFrame = mpeg1 ? 1152 : 576;
    const size_t sideInfo = mpeg1 ? (mono ? 17 : 32) : (mono ? 9 : 17);
    const size_t xingOffset = 4 + sideInfo;
    uint32_t frames = 0;
    if (length >= xingOffset + 12 &&
        (memcmp(header + xingOffset, "Xing", 4) == 0 || memcmp(header + xingOffset, "Info", 4) == 0) &&
        (header[xingOffset + 7] & 1) != 0) {
        frames = mp3ReadBigEndian32(header + xingOffset + 8);
    } else if (length >= 4 + 32 + 18 && memcmp(header + 4 + 32, "VBRI", 4) == 0) {
        frames = mp3ReadBigEndian32(header + 4 + 32 + 14);
    }
    if (frames > 0) {
        return static_cast<uint32_t>((frames * samplesPerFrame + sampleRate / 2) / sampleRate);
    }

    const uint64_t bitrate = static_cast<uint64_t>(mp3BitrateKbps(header)) * 1000;
    if (bitrate == 0 || fileSize <= offset) return 0;
    return static_cast<uint32_t>((static_cast<uint64_t>(fileSize - offset) * 8 + bitrate / 2) / bitrate);
}
