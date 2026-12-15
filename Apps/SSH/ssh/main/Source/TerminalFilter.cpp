// SPDX-License-Identifier: GPL-3.0-or-later
#include "TerminalFilter.h"

namespace ssh_app {

bool EscapeFilter::process(const uint8_t* data, size_t size, Buffer& out) {
    for (size_t i = 0; i < size; i++) {
        const uint8_t c = data[i];
        if (tilde) {
            tilde = false;
            if (c == '.') return false;
            out.append("~", 1);
            if (c == '~') {
                lineStart = false;
                continue;
            }
        } else if (lineStart && c == '~') {
            tilde = true;
            continue;
        }
        out.append(&c, 1);
        lineStart = c == '\r' || c == '\n';
    }
    return true;
}

void LineFeedFilter::process(const uint8_t* data, size_t size, Buffer& out) {
    size_t start = 0;
    for (size_t i = 0; i < size; i++) {
        const bool paired = i > 0 ? data[i - 1] == '\r' : afterReturn;
        if (data[i] == '\n' && !paired) {
            out.append(data + start, i - start);
            out.append("\x1b" "D", 2);
            start = i + 1;
        }
    }
    out.append(data + start, size - start);
    if (size > 0) afterReturn = data[size - 1] == '\r';
}

void sanitize(const uint8_t* text, size_t size, char* out, size_t outSize) {
    size_t used = 0;
    for (size_t i = 0; i < size && used + 1 < outSize; i++) {
        const uint8_t c = text[i];
        if ((c < 0x20 && c != '\n') || c == 0x7f) continue;
        // C1 control characters in UTF-8
        if (c == 0xc2 && i + 1 < size && text[i + 1] >= 0x80 && text[i + 1] <= 0x9f) {
            i++;
            continue;
        }
        out[used++] = static_cast<char>(c);
    }
    out[used] = '\0';
}

}
