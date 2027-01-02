// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../third_party/minimp3/minimp3.h"

#include <cstddef>
#include <cstdint>

// Returns samples per channel, zero for a frame needing more reservoir data, or -1 on error.
int linuxMp3DecodeFrame(mp3dec_t* decoder, const uint8_t* input, size_t inputLength,
                        mp3d_sample_t* output, mp3dec_frame_info_t* info, void* workspace);
