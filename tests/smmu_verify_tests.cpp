#include "smmu_verify.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::cerr << file << ':' << line << ": check failed: " << expression << '\n';
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

void write_bits(std::array<std::uint8_t, smmu::kDescriptorBytes>& raw, unsigned bit,
                unsigned width, std::uint64_t value) {
    for (unsigned i = 0U; i < width; ++i) {
        const unsigned target = bit + i;
        const std::size_t byte_index = static_cast<std::size_t>(target / 8U);
        const unsigned bit_index = target % 8U;
        const std::uint8_t bit_mask = static_cast<std::uint8_t>(1U << bit_index);
        if (((value >> i) & std::uint64_t{1}) != 0U) {
            raw[byte_index] = static_cast<std::uint8_t>(raw[byte_index] | bit_mask);
        } else {
            raw[byte_index] =
                static_cast<std::uint8_t>(raw[byte_index] &
                                          static_cast<std::uint8_t>(~bit_mask));
        }
    }
}

std::array<std::uint8_t, smmu::kDescriptorBytes> make_nested_ste(
    std::uint16_t vmid, std::uint64_t s2_ttb) {
    std::array<std::uint8_t, smmu::kDescriptorBytes> raw{};

    write_bits(raw, 0U, 1U, 1U);
    write_bits(raw, 1U, 3U, 7U);
    write_bits(raw, 4U, 2U, 0U);
    write_bits(raw, 6U, 46U, 0x4000U >> 6U);
    write_bits(raw, 59U, 5U, 0U);

    write_bits(raw, 128U + 0U, 16U, vmid);
    write_bits(raw, 128U + 32U, 6U, 16U);
    write_bits(raw, 128U + 38U, 2U, 2U);
    write_bits(raw, 128U + 46U, 2U, 0U);
    write_bits(raw, 128U + 48U, 3U, 5U);
    write_bits(raw, 128U + 51U, 1U, 1U);
    write_bits(raw, 128U + 54U, 1U, 1U);
    write_bits(raw, 192U + 4U, 48U, s2_ttb >> 4U);

    return raw;
}

std::array<std::uint8_t, smmu::kDescriptorBytes> make_cd(std::uint16_t asid,
                                                         std::uint64_t ttb0) {
    std::array<std::uint8_t, smmu::kDescriptorBytes> raw{};

    write_bits(raw, 0U, 6U, 16U);
    write_bits(raw, 6U, 2U, 0U);
    write_bits(raw, 14U, 1U, 0U);
    write_bits(raw, 16U, 6U, 16U);
    write_bits(raw, 22U, 2U, 0U);
    write_bits(raw, 30U, 1U, 1U);
    write_bits(raw, 31U, 1U, 1U);
    write_bits(raw, 41U, 1U, 1U);
    write_bits(raw, 48U, 16U, asid);
    write_bits(raw, 64U + 4U, 48U, ttb0 >> 4U);

    return raw;
}

void test_compliant_nested_translation() {
    const auto raw_ste = make_nested_ste(0x20U, 0x100000U);
    const auto raw_cd = make_cd(0x1234U, 0x200000U);

    const smmu::Ste ste = smmu::parse_ste(raw_ste);
    const smmu::Cd cd = smmu::parse_cd(raw_cd);

    CHECK(ste.valid);
    CHECK(ste.config == smmu::SteConfig::Nested);
    CHECK(ste.s2_vmid == 0x20U);
    CHECK(ste.s2_ttb == 0x100000U);
    CHECK(ste.s2_aa64);
    CHECK(ste.s2_ptw);
    CHECK(cd.valid);
    CHECK(cd.aa64);
    CHECK(cd.asid == 0x1234U);
    CHECK(cd.ttb0 == 0x200000U);

    const smmu::CheckResult result = smmu::verify_nested_translation(ste, cd);
    CHECK(result.ok());
}

void test_bypass_is_rejected_for_tenant() {
    auto raw = make_nested_ste(0x20U, 0x100000U);
    write_bits(raw, 1U, 3U, 4U);
    const smmu::Ste ste = smmu::parse_ste(raw);
    CHECK(ste.config == smmu::SteConfig::Bypass);

    const smmu::CheckResult result = smmu::validate_ste(ste);
    CHECK(!result.ok());
    CHECK(result.contains(smmu::ErrorCode::SteBypassForTenant));

    smmu::StePolicy non_tenant_policy;
    non_tenant_policy.tenant_passthrough_device = false;
    CHECK(!smmu::validate_ste(ste, non_tenant_policy)
               .contains(smmu::ErrorCode::SteBypassForTenant));
}

void test_cross_tenant_vmid_collision() {
    smmu::StreamBinding first;
    first.stream_id = 0x10U;
    first.tenant_id = 1U;
    first.ste = smmu::parse_ste(make_nested_ste(0x20U, 0x100000U));
    first.cd = smmu::parse_cd(make_cd(0x1U, 0x200000U));

    smmu::StreamBinding second;
    second.stream_id = 0x11U;
    second.tenant_id = 2U;
    second.ste = smmu::parse_ste(make_nested_ste(0x20U, 0x300000U));
    second.cd = smmu::parse_cd(make_cd(0x2U, 0x400000U));

    const smmu::CheckResult result = smmu::audit_stream_bindings({first, second});
    CHECK(!result.ok());
    CHECK(result.contains(smmu::ErrorCode::TenantVmidCollision));
}

void test_cross_tenant_s2ttb_collision() {
    smmu::StreamBinding first;
    first.stream_id = 0x10U;
    first.tenant_id = 1U;
    first.ste = smmu::parse_ste(make_nested_ste(0x20U, 0x100000U));
    first.cd = smmu::parse_cd(make_cd(0x1U, 0x200000U));

    smmu::StreamBinding second;
    second.stream_id = 0x11U;
    second.tenant_id = 2U;
    second.ste = smmu::parse_ste(make_nested_ste(0x21U, 0x100000U));
    second.cd = smmu::parse_cd(make_cd(0x2U, 0x400000U));

    const smmu::CheckResult result = smmu::audit_stream_bindings({first, second});
    CHECK(!result.ok());
    CHECK(result.contains(smmu::ErrorCode::TenantS2TtbCollision));
}

void test_invalid_s2t0sz_s2sl0_combination() {
    auto raw = make_nested_ste(0x20U, 0x100000U);
    write_bits(raw, 128U + 32U, 6U, 16U);
    write_bits(raw, 128U + 38U, 2U, 0U);

    const smmu::Ste ste = smmu::parse_ste(raw);
    const smmu::CheckResult result = smmu::validate_ste(ste);
    CHECK(!result.ok());
    CHECK(result.contains(smmu::ErrorCode::SteInvalidS2T0Sz));
}

void test_nested_requires_s2ptw() {
    auto raw = make_nested_ste(0x20U, 0x100000U);
    write_bits(raw, 128U + 54U, 1U, 0U);

    const smmu::Ste ste = smmu::parse_ste(raw);
    const auto raw_cd = make_cd(0x1234U, 0x200000U);
    const smmu::Cd cd = smmu::parse_cd(raw_cd);

    const smmu::CheckResult result = smmu::verify_nested_translation(ste, cd);
    CHECK(!result.ok());
    CHECK(result.contains(smmu::ErrorCode::SteNestedRequiresS2Ptw));
}

void test_eats_requires_secure_ats_policy() {
    auto raw = make_nested_ste(0x20U, 0x100000U);
    write_bits(raw, 64U + 28U, 2U, 1U);

    const smmu::Ste ste = smmu::parse_ste(raw);
    const smmu::CheckResult rejected = smmu::validate_ste(ste);
    CHECK(!rejected.ok());
    CHECK(rejected.contains(smmu::ErrorCode::SteEatsWithoutSecureAts));

    smmu::StePolicy secure_policy;
    secure_policy.secure_ats_isolation = true;
    CHECK(smmu::validate_ste(ste, secure_policy).ok());
}

void test_reserved_ste_bits_and_alignment() {
    auto raw = make_nested_ste(0x20U, 0x100000U);
    write_bits(raw, 58U, 1U, 1U);
    write_bits(raw, 192U, 1U, 1U);

    const smmu::Ste ste = smmu::parse_ste(raw);
    const smmu::CheckResult result = smmu::validate_ste(ste);
    CHECK(!result.ok());
    CHECK(result.contains(smmu::ErrorCode::SteReservedBits));
    CHECK(result.contains(smmu::ErrorCode::SteS2TtbMisaligned));
}

void test_same_tenant_asid_alias() {
    smmu::StreamBinding first;
    first.stream_id = 0x10U;
    first.tenant_id = 1U;
    first.ste = smmu::parse_ste(make_nested_ste(0x20U, 0x100000U));
    first.cd = smmu::parse_cd(make_cd(0x7U, 0x200000U));

    smmu::StreamBinding second;
    second.stream_id = 0x11U;
    second.tenant_id = 1U;
    second.ste = smmu::parse_ste(make_nested_ste(0x20U, 0x100000U));
    second.cd = smmu::parse_cd(make_cd(0x7U, 0x400000U));

    const smmu::CheckResult result = smmu::audit_stream_bindings({first, second});
    CHECK(!result.ok());
    CHECK(result.contains(smmu::ErrorCode::TenantAsidAlias));
}

void test_missing_sync_barrier() {
    const std::vector<smmu::Command> queue{
        {smmu::CommandType::CfgInvalidateSte, 0x10U},
        {smmu::CommandType::TlbiS12VmAll, 0U},
    };

    const smmu::CheckResult result = smmu::audit_invalidation_sequence(queue, 0x10U);
    CHECK(!result.ok());
    CHECK(result.contains(smmu::ErrorCode::InvalidationMissingSync));
}

void test_complete_invalidation_sequence() {
    const std::vector<smmu::Command> queue{
        {smmu::CommandType::CfgInvalidateSte, 0x10U},
        {smmu::CommandType::TlbiS12VmAll, 0U},
        {smmu::CommandType::Sync, 0U},
    };

    CHECK(smmu::audit_invalidation_sequence(queue, 0x10U).ok());
}

void test_sync_before_invalidations_is_rejected() {
    const std::vector<smmu::Command> queue{
        {smmu::CommandType::Sync, 0U},
        {smmu::CommandType::CfgInvalidateSte, 0x10U},
        {smmu::CommandType::TlbiS12VmAll, 0U},
    };

    const smmu::CheckResult result = smmu::audit_invalidation_sequence(queue, 0x10U);
    CHECK(!result.ok());
    CHECK(result.contains(smmu::ErrorCode::InvalidationSyncOrder));
    CHECK(result.contains(smmu::ErrorCode::InvalidationMissingSync));
}

}  // namespace

int main() {
    test_compliant_nested_translation();
    test_bypass_is_rejected_for_tenant();
    test_cross_tenant_vmid_collision();
    test_cross_tenant_s2ttb_collision();
    test_invalid_s2t0sz_s2sl0_combination();
    test_nested_requires_s2ptw();
    test_eats_requires_secure_ats_policy();
    test_reserved_ste_bits_and_alignment();
    test_same_tenant_asid_alias();
    test_missing_sync_barrier();
    test_complete_invalidation_sequence();
    test_sync_before_invalidations_is_rejected();

    if (failures == 0) {
        std::cout << "all smmu_verify tests passed\n";
        return 0;
    }

    std::cerr << failures << " test check(s) failed\n";
    return 1;
}
