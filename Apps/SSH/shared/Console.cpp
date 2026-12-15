// SPDX-License-Identifier: GPL-3.0-or-later
#include "Console.h"

#include <stdio.h>
#include <termios.h>
#include <unistd.h>

namespace ssh_app {

void disableSignalKeys() {
    termios attributes {};
    if (tcgetattr(STDIN_FILENO, &attributes) == 0) {
        attributes.c_lflag &= ~ISIG;
        tcsetattr(STDIN_FILENO, TCSANOW, &attributes);
    }
}

bool readLine(const char* prompt, bool echo, char* out, size_t outSize) {
    fputs(prompt, stdout);
    fflush(stdout);
    size_t used = 0;
    while (true) {
        char c;
        if (read(STDIN_FILENO, &c, 1) != 1 || c == 0x03 || c == 0x04) {
            fputs("\n", stdout);
            fflush(stdout);
            out[0] = '\0';
            return false;
        }
        if (c == '\r' || c == '\n') break;
        if (c == 0x7f || c == 0x08) {
            if (used == 0) continue;
            // A UTF-8 character is removed as a whole
            do {
                used--;
            } while (used > 0 && (out[used] & 0xc0) == 0x80);
            if (echo) fputs("\b \b", stdout);
        } else if (static_cast<unsigned char>(c) >= 0x20 && used + 1 < outSize) {
            out[used++] = c;
            if (echo) fputc(c, stdout);
        }
        fflush(stdout);
    }
    out[used] = '\0';
    fputs("\n", stdout);
    fflush(stdout);
    return true;
}

}
