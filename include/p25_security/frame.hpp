#pragma once

#include "p25_security/bits.hpp"

namespace p25sec {

constexpr std::uint8_t kDuidHdu = 0x00;
constexpr std::uint8_t kDuidLdu1 = 0x01;
constexpr std::uint8_t kDuidLdu2 = 0x02;

enum class AlgorithmPolicy {
    StrictAes256Only,
    AllowRegisteredMetadata,
};

struct CryptoDescriptor {
    std::uint16_t nac = 0;
    Byte algid = kAlgidClear;
    std::uint16_t kid = 0;
    Mi mi{};
};

struct NidMessage {
    std::uint16_t nac = 0;
    std::uint8_t duid = 0;
};

struct ParseResult {
    bool valid = false;
    Error error = Error::Ok;
    CryptoDescriptor descriptor{};
};

NidMessage decode_nid_message(std::uint16_t nid_word) noexcept;
std::uint16_t encode_nid_message(std::uint16_t nac, std::uint8_t duid) noexcept;

Error check_algorithm(Byte algid, AlgorithmPolicy policy) noexcept;
Error validate_descriptor(const CryptoDescriptor& descriptor, AlgorithmPolicy policy) noexcept;

ParseResult parse_task_packed_sync(const Byte* data, std::size_t size);
Bytes encode_task_packed_sync(const CryptoDescriptor& descriptor);

ParseResult parse_ess_octets(const Byte* data, std::size_t size, std::uint16_t nac);
Bytes encode_ess_octets(const CryptoDescriptor& descriptor);

ParseResult parse_hdu_sync(const Byte* data, std::size_t size);
ParseResult parse_ldu2_es(const Byte* data, std::size_t size, std::uint16_t nac);

ParseResult parse_hdu_sync(const Bytes& data);
ParseResult parse_ldu2_es(const Bytes& data, std::uint16_t nac);

} // namespace p25sec
