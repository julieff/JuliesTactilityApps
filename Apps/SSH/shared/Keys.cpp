// SPDX-License-Identifier: GPL-3.0-or-later
#include "Keys.h"
#include "Wire.h"

extern "C" {
#include "sha256.h"
}

namespace ssh_app {

namespace {

constexpr const char* ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr char MAGIC[] = "openssh-key-v1";
constexpr const char* BEGIN = "-----BEGIN OPENSSH PRIVATE KEY-----";
constexpr const char* END = "-----END OPENSSH PRIVATE KEY-----";

/** @return the offset of `needle`, or `size` */
size_t find(const char* text, size_t size, const char* needle) {
    const size_t needleSize = strlen(needle);
    for (size_t i = 0; i + needleSize <= size; i++) {
        if (memcmp(text + i, needle, needleSize) == 0) return i;
    }
    return size;
}

}

void base64Encode(const uint8_t* data, size_t size, Buffer& out) {
    for (size_t i = 0; i < size; i += 3) {
        const size_t count = size - i < 3 ? size - i : 3;
        uint32_t group = static_cast<uint32_t>(data[i]) << 16;
        if (count > 1) group |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (count > 2) group |= data[i + 2];
        char chars[4] = {
            ALPHABET[(group >> 18) & 63],
            ALPHABET[(group >> 12) & 63],
            count > 1 ? ALPHABET[(group >> 6) & 63] : '=',
            count > 2 ? ALPHABET[group & 63] : '='
        };
        out.append(chars, 4);
    }
}

bool base64Decode(const char* text, size_t size, Buffer& out) {
    uint32_t group = 0;
    int bits = 0;
    bool padded = false;
    for (size_t i = 0; i < size; i++) {
        const char c = text[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c == '=') {
            padded = true;
            continue;
        }
        const char* position = c != '\0' ? strchr(ALPHABET, c) : nullptr;
        if (position == nullptr || padded) return false;
        group = (group << 6) | static_cast<uint32_t>(position - ALPHABET);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            const auto value = static_cast<uint8_t>(group >> bits);
            out.append(&value, 1);
        }
    }
    return out.ok();
}

void publicKeyBlob(const uint8_t publicKey[32], Buffer& out) {
    putString(out, "ssh-ed25519");
    putString(out, publicKey, 32);
}

void publicKeyLine(const uint8_t publicKey[32], const char* comment, Buffer& out) {
    Buffer blob;
    publicKeyBlob(publicKey, blob);
    out.append("ssh-ed25519 ", 12);
    base64Encode(blob.data(), blob.size(), out);
    out.append(" ", 1);
    out.append(comment, strlen(comment));
    out.append("\n", 1);
}

void fingerprint(const uint8_t* blob, size_t size, char* out) {
    uint8_t digest[32];
    SHA256_CTX ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, blob, size);
    sha256_final(&ctx, digest);
    Buffer encoded;
    base64Encode(digest, sizeof(digest), encoded);
    if (!encoded.ok()) {
        *out = '\0';
        return;
    }
    memcpy(out, "SHA256:", 7);
    memcpy(out + 7, encoded.data(), 43);
    out[50] = '\0';
}

void encodePrivateKey(const KeyPair& key, const char* comment, uint32_t check, Buffer& out) {
    Buffer blob, secret, raw, encoded;
    publicKeyBlob(key.publicKey, blob);

    putU32(secret, check);
    putU32(secret, check);
    publicKeyBlob(key.publicKey, secret);
    putString(secret, key.secretKey, 64);
    putString(secret, comment);
    for (uint8_t pad = 1; secret.ok() && secret.size() % 8 != 0; pad++) putByte(secret, pad);

    raw.append(MAGIC, sizeof(MAGIC));
    putString(raw, "none");
    putString(raw, "none");
    putString(raw, "");
    putU32(raw, 1);
    putString(raw, blob.data(), blob.size());
    putString(raw, secret.data(), secret.size());

    base64Encode(raw.data(), raw.size(), encoded);
    if (!blob.ok() || !secret.ok() || !raw.ok() || !encoded.ok()) return;

    out.append(BEGIN, strlen(BEGIN));
    out.append("\n", 1);
    for (size_t i = 0; i < encoded.size(); i += 70) {
        out.append(encoded.data() + i, encoded.size() - i < 70 ? encoded.size() - i : 70);
        out.append("\n", 1);
    }
    out.append(END, strlen(END));
    out.append("\n", 1);
}

KeyParseResult parsePrivateKey(const char* text, size_t size, KeyPair& out) {
    const size_t begin = find(text, size, BEGIN);
    if (begin == size) {
        return find(text, size, "PRIVATE KEY-----") != size ? KeyParseResult::Unsupported : KeyParseResult::Invalid;
    }
    const size_t bodyStart = begin + strlen(BEGIN);
    const size_t bodySize = find(text + bodyStart, size - bodyStart, END);
    if (bodyStart + bodySize == size) return KeyParseResult::Invalid;

    Buffer raw;
    if (!base64Decode(text + bodyStart, bodySize, raw)) return KeyParseResult::Invalid;

    Reader reader(raw.data(), raw.size());
    const uint8_t* magic = reader.raw(sizeof(MAGIC));
    if (magic == nullptr || memcmp(magic, MAGIC, sizeof(MAGIC)) != 0) return KeyParseResult::Invalid;
    size_t cipherSize;
    const uint8_t* cipher = reader.string(&cipherSize);
    size_t kdfSize;
    reader.string(&kdfSize);
    if (!reader.ok()) return KeyParseResult::Invalid;
    if (cipherSize != 4 || memcmp(cipher, "none", 4) != 0) return KeyParseResult::Encrypted;

    size_t ignored;
    reader.string(&ignored);
    if (reader.u32() != 1) return KeyParseResult::Unsupported;
    reader.string(&ignored);
    size_t secretSize;
    const uint8_t* secretData = reader.string(&secretSize);
    if (!reader.ok()) return KeyParseResult::Invalid;

    Reader secret(secretData, secretSize);
    const uint32_t first = secret.u32();
    if (first != secret.u32()) return KeyParseResult::Invalid;
    if (!secret.stringEquals("ssh-ed25519")) return secret.ok() ? KeyParseResult::Unsupported : KeyParseResult::Invalid;
    size_t publicSize, privateSize;
    const uint8_t* publicKey = secret.string(&publicSize);
    const uint8_t* privateKey = secret.string(&privateSize);
    if (!secret.ok() || publicSize != 32 || privateSize != 64 || memcmp(privateKey + 32, publicKey, 32) != 0) {
        return KeyParseResult::Invalid;
    }
    memcpy(out.publicKey, publicKey, 32);
    memcpy(out.secretKey, privateKey, 64);
    return KeyParseResult::Ok;
}

}
