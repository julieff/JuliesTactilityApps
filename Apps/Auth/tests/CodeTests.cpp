// SPDX-License-Identifier: GPL-3.0-or-later
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "Base32.h"
#include "Import.h"
#include "Totp.h"

using namespace auth;

static bool decodesTo(const char* text, const char* expected) {
    uint8_t out[64];
    size_t length = 0;
    if (!decodeBase32(text, out, sizeof(out), length)) return false;
    return length == strlen(expected) && memcmp(out, expected, length) == 0;
}

static void testBase32() {
    assert(decodesTo("MY======", "f"));
    assert(decodesTo("MZXQ====", "fo"));
    assert(decodesTo("MZXW6===", "foo"));
    assert(decodesTo("MZXW6YQ=", "foob"));
    assert(decodesTo("MZXW6YTB", "fooba"));
    assert(decodesTo("MZXW6YTBOI======", "foobar"));
    assert(decodesTo("mzxw 6ytb-oi", "foobar"));
    uint8_t out[4];
    size_t length;
    assert(!decodeBase32("", out, sizeof(out), length));
    assert(!decodeBase32("====", out, sizeof(out), length));
    assert(!decodeBase32("M", out, sizeof(out), length));
    assert(!decodeBase32("MZ1W", out, sizeof(out), length));
    assert(!decodeBase32("MY==MY", out, sizeof(out), length));
    assert(!decodeBase32("MZXW6YTBOI", out, sizeof(out), length));
}

static void testTotp() {
    struct Vector { uint64_t time; const char* sha1; const char* sha256; const char* sha512; };
    const Vector vectors[] = {
        { 59, "94287082", "46119246", "90693936" },
        { 1111111109, "07081804", "68084774", "25091201" },
        { 1111111111, "14050471", "67062674", "99943326" },
        { 1234567890, "89005924", "91819424", "93441116" },
        { 2000000000, "69279037", "90698825", "38618901" },
        { 20000000000ULL, "65353130", "77737706", "47863826" },
    };
    const char* seed = "1234567890123456789012345678901234567890123456789012345678901234";
    auto check = [seed](Algorithm algorithm, size_t secretLength, uint64_t time, const char* expected) {
        Account account;
        account.algorithm = algorithm;
        account.digits = 8;
        account.secretLength = static_cast<uint8_t>(secretLength);
        memcpy(account.secret, seed, secretLength);
        char code[CODE_SIZE];
        totpCode(account, time, code);
        assert(strcmp(code, expected) == 0);
    };
    for (const auto& vector : vectors) {
        check(Algorithm::Sha1, 20, vector.time, vector.sha1);
        check(Algorithm::Sha256, 32, vector.time, vector.sha256);
        check(Algorithm::Sha512, 64, vector.time, vector.sha512);
    }
    // A secret longer than the SHA-1 block is hashed first (checked against Python's hmac)
    Account account;
    account.secretLength = 100;
    memset(account.secret, 'k', 100);
    char code[CODE_SIZE];
    totpCode(account, 59, code);
    assert(strcmp(code, "237130") == 0);
}

static void testUri() {
    Account account;
    assert(importUri("otpauth://totp/Example:alice%40mail.com?secret=MZXW6YTBOI&issuer=Example", account) == ImportResult::Ok);
    assert(strcmp(account.name, "Example:alice@mail.com") == 0);
    assert(account.secretLength == 6 && memcmp(account.secret, "foobar", 6) == 0);
    assert(account.algorithm == Algorithm::Sha1 && account.digits == 6 && account.period == 30);

    assert(importUri("otpauth://totp/bob?secret=MZXW6YTBOI&issuer=Big+Co&algorithm=SHA512&digits=8&period=60", account) == ImportResult::Ok);
    assert(strcmp(account.name, "Big Co:bob") == 0);
    assert(account.algorithm == Algorithm::Sha512 && account.digits == 8 && account.period == 60);

    assert(importUri("otpauth://hotp/bob?secret=MZXW6YTBOI&counter=1", account) == ImportResult::Unsupported);
    assert(importUri("otpauth://totp/bob?secret=MZXW6YTBOI&algorithm=MD5", account) == ImportResult::Unsupported);
    assert(importUri("otpauth://totp/bob", account) == ImportResult::Invalid);
    assert(importUri("otpauth://totp/bob?secret=!!", account) == ImportResult::Invalid);
    assert(importUri("otpauth://totp/bob?secret=MZXW6YTBOI&digits=12", account) == ImportResult::Invalid);
    assert(importUri("otpauth://totp/bob?secret=MZXW6YTBOI&period=0", account) == ImportResult::Invalid);
    assert(importUri("otpauth://totp/bob%2?secret=MZXW6YTBOI", account) == ImportResult::Invalid);
    assert(importUri("https://example.com", account) == ImportResult::Invalid);
    assert(importUri("otpauth://totp/?secret=MZXW6YTBOI", account) == ImportResult::Invalid);

    assert(importSecret("  work ", "mzxw 6ytb oi", account) == ImportResult::Ok);
    assert(strcmp(account.name, "work") == 0 && account.secretLength == 6);
    assert(importSecret("", "MZXW6YTBOI", account) == ImportResult::Invalid);
    assert(importSecret("work", "", account) == ImportResult::Invalid);
}

struct Collected { Account accounts[4]; int count = 0; };

static void collect(const Account& account, void* context) {
    auto* collected = static_cast<Collected*>(context);
    if (collected->count < 4) collected->accounts[collected->count] = account;
    collected->count++;
}

static void testMigration() {
    Collected collected;
    int skipped = 0;
    assert(importLink("otpauth-migration://offline?data=Ch4KBmZvb2JhchIFYWxpY2UaB0V4YW1wbGUgASgBMAIKHAoGZm9vYmFyEgdCaWc6Ym9iGgNCaWcgAigCMAIKGQoGZm9vYmFyEgdjb3VudGVyGgAgASgBMAEQARgB", collect, &collected, skipped) == ImportResult::Ok);
    assert(collected.count == 2 && skipped == 1);
    assert(strcmp(collected.accounts[0].name, "Example:alice") == 0);
    assert(collected.accounts[0].secretLength == 6 && memcmp(collected.accounts[0].secret, "foobar", 6) == 0);
    assert(collected.accounts[0].digits == 6 && collected.accounts[0].algorithm == Algorithm::Sha1);
    assert(strcmp(collected.accounts[1].name, "Big:bob") == 0);
    assert(collected.accounts[1].digits == 8 && collected.accounts[1].algorithm == Algorithm::Sha256);

    Collected none;
    assert(importLink("otpauth-migration://offline?data=Cv8B", collect, &none, skipped) == ImportResult::Invalid);
    assert(importLink("otpauth-migration://offline?data=%%%", collect, &none, skipped) == ImportResult::Invalid);
    assert(importLink("otpauth-migration://offline", collect, &none, skipped) == ImportResult::Invalid);
    assert(none.count == 0);

    assert(importLink("otpauth://totp/bob?secret=MZXW6YTBOI", collect, &none, skipped) == ImportResult::Ok);
    assert(none.count == 1 && skipped == 0);
}

static void testText() {
    Collected collected;
    int skipped = 0;
    assert(importText("work", "MZXW6YTBOI", collect, &collected, skipped) == ImportResult::Ok);
    assert(importText("", "  otpauth://totp/bob?secret=MZXW6YTBOI \r\n", collect, &collected, skipped) == ImportResult::Ok);
    assert(collected.count == 2);
    assert(strcmp(collected.accounts[0].name, "work") == 0 && strcmp(collected.accounts[1].name, "bob") == 0);
    assert(importText("", "MZXW6YTBOI", collect, &collected, skipped) == ImportResult::Invalid);
    assert(importText("x", "", collect, &collected, skipped) == ImportResult::Invalid);
    assert(collected.count == 2);
}

int main() {
    testText();
    testBase32();
    testTotp();
    testUri();
    testMigration();
    puts("CodeTests passed");
    return 0;
}
