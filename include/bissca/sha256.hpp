#pragma once

#include "bissca/common.hpp"

namespace bissca {

// Streaming FIPS 180-4 SHA-256. All quantities are native big-endian
// semantics inside the algorithm; the API consumes/returns byte buffers.
class Sha256 {
public:
    static constexpr size_t DIGEST_SIZE = 32;
    static constexpr size_t BLOCK_SIZE = 64;

    Sha256();

    void update(const uint8_t* data, size_t len);
    void update(const Bytes& data) { update(data.data(), data.size()); }
    Bytes final();

    static Bytes hash(const uint8_t* data, size_t len);
    static Bytes hash(const Bytes& data) { return hash(data.data(), data.size()); }

private:
    void compress(const uint8_t* block);

    uint32_t state_[8];
    uint64_t totalLen_ = 0;
    uint8_t buffer_[BLOCK_SIZE];
    size_t bufferLen_ = 0;
    bool finalized_ = false;
};

Bytes sha256(const uint8_t* data, size_t len);
Bytes sha256(const Bytes& data);

} // namespace bissca
