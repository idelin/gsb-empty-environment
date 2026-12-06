#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "s2/bytes.hpp"
#include "s2/error.hpp"

namespace s2 {

inline constexpr std::uint8_t kS2ExtensionSpan = 0x01;
inline constexpr std::uint8_t kS2ExtensionMpan = 0x02;
inline constexpr std::uint8_t kS2ExtensionMgrp = 0x03;
inline constexpr std::uint8_t kS2ExtensionMos = 0x04;
inline constexpr std::uint8_t kS2CriticalBit = 0x80;

inline constexpr std::size_t kSpanEntropySize = 16;
inline constexpr std::size_t kMpanInnerStateSize = 16;

using SpanEntropy = std::array<Byte, kSpanEntropySize>;
using MpanInnerState = std::array<Byte, kMpanInnerStateSize>;

struct ExtensionTlv {
    std::uint8_t type = 0;
    bool critical = false;
    ByteVector value;
};

struct MpanExtensionValue {
    std::uint8_t group_id = 0;
    MpanInnerState inner_state{};
};

struct S2Extension {
    std::uint8_t key_bits = 0;

    bool has_span = false;
    SpanEntropy span{};

    bool has_mpan = false;
    MpanExtensionValue mpan{};

    bool has_mgrp = false;
    std::uint8_t mgrp = 0;

    bool has_mos = false;
    std::uint8_t mos_value = 1;

    std::vector<ExtensionTlv> unknown;
};

S2Status encodeS2Extension(const S2Extension& extension, ByteVector& output);
S2Status decodeS2Extension(ByteSpan bytes, S2Extension& extension);

ByteVector makeSpanTlv(const SpanEntropy& span, bool critical = false);
ByteVector makeMpanTlv(const MpanExtensionValue& mpan, bool critical = false);
ByteVector makeMgrpTlv(std::uint8_t group);
ByteVector makeMosTlv(std::uint8_t value = 1);

}  // namespace s2
