// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ESP_PLATFORM

#define MINIMP3_ONLY_MP3
#define MINIMP3_IMPLEMENTATION
#include "LinuxMp3Decoder.h"

#include <climits>

int linuxMp3DecodeFrame(mp3dec_t* decoder, const uint8_t* input, size_t inputLength,
                        mp3d_sample_t* output, mp3dec_frame_info_t* info, void* workspace) {
    if (inputLength > INT_MAX) return -1;
    *info = {};
    const int samples = mp3dec_decode_frame_with_scratch(
        decoder, input, static_cast<int>(inputLength), output, info, workspace);
    if (info->frame_offset != 0 || info->frame_bytes != static_cast<int>(inputLength) ||
        info->layer != 3 || samples < 0 || samples > 1152 || info->channels < 1 ||
        info->channels > 2 || info->hz <= 0 || (samples == 0 && decoder->header[0] != 0xff)) {
        return -1;
    }
    return samples;
}

#endif
