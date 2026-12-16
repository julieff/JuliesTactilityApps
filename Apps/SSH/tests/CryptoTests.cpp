// SPDX-License-Identifier: GPL-3.0-or-later
#include "Cipher.h"
extern "C" {
#include "monocypher-ed25519.h"
#include "monocypher.h"
#include "sha256.h"
}
#include <cassert>
#include <cstdio>
#include <cstring>

static void hex(const char* text, uint8_t* out) {
    for (size_t i = 0; text[2 * i] != '\0'; i++) {
        unsigned value;
        sscanf(text + 2 * i, "%2x", &value);
        out[i] = static_cast<uint8_t>(value);
    }
}

int main() {
    // FIPS 180-2 "abc"
    {
        uint8_t digest[32], expected[32];
        SHA256_CTX ctx;
        sha256_init(&ctx);
        sha256_update(&ctx, reinterpret_cast<const uint8_t*>("abc"), 3);
        sha256_final(&ctx, digest);
        hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", expected);
        assert(memcmp(digest, expected, 32) == 0);
    }
    // RFC 7748 section 6.1
    {
        uint8_t secret[32], peer[32], shared[32], expected[32];
        hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", secret);
        hex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", peer);
        hex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", expected);
        crypto_x25519(shared, secret, peer);
        assert(memcmp(shared, expected, 32) == 0);
    }
    // RFC 8032 section 7.1, TEST 2
    {
        uint8_t seed[32], secretKey[64], publicKey[32], expectedPublic[32], signature[64], expected[64];
        hex("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", seed);
        hex("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", expectedPublic);
        hex("92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
            "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00", expected);
        crypto_ed25519_key_pair(secretKey, publicKey, seed);
        assert(memcmp(publicKey, expectedPublic, 32) == 0);
        const uint8_t message[] = { 0x72 };
        crypto_ed25519_sign(signature, secretKey, message, 1);
        assert(memcmp(signature, expected, 64) == 0);
        assert(crypto_ed25519_check(signature, publicKey, message, 1) == 0);
    }
    // chacha20-poly1305@openssh.com, vector computed with Python's cryptography package
    {
        uint8_t key[64];
        for (int i = 0; i < 64; i++) key[i] = static_cast<uint8_t>(i);
        uint8_t plain[20], packet[20], expected[36], tag[16];
        hex("000000100a68656c6c6f00000000000000000000", plain);
        hex("a39afcba222e702f22ec2a5e6c6dbbf0d78fd32c4ceabf08b931f0db7431cdd90a90c193", expected);
        ssh_app::Cipher cipher;
        cipher.setKey(key);
        memcpy(packet, plain, 20);
        cipher.seal(7, packet, 20, tag);
        assert(memcmp(packet, expected, 20) == 0);
        assert(memcmp(tag, expected + 20, 16) == 0);
        assert(cipher.decryptLength(7, packet) == 16);
        assert(cipher.open(7, packet, 20, tag));
        assert(memcmp(packet, plain, 20) == 0);

        memcpy(packet, expected, 20);
        packet[9] ^= 1;
        assert(!cipher.open(7, packet, 20, tag));
        memcpy(packet, expected, 20);
        assert(!cipher.open(8, packet, 20, tag));
    }
    puts("CryptoTests passed");
}
