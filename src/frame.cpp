#include "p25_security/frame.hpp"
#include "p25_security/lfsr.hpp"

#include <algorithm>

namespace p25sec {

NidMessage decode_nid_message(std::uint16_t nid_word) noexcept {
    return {static_cast<std::uint16_t>((nid_word >> 4) & kNacMask),
            static_cast<std::uint8_t>(nid_word & 0x000FU)};
}

std::uint16_t encode_nid_message(std::uint16_t nac, std::uint8_t duid) noexcept {
    return static_cast<std::uint16_t>(((nac & kNacMask) << 4) | (duid & 0x0FU));
}

Error check_algorithm(Byte algid, AlgorithmPolicy policy) noexcept {
    if (policy == AlgorithmPolicy::StrictAes256Only) {
        if (algid == kAlgidAes256) {
            return Error::Ok;
        }
        if (algid == kAlgidClear) {
            return Error::PlaintextDowngrade;
        }
        return Error::UnsupportedAlgid;
    }

    switch (algid) {
        case kAlgidClear:
        case 0x81:
        case 0x83:
        case kAlgidAes256:
        case kAlgidAes128:
        case 0x86:
        case kAlgidAes256OfbFraming:
        case 0x9F:
        case 0xAA:
            return Error::Ok;
        default:
            return Error::UnsupportedAlgid;
    }
}

Error validate_descriptor(const CryptoDescriptor& descriptor, AlgorithmPolicy policy) noexcept {
    if (!is_valid_nac(descriptor.nac)) {
        return Error::InvalidNac;
    }
    const Error algorithm_error = check_algorithm(descriptor.algid, policy);
    if (algorithm_error != Error::Ok) {
        return algorithm_error;
    }
    if (policy == AlgorithmPolicy::StrictAes256Only && mi_is_zero(descriptor.mi)) {
        return Error::InvalidMi;
    }
    return Error::Ok;
}

ParseResult parse_task_packed_sync(const Byte* data, std::size_t size) {
    ParseResult result;
    if (data == nullptr || size < 14U) {
        result.error = Error::BufferTooSmall;
        return result;
    }

    BitReader reader(data, size);
    std::uint64_t nac = 0;
    std::uint64_t algid = 0;
    std::uint64_t kid = 0;
    if (!reader.read_bits(12, nac) || !reader.read_bits(8, algid) ||
        !reader.read_bits(16, kid) || !reader.read_bytes(9, result.descriptor.mi.data())) {
        result.error = Error::InvalidBitLayout;
        return result;
    }

    result.descriptor.nac = static_cast<std::uint16_t>(nac);
    result.descriptor.algid = static_cast<Byte>(algid);
    result.descriptor.kid = static_cast<std::uint16_t>(kid);
    result.valid = true;
    return result;
}

Bytes encode_task_packed_sync(const CryptoDescriptor& descriptor) {
    BitWriter writer;
    writer.write_bits(descriptor.nac & kNacMask, 12);
    writer.write_bits(descriptor.algid, 8);
    writer.write_bits(descriptor.kid, 16);
    writer.write_mi(descriptor.mi);
    writer.align_to_byte();
    return writer.bytes();
}

ParseResult parse_ess_octets(const Byte* data, std::size_t size, std::uint16_t nac) {
    ParseResult result;
    if (data == nullptr || size < 12U) {
        result.error = Error::BufferTooSmall;
        return result;
    }
    if (!is_valid_nac(nac)) {
        result.error = Error::InvalidNac;
        return result;
    }

    result.descriptor.nac = nac;
    std::copy(data, data + 9, result.descriptor.mi.data());
    result.descriptor.algid = data[9];
    result.descriptor.kid = load_be16(data + 10);
    result.valid = true;
    return result;
}

Bytes encode_ess_octets(const CryptoDescriptor& descriptor) {
    Bytes encoded(12);
    std::copy(descriptor.mi.begin(), descriptor.mi.end(), encoded.begin());
    encoded[9] = descriptor.algid;
    store_be16(encoded.data() + 10, descriptor.kid);
    return encoded;
}

ParseResult parse_hdu_sync(const Byte* data, std::size_t size) {
    return parse_task_packed_sync(data, size);
}

ParseResult parse_ldu2_es(const Byte* data, std::size_t size, std::uint16_t nac) {
    return parse_ess_octets(data, size, nac);
}

ParseResult parse_hdu_sync(const Bytes& data) {
    return parse_hdu_sync(data.data(), data.size());
}

ParseResult parse_ldu2_es(const Bytes& data, std::uint16_t nac) {
    return parse_ldu2_es(data.data(), data.size(), nac);
}

} // namespace p25sec
