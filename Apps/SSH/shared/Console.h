// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>

namespace ssh_app {

/** Makes Ctrl+C arrive on stdin as the byte 0x03 instead of raising SIGINT */
void disableSignalKeys();

/**
 * Prints `prompt` and reads one line from stdin, which delivers raw unechoed bytes.
 * @param echo whether typed characters are shown
 * @return false on Ctrl+C, Ctrl+D or when stdin is closed
 */
bool readLine(const char* prompt, bool echo, char* out, size_t outSize);

}
