#include "shim6/random.hpp"

#include <array>
#include <algorithm>
#include <cstring>
#include <ctime>
#include <utility>

#if defined(__APPLE__)
#include <stdlib.h>
#elif defined(__linux__)
#include <sys/random.h>
#include <unistd.h>
#endif

namespace shim6 {

std::uint32_t SystemRandom::nextU32() {
    std::uint32_t value = 0;
    Result<Bytes> bytes = randomBytes(sizeof(value));
    if (!bytes.ok()) {
        return 0;
    }
    std::memcpy(&value, bytes.value().data(), sizeof(value));
    return value;
}

Result<Bytes> SystemRandom::randomBytes(std::size_t length) {
    Bytes result(length);
    if (length == 0) {
        return result;
    }
#if defined(__APPLE__)
    arc4random_buf(result.data(), length);
    return result;
#elif defined(__linux__)
    std::size_t offset = 0;
    while (offset < length) {
        ssize_t generated = getrandom(result.data() + offset, length - offset, 0);
        if (generated < 0) {
            return Result<Bytes>(ProtocolError::RandomFailure, "getrandom failed");
        }
        offset += static_cast<std::size_t>(generated);
    }
    return result;
#else
    return Result<Bytes>(ProtocolError::RandomFailure, "no system random source");
#endif
}

FixedRandom::FixedRandom(Bytes seed) : seed_(std::move(seed)) {
    while (seed_.size() < 8) {
        seed_.push_back(static_cast<std::uint8_t>(counter_ & 0xffU));
        ++counter_;
    }
}

FixedRandom::FixedRandom(std::uint32_t value) {
    seed_.resize(4);
    storeBe32(seed_.data(), value);
}

std::uint32_t FixedRandom::nextU32() {
    std::uint64_t state = 0;
    for (std::uint8_t byte : seed_) {
        state = (state << 8) | byte;
    }
    state += 0x9e3779b97f4a7c15ULL + counter_ * 0xbf58476d1ce4e5b9ULL;
    state = (state ^ (state >> 30)) * 0xbf58476d1ce4e5b9ULL;
    state = (state ^ (state >> 27)) * 0x94d049bb133111ebULL;
    state ^= state >> 31;
    ++counter_;
    return static_cast<std::uint32_t>(state & 0xffffffffULL);
}

Result<Bytes> FixedRandom::randomBytes(std::size_t length) {
    Bytes result;
    result.reserve(length);
    while (result.size() < length) {
        std::uint32_t word = nextU32();
        std::uint8_t encoded[4];
        storeBe32(encoded, word);
        std::size_t take = std::min<std::size_t>(4, length - result.size());
        appendRaw(result, encoded, take);
    }
    return result;
}

std::uint64_t SystemClock::nowSeconds() const {
    return static_cast<std::uint64_t>(std::time(nullptr));
}

std::unique_ptr<RandomSource> makeSystemRandom() {
    return std::make_unique<SystemRandom>();
}

} // namespace shim6
