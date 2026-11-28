#include "mptcp/control.hpp"
#include "mptcp/dss.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mptcp {
namespace {

void append_u64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        const auto byte = static_cast<std::uint8_t>(
            (value >> static_cast<unsigned>(shift)) & 0xFFU);
        out.push_back(byte);
    }
}

[[nodiscard]] std::uint64_t read_u64(const std::uint8_t* p) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8U; ++i) {
        value = (value << 8U) | static_cast<std::uint64_t>(p[i]);
    }
    return value;
}

[[nodiscard]] bool basic_header(ByteView bytes,
                                std::uint8_t expected_subtype,
                                ControlDecodeStatus& status) noexcept {
    if (bytes.size_bytes < 2U) {
        status = ControlDecodeStatus::Truncated;
        return false;
    }
    if (bytes[0] != kMptcpOptionKind) {
        status = ControlDecodeStatus::WrongKind;
        return false;
    }
    if (bytes[1] < 4U) {
        status = ControlDecodeStatus::BadLength;
        return false;
    }
    if (bytes.size_bytes < bytes[1]) {
        status = ControlDecodeStatus::Truncated;
        return false;
    }
    if (static_cast<std::uint8_t>(bytes[2] >> 4U) != expected_subtype) {
        status = ControlDecodeStatus::WrongSubtype;
        return false;
    }
    status = ControlDecodeStatus::Ok;
    return true;
}

}  // namespace

std::vector<std::uint8_t> encode_mp_prio(const MpPrioOption& option) {
    std::vector<std::uint8_t> out;
    out.push_back(kMptcpOptionKind);
    out.push_back(4U);
    out.push_back(static_cast<std::uint8_t>(kMpPrioSubtype << 4U));
    out.push_back(static_cast<std::uint8_t>(option.backup ? 0x01U : 0x00U));
    return out;
}

MpPrioDecodeResult decode_mp_prio(ByteView bytes) noexcept {
    MpPrioDecodeResult result{};
    if (!basic_header(bytes, kMpPrioSubtype, result.status)) {
        return result;
    }
    if (bytes[1] != 4U) {
        result.status = ControlDecodeStatus::BadLength;
        return result;
    }
    result.option.backup = (bytes[3] & 0x01U) != 0U;
    result.consumed = 4U;
    result.status = ControlDecodeStatus::Ok;
    return result;
}

std::vector<std::uint8_t> encode_mp_fail(const MpFailOption& option) {
    std::vector<std::uint8_t> out;
    out.push_back(kMptcpOptionKind);
    out.push_back(12U);
    out.push_back(static_cast<std::uint8_t>(kMpFailSubtype << 4U));
    out.push_back(0U);
    append_u64(out, option.data_ack);
    return out;
}

MpFailDecodeResult decode_mp_fail(ByteView bytes) noexcept {
    MpFailDecodeResult result{};
    if (!basic_header(bytes, kMpFailSubtype, result.status)) {
        return result;
    }
    if (bytes[1] != 12U) {
        result.status = ControlDecodeStatus::BadLength;
        return result;
    }
    result.option.data_ack = read_u64(bytes.data_ptr + 4U);
    result.consumed = 12U;
    result.status = ControlDecodeStatus::Ok;
    return result;
}

}  // namespace mptcp
