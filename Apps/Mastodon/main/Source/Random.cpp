#include "Random.h"

#ifdef ESP_PLATFORM
#include <crypt/crypt.h>
#else
#include <cstdio>
#endif

#include <algorithm>

namespace mastodon {

bool secureRandom(uint8_t* out, size_t size) {
#ifdef ESP_PLATFORM
    // esp_fill_random(): a hardware RNG, which is secure while Wi-Fi is on, as it is for any request
    uint8_t block[16];
    for (size_t offset = 0; offset < size; offset += sizeof(block)) {
        crypt_generate_iv(block);
        std::copy_n(block, std::min(sizeof(block), size - offset), out + offset);
    }
    return true;
#else
    // The simulator's crypt_generate_iv() isn't meant for secrets, the kernel's generator is
    FILE* file = std::fopen("/dev/urandom", "rb");
    if (file == nullptr) return false;
    const bool ok = std::fread(out, 1, size, file) == size;
    std::fclose(file);
    return ok;
#endif
}

std::string randomKey() {
    uint8_t bytes[16];
    if (!secureRandom(bytes, sizeof(bytes))) return {};
    static constexpr char hex[] = "0123456789abcdef";
    std::string key;
    for (const uint8_t byte : bytes) {
        key += hex[byte >> 4];
        key += hex[byte & 15];
    }
    return key;
}

}
