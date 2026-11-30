#ifndef SMMUV3_STREAM_TABLE_HPP
#define SMMUV3_STREAM_TABLE_HPP

#include "smmuv3/types.hpp"

#include <cstddef>
#include <cstdint>

namespace smmuv3 {

struct StreamTableConfig {
    StreamTableMode mode{StreamTableMode::Linear};
    std::uint64_t base{0};
    std::uint32_t entries{64};
    std::uint32_t sid_bits{16};
    std::uint8_t split{8};
    std::uint8_t max_l2_span{11};

    [[nodiscard]] bool valid(Event& event) const noexcept {
        if (mode != StreamTableMode::Linear &&
            mode != StreamTableMode::TwoLevel) {
            event = Event{EventType::C_BAD_STE, EventReason::BadConfig,
                          FaultClass::ST};
            return false;
        }
        if (entries == 0U) {
            event = Event{EventType::C_BAD_STE, EventReason::BadConfig, FaultClass::ST};
            return false;
        }
        if (sid_bits == 0U || sid_bits > 32U) {
            event = Event{EventType::C_BAD_STE, EventReason::BadConfig, FaultClass::ST};
            return false;
        }
        if (mode == StreamTableMode::TwoLevel) {
            if (split > 31U || split > sid_bits) {
                event = Event{EventType::C_BAD_STE, EventReason::BadConfig,
                              FaultClass::ST};
                return false;
            }
            if (max_l2_span == 0U || max_l2_span > 11U) {
                event = Event{EventType::C_BAD_STE, EventReason::BadConfig,
                              FaultClass::ST};
                return false;
            }
        }
        if ((base & 0x3FU) != 0U) {
            event = Event{EventType::C_BAD_STE, EventReason::BadPointer, FaultClass::ST};
            return false;
        }
        return true;
    }
};

struct Stage2Config {
    std::uint64_t ttb{0};
    Granule granule{Granule::G4K};
    std::uint8_t t0sz{16};
    std::uint8_t ps{5};
    bool aa64{true};
};

struct StreamTableEntry {
    bool valid{false};
    SteConfig config{SteConfig::Abort};
    Granule s1_granule{Granule::G4K};
    std::uint16_t s1cdmax{0};
    std::uint16_t vmid{0};
    std::uint64_t cd_table{0};
    Stage2Config s2{};
};

struct ContextDescriptor {
    bool valid{false};
    std::uint16_t asid{0};
    std::uint64_t ttbr0{0};
    std::uint64_t ttbr1{0};
    std::uint8_t t0sz{16};
    std::uint8_t t1sz{16};
    Granule tg0{Granule::G4K};
    Granule tg1{Granule::G4K};
    bool epd0{false};
    bool epd1{false};
    std::uint8_t ips{5};
};

struct L1StreamTableDescriptor {
    bool valid{false};
    std::uint8_t span{0};
    std::uint64_t l2_base{0};
};

[[nodiscard]] inline bool config_uses_stage1(SteConfig config) noexcept {
    return config == SteConfig::Stage1Only || config == SteConfig::Nested;
}

[[nodiscard]] inline bool config_uses_stage2(SteConfig config) noexcept {
    return config == SteConfig::Stage2Only || config == SteConfig::Nested;
}

[[nodiscard]] inline std::uint8_t granule_code(Granule granule) noexcept {
    return static_cast<std::uint8_t>(granule);
}

[[nodiscard]] inline bool granule_from_code(std::uint8_t code, Granule& out) noexcept {
    switch (code) {
    case 0U:
        out = Granule::G4K;
        return true;
    case 1U:
        out = Granule::G16K;
        return true;
    case 2U:
        out = Granule::G64K;
        return true;
    default:
        return false;
    }
}

[[nodiscard]] inline std::uint8_t ste_config_code(SteConfig config) noexcept {
    return static_cast<std::uint8_t>(config) & 0x7U;
}

[[nodiscard]] inline bool ste_config_from_code(std::uint8_t code, SteConfig& out) noexcept {
    switch (code & 0x7U) {
    case 0b000U:
        out = SteConfig::Abort;
        return true;
    case 0b100U:
        out = SteConfig::Bypass;
        return true;
    case 0b101U:
        out = SteConfig::Stage1Only;
        return true;
    case 0b110U:
        out = SteConfig::Stage2Only;
        return true;
    case 0b111U:
        out = SteConfig::Nested;
        return true;
    default:
        return false;
    }
}

[[nodiscard]] inline std::uint64_t encode_l1std(std::uint8_t span,
                                                std::uint64_t l2_base) noexcept {
    return static_cast<std::uint64_t>(span & 0x1FU) |
           (l2_base & ~static_cast<std::uint64_t>(0x3FU));
}

[[nodiscard]] inline bool decode_l1std(std::uint64_t raw, L1StreamTableDescriptor& out,
                                       Event& event) noexcept {
    out.valid = raw != 0U;
    out.span = static_cast<std::uint8_t>(raw & 0x1FU);
    out.l2_base = raw & ~static_cast<std::uint64_t>(0x3FU);
    if (out.span == 0U) {
        event = Event{EventType::C_BAD_STE, EventReason::BadSpan, FaultClass::ST};
        return false;
    }
    if ((raw & 0x20U) != 0U) {
        event = Event{EventType::C_BAD_STE, EventReason::ReservedBits, FaultClass::ST};
        return false;
    }
    return true;
}

[[nodiscard]] inline bool encode_ste(const StreamTableEntry& ste,
                                     std::uint8_t raw[kSteBytes]) noexcept {
    for (std::size_t i = 0; i < kSteBytes; ++i) {
        raw[i] = 0U;
    }
    std::uint64_t word0 = 0U;
    if (ste.valid) {
        word0 |= 1U;
    }
    word0 |= static_cast<std::uint64_t>(ste_config_code(ste.config)) << 1U;
    word0 |= static_cast<std::uint64_t>(granule_code(ste.s1_granule)) << 4U;
    word0 |= (static_cast<std::uint64_t>(ste.s1cdmax) & 0x3FFU) << 6U;
    word0 |= static_cast<std::uint64_t>(ste.vmid) << 16U;
    detail::store_le64(raw, word0);
    detail::store_le64(raw + 8U, ste.cd_table & ~static_cast<std::uint64_t>(0x3FU));
    detail::store_le64(raw + 16U, ste.s2.ttb & ~static_cast<std::uint64_t>(0x3FU));
    const std::uint64_t word3 =
        (static_cast<std::uint64_t>(ste.s2.t0sz) & 0x3FU) |
        (static_cast<std::uint64_t>(granule_code(ste.s2.granule)) << 6U) |
        ((static_cast<std::uint64_t>(ste.s2.ps) & 0xFU) << 8U) |
        (ste.s2.aa64 ? (static_cast<std::uint64_t>(1) << 12U) : 0U);
    detail::store_le64(raw + 24U, word3);
    return true;
}

[[nodiscard]] inline bool decode_ste(const std::uint8_t raw[kSteBytes],
                                     StreamTableEntry& out, Event& event) noexcept {
    const std::uint64_t word0 = detail::load_le64(raw);
    const std::uint64_t word1 = detail::load_le64(raw + 8U);
    const std::uint64_t word2 = detail::load_le64(raw + 16U);
    const std::uint64_t word3 = detail::load_le64(raw + 24U);

    out.valid = (word0 & 1U) != 0U;
    if (!out.valid) {
        event = Event{EventType::C_BAD_STE, EventReason::BadConfig, FaultClass::ST};
        return false;
    }
    if (!ste_config_from_code(static_cast<std::uint8_t>((word0 >> 1U) & 0x7U),
                              out.config)) {
        event = Event{EventType::C_BAD_STE, EventReason::BadConfig, FaultClass::ST};
        return false;
    }
    if (!granule_from_code(static_cast<std::uint8_t>((word0 >> 4U) & 0x3U),
                           out.s1_granule)) {
        event = Event{EventType::C_BAD_STE, EventReason::BadConfig, FaultClass::ST};
        return false;
    }
    out.s1cdmax = static_cast<std::uint16_t>((word0 >> 6U) & 0x3FFU);
    out.vmid = static_cast<std::uint16_t>((word0 >> 16U) & 0xFFFFU);
    out.cd_table = word1 & ~static_cast<std::uint64_t>(0x3FU);
    out.s2.ttb = word2 & ~static_cast<std::uint64_t>(0x3FU);
    if ((word1 & 0x3FU) != 0U || (word2 & 0x3FU) != 0U) {
        event = Event{EventType::C_BAD_STE, EventReason::BadPointer, FaultClass::ST};
        return false;
    }
    out.s2.t0sz = static_cast<std::uint8_t>(word3 & 0x3FU);
    if (!granule_from_code(static_cast<std::uint8_t>((word3 >> 6U) & 0x3U),
                           out.s2.granule)) {
        event = Event{EventType::C_BAD_STE, EventReason::BadConfig, FaultClass::ST};
        return false;
    }
    out.s2.ps = static_cast<std::uint8_t>((word3 >> 8U) & 0xFU);
    out.s2.aa64 = ((word3 >> 12U) & 1U) != 0U;
    return true;
}

[[nodiscard]] inline bool encode_cd(const ContextDescriptor& cd,
                                    std::uint8_t raw[kCdBytes]) noexcept {
    for (std::size_t i = 0; i < kCdBytes; ++i) {
        raw[i] = 0U;
    }
    std::uint64_t word0 = 0U;
    if (cd.valid) {
        word0 |= 1U;
    }
    word0 |= static_cast<std::uint64_t>(cd.asid) << 16U;
    detail::store_le64(raw, word0);
    detail::store_le64(raw + 8U, cd.ttbr0 & ~static_cast<std::uint64_t>(0x3FU));
    detail::store_le64(raw + 16U, cd.ttbr1 & ~static_cast<std::uint64_t>(0x3FU));
    const std::uint64_t word3 =
        (static_cast<std::uint64_t>(cd.t0sz) & 0x3FU) |
        (static_cast<std::uint64_t>(granule_code(cd.tg0)) << 6U) |
        (cd.epd0 ? (static_cast<std::uint64_t>(1) << 8U) : 0U) |
        ((static_cast<std::uint64_t>(cd.ips) & 0x7U) << 9U);
    detail::store_le64(raw + 24U, word3);
    const std::uint64_t word4 =
        (static_cast<std::uint64_t>(cd.t1sz) & 0x3FU) |
        (static_cast<std::uint64_t>(granule_code(cd.tg1)) << 6U) |
        (cd.epd1 ? (static_cast<std::uint64_t>(1) << 8U) : 0U);
    detail::store_le64(raw + 32U, word4);
    return true;
}

[[nodiscard]] inline bool decode_cd(const std::uint8_t raw[kCdBytes],
                                    ContextDescriptor& out, Event& event) noexcept {
    const std::uint64_t word0 = detail::load_le64(raw);
    const std::uint64_t word1 = detail::load_le64(raw + 8U);
    const std::uint64_t word2 = detail::load_le64(raw + 16U);
    const std::uint64_t word3 = detail::load_le64(raw + 24U);
    const std::uint64_t word4 = detail::load_le64(raw + 32U);

    out.valid = (word0 & 1U) != 0U;
    if (!out.valid) {
        event = Event{EventType::C_BAD_CD, EventReason::BadConfig, FaultClass::CD};
        return false;
    }
    out.asid = static_cast<std::uint16_t>((word0 >> 16U) & 0xFFFFU);
    out.ttbr0 = word1 & ~static_cast<std::uint64_t>(0x3FU);
    out.ttbr1 = word2 & ~static_cast<std::uint64_t>(0x3FU);
    if ((word1 & 0x3FU) != 0U || (word2 & 0x3FU) != 0U) {
        event = Event{EventType::C_BAD_CD, EventReason::BadPointer, FaultClass::CD};
        return false;
    }
    out.t0sz = static_cast<std::uint8_t>(word3 & 0x3FU);
    if (!granule_from_code(static_cast<std::uint8_t>((word3 >> 6U) & 0x3U),
                           out.tg0)) {
        event = Event{EventType::C_BAD_CD, EventReason::BadConfig, FaultClass::CD};
        return false;
    }
    out.epd0 = ((word3 >> 8U) & 1U) != 0U;
    out.ips = static_cast<std::uint8_t>((word3 >> 9U) & 0x7U);
    out.t1sz = static_cast<std::uint8_t>(word4 & 0x3FU);
    if (!granule_from_code(static_cast<std::uint8_t>((word4 >> 6U) & 0x3U),
                           out.tg1)) {
        event = Event{EventType::C_BAD_CD, EventReason::BadConfig, FaultClass::CD};
        return false;
    }
    out.epd1 = ((word4 >> 8U) & 1U) != 0U;
    return true;
}

} // namespace smmuv3

#endif // SMMUV3_STREAM_TABLE_HPP
