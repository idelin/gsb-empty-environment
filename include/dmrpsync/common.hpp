#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dmrpsync {

using Bytes = std::vector<uint8_t>;

// Protocol policy constants shared by the PI header and EMB/LC fragments.
constexpr uint8_t ALG_PLAINTEXT = 0x00;       // no privacy (clear voice)
constexpr uint8_t ALG_BASIC_PRIVACY = 0x01;   // legacy weak Basic Privacy
constexpr uint8_t ALG_AES128 = 0x24;          // AES-128 (not accepted here)
constexpr uint8_t ALG_AES256 = 0x25;          // DMRA enhanced AES-256 (mandated)

constexpr uint32_t SUPERFRAME_PERIOD_MS = 360; // voice superframe boundary
constexpr unsigned MI_BYTES = 4;               // 32-bit Message Indicator
constexpr unsigned MI_SHARD_COUNT = 4;        // one MI octet per EMB fragment
constexpr size_t AES256_KEY_BYTES = 32;
constexpr size_t AES_BLOCK_BYTES = 16;

enum class Error : uint8_t {
    Ok = 0,
    MalformedLength,      // wire buffer has an unexpected length
    BadMagic,             // PI magic / EMB tag mismatch
    BadVersion,           // unsupported PI version
    BadCrc,               // CRC-16 verification failed (tamper/corruption)
    UnsupportedAlgorithm, // Algorithm ID != 0x25 (downgrade attempt)
    UnknownKeyId,         // Key ID is not registered in the key registry
    BadKeyLength,         // registered/ supplied key is not 32 bytes
    FragmentBounds,       // fragment index/total/tag-field out of range
    FragmentEpoch,        // shards from different MI epochs / conflict
    ReassemblyIncomplete, // a full MI shard set has not been collected
    NotSynchronized,      // receiver has no trusted PI/key or MI anchor
    MiStall,              // MI repeated across a superframe boundary
    MiReplay,             // old/duplicate superframe or recycled MI
    MiEvolution,          // MI does not follow the mandated LFSR chain
    PiMiMismatch,         // PI header MI disagrees with reassembled EMB MI
    Tampered,             // conflicting content for the same epoch
    InvalidArgument
};

const char* errorName(Error code);

struct Status {
    Error code = Error::Ok;
    std::string detail;

    Status() = default;
    Status(Error c, std::string d = {}) : code(c), detail(std::move(d)) {}

    bool ok() const { return code == Error::Ok; }
    explicit operator bool() const { return ok(); }

    static Status success() { return Status{}; }
    static Status failure(Error c, std::string detail = {}) {
        return Status{c, std::move(detail)};
    }
};

inline uint16_t loadBe16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t loadBe32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline void storeBe16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

inline void storeBe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

} // namespace dmrpsync
