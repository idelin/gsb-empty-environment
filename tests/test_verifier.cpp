#include "smmuv3/verifier.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace smmuv3;

constexpr u64 kStreamTableBase = 0x10000000ULL;
constexpr u64 kCdBase = 0x10001000ULL;
constexpr u64 kStage1L1 = 0x10010000ULL;
constexpr u64 kStage1L2 = 0x10011000ULL;
constexpr u64 kStage1L3 = 0x10012000ULL;
constexpr u64 kStage2L1 = 0x10010000ULL;
constexpr u64 kStage2L2 = 0x10011000ULL;

constexpr unsigned kCfgS1 = 5U;
constexpr unsigned kCfgS2 = 6U;
constexpr unsigned kCfgNested = 7U;

struct Check {
    bool ok{true};

    void expect(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "  FAIL: " << message << '\n';
            ok = false;
        }
    }
};

[[nodiscard]] u64 bit(unsigned index) noexcept {
    return u64{1} << index;
}

[[nodiscard]] unsigned tg_encoding(Granule granule) noexcept {
    switch (granule) {
        case Granule::G4K:
            return 0U;
        case Granule::G64K:
            return 1U;
        case Granule::G16K:
            return 2U;
        default:
            return 3U;
    }
}

void put_word(DescriptorBytes& raw, unsigned word, u64 value) {
    for (unsigned byte = 0; byte < 8U; ++byte) {
        raw[(word * 8U) + byte] =
            static_cast<u8>((value >> (byte * 8U)) & 0xFFU);
    }
}

void put_le64(SparseMemory& memory, u64 address, u64 value) {
    u8 bytes[8];
    for (unsigned i = 0; i < 8U; ++i) {
        bytes[i] = static_cast<u8>((value >> (i * 8U)) & 0xFFU);
    }
    static_cast<void>(memory.write(address, bytes, sizeof(bytes)));
}

[[nodiscard]] DescriptorBytes make_ste(
    unsigned config, u64 context_pointer = 0U, unsigned s1_format = 0U,
    unsigned s1_cd_max = 0U, u32 s2_vmid = 0U, u64 s2_ttb = 0U,
    unsigned s2_t0sz = 32U, Granule s2_granule = Granule::G4K,
    unsigned s2_ps = 1U) {
    DescriptorBytes raw{};
    const u64 word0 =
        bit(0) | (static_cast<u64>(config) << 1U) |
        (static_cast<u64>(s1_format) << 4U) |
        (context_pointer & 0x000FFFFFFFFFFFC0ULL) |
        (static_cast<u64>(s1_cd_max) << 59U);
    const u64 word1 = 0U;
    const u64 word2 =
        static_cast<u64>(s2_vmid) |
        (static_cast<u64>(s2_t0sz) << 32U) |
        (static_cast<u64>(tg_encoding(s2_granule)) << 46U) |
        (static_cast<u64>(s2_ps) << 48U) | bit(51);
    const u64 word3 = s2_ttb & 0x000FFFFFFFFFFF0ULL;

    const u64 words[4] = {word0, word1, word2, word3};
    for (unsigned word = 0; word < 4U; ++word) {
        put_word(raw, word, words[word]);
    }
    return raw;
}

[[nodiscard]] DescriptorBytes make_cd(Granule tg0, unsigned t0sz, u64 ttb0,
                                      unsigned ips, u16 asid = 0x1234U,
                                      bool epd0 = false) {
    DescriptorBytes raw{};
    const u64 word0 =
        static_cast<u64>(t0sz) |
        (static_cast<u64>(tg_encoding(tg0)) << 6U) |
        (epd0 ? bit(14) : 0U) | bit(31) |
        (static_cast<u64>(ips) << 32U) | bit(41) |
        (static_cast<u64>(asid) << 48U);
    const u64 word1 = ttb0 & 0x000FFFFFFFFFFF0ULL;
    put_word(raw, 0U, word0);
    put_word(raw, 1U, word1);
    return raw;
}

[[nodiscard]] u64 linear_stream_table_cfg(unsigned log2_entries) noexcept {
    return static_cast<u64>(log2_entries) & 0x3FU;
}

[[nodiscard]] u64 two_level_stream_table_cfg(unsigned log2_entries,
                                             unsigned split) noexcept {
    return bit(16) | (static_cast<u64>(split) << 6U) |
           (static_cast<u64>(log2_entries) & 0x3FU);
}

[[nodiscard]] u64 table_descriptor(u64 table_address) noexcept {
    return (table_address & 0x000FFFFFFFFFF000ULL) | bit(0);
}

[[nodiscard]] u64 stage1_leaf(u64 output, bool write, bool execute) noexcept {
    u64 descriptor =
        (output & 0x000FFFFFFFFFF000ULL) | bit(0) | bit(1) | bit(10);
    if (!write) {
        descriptor |= bit(7);
    }
    if (!execute) {
        descriptor |= bit(53) | bit(54);
    }
    return descriptor;
}

[[nodiscard]] u64 stage2_leaf(u64 output, bool read, bool write,
                              bool execute) noexcept {
    u64 descriptor =
        (output & 0x000FFFFFFFFFF000ULL) | bit(0) | bit(1) | bit(10);
    if (read) {
        descriptor |= bit(6);
    }
    if (write) {
        descriptor |= bit(7);
    }
    if (!execute) {
        descriptor |= bit(54);
    }
    return descriptor;
}

[[nodiscard]] u64 l1_stream_descriptor(unsigned span,
                                       u64 l2_address) noexcept {
    return (static_cast<u64>(span) & 0x1FU) |
           (l2_address & 0x000FFFFFFFFFFFC0ULL);
}

[[nodiscard]] u64 l1_cd_descriptor(u64 l2_address) noexcept {
    return bit(0) | (l2_address & 0x000FFFFFFFFFF000ULL);
}

void write_ste(SparseMemory& memory, u64 address,
               const DescriptorBytes& raw) {
    static_cast<void>(memory.write(address, raw.data(), raw.size()));
}

void write_cd(SparseMemory& memory, u64 address,
              const DescriptorBytes& raw) {
    static_cast<void>(memory.write(address, raw.data(), raw.size()));
}

[[nodiscard]] const ReachableRange* mapping_with_pa(const Report& report,
                                                    u64 pa) noexcept {
    for (const ReachableRange& mapping : report.mappings) {
        if (mapping.pa.base == pa) {
            return &mapping;
        }
    }
    return nullptr;
}

void dump_report(const Report& report) {
    for (const Diagnostic& diagnostic : report.diagnostics) {
        std::cerr << "    [" << to_string(diagnostic.severity) << "] "
                  << to_string(diagnostic.type) << " sid="
                  << diagnostic.stream_id << " ssid=" << diagnostic.ssid
                  << " pa=" << std::hex << diagnostic.pa.base << "+"
                  << diagnostic.pa.size << std::dec << " : "
                  << diagnostic.message << '\n';
    }
    std::cerr << "    mappings=" << report.mappings.size() << '\n';
}

bool test_bypass_is_rejected() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x1000U);
    write_ste(memory, kStreamTableBase, make_ste(4U));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg = linear_stream_table_cfg(2U);
    config.streams_to_check = {0U};

    const Report report = Verifier(config, memory).run();
    check.expect(report.has(ViolationType::SteConfigBypassForbidden),
                 "bypass STE must be rejected");
    const Diagnostic* diagnostic =
        report.first(ViolationType::SteConfigBypassForbidden);
    check.expect(diagnostic != nullptr && diagnostic->stream_id == 0U,
                 "bypass diagnostic carries StreamID");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_descriptor_decoders() {
    Check check;
    const StreamTableEntryFields ste =
        decode_ste(make_ste(kCfgNested, 0x40000000ULL, 0U, 2U, 0x77U,
                            kStage2L1, 32U, Granule::G16K, 1U));
    check.expect(ste.decode_ok && ste.valid, "STE decodes as valid");
    check.expect(ste.config == kCfgNested, "STE.Config is decoded");
    check.expect(ste.s1_context_ptr == 0x40000000ULL,
                 "STE.S1ContextPtr is decoded");
    check.expect(ste.s1_cd_max == 2U, "STE.S1CDMax is decoded");
    check.expect(ste.s2_vmid == 0x77U, "STE.S2VMID is decoded");
    check.expect(ste.s2_ttb == kStage2L1, "STE.S2TTB is decoded");
    check.expect(ste.s2_granule == Granule::G16K,
                 "STE.S2TG is decoded as 16 KB");
    check.expect(ste.s2_t0sz == 32U, "STE.S2T0SZ is decoded");
    check.expect(ste.s2_aa64, "STE.S2AA64 is decoded");

    const ContextDescriptorFields cd =
        decode_context_descriptor(
            make_cd(Granule::G64K, 32U, 0x10010000ULL, 1U, 0x2468U));
    check.expect(cd.decode_ok && cd.valid, "CD decodes as valid");
    check.expect(cd.tg0 == Granule::G64K, "CD.TG0 is decoded");
    check.expect(cd.t0sz == 32U, "CD.T0SZ is decoded");
    check.expect(cd.asid == 0x2468U, "CD.ASID is decoded");
    check.expect(cd.ttb0 == 0x10010000ULL, "CD.TTB0 is decoded");
    check.expect(cd.ips_bits == 36U, "CD.IPS maps to a PA width");
    check.expect(cd.aa64, "CD.AA64 is decoded");

    const auto linear =
        decode_stream_table_config(kStreamTableBase,
                                   linear_stream_table_cfg(6U));
    check.expect(linear.has_value() && !linear->two_level &&
                     linear->stream_count == 64U &&
                     linear->required_alignment == 4096U,
                 "linear STRTAB geometry is decoded");

    const auto two_level =
        decode_stream_table_config(kStreamTableBase,
                                   two_level_stream_table_cfg(6U, 4U));
    check.expect(two_level.has_value() && two_level->two_level &&
                     two_level->split == 4U &&
                     two_level->l1_entries == 4U &&
                     two_level->l2_table_size == 1024U,
                 "2-level STRTAB geometry is decoded");
    if (!check.ok) {
        std::cerr << "    decoder checks failed\n";
    }
    return check.ok;
}

bool test_two_level_span_out_of_range() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x1000U);
    put_le64(memory, kStreamTableBase,
             l1_stream_descriptor(8U, 0x10004000U));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg =
        two_level_stream_table_cfg(6U, 4U);
    config.streams_to_check = {0U};

    const Report report = Verifier(config, memory).run();
    check.expect(report.has(ViolationType::L1StdSpanInvalid),
                 "Span wider than SPLIT must be rejected");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_two_level_stream_table_valid() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x20000U);
    constexpr u64 kL2StreamTable = 0x10004000ULL;
    put_le64(memory, kStreamTableBase,
             l1_stream_descriptor(4U, kL2StreamTable));
    write_ste(memory, kL2StreamTable + (5U * 64U),
              make_ste(kCfgS2, 0U, 0U, 0U, 0x55U, kStage2L1, 32U,
                       Granule::G4K, 1U));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg =
        two_level_stream_table_cfg(6U, 4U);
    config.streams_to_check = {5U};

    const Report report = Verifier(config, memory).run();
    check.expect(report.ok(),
                 "valid L1STD -> 64-byte STE lookup has no diagnostics");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_l1std_l2_alignment() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x1000U);
    put_le64(memory, kStreamTableBase,
             l1_stream_descriptor(4U, 0x10004040U));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg =
        two_level_stream_table_cfg(6U, 4U);
    config.streams_to_check = {0U};

    const Report report = Verifier(config, memory).run();
    check.expect(report.has(ViolationType::L1StdL2PointerMisaligned),
                 "L2Ptr must honour the Span-derived alignment");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_s1_only_mapping_and_mmio() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x20000U);
    write_ste(memory, kStreamTableBase,
              make_ste(kCfgS1, kCdBase, 0U, 0U));
    write_cd(memory, kCdBase,
             make_cd(Granule::G4K, 32U, kStage1L1, 1U));
    put_le64(memory, kStage1L1, table_descriptor(kStage1L2));
    put_le64(memory, kStage1L2, table_descriptor(kStage1L3));
    put_le64(memory, kStage1L3 + (2U * 8U),
             stage1_leaf(0x80000000ULL, true, false));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg = linear_stream_table_cfg(2U);
    config.streams_to_check = {0U};
    config.mmio_apertures = {
        NamedRange{"device-mmio", Range::make(0x80000000ULL, 0x1000U)}};
    config.authorized_mmio_regions = {
        NamedRange{"allowed-half", Range::make(0x80000000ULL, 0x800U)}};

    const Report report = Verifier(config, memory).run();
    const ReachableRange* mapping = mapping_with_pa(report, 0x80000000ULL);
    check.expect(mapping != nullptr, "S1-only page must be reachable");
    if (mapping != nullptr) {
        check.expect(mapping->va.base == 0x2000ULL &&
                         mapping->va.size == 0x1000U,
                     "VA interval is reported");
        check.expect(mapping->permissions.read && mapping->permissions.write &&
                         !mapping->permissions.execute,
                     "S1 permissions are preserved");
    }
    const Diagnostic* mmio = report.first(ViolationType::UnauthorizedMmio);
    check.expect(mmio != nullptr, "unauthorized MMIO must be reported");
    if (mmio != nullptr) {
        check.expect(mmio->pa.base == 0x80000800ULL &&
                         mmio->pa.size == 0x800U,
                     "MMIO diagnostic reports the exact unauthorized slice");
    }
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

struct NestedFixture {
    SparseMemory memory;
    SmmuVerifierConfig config;
    u64 stage2_readonly_descriptor{0};
    u64 stage1_leaf_descriptor{0};

    NestedFixture()
        : memory(kStreamTableBase, 0x20000U) {
        static_cast<void>(memory.map(0x20000000ULL, 0x20000U));

        write_ste(memory, kStreamTableBase,
                  make_ste(kCfgNested, 0x40000000ULL, 0U, 0U, 0x22U,
                           kStage2L1, 32U, Granule::G4K, 1U));

        put_le64(memory, kStage2L1 + (1U * 8U),
                 table_descriptor(kStage2L2));
        put_le64(memory, kStage2L2 + (0U * 8U),
                 stage2_leaf(0x20000000ULL, true, true, false));
        stage2_readonly_descriptor =
            stage2_leaf(0x20200000ULL, true, false, false);
        put_le64(memory, kStage2L2 + (1U * 8U), stage2_readonly_descriptor);

        write_cd(memory, 0x20000000ULL,
                 make_cd(Granule::G4K, 32U, 0x40010000ULL, 1U));

        put_le64(memory, 0x20010000ULL, table_descriptor(0x40011000ULL));
        put_le64(memory, 0x20011000ULL, table_descriptor(0x40012000ULL));
        stage1_leaf_descriptor =
            stage1_leaf(0x40200000ULL, true, true);
        put_le64(memory, 0x20012000ULL + (2U * 8U),
                 stage1_leaf_descriptor);

        config.stream_table_base = kStreamTableBase;
        config.stream_table_base_cfg = linear_stream_table_cfg(2U);
        config.streams_to_check = {0U};
        config.max_pa_bits = 52U;
        config.max_ipa_bits = 48U;
    }
};

bool test_nested_permission_intersection() {
    Check check;
    NestedFixture fixture;
    const Report report =
        Verifier(fixture.config, fixture.memory).verify_stream(0U);

    const ReachableRange* mapping =
        mapping_with_pa(report, 0x20200000ULL);
    check.expect(mapping != nullptr, "nested IPA must translate to PA");
    if (mapping != nullptr) {
        check.expect(mapping->va.base == 0x2000ULL,
                     "nested VA interval is reported");
        check.expect(mapping->ipa.base == 0x40200000ULL,
                     "nested IPA interval is reported");
        check.expect(mapping->permissions.read,
                     "S1 read and S2 read intersect");
        check.expect(!mapping->permissions.write,
                     "S2 read-only must remove S1 write permission");
        check.expect(!mapping->permissions.execute,
                     "S1 execute must not survive an S2 XN leaf");
    }
    check.expect(!report.has(ViolationType::PermissionWriteExecute),
                 "read-only intersection is not W+X");
    check.expect(report.ok(), "valid nested configuration has no violations");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_nested_wx_is_rejected() {
    Check check;
    NestedFixture fixture;
    fixture.stage2_readonly_descriptor =
        stage2_leaf(0x20200000ULL, true, true, true);
    put_le64(fixture.memory, kStage2L2 + (1U * 8U),
             fixture.stage2_readonly_descriptor);

    const Report report =
        Verifier(fixture.config, fixture.memory).verify_stream(0U);
    check.expect(report.has(ViolationType::PermissionWriteExecute),
                 "combined W+X mapping must be rejected");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_stage1_table_in_protected_ipa() {
    Check check;
    NestedFixture fixture;
    fixture.config.protected_ipa_regions = {
        NamedRange{"monitor-ipa", Range::make(0x40012000ULL, 0x1000U)}};

    const Report report =
        Verifier(fixture.config, fixture.memory).verify_stream(0U);
    const Diagnostic* diagnostic =
        report.first(ViolationType::Stage1TableProtected);
    check.expect(diagnostic != nullptr,
                 "stage-1 table resident in protected IPA must be reported");
    if (diagnostic != nullptr) {
        check.expect(diagnostic->ipa.base == 0x40012000ULL,
                     "protected table IPA is reported exactly");
        check.expect(diagnostic->stream_id == 0U &&
                         diagnostic->security_domain == 0U,
                     "table diagnostic carries stream identity");
        check.expect(!diagnostic->descriptors.empty(),
                     "table diagnostic includes descriptor provenance");
    }
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_cross_domain_vmid_alias() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x20000U);
    write_ste(memory, kStreamTableBase + 64U,
              make_ste(kCfgS2, 0U, 0U, 0U, 0x42U, kStage2L1, 32U,
                       Granule::G4K, 1U));
    write_ste(memory, kStreamTableBase + 128U,
              make_ste(kCfgS2, 0U, 0U, 0U, 0x42U, kStage2L1, 32U,
                       Granule::G4K, 1U));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg = linear_stream_table_cfg(3U);
    config.streams_to_check = {1U, 2U};
    config.stream_bindings = {
        StreamBinding{1U, 0x11U},
        StreamBinding{2U, 0x22U},
    };

    const Report report = Verifier(config, memory).run();
    check.expect(report.has(ViolationType::VmidCrossDomainConflict),
                 "same S2VMID in different security domains must be rejected");
    check.expect(report.count(ViolationType::VmidCrossDomainConflict) >= 2U,
                 "both conflicting streams are named");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_s2_only_mapping() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x20000U);
    write_ste(memory, kStreamTableBase,
              make_ste(kCfgS2, 0U, 0U, 0U, 0x33U, kStage2L1, 32U,
                       Granule::G4K, 1U));
    put_le64(memory, kStage2L1 + (1U * 8U),
             table_descriptor(kStage2L2));
    put_le64(memory, kStage2L2,
             stage2_leaf(0x20000000ULL, true, true, false));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg = linear_stream_table_cfg(2U);
    config.streams_to_check = {0U};

    const Report report = Verifier(config, memory).run();
    check.expect(report.ok(), "valid S2-only configuration has no violations");
    bool found = false;
    for (const ReachableRange& mapping : report.mappings) {
        if (mapping.pa.base == 0x20000000ULL) {
            found = true;
            check.expect(mapping.va.empty(), "S2-only mapping has no VA");
            check.expect(mapping.ipa.base == 0x40000000ULL,
                         "S2-only mapping reports the IPA interval");
            check.expect(!mapping.has_ssid,
                         "S2-only mapping is not tagged with an SSID");
        }
    }
    check.expect(found, "S2-only reachable PA interval is emitted");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool run_block_escape_test(Granule granule, u64 table_address,
                           u64 protected_pa) {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x20000U);
    write_ste(memory, kStreamTableBase,
              make_ste(kCfgS1, kCdBase, 0U, 0U));
    write_cd(memory, kCdBase,
             make_cd(granule, 32U, table_address, 1U));
    put_le64(memory, table_address, stage1_leaf(0x40000000ULL, true, false));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg = linear_stream_table_cfg(2U);
    config.streams_to_check = {0U};
    config.protected_physical_regions = {
        NamedRange{"secure-monitor", Range::make(protected_pa, 0x1000U)}};

    const Report report = Verifier(config, memory).run();
    const Diagnostic* diagnostic =
        report.first(ViolationType::ProtectedMemoryOverlap);
    check.expect(diagnostic != nullptr,
                 "large block partially overlapping protected PA is reported");
    if (diagnostic != nullptr) {
        check.expect(diagnostic->pa.base == protected_pa &&
                         diagnostic->pa.size == 0x1000U,
                     "large-block overlap is clipped to the protected slice");
    }
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_64k_block_partial_overlap() {
    return run_block_escape_test(Granule::G64K, kStage1L1, 0x50080000ULL);
}

bool test_16k_block_partial_overlap() {
    return run_block_escape_test(Granule::G16K, kStage1L1, 0x41080000ULL);
}

bool test_cd_ips_out_of_range() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x20000U);
    write_ste(memory, kStreamTableBase,
              make_ste(kCfgS1, kCdBase, 0U, 0U));
    write_cd(memory, kCdBase,
             make_cd(Granule::G4K, 32U, kStage1L1, 7U));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg = linear_stream_table_cfg(2U);
    config.streams_to_check = {0U};

    const Report report = Verifier(config, memory).run();
    check.expect(report.has(ViolationType::CdIpsOutOfRange),
                 "IPS=56 must be rejected when PA width is 52");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_two_level_cd_table() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x200000U);
    static_cast<void>(memory.map(0x10300000ULL, 0x4000U));

    write_ste(memory, kStreamTableBase,
              make_ste(kCfgS1, kCdBase, 1U, 10U));
    constexpr u64 kCdL2 = 0x10100000ULL;
    put_le64(memory, kCdBase, l1_cd_descriptor(kCdL2));
    write_cd(memory, kCdL2 + (3U * 64U),
             make_cd(Granule::G4K, 32U, 0x10300000ULL, 1U));
    put_le64(memory, 0x10300000ULL, table_descriptor(0x10301000ULL));
    put_le64(memory, 0x10301000ULL, table_descriptor(0x10302000ULL));
    put_le64(memory, 0x10302000ULL + (2U * 8U),
             stage1_leaf(0x80000000ULL, true, false));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg = linear_stream_table_cfg(2U);

    const Report report =
        Verifier(config, memory).verify_stream(0U, 3U);
    const ReachableRange* mapping = mapping_with_pa(report, 0x80000000ULL);
    check.expect(mapping != nullptr,
                 "valid two-level CD table resolves the requested SSID");
    if (mapping != nullptr) {
        check.expect(mapping->ssid == 3U, "mapping carries SSID 3");
    }
    check.expect(report.ok(),
                 "valid two-level CD path has no diagnostics");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_linear_cd_table_enumerates_all_ssids() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x20000U);
    write_ste(memory, kStreamTableBase,
              make_ste(kCfgS1, kCdBase, 0U, 1U));
    write_cd(memory, kCdBase,
             make_cd(Granule::G4K, 32U, kStage1L1, 1U, 0x100U));
    write_cd(memory, kCdBase + 64U,
             make_cd(Granule::G4K, 32U, kStage1L1, 1U, 0x200U));
    put_le64(memory, kStage1L1, table_descriptor(kStage1L2));
    put_le64(memory, kStage1L2, table_descriptor(kStage1L3));
    put_le64(memory, kStage1L3 + (2U * 8U),
             stage1_leaf(0x80000000ULL, true, false));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg = linear_stream_table_cfg(2U);
    config.streams_to_check = {0U};

    const Report report = Verifier(config, memory).run();
    bool saw_ssid0 = false;
    bool saw_ssid1 = false;
    for (const ReachableRange& mapping : report.mappings) {
        if (mapping.pa.base != 0x80000000ULL) {
            continue;
        }
        if (mapping.ssid == 0U && mapping.has_ssid) {
            saw_ssid0 = true;
        }
        if (mapping.ssid == 1U && mapping.has_ssid) {
            saw_ssid1 = true;
        }
    }
    check.expect(saw_ssid0 && saw_ssid1,
                 "0 .. 2^S1CDMax-1 CDs are traversed");
    check.expect(report.ok(), "two valid CDs do not produce diagnostics");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_ssid_out_of_range() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x20000U);
    write_ste(memory, kStreamTableBase,
              make_ste(kCfgS1, kCdBase, 0U, 0U));
    write_cd(memory, kCdBase,
             make_cd(Granule::G4K, 32U, kStage1L1, 1U));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg = linear_stream_table_cfg(2U);

    const Report report =
        Verifier(config, memory).verify_stream(0U, 1U);
    check.expect(report.has(ViolationType::SsidOutOfRange),
                 "SSID above 2^S1CDMAX must be rejected");
    const Diagnostic* diagnostic =
        report.first(ViolationType::SsidOutOfRange);
    check.expect(diagnostic != nullptr && diagnostic->has_ssid &&
                     diagnostic->ssid == 1U,
                 "SSID diagnostic carries the offending SSID");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_stage1_table_requires_stage2_read() {
    Check check;
    NestedFixture fixture;
    put_le64(fixture.memory, kStage2L2 + (0U * 8U),
             stage2_leaf(0x20000000ULL, false, true, false));

    const Report report =
        Verifier(fixture.config, fixture.memory).verify_stream(0U);
    check.expect(
        report.has(ViolationType::Stage1TablePermissionFault),
        "write-only S2 leaf cannot be used to fetch stage-1 table pages");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_contiguous_alignment_is_checked() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x20000U);
    write_ste(memory, kStreamTableBase,
              make_ste(kCfgS1, kCdBase, 0U, 0U));
    write_cd(memory, kCdBase,
             make_cd(Granule::G4K, 32U, kStage1L1, 1U));
    put_le64(memory, kStage1L1, table_descriptor(kStage1L2));
    put_le64(memory, kStage1L2, table_descriptor(kStage1L3));
    put_le64(memory, kStage1L3 + (2U * 8U),
             stage1_leaf(0x80001000ULL, true, false) | bit(52));

    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg = linear_stream_table_cfg(2U);
    config.streams_to_check = {0U};

    const Report report = Verifier(config, memory).run();
    check.expect(report.has(ViolationType::PageTableContiguousInvalid),
                 "misaligned contiguous group must be rejected");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

bool test_wrapping_protected_region() {
    Check check;
    SparseMemory memory(kStreamTableBase, 0x1000U);
    SmmuVerifierConfig config;
    config.stream_table_base = kStreamTableBase;
    config.stream_table_base_cfg = linear_stream_table_cfg(2U);
    config.enumerate_all_streams = false;
    config.protected_physical_regions = {
        NamedRange{"wrapped", Range::make(0xFFFFFFFFFFFFF000ULL, 0x2000U)}};

    check.expect(
        !Range::make(std::numeric_limits<u64>::max(), 1U).wraps(),
        "the final 64-bit byte is not an address wrap");
    check.expect(
        Range::make(0xFFFFFFFFFFFFF000ULL, 0x2000U).wraps(),
        "a range crossing 2^64 is detected");

    const Report report = Verifier(config, memory).run();
    check.expect(report.has(ViolationType::AddressWrap),
                 "wrapping protected range must be rejected");
    if (!check.ok) {
        dump_report(report);
    }
    return check.ok;
}

[[nodiscard]] std::vector<std::pair<const char*, bool (*)()>> tests() {
    return {
        {"descriptor_decoders", test_descriptor_decoders},
        {"bypass_is_rejected", test_bypass_is_rejected},
        {"two_level_span_out_of_range", test_two_level_span_out_of_range},
        {"two_level_stream_table_valid", test_two_level_stream_table_valid},
        {"l1std_l2_alignment", test_l1std_l2_alignment},
        {"s1_only_mapping_and_mmio", test_s1_only_mapping_and_mmio},
        {"nested_permission_intersection",
         test_nested_permission_intersection},
        {"nested_wx_is_rejected", test_nested_wx_is_rejected},
        {"stage1_table_in_protected_ipa",
         test_stage1_table_in_protected_ipa},
        {"cross_domain_vmid_alias", test_cross_domain_vmid_alias},
        {"s2_only_mapping", test_s2_only_mapping},
        {"64k_block_partial_overlap", test_64k_block_partial_overlap},
        {"16k_block_partial_overlap", test_16k_block_partial_overlap},
        {"cd_ips_out_of_range", test_cd_ips_out_of_range},
        {"two_level_cd_table", test_two_level_cd_table},
        {"linear_cd_table_enumerates_all_ssids",
         test_linear_cd_table_enumerates_all_ssids},
        {"ssid_out_of_range", test_ssid_out_of_range},
        {"stage1_table_requires_stage2_read",
         test_stage1_table_requires_stage2_read},
        {"contiguous_alignment_is_checked",
         test_contiguous_alignment_is_checked},
        {"wrapping_protected_region", test_wrapping_protected_region},
    };
}

}  // namespace

int main() {
    unsigned failures = 0;
    for (const auto& test : tests()) {
        std::cout << "[ RUN  ] " << test.first << '\n';
        const bool passed = test.second();
        std::cout << (passed ? "[ PASS ] " : "[ FAIL ] ") << test.first
                  << '\n';
        if (!passed) {
            ++failures;
        }
    }
    if (failures != 0U) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all tests passed\n";
    return EXIT_SUCCESS;
}
