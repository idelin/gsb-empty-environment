#pragma once

#include "types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace link16::crypto {

// Streaming SHA-256 (FIPS 180-4), pure C++17.
class Sha256 {
public:
    Sha256();

    void update(const uint8_t* data, std::size_t length);
    void finalize(std::array<uint8_t, 32>& digest);

    static std::array<uint8_t, 32> hash(const uint8_t* data, std::size_t length);
    static std::array<uint8_t, 32> hash(const std::vector<uint8_t>& data);

private:
    void processBlock(const uint8_t* block);

    uint32_t state_[8];
    uint64_t bitLength_;
    uint8_t buffer_[64];
    std::size_t bufferLength_;
};

// Streaming HMAC-SHA256 (RFC 2104).
class HmacSha256 {
public:
    HmacSha256(const uint8_t* key, std::size_t keyLength);
    HmacSha256(const std::array<uint8_t, kKeySize>& key);

    void update(const uint8_t* data, std::size_t length);
    void update(const std::vector<uint8_t>& data);
    std::array<uint8_t, kTagSize> finalize();

private:
    Sha256 inner_;
    Sha256 outer_;
};

// Constant-time byte comparison: no early exit and no data-dependent branch.
bool constantTimeEqual(const uint8_t* a, const uint8_t* b, std::size_t length);
bool constantTimeEqual(const std::array<uint8_t, kTagSize>& a,
                       const std::array<uint8_t, kTagSize>& b);

// HMAC-SHA256 counter-mode keystream XOR. Encryption and decryption are the
// same operation. `domain` separates uses (J-header transport vs payload
// message) so the two CVLL layers never share a keystream context.
std::vector<uint8_t> ctrCrypt(const std::array<uint8_t, kKeySize>& key,
                              const uint8_t* domain, std::size_t domainLength,
                              uint64_t nonce, const std::vector<uint8_t>& input);

void writeBe16(uint8_t* output, uint16_t value);
void writeBe32(uint8_t* output, uint32_t value);
void writeBe64(uint8_t* output, uint64_t value);

uint16_t readBe16(const uint8_t* input);
uint32_t readBe32(const uint8_t* input);
uint64_t readBe64(const uint8_t* input);

} // namespace link16::crypto
