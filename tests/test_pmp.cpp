#include "gsb/pmp.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace {

namespace pmp = gsb::pmp;

int g_failures = 0;

void check(bool condition, const char* expression, const char* test) {
    if (!condition) {
        std::printf("FAIL [%s]: %s\n", test, expression);
        ++g_failures;
    }
}

void check_u64(
    std::uint64_t actual,
    std::uint64_t expected,
    const char* expression,
    const char* test) {
    if (actual != expected) {
        std::printf(
            "FAIL [%s]: %s (actual=%llu expected=%llu)\n",
            test,
            expression,
            static_cast<unsigned long long>(actual),
            static_cast<unsigned long long>(expected));
        ++g_failures;
    }
}

constexpr std::uint8_t cfg_bits(
    bool lock,
    bool read,
    bool write,
    bool execute,
    pmp::AddressMode mode) {
    return static_cast<std::uint8_t>(
        (lock ? pmp::kPmpL : 0U) |
        (read ? pmp::kPmpR : 0U) |
        (write ? pmp::kPmpW : 0U) |
        (execute ? pmp::kPmpX : 0U) |
        (static_cast<unsigned int>(mode) << 3U));
}

std::uint64_t napot_addr(std::uint64_t base, std::uint64_t size) {
    return (base >> 2U) | ((size >> 3U) - 1U);
}

bool permissions_equal(
    const pmp::Permissions& permissions,
    bool read,
    bool write,
    bool execute) {
    return permissions.read == read &&
           permissions.write == write &&
           permissions.execute == execute;
}

void test_napot_full_ones_boundary() {
    const char* test = "napot-full-ones";
    pmp::PmpConfig config{};
    config.cfg[0] = cfg_bits(
        false,
        true,
        false,
        true,
        pmp::AddressMode::Napot);
    config.addr[0] = UINT64_MAX;

    const pmp::DecodedRegion region = pmp::decode_region(config, 0U);
    check(region.valid(), "region.valid()", test);
    check(region.range.end_is_top, "region.range.end_is_top", test);
    check(region.saturated_to_full_space, "region.saturated_to_full_space", test);
    check_u64(region.range.begin, 0U, "region.range.begin", test);
    check(region.range.contains(0U), "region.range.contains(0)", test);
    check(region.range.contains(UINT64_MAX),
          "region.range.contains(UINT64_MAX)",
          test);

    const pmp::Auditor auditor(config);
    check(auditor.check_access(
              0U, pmp::Privilege::Machine, pmp::AccessType::Execute)
              .allowed(),
          "machine execute at 0",
          test);
    check(auditor.check_access(
              UINT64_MAX,
              pmp::Privilege::Supervisor,
              pmp::AccessType::Read)
              .allowed(),
          "supervisor read at top",
          test);

    config.addr[1] = (1ULL << 60U) - 1ULL;
    config.cfg[1] = cfg_bits(
        false,
        true,
        false,
        false,
        pmp::AddressMode::Napot);
    const pmp::DecodedRegion lower = pmp::decode_region(config, 1U);
    check(lower.valid(), "60 trailing ones valid", test);
    check(!lower.range.end_is_top, "60 trailing ones not top", test);
    check_u64(lower.range.begin, 0U, "60 trailing ones begin", test);
    check_u64(
        lower.range.end,
        1ULL << 63U,
        "60 trailing ones end",
        test);

    config.addr[2] = (1ULL << 61U) - 1ULL;
    config.cfg[2] = cfg_bits(
        false,
        true,
        false,
        false,
        pmp::AddressMode::Napot);
    const pmp::DecodedRegion full = pmp::decode_region(config, 2U);
    check(full.valid(), "61 trailing ones valid", test);
    check(full.range.end_is_top, "61 trailing ones reaches top", test);
}

void test_napot_alignment_and_modes() {
    const char* test = "napot-alignment";
    pmp::PmpConfig config{};

    config.cfg[0] = cfg_bits(
        false,
        true,
        false,
        false,
        pmp::AddressMode::Napot);
    config.addr[0] = napot_addr(0x1000U, 64U);
    const pmp::DecodedRegion napot = pmp::decode_region(config, 0U);
    check(napot.valid(), "napot valid", test);
    check_u64(napot.range.begin, 0x1000U, "napot begin", test);
    check_u64(napot.range.end, 0x1040U, "napot end", test);
    check(napot.range.contains(0x103FU), "napot last byte", test);
    check(!napot.range.contains(0x1040U), "napot end exclusive", test);

    config.cfg[1] = cfg_bits(
        false,
        true,
        false,
        false,
        pmp::AddressMode::Na4);
    config.addr[1] = 0x2000U >> 2U;
    const pmp::DecodedRegion na4 = pmp::decode_region(config, 1U);
    check(na4.valid(), "na4 valid", test);
    check_u64(na4.range.begin, 0x2000U, "na4 begin", test);
    check_u64(na4.range.end, 0x2004U, "na4 end", test);

    config.cfg[2] = cfg_bits(
        false,
        true,
        false,
        false,
        pmp::AddressMode::Tor);
    config.addr[2] = 0x3000U >> 2U;
    const pmp::DecodedRegion tor = pmp::decode_region(config, 2U);
    check(tor.valid(), "tor valid", test);
    check_u64(tor.range.begin, 0x2000U, "tor begin", test);
    check_u64(tor.range.end, 0x3000U, "tor end", test);

    config.cfg[3] = cfg_bits(
        false,
        true,
        false,
        false,
        pmp::AddressMode::Off);
    const pmp::DecodedRegion off = pmp::decode_region(config, 3U);
    check(off.status == pmp::DecodeStatus::Off, "off status", test);
}

void test_tor_reversal_and_zero_width() {
    const char* test = "tor-errors";
    pmp::PmpConfig config{};
    config.cfg[0] = cfg_bits(
        false,
        true,
        false,
        false,
        pmp::AddressMode::Tor);
    config.addr[0] = 0x100U;
    config.cfg[1] = cfg_bits(
        false,
        true,
        false,
        false,
        pmp::AddressMode::Tor);
    config.addr[1] = 0x100U;
    config.cfg[2] = cfg_bits(
        false,
        true,
        false,
        false,
        pmp::AddressMode::Tor);
    config.addr[2] = 0x80U;

    const pmp::AuditReport report = pmp::Auditor(config).audit();
    check(report.has(pmp::IssueKind::TorZeroWidth), "zero width found", test);
    check(report.has(pmp::IssueKind::TorReversed), "reversal found", test);
}

void test_mml_truth_table_all_branches() {
    const char* test = "mml-truth-table";
    struct Expected {
        bool m_read;
        bool m_write;
        bool m_execute;
        bool s_read;
        bool s_write;
        bool s_execute;
    };

    const std::array<Expected, 16U> expected{{
        {false, false, false, false, false, false},  // 0000
        {false, false, false, false, false, true},   // 0001
        {true, true, false, true, false, false},     // 0010
        {true, true, false, true, true, false},      // 0011
        {false, false, false, true, false, false},   // 0100
        {false, false, false, true, false, true},    // 0101
        {false, false, false, true, true, false},    // 0110
        {false, false, false, true, true, true},     // 0111
        {false, false, false, false, false, false},  // 1000
        {false, false, true, false, false, false},   // 1001
        {false, false, true, false, false, true},    // 1010
        {true, false, true, false, false, true},     // 1011
        {true, false, false, false, false, false},   // 1100
        {true, false, true, false, false, false},    // 1101
        {true, true, false, false, false, false},    // 1110
        {true, false, false, true, false, false},    // 1111
    }};

    pmp::Mseccfg mseccfg{};
    mseccfg.mml = true;
    for (std::size_t index = 0U; index < expected.size(); ++index) {
        std::uint8_t cfg = 0U;
        if ((index & 8U) != 0U) {
            cfg = static_cast<std::uint8_t>(cfg | pmp::kPmpL);
        }
        if ((index & 4U) != 0U) {
            cfg = static_cast<std::uint8_t>(cfg | pmp::kPmpR);
        }
        if ((index & 2U) != 0U) {
            cfg = static_cast<std::uint8_t>(cfg | pmp::kPmpW);
        }
        if ((index & 1U) != 0U) {
            cfg = static_cast<std::uint8_t>(cfg | pmp::kPmpX);
        }

        const pmp::EffectivePermissions permissions =
            pmp::evaluate_permissions(cfg, mseccfg);
        const Expected& branch = expected[index];
        check(permissions_equal(
                  permissions.machine,
                  branch.m_read,
                  branch.m_write,
                  branch.m_execute),
              "machine permission branch",
              test);
        check(permissions_equal(
                  permissions.supervisor_user,
                  branch.s_read,
                  branch.s_write,
                  branch.s_execute),
              "supervisor permission branch",
              test);
    }
}

void test_reserved_encoding_and_shared_rules() {
    const char* test = "reserved-and-shared";
    pmp::PmpConfig config{};
    config.cfg[0] = cfg_bits(
        false,
        false,
        true,
        false,
        pmp::AddressMode::Napot);
    config.addr[0] = napot_addr(0x1000U, 0x1000U);
    pmp::AuditReport report = pmp::Auditor(config).audit();
    check(report.has(pmp::IssueKind::ReservedWriteWithoutRead),
          "MML=0 R0W1 reserved",
          test);

    config.mseccfg.mml = true;
    report = pmp::Auditor(config).audit();
    check(!report.has(pmp::IssueKind::ReservedWriteWithoutRead),
          "MML=1 R0W1 is defined",
          test);

    config = pmp::PmpConfig{};
    config.mseccfg.mml = true;
    config.cfg[0] = cfg_bits(
        false,
        false,
        true,
        true,
        pmp::AddressMode::Napot);
    config.addr[0] = napot_addr(0x1000U, 0x1000U);
    config.cfg[1] = cfg_bits(
        true,
        false,
        true,
        false,
        pmp::AddressMode::Napot);
    config.addr[1] = napot_addr(0x2000U, 0x1000U);
    config.cfg[2] = cfg_bits(
        true,
        true,
        true,
        true,
        pmp::AddressMode::Napot);
    config.addr[2] = napot_addr(0x3000U, 0x1000U);
    config.cfg[3] = cfg_bits(
        true,
        false,
        true,
        true,
        pmp::AddressMode::Napot);
    config.addr[3] = napot_addr(0x4000U, 0x1000U);
    config.cfg[4] = cfg_bits(
        false,
        false,
        true,
        false,
        pmp::AddressMode::Napot);
    config.addr[4] = napot_addr(0x5000U, 0x1000U);

    report = pmp::Auditor(config).audit();
    check(report.has(pmp::IssueKind::SharedWritableRegion),
          "shared writable detected",
          test);
    check(report.has(pmp::IssueKind::SharedExecutableRegion),
          "shared executable detected",
          test);
    check(report.count(pmp::IssueKind::SharedWritableRegion) == 1U,
          "only 0011 writable",
          test);
    check(report.count(pmp::IssueKind::SharedExecutableRegion) == 2U,
          "1010 and 1011 executable",
          test);
}

void test_shadowing_audit_and_access_priority() {
    const char* test = "shadowing";
    pmp::PmpConfig config{};
    config.cfg[0] = cfg_bits(
        false,
        true,
        true,
        false,
        pmp::AddressMode::Napot);
    config.addr[0] = napot_addr(0x1000U, 0x1000U);
    config.cfg[1] = cfg_bits(
        true,
        true,
        false,
        true,
        pmp::AddressMode::Napot);
    config.addr[1] = napot_addr(0x1000U, 0x1000U);

    pmp::ProtectedLayout layout{};
    check(layout.add_firmware_code(pmp::AddressRange::make(0x1000U, 0x2000U)),
          "add firmware range",
          test);

    const pmp::Auditor auditor(config);
    const pmp::AuditReport report = auditor.audit(layout);
    check(report.has(pmp::IssueKind::ShadowedLockedRegion),
          "shadow issue present",
          test);
    check(report.has(pmp::IssueKind::FirmwareCodeNotLocked),
          "firmware unlocked found",
          test);
    check(report.has(pmp::IssueKind::FirmwareCodeNotReadOnlyExecutable),
          "firmware writable found",
          test);

    const pmp::AccessCheck write = auditor.check_access(
        0x1800U,
        pmp::Privilege::Machine,
        pmp::AccessType::Write);
    check(write.allowed(), "shadowed write allowed", test);
    check(write.entry == 0U, "lowest index wins", test);
}

void test_firmware_and_secret_policy() {
    const char* test = "firmware-secret";
    pmp::PmpConfig config{};
    config.mseccfg.mml = true;
    config.mseccfg.mmwp = true;
    config.cfg[0] = cfg_bits(
        true,
        true,
        false,
        true,
        pmp::AddressMode::Napot);
    config.addr[0] = napot_addr(0x1000U, 0x1000U);
    config.cfg[1] = cfg_bits(
        true,
        true,
        false,
        false,
        pmp::AddressMode::Napot);
    config.addr[1] = napot_addr(0x3000U, 0x1000U);

    pmp::ProtectedLayout layout{};
    check(layout.add_firmware_code(pmp::AddressRange::make(0x1000U, 0x2000U)),
          "add firmware",
          test);
    check(layout.add_secret_data(pmp::AddressRange::make(0x3000U, 0x4000U)),
          "add secret",
          test);

    const pmp::AuditReport report = pmp::Auditor(config).audit(layout);
    check(!report.has(pmp::IssueKind::FirmwareCodeUnprotected),
          "firmware protected",
          test);
    check(!report.has(pmp::IssueKind::FirmwareCodeNotLocked),
          "firmware locked",
          test);
    check(!report.has(pmp::IssueKind::FirmwareCodeNotReadOnlyExecutable),
          "firmware read-only executable",
          test);
    check(!report.has(pmp::IssueKind::SecretRegionNotLocked),
          "secret locked",
          test);
    check(!report.has(pmp::IssueKind::SecretExposedToLowerPrivilege),
          "secret M-only",
          test);

    config.mseccfg.mml = false;
    config.cfg[1] = cfg_bits(
        false,
        true,
        false,
        false,
        pmp::AddressMode::Napot);
    const pmp::AuditReport leak =
        pmp::Auditor(config).audit(layout);
    check(leak.has(pmp::IssueKind::SecretRegionNotLocked),
          "unlocked secret detected",
          test);
    check(leak.has(pmp::IssueKind::SecretExposedToLowerPrivilege),
          "S/U secret leak detected",
          test);
}

void test_locked_entry_write_protection() {
    const char* test = "locked-writes";
    pmp::PmpConfig config{};
    config.cfg[0] = cfg_bits(
        true,
        true,
        false,
        true,
        pmp::AddressMode::Napot);
    config.addr[0] = napot_addr(0x4000U, 0x1000U);

    const std::uint64_t original_addr = config.addr[0];
    check(config.write_pmpaddr(0U, napot_addr(0x8000U, 0x1000U)) ==
              pmp::WriteStatus::IgnoredLocked,
          "locked pmpaddr write ignored",
          test);
    check_u64(config.addr[0], original_addr, "pmpaddr unchanged", test);
    check(config.write_pmpcfg(
              0U,
              cfg_bits(
                  true,
                  true,
                  true,
                  false,
                  pmp::AddressMode::Napot)) ==
              pmp::WriteStatus::IgnoredLocked,
          "locked pmpcfg write ignored",
          test);
    check(config.write_mseccfg(pmp::kMseccfgRlb) ==
              pmp::WriteStatus::IgnoredSticky,
          "RLB cannot be re-enabled after lock",
          test);

    config.mseccfg.rlb = true;
    check(config.write_pmpaddr(0U, napot_addr(0x8000U, 0x1000U)) ==
              pmp::WriteStatus::Applied,
          "RLB permits locked pmpaddr write",
          test);
    check(config.write_pmpcfg(
              0U,
              cfg_bits(
                  true,
                  true,
                  false,
                  true,
                  pmp::AddressMode::Napot)) ==
              pmp::WriteStatus::Applied,
          "RLB permits locked pmpcfg write",
          test);
    check(config.write_mseccfg(0U) == pmp::WriteStatus::Applied,
          "RLB can be cleared",
          test);
    check(config.write_mseccfg(pmp::kMseccfgRlb) ==
              pmp::WriteStatus::IgnoredSticky,
          "cleared RLB remains sticky with locked entry",
          test);

    pmp::PmpConfig sticky{};
    sticky.mseccfg.mml = true;
    check(sticky.write_mseccfg(0U) == pmp::WriteStatus::IgnoredSticky,
          "MML is sticky",
          test);
    check(sticky.mseccfg.mml, "MML remains set", test);
    check(sticky.write_mseccfg(pmp::kMseccfgMmwp) ==
              pmp::WriteStatus::PartiallyApplied,
          "sticky field does not block other mseccfg bits",
          test);
    check(sticky.mseccfg.mml && sticky.mseccfg.mmwp,
          "MML retained and MMWP applied",
          test);

    pmp::PmpConfig executable{};
    executable.mseccfg.mml = true;
    check(executable.write_pmpcfg(
              0U,
              cfg_bits(
                  true,
                  true,
                  false,
                  true,
                  pmp::AddressMode::Napot)) ==
              pmp::WriteStatus::IgnoredExecutableLockedRule,
          "MML=1 executable locked rule needs RLB",
          test);
    check(executable.write_pmpcfg(
              0U,
              cfg_bits(
                  true,
                  false,
                  true,
                  false,
                  pmp::AddressMode::Napot)) ==
              pmp::WriteStatus::IgnoredExecutableLockedRule,
          "MML=1 1010 shared executable rule needs RLB",
          test);
    check(executable.write_pmpcfg(
              0U,
              cfg_bits(
                  true,
                  true,
                  true,
                  true,
                  pmp::AddressMode::Napot)) ==
              pmp::WriteStatus::Applied,
          "1111 shared read-only is accepted",
          test);

    pmp::PmpConfig reserved{};
    check(reserved.write_pmpcfg(
              0U,
              cfg_bits(
                  false,
                  false,
                  true,
                  false,
                  pmp::AddressMode::Napot)) ==
              pmp::WriteStatus::InvalidReservedEncoding,
          "MML=0 reserved write rejected",
          test);
    check(reserved.write_pmpcfg(
              0U,
              static_cast<std::uint8_t>(
                  pmp::kPmpReservedMask |
                  cfg_bits(
                      false,
                      true,
                      false,
                      false,
                      pmp::AddressMode::Napot))) ==
              pmp::WriteStatus::InvalidReservedBits,
          "reserved pmpcfg bits rejected",
          test);
}

void test_access_decisions_and_mmwp() {
    const char* test = "access-mmwp";
    pmp::PmpConfig config{};
    config.mseccfg.mmwp = true;
    const pmp::Auditor empty(config);
    check(empty.check_access(
              0U, pmp::Privilege::Machine, pmp::AccessType::Read)
              .decision == pmp::AccessDecision::DeniedNoMatch,
          "MMWP=1 default deny",
          test);
    check(empty.check_access(
              0U, pmp::Privilege::Supervisor, pmp::AccessType::Read)
              .decision == pmp::AccessDecision::DeniedNoMatch,
          "S-mode no entry denied",
          test);
    check(!empty.audit().has(pmp::IssueKind::DefaultAllowGap),
          "MMWP=1 closes default allow gap",
          test);

    config.mseccfg.mmwp = false;
    const pmp::Auditor allow(config);
    check(allow.check_access(
              0U, pmp::Privilege::Machine, pmp::AccessType::Write)
              .decision == pmp::AccessDecision::Allowed,
          "MMWP=0 default allow",
          test);
    check(allow.check_access(
              0U, pmp::Privilege::User, pmp::AccessType::Read)
              .decision == pmp::AccessDecision::DeniedNoMatch,
          "U-mode no entry denied",
          test);
    check(allow.audit().has(pmp::IssueKind::DefaultAllowGap),
          "MMWP=0 gap detected",
          test);

    pmp::PmpConfig table{};
    table.mseccfg.mml = true;
    table.cfg[0] = cfg_bits(
        true,
        false,
        false,
        true,
        pmp::AddressMode::Napot);
    table.addr[0] = napot_addr(0x1000U, 0x1000U);
    table.cfg[1] = cfg_bits(
        true,
        false,
        true,
        false,
        pmp::AddressMode::Napot);
    table.addr[1] = napot_addr(0x2000U, 0x1000U);
    table.cfg[2] = cfg_bits(
        true,
        true,
        true,
        true,
        pmp::AddressMode::Napot);
    table.addr[2] = napot_addr(0x3000U, 0x1000U);
    const pmp::Auditor tabled(table);

    check(tabled.check_access(
              0x1000U, pmp::Privilege::Machine, pmp::AccessType::Execute)
              .allowed(),
          "1001 M execute",
          test);
    check(!tabled.check_access(
              0x1000U, pmp::Privilege::Machine, pmp::AccessType::Read)
              .allowed(),
          "1001 M read denied",
          test);
    check(!tabled.check_access(
              0x1000U, pmp::Privilege::Supervisor, pmp::AccessType::Execute)
              .allowed(),
          "1001 S execute denied",
          test);
    check(tabled.check_access(
              0x2000U, pmp::Privilege::Machine, pmp::AccessType::Execute)
              .allowed(),
          "1010 M execute",
          test);
    check(tabled.check_access(
              0x2000U, pmp::Privilege::User, pmp::AccessType::Execute)
              .allowed(),
          "1010 U execute",
          test);
    check(!tabled.check_access(
              0x2000U, pmp::Privilege::Supervisor, pmp::AccessType::Read)
              .allowed(),
          "1010 S read denied",
          test);
    check(tabled.check_access(
              0x3000U, pmp::Privilege::Machine, pmp::AccessType::Read)
              .allowed(),
          "1111 M read",
          test);
    check(tabled.check_access(
              0x3000U, pmp::Privilege::Supervisor, pmp::AccessType::Read)
              .allowed(),
          "1111 S read",
          test);
    check(!tabled.check_access(
              0x3000U, pmp::Privilege::Machine, pmp::AccessType::Write)
              .allowed(),
          "1111 M write denied",
          test);
    check(!tabled.check_access(
              0x3000U, pmp::Privilege::User, pmp::AccessType::Execute)
              .allowed(),
          "1111 U execute denied",
          test);
}

void test_lowest_index_denial() {
    const char* test = "lowest-index";
    pmp::PmpConfig config{};
    config.cfg[0] = cfg_bits(
        true,
        false,
        false,
        false,
        pmp::AddressMode::Napot);
    config.addr[0] = napot_addr(0x5000U, 0x1000U);
    config.cfg[1] = cfg_bits(
        true,
        true,
        false,
        false,
        pmp::AddressMode::Napot);
    config.addr[1] = napot_addr(0x5000U, 0x1000U);

    const pmp::AccessCheck denied = pmp::Auditor(config).check_access(
        0x5800U,
        pmp::Privilege::Supervisor,
        pmp::AccessType::Read);
    check(!denied.allowed(), "lowest entry denies", test);
    check(denied.entry == 0U, "entry zero selected", test);
    check(denied.decision == pmp::AccessDecision::DeniedPermission,
          "permission denial reason",
          test);
}

void test_reserved_config_bits_audit() {
    const char* test = "reserved-config";
    pmp::PmpConfig config{};
    config.cfg[0] = static_cast<std::uint8_t>(
        pmp::kPmpReservedMask |
        cfg_bits(
            false,
            true,
            false,
            false,
            pmp::AddressMode::Napot));
    config.addr[0] = napot_addr(0x6000U, 0x1000U);
    const pmp::AuditReport report = pmp::Auditor(config).audit();
    check(report.has(pmp::IssueKind::ReservedConfigBits),
          "reserved bits reported",
          test);
}

}  // namespace

int main() {
    test_napot_full_ones_boundary();
    test_napot_alignment_and_modes();
    test_tor_reversal_and_zero_width();
    test_mml_truth_table_all_branches();
    test_reserved_encoding_and_shared_rules();
    test_shadowing_audit_and_access_priority();
    test_firmware_and_secret_policy();
    test_locked_entry_write_protection();
    test_access_decisions_and_mmwp();
    test_lowest_index_denial();
    test_reserved_config_bits_audit();

    if (g_failures != 0) {
        std::printf("%d test assertion(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all PMP/Smepmp audit tests passed\n");
    return 0;
}
