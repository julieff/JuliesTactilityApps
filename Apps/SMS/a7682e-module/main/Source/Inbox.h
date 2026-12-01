#pragma once

// Parser for the text-mode answer of AT+CMGL="ALL". It only depends on the C library so it can be tested on a host.

#include <a7682e/messages.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace a7682e_inbox {

struct IncomingSms {
    int index;
    char number[A7682E_PHONE_NUMBER_MAX + 1];
    uint32_t fingerprint;
    char text[A7682E_MESSAGE_MAX + 1];
};

namespace detail {

inline uint32_t hashLine(const char* text) {
    uint32_t hash = 2166136261U;
    for (; *text != '\0'; ++text) hash = (hash ^ static_cast<unsigned char>(*text)) * 16777619U;
    return hash;
}

// Reads "text" at *cursor, then moves past the closing quote and a following comma
inline bool readQuoted(const char** cursor, char* out, size_t capacity) {
    const char* p = *cursor;
    while (*p == ' ') ++p;
    if (*p != '"') return false;
    ++p;
    size_t length = 0;
    while (*p != '\0' && *p != '"') {
        if (length + 1 < capacity) out[length++] = *p;
        ++p;
    }
    if (*p != '"') return false;
    out[length] = '\0';
    ++p;
    if (*p == ',') ++p;
    *cursor = p;
    return true;
}

inline void sanitizeNumber(char* number) {
    for (char* p = number; *p != '\0'; ++p) {
        if (*p < 0x21 || *p > 0x7E) *p = '_';
    }
}

struct Current {
    bool active = false;
    IncomingSms sms {};
    size_t length = 0;
    bool hasBodyLine = false;
};

inline bool parseHeader(const char* line, Current& current) {
    const char* p = line + 6; // after "+CMGL:"
    char* end = nullptr;
    const long index = std::strtol(p, &end, 10);
    if (end == p || *end != ',') return false;
    p = end + 1;
    char status[24];
    if (!readQuoted(&p, status, sizeof(status))) return false;
    if (std::strcmp(status, "REC UNREAD") != 0 && std::strcmp(status, "REC READ") != 0) return false;
    if (!readQuoted(&p, current.sms.number, sizeof(current.sms.number))) return false;
    sanitizeNumber(current.sms.number);
    if (current.sms.number[0] == '\0') std::strcpy(current.sms.number, "unknown");
    current.sms.index = static_cast<int>(index);
    current.sms.fingerprint = hashLine(p);
    return true;
}

inline void appendBodyLine(Current& current, const char* line) {
    if (current.hasBodyLine && current.length < A7682E_MESSAGE_MAX) current.sms.text[current.length++] = '\n';
    current.hasBodyLine = true;
    for (; *line != '\0' && current.length < A7682E_MESSAGE_MAX; ++line) {
        const unsigned char c = static_cast<unsigned char>(*line);
        current.sms.text[current.length++] = (c >= 0x20 && c <= 0x7E) ? static_cast<char>(c) : '?';
    }
    current.sms.text[current.length] = '\0';
}

} // namespace detail

/**
 * Calls @a onMessage(const IncomingSms&) for every complete received message of the answer.
 * The buffer is modified.
 * @param truncated the answer was cut off, so the last message may be incomplete and is skipped
 * @return false when the answer isn't a complete listing, or onMessage returned false
 */
template<typename Handler>
bool parseListing(char* buffer, bool truncated, Handler&& onMessage) {
    size_t length = std::strlen(buffer);
    auto trim = [&]() {
        while (length > 0 && (buffer[length - 1] == '\r' || buffer[length - 1] == '\n' ||
                              buffer[length - 1] == ' ')) {
            buffer[--length] = '\0';
        }
    };
    trim();
    if (!truncated) {
        // Only the last line ends the listing: a message may say "OK" itself
        size_t start = length;
        while (start > 0 && buffer[start - 1] != '\n') --start;
        if (std::strcmp(buffer + start, "OK") != 0) return false;
        length = start;
        buffer[length] = '\0';
        trim();
    }

    detail::Current current;
    bool ok = true;
    auto emit = [&]() {
        if (!current.active) return;
        if (current.length == 0) std::strcpy(current.sms.text, "(empty message)");
        if (!onMessage(static_cast<const IncomingSms&>(current.sms))) ok = false;
        current = detail::Current {};
    };

    char* line = buffer;
    while (*line != '\0' && ok) {
        char* next = std::strchr(line, '\n');
        if (next != nullptr) *next = '\0';
        size_t lineLength = std::strlen(line);
        if (lineLength > 0 && line[lineLength - 1] == '\r') line[--lineLength] = '\0';

        if (std::strncmp(line, "+CMGL:", 6) == 0) {
            emit();
            current = detail::Current {};
            current.active = detail::parseHeader(line, current);
        } else if (current.active) {
            detail::appendBodyLine(current, line);
        }
        if (next == nullptr) break;
        line = next + 1;
    }
    if (!truncated) emit();
    return ok;
}

} // namespace a7682e_inbox
