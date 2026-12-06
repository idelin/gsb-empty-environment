#pragma once

#include "ptp_security/byte_io.hpp"

namespace ptpsec {

class Sha256 {
public:
    Sha256();

    void update(const std::uint8_t* data, std::size_t length);
    void update(const ByteVector& data);
    ByteVector finalize();

    static ByteVector hash(const std::uint8_t* data, std::size_t length);
    static ByteVector hash(const ByteVector& data);

private:
    void compress(const std::uint8_t block[64]);

    std::uint32_t state_[8];
    std::uint8_t buffer_[64];
    std::size_t buffer_length_ = 0;
    std::uint64_t total_bits_ = 0;
};

ByteVector hmacSha256(const ByteVector& key, const std::uint8_t* message,
                      std::size_t message_length);
ByteVector hmacSha256(const ByteVector& key, const ByteVector& message);
ByteVector hmacSha256Truncated128(const ByteVector& key,
                                  const std::uint8_t* message,
                                  std::size_t message_length);
ByteVector hmacSha256Truncated128(const ByteVector& key,
                                  const ByteVector& message);

} // namespace ptpsec
