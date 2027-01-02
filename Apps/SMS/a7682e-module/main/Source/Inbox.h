// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <a7682e/messages.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace a7682e_inbox {

struct IncomingSms {
    int index;
    char number[A7682E_PHONE_NUMBER_MAX + 1];
    uint32_t fingerprint;
    uint8_t identity[260];
    size_t identityLength;
    char text[A7682E_MESSAGE_MAX + 1];
};

namespace detail {

inline int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

inline unsigned septet(const uint8_t* data, size_t length, size_t bit) {
    const size_t byte = bit / 8;
    unsigned value = data[byte] >> (bit % 8);
    if (bit % 8 > 1 && byte + 1 < length) value |= static_cast<unsigned>(data[byte + 1]) << (8 - bit % 8);
    return value & 0x7f;
}

inline char gsmCharacter(unsigned value, bool extended) {
    if (extended) {
        switch (value) {
            case 0x14: return '^';
            case 0x28: return '{';
            case 0x29: return '}';
            case 0x2f: return '\\';
            case 0x3c: return '[';
            case 0x3d: return '~';
            case 0x3e: return ']';
            case 0x40: return '|';
            default: return '?';
        }
    }
    if (value == 0) return '@';
    if (value == 2) return '$';
    if (value == 10) return '\n';
    if (value == 13) return '\r';
    if (value >= 0x20 && value <= 0x7a && value != 0x24 && value != 0x40 &&
        value != 0x5b && value != 0x5c && value != 0x5d && value != 0x5e &&
        value != 0x5f && value != 0x60) return static_cast<char>(value);
    if (value == 0x11) return '_';
    return '?';
}

inline bool decodePdu(const uint8_t* pdu, size_t size, IncomingSms& sms) {
    if (size < 2) return false;
    size_t pos = 1 + pdu[0];
    if (pos + 3 > size) return false;
    const uint8_t flags = pdu[pos++];
    if ((flags & 3) != 0) return false;
    const size_t addressLength = pdu[pos++];
    const uint8_t addressType = pdu[pos++];
    const size_t addressBytes = (addressLength + 1) / 2;
    if (addressBytes > size - pos) return false;
    size_t numberLength = 0;
    if ((addressType & 0x70) == 0x50) {
        const size_t count = addressLength * 4 / 7;
        if (count > A7682E_PHONE_NUMBER_MAX) return false;
        for (size_t i = 0; i < count; ++i) {
            sms.number[numberLength++] = gsmCharacter(septet(pdu + pos, addressBytes, i * 7), false);
        }
    } else {
        if ((addressType & 0x70) == 0x10) sms.number[numberLength++] = '+';
        if (numberLength + addressLength > A7682E_PHONE_NUMBER_MAX) return false;
        for (size_t i = 0; i < addressLength; ++i) {
            const unsigned digit = (pdu[pos + i / 2] >> ((i % 2) * 4)) & 15;
            if (digit > 9) return false;
            sms.number[numberLength++] = static_cast<char>('0' + digit);
        }
    }
    sms.number[numberLength] = '\0';
    if (numberLength == 0) return false;
    pos += addressBytes;
    if (size - pos < 10) return false;
    ++pos; // protocol identifier
    const uint8_t dcs = pdu[pos++];
    pos += 7; // service-centre timestamp
    const size_t userLength = pdu[pos++];
    unsigned encoding = 0;
    if ((dcs & 0xc0) == 0) {
        if (dcs & 0x20) return false;
        encoding = (dcs >> 2) & 3;
    } else if ((dcs & 0xf0) == 0xf0) {
        encoding = (dcs & 4) ? 1 : 0;
    } else if ((dcs & 0xf0) == 0xe0) {
        encoding = 2;
    } else if ((dcs & 0xf0) != 0xc0 && (dcs & 0xf0) != 0xd0) {
        return false;
    }
    if (encoding == 3) return false;
    const size_t bytes = encoding == 0 ? (userLength * 7 + 7) / 8 : userLength;
    if (bytes != size - pos) return false;
    size_t headerBytes = 0;
    if (flags & 0x40) {
        if (bytes == 0) return false;
        headerBytes = static_cast<size_t>(pdu[pos]) + 1;
        if (headerBytes > bytes) return false;
    }
    size_t out = 0;
    if (encoding == 0) {
        const size_t headerSeptets = (headerBytes * 8 + 6) / 7;
        if (headerSeptets > userLength) return false;
        bool extended = false;
        for (size_t i = headerSeptets; i < userLength && out < A7682E_MESSAGE_MAX; ++i) {
            const unsigned value = septet(pdu + pos, bytes, i * 7);
            if (!extended && value == 0x1b) {
                extended = true;
                continue;
            }
            sms.text[out++] = gsmCharacter(value, extended);
            extended = false;
        }
        if (extended && out < A7682E_MESSAGE_MAX) sms.text[out++] = '?';
    } else {
        const size_t stride = encoding == 2 ? 2 : 1;
        if ((bytes - headerBytes) % stride != 0) return false;
        for (size_t i = headerBytes; i < bytes && out < A7682E_MESSAGE_MAX; i += stride) {
            const unsigned value = stride == 2 ? (static_cast<unsigned>(pdu[pos + i]) << 8) | pdu[pos + i + 1] :
                                                pdu[pos + i];
            sms.text[out++] = (value >= 0x20 && value <= 0x7e) || value == '\n' || value == '\r' ?
                              static_cast<char>(value) : '?';
        }
    }
    sms.text[out] = '\0';
    if (out == 0) std::strcpy(sms.text, "(empty message)");
    return true;
}

} // namespace detail

enum class ReadResult { Received, Other, Unsupported, Invalid };

// AT+CMGR is issued for one known slot in PDU mode; the PDU line is hexadecimal,
// so message text cannot impersonate a modem header or terminal result.
inline ReadResult parseRead(const char* response, int index, const char* storage, IncomingSms& sms) {
    if (storage == nullptr || storage[0] == '\0' || storage[1] == '\0' || storage[2] != '\0' ||
        index < 1 || index > 65535) return ReadResult::Invalid;
    while (*response == '\r' || *response == '\n') ++response;
    if (std::strncmp(response, "+CMGR:", 6) != 0) return ReadResult::Invalid;
    const char* p = response + 6;
    char* end = nullptr;
    const long status = std::strtol(p, &end, 10);
    if (end == p || *end != ',') return ReadResult::Invalid;
    if (status < 0 || status > 3) return ReadResult::Invalid;
    const char* lineEnd = std::strchr(end, '\n');
    if (lineEnd == nullptr) return ReadResult::Invalid;
    const char* lastComma = end;
    for (const char* q = end; q < lineEnd; ++q) if (*q == ',') lastComma = q;
    if (lastComma + 1 == lineEnd || lastComma[1] < '0' || lastComma[1] > '9') return ReadResult::Invalid;
    const unsigned long tpduLength = std::strtoul(lastComma + 1, &end, 10);
    if (end != lineEnd && !(end + 1 == lineEnd && *end == '\r')) return ReadResult::Invalid;
    p = lineEnd + 1;
    uint8_t pdu[256];
    size_t count = 0;
    uint32_t hash = (2166136261U ^ static_cast<uint32_t>(index)) * 16777619U;
    while (*p != '\0' && *p != '\r' && *p != '\n') {
        const int hi = detail::hexDigit(*p++);
        if (hi < 0 || *p == '\0') return ReadResult::Invalid;
        const int lo = detail::hexDigit(*p++);
        if (lo < 0 || count == sizeof(pdu)) return ReadResult::Invalid;
        const uint8_t byte = static_cast<uint8_t>((hi << 4) | lo);
        pdu[count++] = byte;
        hash = (hash ^ byte) * 16777619U;
    }
    while (*p == '\r' || *p == '\n') ++p;
    if (std::strncmp(p, "OK", 2) != 0 || (p[2] != '\r' && p[2] != '\n' && p[2] != '\0')) {
        return ReadResult::Invalid;
    }
    if (count == 0 || pdu[0] + 1U > count || count - pdu[0] - 1 != tpduLength) return ReadResult::Invalid;
    sms = IncomingSms {};
    sms.index = index;
    sms.fingerprint = hash;
    sms.identity[0] = static_cast<uint8_t>(storage[0]);
    sms.identity[1] = static_cast<uint8_t>(storage[1]);
    sms.identity[2] = static_cast<uint8_t>(index);
    sms.identity[3] = static_cast<uint8_t>(index >> 8);
    std::memcpy(sms.identity + 4, pdu, count);
    sms.identityLength = count + 4;
    if (status != 0 && status != 1) return ReadResult::Other;
    return detail::decodePdu(pdu, count, sms) ? ReadResult::Received : ReadResult::Unsupported;
}

inline bool parseStorageCapacity(const char* response, char (&storage)[3], unsigned& capacity) {
    const char* p = std::strstr(response, "+CPMS:");
    if (p == nullptr) return false;
    p = std::strchr(p, '"');
    if (p == nullptr || p[1] < 'A' || p[1] > 'Z' || p[2] < 'A' || p[2] > 'Z' || p[3] != '"') return false;
    storage[0] = p[1];
    storage[1] = p[2];
    storage[2] = '\0';
    p += 3;
    if (*++p != ',') return false;
    char* end = nullptr;
    if (p[1] < '0' || p[1] > '9') return false;
    const unsigned long used = std::strtoul(p + 1, &end, 10);
    if (end == p + 1 || *end != ',') return false;
    const char* totalStart = end + 1;
    if (*totalStart < '0' || *totalStart > '9') return false;
    const unsigned long total = std::strtoul(totalStart, &end, 10);
    if (*end != ',' || total > 65535 || used > total) return false;
    capacity = static_cast<unsigned>(total);
    return true;
}

inline bool isEmptySlotResponse(const char* response) {
    while (*response == '\r' || *response == '\n') ++response;
    const char* numeric = "+CMS ERROR: 321";
    const char* text = "+CMS ERROR: Invalid memory index";
    const size_t numericLength = std::strlen(numeric);
    const size_t textLength = std::strlen(text);
    const char* end = nullptr;
    if (std::strncmp(response, numeric, numericLength) == 0) end = response + numericLength;
    else if (std::strncmp(response, text, textLength) == 0) end = response + textLength;
    if (end == nullptr || (*end != '\r' && *end != '\n')) return false;
    while (*end == '\r' || *end == '\n') ++end;
    return *end == '\0';
}

} // namespace a7682e_inbox
