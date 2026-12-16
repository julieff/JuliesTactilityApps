// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "Buffer.h"

namespace ssh_app {

constexpr size_t PATH_SIZE = 256;

/** The path of a file in the data directory that both commands share. Creates the directory. */
bool dataPath(const char* name, char out[PATH_SIZE]);
bool readFile(const char* path, size_t maxSize, Buffer& out);
bool writeFile(const char* path, const Buffer& data);
/** Replaces the file with one that only its owner can read. A failure leaves the existing file in place. */
bool writePrivateFile(const char* path, const Buffer& data);
void randomBytes(uint8_t* out, size_t size);

}
