#include "smmu_verify.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace smmu {
namespace {

constexpr std::uint64_t mask_bits(unsigned width) noexcept {
    return width >= 64U ? ~std::uint64_t{0} : ((std::uint64_t{1} << width) - 1U);
}

constexpr std::uint64_t extract_bits(std::uint64_t value, unsigned low,
                                    unsigned width) noexcept {
    return (value >> low) & mask_bits(width);
}

constexpr unsigned kSteWord0ReservedLow = 52U;
constexpr unsigned kSteWord0ReservedWidth = 7U;
constexpr std::uint64_t kSteWord0Reserved =
    ((std::uint64_t{1} << kSteWord0ReservedWidth) - 1U) << kSteWord0ReservedLow;
constexpr std::uint64_t kSteWord1Reserved =
    (mask_bits(19U) << 8U) | (mask_bits(20U) << 32U) | (mask_bits(8U) << 56U);
constexpr std::uint64_t kSteWord2Reserved =
    (std::uint64_t{1} << 53U) | (mask_bits(3U) << 55U) | (mask_bits(4U) << 60U);
constexpr std::uint64_t kSteWord3Reserved = mask_bits(4U) | (mask_bits(12U) << 52U);

constexpr std::uint64_t load_le64(const std::array<std::uint8_t, kDescriptorBytes>& raw,
                                  std::size_t word_index) noexcept {
    std::uint64_t value = 0U;
    for (std::size_t i = 0U; i < 8U; ++i) {
        const std::uint64_t byte = static_cast<std::uint64_t>(raw[word_index * 8U + i]);
        value |= byte << static_cast<unsigned>(i * 8U);
    }
    return value;
}

constexpr bool has_active_stage2(SteConfig config) noexcept {
    return config == SteConfig::Stage2 || config == SteConfig::Nested;
}

constexpr bool has_active_stage1(SteConfig config) noexcept {
    return config == SteConfig::Stage1 || config == SteConfig::Nested;
}

constexpr unsigned stage2_granule_shift(std::uint8_t tg) noexcept {
    return tg == 0U ? 12U : (tg == 1U ? 16U : 14U);
}

constexpr unsigned stage2_start_level(std::uint8_t sl0) noexcept {
    // SMMUv3 encoding: 0b00 -> level 2, 0b01 -> level 1, 0b10 -> level 0.
    return 2U - static_cast<unsigned>(sl0);
}

bool stage2_t0sz_is_valid(std::uint8_t tg, std::uint8_t sl0,
                          std::uint8_t t0sz) noexcept {
    if (tg > 2U || sl0 > 2U) {
        return false;
    }

    const unsigned granule_shift = stage2_granule_shift(tg);
    const unsigned level = stage2_start_level(sl0);
    const unsigned single_table_bits = granule_shift + 9U * (4U - level);
    const unsigned maximum_with_concat = single_table_bits + 4U;
    const unsigned architectural_floor = tg == 1U ? 12U : 16U;
    const unsigned concat_floor =
        maximum_with_concat >= 64U ? 0U : 64U - maximum_with_concat;
    const unsigned minimum = std::max(architectural_floor, concat_floor);

    return t0sz >= minimum && t0sz <= 39U;
}

constexpr unsigned stage1_granule_shift_tg0(std::uint8_t tg) noexcept {
    // CD.TG0: 0b00=4KB, 0b01=64KB, 0b10=16KB.
    return tg == 0U ? 12U : (tg == 1U ? 16U : 14U);
}

constexpr unsigned stage1_granule_shift_tg1(std::uint8_t tg) noexcept {
    // CD.TG1: 0b00=4KB, 0b01=16KB, 0b10=64KB.
    return tg == 0U ? 12U : (tg == 1U ? 14U : 16U);
}

constexpr bool stage1_tsz_is_valid(unsigned granule_shift, std::uint8_t tsz) noexcept {
    const unsigned architectural_floor = granule_shift == 16U ? 12U : 16U;
    return tsz >= architectural_floor && tsz <= 39U;
}

constexpr std::uint64_t ttb_address(const std::uint64_t raw_word,
                                   unsigned encoded_low) noexcept {
    return extract_bits(raw_word, encoded_low, 48U) << encoded_low;
}

struct Stage2Owner {
    std::uint64_t tenant_id;
    std::uint32_t stream_id;
};

struct StreamOwner {
    std::uint64_t tenant_id;
};

std::optional<std::size_t> find_command(const std::vector<Command>& queue,
                                        CommandType type,
                                        std::optional<std::uint32_t> stream_id) noexcept {
    for (std::size_t i = 0U; i < queue.size(); ++i) {
        if (queue[i].type != type) {
            continue;
        }
        if (stream_id.has_value() && queue[i].stream_id != stream_id.value()) {
            continue;
        }
        return i;
    }
    return std::nullopt;
}

}  // namespace

const char* to_string(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::SteReservedBits:
            return "STE_RESERVED_BITS";
        case ErrorCode::SteInvalidConfig:
            return "STE_INVALID_CONFIG";
        case ErrorCode::SteInvalidS1Format:
            return "STE_INVALID_S1_FORMAT";
        case ErrorCode::SteContextPtrMisaligned:
            return "STE_CONTEXT_PTR_MISALIGNED";
        case ErrorCode::SteContextPtrNull:
            return "STE_CONTEXT_PTR_NULL";
        case ErrorCode::SteS2TtbMisaligned:
            return "STE_S2TTB_MISALIGNED";
        case ErrorCode::SteS2TtbNull:
            return "STE_S2TTB_NULL";
        case ErrorCode::SteS2Aa64Required:
            return "STE_S2AA64_REQUIRED";
        case ErrorCode::SteInvalidS2Granule:
            return "STE_INVALID_S2TG";
        case ErrorCode::SteInvalidS2StartLevel:
            return "STE_INVALID_S2SL0";
        case ErrorCode::SteInvalidS2PhysicalSize:
            return "STE_INVALID_S2PS";
        case ErrorCode::SteInvalidS2T0Sz:
            return "STE_INVALID_S2T0SZ";
        case ErrorCode::SteBypassForTenant:
            return "STE_BYPASS_FOR_TENANT";
        case ErrorCode::SteEatsReserved:
            return "STE_EATS_RESERVED";
        case ErrorCode::SteEatsWithoutSecureAts:
            return "STE_EATS_WITHOUT_SECURE_ATS";
        case ErrorCode::SteNestedRequiresS2Ptw:
            return "STE_NESTED_REQUIRES_S2PTW";
        case ErrorCode::SteNotValid:
            return "STE_NOT_VALID";
        case ErrorCode::CdNotValid:
            return "CD_NOT_VALID";
        case ErrorCode::CdAa64Required:
            return "CD_AA64_REQUIRED";
        case ErrorCode::CdInvalidGranule:
            return "CD_INVALID_TG";
        case ErrorCode::CdInvalidT0Sz:
            return "CD_INVALID_T0SZ";
        case ErrorCode::CdInvalidT1Sz:
            return "CD_INVALID_T1SZ";
        case ErrorCode::CdTtb0Misaligned:
            return "CD_TTB0_MISALIGNED";
        case ErrorCode::CdTtb1Misaligned:
            return "CD_TTB1_MISALIGNED";
        case ErrorCode::CdTtb0Null:
            return "CD_TTB0_NULL";
        case ErrorCode::CdTtb1Null:
            return "CD_TTB1_NULL";
        case ErrorCode::CdNoActiveRoot:
            return "CD_NO_ACTIVE_ROOT";
        case ErrorCode::NestedRequiresSteConfig:
            return "NESTED_REQUIRES_STE_CONFIG";
        case ErrorCode::NestedRequiresActiveCd:
            return "NESTED_REQUIRES_ACTIVE_CD";
        case ErrorCode::TenantVmidCollision:
            return "TENANT_VMID_COLLISION";
        case ErrorCode::TenantS2TtbCollision:
            return "TENANT_S2TTB_COLLISION";
        case ErrorCode::TenantAsidAlias:
            return "TENANT_ASID_ALIAS";
        case ErrorCode::DuplicateStreamId:
            return "DUPLICATE_STREAM_ID";
        case ErrorCode::BindingMissingCd:
            return "BINDING_MISSING_CD";
        case ErrorCode::InvalidationMissingCfgSte:
            return "INVALIDATION_MISSING_CFGI_STE";
        case ErrorCode::InvalidationMissingTlbi:
            return "INVALIDATION_MISSING_TLBI_S12_VMALL";
        case ErrorCode::InvalidationMissingSync:
            return "INVALIDATION_MISSING_SYNC";
        case ErrorCode::InvalidationSyncOrder:
            return "INVALIDATION_SYNC_ORDER";
    }
    return "UNKNOWN";
}

bool CheckResult::contains(ErrorCode code) const noexcept {
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

std::string CheckResult::summary() const {
    std::string text;
    for (const Diagnostic& diagnostic : diagnostics) {
        text += to_string(diagnostic.code);
        text += " [";
        text += diagnostic.field;
        text += "]: ";
        text += diagnostic.message;
        text += '\n';
    }
    return text;
}

void CheckResult::add(ErrorCode code, std::string field, std::string message) {
    diagnostics.push_back(Diagnostic{code, std::move(field), std::move(message)});
}

void CheckResult::merge(const CheckResult& other) {
    diagnostics.insert(diagnostics.end(), other.diagnostics.begin(),
                       other.diagnostics.end());
}

Ste parse_ste(const std::array<std::uint8_t, kDescriptorBytes>& raw) noexcept {
    Ste ste;
    for (std::size_t i = 0U; i < ste.words.size(); ++i) {
        ste.words[i] = load_le64(raw, i);
    }

    const std::uint64_t word0 = ste.words[0];
    const std::uint64_t word1 = ste.words[1];
    const std::uint64_t word2 = ste.words[2];
    const std::uint64_t word3 = ste.words[3];

    ste.valid = (word0 & std::uint64_t{1}) != 0U;
    ste.config = static_cast<SteConfig>(extract_bits(word0, 1U, 3U));
    ste.s1_format = static_cast<std::uint8_t>(extract_bits(word0, 4U, 2U));
    ste.s1_context_ptr = extract_bits(word0, 6U, 46U) << 6U;
    ste.s1_cd_max = static_cast<std::uint8_t>(extract_bits(word0, 59U, 5U));

    ste.eats = static_cast<std::uint8_t>(extract_bits(word1, 28U, 2U));

    ste.s2_vmid = static_cast<std::uint16_t>(extract_bits(word2, 0U, 16U));
    ste.s2_t0sz = static_cast<std::uint8_t>(extract_bits(word2, 32U, 6U));
    ste.s2_sl0 = static_cast<std::uint8_t>(extract_bits(word2, 38U, 2U));
    ste.s2_tg = static_cast<std::uint8_t>(extract_bits(word2, 46U, 2U));
    ste.s2_ps = static_cast<std::uint8_t>(extract_bits(word2, 48U, 3U));
    ste.s2_aa64 = extract_bits(word2, 51U, 1U) != 0U;
    ste.s2_ptw = extract_bits(word2, 54U, 1U) != 0U;

    ste.s2_ttb = ttb_address(word3, 4U);
    return ste;
}

Cd parse_cd(const std::array<std::uint8_t, kDescriptorBytes>& raw) noexcept {
    Cd cd;
    for (std::size_t i = 0U; i < cd.words.size(); ++i) {
        cd.words[i] = load_le64(raw, i);
    }

    const std::uint64_t word0 = cd.words[0];

    cd.t0sz = static_cast<std::uint8_t>(extract_bits(word0, 0U, 6U));
    cd.tg0 = static_cast<std::uint8_t>(extract_bits(word0, 6U, 2U));
    cd.epd0 = extract_bits(word0, 14U, 1U) != 0U;
    cd.t1sz = static_cast<std::uint8_t>(extract_bits(word0, 16U, 6U));
    cd.tg1 = static_cast<std::uint8_t>(extract_bits(word0, 22U, 2U));
    cd.epd1 = extract_bits(word0, 30U, 1U) != 0U;
    cd.valid = extract_bits(word0, 31U, 1U) != 0U;
    cd.aa64 = extract_bits(word0, 41U, 1U) != 0U;
    cd.asid = static_cast<std::uint16_t>(extract_bits(word0, 48U, 16U));

    cd.ttb0 = ttb_address(cd.words[1], 4U);
    cd.ttb1 = ttb_address(cd.words[2], 4U);
    return cd;
}

std::optional<Ste> parse_ste(const std::uint8_t* data, std::size_t size) noexcept {
    if (data == nullptr || size != kDescriptorBytes) {
        return std::nullopt;
    }
    std::array<std::uint8_t, kDescriptorBytes> raw{};
    std::copy(data, data + kDescriptorBytes, raw.begin());
    return parse_ste(raw);
}

std::optional<Cd> parse_cd(const std::uint8_t* data, std::size_t size) noexcept {
    if (data == nullptr || size != kDescriptorBytes) {
        return std::nullopt;
    }
    std::array<std::uint8_t, kDescriptorBytes> raw{};
    std::copy(data, data + kDescriptorBytes, raw.begin());
    return parse_cd(raw);
}

CheckResult validate_ste(const Ste& ste, const StePolicy& policy) {
    CheckResult result;
    if (!ste.valid) {
        return result;
    }

    if ((ste.words[0] & kSteWord0Reserved) != 0U) {
        result.add(ErrorCode::SteReservedBits, "STE.WORD0",
                   "reserved bits [58:52] must be zero");
    }
    if ((ste.words[1] & kSteWord1Reserved) != 0U) {
        result.add(ErrorCode::SteReservedBits, "STE.WORD1",
                   "reserved bits in word 1 must be zero");
    }
    if ((ste.words[2] & kSteWord2Reserved) != 0U) {
        result.add(ErrorCode::SteReservedBits, "STE.WORD2",
                   "reserved bits in word 2 must be zero");
    }
    if ((ste.words[3] & kSteWord3Reserved) != 0U) {
        result.add(ErrorCode::SteReservedBits, "STE.WORD3",
                   "S2TTB low alignment bits and high reserved bits must be zero");
    }
    for (std::size_t i = 4U; i < ste.words.size(); ++i) {
        if (ste.words[i] != 0U) {
            result.add(ErrorCode::SteReservedBits, "STE.WORD" + std::to_string(i),
                       "upper STE words must be zero");
            break;
        }
    }

    const std::uint8_t config = static_cast<std::uint8_t>(ste.config);
    if (config == static_cast<std::uint8_t>(SteConfig::Bypass) &&
        policy.tenant_passthrough_device) {
        result.add(ErrorCode::SteBypassForTenant, "STE.Config",
                   "Config=0b100 bypasses translation and must not be assigned "
                   "to a tenant passthrough device");
    } else if (config != static_cast<std::uint8_t>(SteConfig::Abort) &&
               config != static_cast<std::uint8_t>(SteConfig::Bypass) &&
               config != static_cast<std::uint8_t>(SteConfig::Stage1) &&
               config != static_cast<std::uint8_t>(SteConfig::Stage2) &&
               config != static_cast<std::uint8_t>(SteConfig::Nested)) {
        result.add(ErrorCode::SteInvalidConfig, "STE.Config",
                   "Config encoding is reserved");
    }

    if (ste.eats == 3U) {
        result.add(ErrorCode::SteEatsReserved, "STE.EATS",
                   "EATS=0b11 is reserved");
    } else if (ste.eats != 0U && !policy.secure_ats_isolation) {
        result.add(ErrorCode::SteEatsWithoutSecureAts, "STE.EATS",
                   "EATS may only be enabled with a secure ATS isolation policy");
    }

    if (has_active_stage1(ste.config)) {
        if (ste.s1_format == 1U) {
            result.add(ErrorCode::SteInvalidS1Format, "STE.S1Fmt",
                       "S1Fmt=0b01 is reserved");
        }
        if ((ste.s1_context_ptr & std::uint64_t{0x3fU}) != 0U) {
            result.add(ErrorCode::SteContextPtrMisaligned, "STE.S1ContextPtr",
                       "S1ContextPtr must be 64-byte aligned");
        }
        if (ste.s1_context_ptr == 0U) {
            result.add(ErrorCode::SteContextPtrNull, "STE.S1ContextPtr",
                       "active Stage-1 translation requires a context table pointer");
        }
    }

    if (has_active_stage2(ste.config)) {
        if (!ste.s2_aa64) {
            result.add(ErrorCode::SteS2Aa64Required, "STE.S2AA64",
                       "Stage-2 translation requires AArch64 tables");
        }

        if (ste.s2_tg > 2U) {
            result.add(ErrorCode::SteInvalidS2Granule, "STE.S2TG",
                       "S2TG=0b11 is reserved");
        }
        if (ste.s2_sl0 > 2U) {
            result.add(ErrorCode::SteInvalidS2StartLevel, "STE.S2SL0",
                       "S2SL0=0b11 is reserved");
        }
        if (ste.s2_ps > 6U) {
            result.add(ErrorCode::SteInvalidS2PhysicalSize, "STE.S2PS",
                       "S2PS=0b111 is reserved");
        }
        if (ste.s2_tg <= 2U && ste.s2_sl0 <= 2U &&
            !stage2_t0sz_is_valid(ste.s2_tg, ste.s2_sl0, ste.s2_t0sz)) {
            result.add(ErrorCode::SteInvalidS2T0Sz, "STE.S2T0SZ",
                       "S2T0SZ is inconsistent with the S2TG/S2SL0 starting "
                       "level and exceeds the maximum permitted concatenation");
        }

        if ((ste.words[3] & std::uint64_t{0x0fU}) != 0U) {
            result.add(ErrorCode::SteS2TtbMisaligned, "STE.S2TTB",
                       "S2TTB must be 16-byte aligned");
        }
        if ((ste.s2_ttb & std::uint64_t{0x0fU}) != 0U) {
            result.add(ErrorCode::SteS2TtbMisaligned, "STE.S2TTB",
                       "S2TTB must be 16-byte aligned");
        }
        if (ste.s2_ttb == 0U) {
            result.add(ErrorCode::SteS2TtbNull, "STE.S2TTB",
                       "active Stage-2 translation requires a table root");
        }

        if (ste.config == SteConfig::Nested && !ste.s2_ptw) {
            result.add(ErrorCode::SteNestedRequiresS2Ptw, "STE.S2PTW",
                       "nested translation requires protected table walks");
        }
    }

    return result;
}

CheckResult validate_cd(const Cd& cd) {
    CheckResult result;
    if (!cd.valid) {
        return result;
    }

    if (!cd.aa64) {
        result.add(ErrorCode::CdAa64Required, "CD.AA64",
                   "Stage-1 CD requires AArch64 translation tables");
    }
    if (cd.epd0 && cd.epd1) {
        result.add(ErrorCode::CdNoActiveRoot, "CD.EPD0/EPD1",
                   "both Stage-1 table walks are disabled");
    }

    if (!cd.epd0) {
        if (cd.tg0 > 2U) {
            result.add(ErrorCode::CdInvalidGranule, "CD.TG0",
                       "TG0=0b11 is reserved");
        } else if (!stage1_tsz_is_valid(stage1_granule_shift_tg0(cd.tg0),
                                       cd.t0sz)) {
            result.add(ErrorCode::CdInvalidT0Sz, "CD.T0SZ",
                       "T0SZ is outside the architectural range for TG0");
        }
        if ((cd.words[1] & std::uint64_t{0x0fU}) != 0U ||
            (cd.ttb0 & std::uint64_t{0x0fU}) != 0U) {
            result.add(ErrorCode::CdTtb0Misaligned, "CD.TTB0",
                       "TTB0 must be 16-byte aligned");
        }
        if (cd.ttb0 == 0U) {
            result.add(ErrorCode::CdTtb0Null, "CD.TTB0",
                       "active low-address root requires TTB0");
        }
    }

    if (!cd.epd1) {
        if (cd.tg1 > 2U) {
            result.add(ErrorCode::CdInvalidGranule, "CD.TG1",
                       "TG1=0b11 is reserved");
        } else if (!stage1_tsz_is_valid(stage1_granule_shift_tg1(cd.tg1),
                                       cd.t1sz)) {
            result.add(ErrorCode::CdInvalidT1Sz, "CD.T1SZ",
                       "T1SZ is outside the architectural range for TG1");
        }
        if ((cd.words[2] & std::uint64_t{0x0fU}) != 0U ||
            (cd.ttb1 & std::uint64_t{0x0fU}) != 0U) {
            result.add(ErrorCode::CdTtb1Misaligned, "CD.TTB1",
                       "TTB1 must be 16-byte aligned");
        }
        if (cd.ttb1 == 0U) {
            result.add(ErrorCode::CdTtb1Null, "CD.TTB1",
                       "active high-address root requires TTB1");
        }
    }

    return result;
}

CheckResult verify_nested_translation(const Ste& ste, const Cd& cd,
                                      const StePolicy& policy) {
    CheckResult result = validate_ste(ste, policy);
    result.merge(validate_cd(cd));

    if (!ste.valid) {
        result.add(ErrorCode::SteNotValid, "STE.V",
                   "nested translation requires a valid STE");
    } else if (ste.config != SteConfig::Nested) {
        result.add(ErrorCode::NestedRequiresSteConfig, "STE.Config",
                   "expected Config=0b111 for nested Stage-1 + Stage-2 translation");
    }

    if (!cd.valid) {
        result.add(ErrorCode::NestedRequiresActiveCd, "CD.V",
                   "nested translation requires an active Stage-1 CD");
    }

    return result;
}

CheckResult audit_stream_bindings(const std::vector<StreamBinding>& bindings,
                                  const StePolicy& policy) {
    CheckResult result;
    std::map<std::uint32_t, StreamOwner> stream_owners;
    std::map<std::uint16_t, Stage2Owner> vmid_owners;
    std::map<std::uint64_t, Stage2Owner> s2ttb_owners;
    std::map<std::pair<std::uint64_t, std::uint16_t>, std::uint64_t> asid_roots;

    for (const StreamBinding& binding : bindings) {
        const auto stream_insert =
            stream_owners.emplace(binding.stream_id, StreamOwner{binding.tenant_id});
        if (!stream_insert.second && stream_insert.first->second.tenant_id != binding.tenant_id) {
            result.add(ErrorCode::DuplicateStreamId, "StreamID",
                       "StreamID is bound to more than one tenant");
        }

        result.merge(validate_ste(binding.ste, policy));
        if (!binding.ste.valid) {
            continue;
        }

        if (binding.ste.stage2_enabled()) {
            const Stage2Owner owner{binding.tenant_id, binding.stream_id};
            const auto vmid_insert =
                vmid_owners.emplace(binding.ste.s2_vmid, owner);
            if (!vmid_insert.second &&
                vmid_insert.first->second.tenant_id != binding.tenant_id) {
                result.add(ErrorCode::TenantVmidCollision, "STE.S2VMID",
                           "different tenants share the same Stage-2 VMID");
            }

            const auto ttb_insert =
                s2ttb_owners.emplace(binding.ste.s2_ttb, owner);
            if (!ttb_insert.second &&
                ttb_insert.first->second.tenant_id != binding.tenant_id) {
                result.add(ErrorCode::TenantS2TtbCollision, "STE.S2TTB",
                           "different tenants share the same Stage-2 root table");
            }
        }

        if (!binding.ste.stage1_enabled()) {
            continue;
        }

        if (!binding.cd.has_value()) {
            result.add(ErrorCode::BindingMissingCd, "CD",
                       "Stage-1 translation requires a context descriptor");
            continue;
        }

        const Cd& cd = binding.cd.value();
        if (!cd.valid) {
            result.add(ErrorCode::CdNotValid, "CD.V",
                       "Stage-1 translation references an invalid CD");
            continue;
        }
        result.merge(validate_cd(cd));

        if (!cd.epd0) {
            const std::pair<std::uint64_t, std::uint16_t> key{
                binding.tenant_id, cd.asid};
            const auto root_insert = asid_roots.emplace(key, cd.ttb0);
            if (!root_insert.second && root_insert.first->second != cd.ttb0) {
                result.add(ErrorCode::TenantAsidAlias, "CD.ASID",
                           "the same tenant reuses one ASID for different TTB0 roots");
            }
        }
    }

    return result;
}

CheckResult audit_invalidation_sequence(const std::vector<Command>& queue,
                                        std::uint32_t stream_id) {
    CheckResult result;

    const auto cfg_index =
        find_command(queue, CommandType::CfgInvalidateSte, stream_id);
    const auto tlbi_index =
        find_command(queue, CommandType::TlbiS12VmAll, std::nullopt);

    if (!cfg_index.has_value()) {
        result.add(ErrorCode::InvalidationMissingCfgSte, "CMD_CFGI_STE",
                   "missing CMD_CFGI_STE for the modified StreamID");
    }
    if (!tlbi_index.has_value()) {
        result.add(ErrorCode::InvalidationMissingTlbi, "CMD_TLBI_S12_VMALL",
                   "missing Stage-1/Stage-2 TLB invalidation");
    }

    if (!cfg_index.has_value() || !tlbi_index.has_value()) {
        return result;
    }

    const std::size_t required_prefix =
        std::max(cfg_index.value(), tlbi_index.value());
    const auto sync_index = find_command(queue, CommandType::Sync, std::nullopt);

    bool sync_after = false;
    for (std::size_t i = required_prefix + 1U; i < queue.size(); ++i) {
        if (queue[i].type == CommandType::Sync) {
            sync_after = true;
            break;
        }
    }

    if (!sync_after) {
        if (sync_index.has_value()) {
            result.add(ErrorCode::InvalidationSyncOrder, "CMD_SYNC",
                       "CMD_SYNC occurs before the required invalidation commands");
        }
        result.add(ErrorCode::InvalidationMissingSync, "CMD_SYNC",
                   "missing CMD_SYNC barrier after invalidation completion");
    }

    return result;
}

}  // namespace smmu
