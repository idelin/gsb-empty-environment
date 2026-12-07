#include "cbke/rng.hpp"

#include <cstdio>
#include <cstring>

#if defined(__APPLE__)
extern "C" void arc4random_buf(void* buffer, std::size_t length);
#define CBKE_USE_ARC4RANDOM 1
#elif defined(__linux__)
#include <sys/random.h>
#include <unistd.h>
#define CBKE_USE_GETRANDOM 1
#endif

namespace cbke {

namespace {

[[maybe_unused]] void fallback_urandom(std::uint8_t* out, std::size_t length) {
    std::FILE* file = std::fopen("/dev/urandom", "rb");
    if (file != nullptr) {
        std::size_t read = std::fread(out, 1, length, file);
        std::fclose(file);
        if (read == length) {
            return;
        }
    }
    // Last-resort userspace mixing; never used on the supported target OSes.
    std::uint64_t state = 0x9e3779b97f4a7c15ULL ^
                          static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(out));
    for (std::size_t i = 0; i < length; ++i) {
        state += 0x9e3779b97f4a7c15ULL;
        std::uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z ^= z >> 31;
        out[i] = static_cast<std::uint8_t>(z >> ((i % 8) * 8));
    }
}

} // namespace

void random_bytes(std::uint8_t* out, std::size_t length) {
#if defined(CBKE_USE_ARC4RANDOM)
    arc4random_buf(out, length);
#elif defined(CBKE_USE_GETRANDOM)
    std::size_t done = 0;
    while (done < length) {
        ssize_t got = ::getrandom(out + done, length - done, 0);
        if (got <= 0) {
            fallback_urandom(out + done, length - done);
            return;
        }
        done += static_cast<std::size_t>(got);
    }
#else
    fallback_urandom(out, length);
#endif
}

Bytes random_bytes(std::size_t length) {
    Bytes out(length);
    random_bytes(out.data(), out.size());
    return out;
}

} // namespace cbke
