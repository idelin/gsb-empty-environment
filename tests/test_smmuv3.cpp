#include "smmuv3/smmuv3.hpp"

#include <array>
#include <cstdint>
#include <iostream>

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::cerr << file << ':' << line << ": CHECK failed: " << expression
                  << '\n';
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

using smmuv3::AccessType;
using smmuv3::Command;
using smmuv3::ContextDescriptor;
using smmuv3::Event;
using smmuv3::EventReason;
using smmuv3::EventType;
using smmuv3::FaultClass;
using smmuv3::FlatMemory;
using smmuv3::Granule;
using smmuv3::Permissions;
using smmuv3::Smmu;
using smmuv3::SmmuConfig;
using smmuv3::Stage2Config;
using smmuv3::SteConfig;
using smmuv3::StreamTableConfig;
using smmuv3::StreamTableEntry;
using smmuv3::StreamTableMode;
using smmuv3::TlbEntry;
using smmuv3::TlbKey;
using smmuv3::Tlb;

constexpr std::uint64_t kStreamTableBase = 0x1000;
constexpr std::uint64_t kCmdqBase = 0x700000;
constexpr std::uint64_t kPageSize = 0x1000;

struct Geo {
    std::uint64_t s1_root;
    std::uint64_t s1_alloc;
    std::uint64_t s2_root;
    std::uint64_t s2_alloc;
    std::uint64_t data_ipa;
    std::uint64_t data_pa;
    std::uint64_t cd_ipa;
    std::uint64_t cd_pa;
};

constexpr Geo kGeoA{
    0x100000,
    0x101000,
    0x400000,
    0x401000,
    0x200000,
    0x500000,
    0x300000,
    0x600000,
};

constexpr Geo kGeoB{
    0x110000,
    0x111000,
    0x440000,
    0x441000,
    0x210000,
    0x510000,
    0x310000,
    0x610000,
};

constexpr Geo kGeoC{
    0x120000,
    0x121000,
    0x460000,
    0x461000,
    0x230000,
    0x530000,
    0x330000,
    0x630000,
};

struct NestedOptions {
    bool map_s1_tables{true};
    bool s1_tables_read{true};
    int fault_table_index{-1};
    bool map_cd{true};
    bool map_final{true};
    bool s1_write{true};
    bool s2_write{true};
};

class PageTableBuilder {
public:
    PageTableBuilder(FlatMemory& memory, std::uint64_t root,
                     std::uint64_t allocation_start, bool stage2,
                     Granule granule = Granule::G4K)
        : memory_(memory), root_(root), next_(allocation_start), stage2_(stage2),
          granule_(granule) {}

    [[nodiscard]] bool map_page(std::uint64_t va, std::uint64_t pa, bool read,
                                bool write, bool execute) {
        std::uint64_t table = root_;
        const int offset = offset_bits();
        const int index_width = index_bits();
        const std::uint64_t index_mask =
            (static_cast<std::uint64_t>(1) << index_width) - 1U;
        for (int level = first_level(); level < 3; ++level) {
            const int shift = offset + index_width * (3 - level);
            const std::uint64_t index = (va >> shift) & index_mask;
            const std::uint64_t slot = table + index * 8U;
            std::uint64_t descriptor = 0;
            if (!memory_.read64(slot, descriptor)) {
                return false;
            }
            if ((descriptor & 0x3U) != 0x3U) {
                const std::uint64_t next_table = next_;
                next_ += granule_size();
                if (!memory_.write64(slot, next_table | 0x3U)) {
                    return false;
                }
                table = next_table;
            } else {
                table = descriptor & ~(granule_size() - 1U);
            }
        }

        const std::uint64_t index =
            (va >> static_cast<unsigned int>(offset)) & index_mask;
        const std::uint64_t slot = table + index * 8U;
        std::uint64_t descriptor =
            (pa & ~(granule_size() - 1U)) | 0x3U | (1U << 10U);
        if (stage2_) {
            if (read) {
                descriptor |= 1U << 6U;
            }
            if (write) {
                descriptor |= 1U << 7U;
            }
            if (!execute) {
                descriptor |= 1ULL << 54U;
            }
        } else {
            if (!write) {
                descriptor |= 1U << 7U;
            }
            if (!execute) {
                descriptor |= (1ULL << 53U) | (1ULL << 54U);
            }
        }
        return memory_.write64(slot, descriptor);
    }

private:
    [[nodiscard]] int offset_bits() const {
        switch (granule_) {
        case Granule::G4K:
            return 12;
        case Granule::G16K:
            return 14;
        case Granule::G64K:
            return 16;
        }
        return 12;
    }

    [[nodiscard]] int index_bits() const {
        switch (granule_) {
        case Granule::G4K:
            return 9;
        case Granule::G16K:
            return 11;
        case Granule::G64K:
            return 13;
        }
        return 9;
    }

    [[nodiscard]] int first_level() const {
        return granule_ == Granule::G64K ? 1 : 0;
    }

    [[nodiscard]] std::uint64_t granule_size() const {
        return static_cast<std::uint64_t>(1) << offset_bits();
    }

    FlatMemory& memory_;
    std::uint64_t root_;
    std::uint64_t next_;
    bool stage2_;
    Granule granule_;
};

[[nodiscard]] SmmuConfig linear_config(std::uint32_t cmdq_entries = 16U) {
    SmmuConfig config{};
    config.stream_table.mode = StreamTableMode::Linear;
    config.stream_table.base = kStreamTableBase;
    config.stream_table.entries = 256U;
    config.stream_table.sid_bits = 16U;
    config.cmdq_base = kCmdqBase;
    config.cmdq_entries = cmdq_entries;
    return config;
}

[[nodiscard]] bool write_ste(FlatMemory& memory, std::uint64_t address,
                             const StreamTableEntry& ste) {
    std::array<std::uint8_t, smmuv3::kSteBytes> raw{};
    if (!smmuv3::encode_ste(ste, raw.data())) {
        return false;
    }
    return memory.write(address, raw.data(), raw.size());
}

[[nodiscard]] bool write_cd(FlatMemory& memory, std::uint64_t address,
                            const ContextDescriptor& cd) {
    std::array<std::uint8_t, smmuv3::kCdBytes> raw{};
    if (!smmuv3::encode_cd(cd, raw.data())) {
        return false;
    }
    return memory.write(address, raw.data(), raw.size());
}

[[nodiscard]] ContextDescriptor make_cd(std::uint16_t asid,
                                        std::uint64_t ttbr0) {
    ContextDescriptor cd{};
    cd.valid = true;
    cd.asid = asid;
    cd.ttbr0 = ttbr0;
    cd.t0sz = 16U;
    cd.t1sz = 0U;
    cd.tg0 = Granule::G4K;
    cd.tg1 = Granule::G4K;
    cd.epd0 = false;
    cd.epd1 = true;
    return cd;
}

[[nodiscard]] Stage2Config make_s2(std::uint64_t ttb) {
    Stage2Config s2{};
    s2.ttb = ttb;
    s2.granule = Granule::G4K;
    s2.t0sz = 16U;
    s2.ps = 5U;
    s2.aa64 = true;
    return s2;
}

[[nodiscard]] bool build_nested_context(FlatMemory& memory, Smmu& smmu,
                                        std::uint32_t stream_id,
                                        std::uint16_t vmid, std::uint16_t asid,
                                        const Geo& geo,
                                        const NestedOptions& options = {}) {
    (void)smmu;
    PageTableBuilder stage2(memory, geo.s2_root, geo.s2_alloc, true);
    for (int index = 0; index < 4; ++index) {
        if (!options.map_s1_tables || index == options.fault_table_index) {
            continue;
        }
        const std::uint64_t page = geo.s1_root + static_cast<std::uint64_t>(index) *
                                                    kPageSize;
        if (!stage2.map_page(page, page, options.s1_tables_read,
                             !options.s1_tables_read, false)) {
            return false;
        }
    }
    if (options.map_cd &&
        !stage2.map_page(geo.cd_ipa, geo.cd_pa, true, false, false)) {
        return false;
    }
    if (options.map_final &&
        !stage2.map_page(geo.data_ipa, geo.data_pa, true, options.s2_write,
                         true)) {
        return false;
    }

    PageTableBuilder stage1(memory, geo.s1_root, geo.s1_alloc, false);
    if (!stage1.map_page(0x1000U, geo.data_ipa, true, options.s1_write, true)) {
        return false;
    }
    if (!write_cd(memory, geo.cd_pa, make_cd(asid, geo.s1_root))) {
        return false;
    }

    StreamTableEntry ste{};
    ste.valid = true;
    ste.config = SteConfig::Nested;
    ste.s1_granule = Granule::G4K;
    ste.s1cdmax = 0U;
    ste.vmid = vmid;
    ste.cd_table = geo.cd_ipa;
    ste.s2 = make_s2(geo.s2_root);
    return write_ste(memory, kStreamTableBase +
                                 static_cast<std::uint64_t>(stream_id) * 64U,
                     ste);
}

void test_l1std_span_validation() {
    FlatMemory memory(2U * 1024U * 1024U);
    SmmuConfig config{};
    config.stream_table.mode = StreamTableMode::TwoLevel;
    config.stream_table.base = 0x2000U;
    config.stream_table.entries = 64U;
    config.stream_table.sid_bits = 16U;
    config.stream_table.split = 8U;
    Smmu smmu(memory, config);
    constexpr std::uint32_t sid = 0x1234U;
    const std::uint64_t l1_address = 0x2000U + (sid >> 8U) * 8U;

    CHECK(memory.write64(l1_address, smmuv3::encode_l1std(0U, 0x3000U)));
    auto result = smmu.translate(sid, 0x1000U);
    CHECK(!result.ok);
    CHECK(result.event.type == EventType::C_BAD_STE);
    CHECK(result.event.reason == EventReason::BadSpan);
    CHECK(result.event.cls == FaultClass::ST);

    CHECK(memory.write64(l1_address, smmuv3::encode_l1std(12U, 0x3000U)));
    result = smmu.translate(sid, 0x1000U);
    CHECK(!result.ok);
    CHECK(result.event.type == EventType::C_BAD_STE);
    CHECK(result.event.reason == EventReason::BadSpan);

    CHECK(memory.write64(l1_address, smmuv3::encode_l1std(9U, 0x3000U)));
    StreamTableEntry bypass{};
    bypass.valid = true;
    bypass.config = SteConfig::Bypass;
    const std::uint64_t ste_address =
        0x3000U + (static_cast<std::uint64_t>(sid) & 0xFFU) * 64U;
    CHECK(write_ste(memory, ste_address, bypass));
    result = smmu.translate(sid, 0xDEADBEEFU);
    CHECK(result.ok);
    CHECK(result.pa == 0xDEADBEEFU);

    SmmuConfig too_small = config;
    too_small.stream_table.entries = 4U;
    Smmu small_smmu(memory, too_small);
    result = small_smmu.translate(sid, 0x1000U);
    CHECK(!result.ok);
    CHECK(result.event.type == EventType::C_BAD_STE);
}

void test_config_routing_modes() {
    FlatMemory memory(32U * 1024U * 1024U);
    Smmu smmu(memory, linear_config());

    StreamTableEntry abort{};
    abort.valid = true;
    abort.config = SteConfig::Abort;
    CHECK(write_ste(memory, kStreamTableBase + 1U * 64U, abort));
    auto result = smmu.translate(1U, 0x1000U);
    CHECK(!result.ok);
    CHECK(result.event.type == EventType::C_BAD_STE);
    CHECK(result.event.reason == EventReason::Abort);

    StreamTableEntry bypass{};
    bypass.valid = true;
    bypass.config = SteConfig::Bypass;
    CHECK(write_ste(memory, kStreamTableBase + 2U * 64U, bypass));
    result = smmu.translate(2U, 0x12345000U);
    CHECK(result.ok);
    CHECK(result.pa == 0x12345000U);
    CHECK(result.permissions.read);
    CHECK(result.permissions.write);

    const Geo geo = kGeoA;
    PageTableBuilder stage1(memory, geo.s1_root, geo.s1_alloc, false);
    CHECK(stage1.map_page(0x1000U, geo.data_pa, true, true, true));
    CHECK(write_cd(memory, geo.cd_pa, make_cd(0x33U, geo.s1_root)));

    StreamTableEntry stage1_only{};
    stage1_only.valid = true;
    stage1_only.config = SteConfig::Stage1Only;
    stage1_only.s1_granule = Granule::G4K;
    stage1_only.vmid = 0x11U;
    stage1_only.cd_table = geo.cd_pa;
    CHECK(write_ste(memory, kStreamTableBase + 3U * 64U, stage1_only));
    result = smmu.translate(3U, 0x1000U);
    CHECK(result.ok);
    CHECK(result.pa == geo.data_pa);
    CHECK(result.ipa == geo.data_pa);

    PageTableBuilder stage2(memory, geo.s2_root, geo.s2_alloc, true);
    CHECK(stage2.map_page(0x200000U, 0x520000U, true, true, true));
    StreamTableEntry stage2_only{};
    stage2_only.valid = true;
    stage2_only.config = SteConfig::Stage2Only;
    stage2_only.vmid = 0x22U;
    stage2_only.s2 = make_s2(geo.s2_root);
    CHECK(write_ste(memory, kStreamTableBase + 4U * 64U, stage2_only));
    result = smmu.translate(4U, 0x200000U);
    CHECK(result.ok);
    CHECK(result.pa == 0x520000U);
    CHECK(result.ipa == 0x200000U);
}

void test_nested_translation_and_permission_intersection() {
    FlatMemory memory(32U * 1024U * 1024U);
    Smmu smmu(memory, linear_config());
    CHECK(build_nested_context(memory, smmu, 0x10U, 0x101U, 0x55U, kGeoA));

    auto result = smmu.translate(0x10U, 0x1000U, AccessType::Read);
    CHECK(result.ok);
    CHECK(result.pa == kGeoA.data_pa);
    CHECK(result.ipa == kGeoA.data_ipa);
    CHECK(result.permissions.read);
    CHECK(result.permissions.write);

    result = smmu.translate(0x10U, 0x1000U, AccessType::Write);
    CHECK(result.ok);
    CHECK(result.tlb_hit);

    PageTableBuilder stage2(memory, kGeoA.s2_root, 0U, true);
    CHECK(stage2.map_page(kGeoA.data_ipa, kGeoA.data_pa, true, false, true));
    smmu.invalidate_all();
    result = smmu.translate(0x10U, 0x1000U, AccessType::Write);
    CHECK(!result.ok);
    CHECK(result.event.type == EventType::F_PERMISSION);
    CHECK(result.event.s2);
    CHECK(result.event.cls == FaultClass::IN);
    result = smmu.translate(0x10U, 0x1000U, AccessType::Read);
    CHECK(result.ok);
    CHECK(result.permissions.read);
    CHECK(!result.permissions.write);

    PageTableBuilder stage1(memory, kGeoA.s1_root, 0U, false);
    CHECK(stage1.map_page(0x1000U, kGeoA.data_ipa, true, false, true));
    smmu.invalidate_all();
    result = smmu.translate(0x10U, 0x1000U, AccessType::Write);
    CHECK(!result.ok);
    CHECK(result.event.type == EventType::F_PERMISSION);
    CHECK(!result.event.s2);
    CHECK(result.event.cls == FaultClass::IN);

    CHECK(build_nested_context(memory, smmu, 0x11U, 0x111U, 0x99U, kGeoC));
    std::uint64_t leaf = 0;
    const std::uint64_t leaf_address = kGeoC.s1_root + 3U * kPageSize + 8U;
    CHECK(memory.read64(leaf_address, leaf));
    CHECK(memory.write64(leaf_address, leaf | (1ULL << 6U)));
    smmu.invalidate_all();
    result = smmu.translate(0x11U, 0x1000U, AccessType::Read, true);
    CHECK(!result.ok);
    CHECK(result.event.type == EventType::F_PERMISSION);
    CHECK(!result.event.s2);
    result = smmu.translate(0x11U, 0x1000U, AccessType::Read, false);
    CHECK(result.ok);
    CHECK(result.pa == kGeoC.data_pa);
}

void test_nested_stage1_table_stage2_faults() {
    {
        FlatMemory memory(32U * 1024U * 1024U);
        Smmu smmu(memory, linear_config());
        NestedOptions options{};
        options.fault_table_index = 2;
        CHECK(build_nested_context(memory, smmu, 0x20U, 0x201U, 0x66U, kGeoA,
                                   options));
        const auto result = smmu.translate(0x20U, 0x1000U);
        CHECK(!result.ok);
        CHECK(result.event.type == EventType::F_TRANSLATION);
        CHECK(result.event.s2);
        CHECK(result.event.cls == FaultClass::TT);
        CHECK(result.event.ipa_valid);
        CHECK(result.event.addr == kGeoA.s1_root + 2U * kPageSize);
        Event recorded{};
        CHECK(smmu.event_queue().pop(recorded));
        CHECK(recorded.type == EventType::F_TRANSLATION);
        CHECK(recorded.s2);
        CHECK(recorded.cls == FaultClass::TT);
    }
    {
        FlatMemory memory(32U * 1024U * 1024U);
        Smmu smmu(memory, linear_config());
        NestedOptions options{};
        options.s1_tables_read = false;
        CHECK(build_nested_context(memory, smmu, 0x21U, 0x211U, 0x67U, kGeoA,
                                   options));
        const auto result = smmu.translate(0x21U, 0x1000U);
        CHECK(!result.ok);
        CHECK(result.event.type == EventType::F_PERMISSION);
        CHECK(result.event.s2);
        CHECK(result.event.cls == FaultClass::TT);
    }
    {
        FlatMemory memory(32U * 1024U * 1024U);
        Smmu smmu(memory, linear_config());
        NestedOptions options{};
        options.map_cd = false;
        CHECK(build_nested_context(memory, smmu, 0x22U, 0x221U, 0x68U, kGeoA,
                                   options));
        const auto result = smmu.translate(0x22U, 0x1000U);
        CHECK(!result.ok);
        CHECK(result.event.type == EventType::F_TRANSLATION);
        CHECK(result.event.s2);
        CHECK(result.event.cls == FaultClass::CD);
    }
    {
        FlatMemory memory(32U * 1024U * 1024U);
        Smmu smmu(memory, linear_config());
        NestedOptions options{};
        options.map_final = false;
        CHECK(build_nested_context(memory, smmu, 0x23U, 0x231U, 0x69U, kGeoA,
                                   options));
        const auto result = smmu.translate(0x23U, 0x1000U);
        CHECK(!result.ok);
        CHECK(result.event.type == EventType::F_TRANSLATION);
        CHECK(result.event.s2);
        CHECK(result.event.cls == FaultClass::IN);
        CHECK(result.event.ipa_valid);
        CHECK(result.event.addr == kGeoA.data_ipa);
    }
}

void test_tlb_vmid_asid_isolation() {
    FlatMemory memory(32U * 1024U * 1024U);
    Smmu smmu(memory, linear_config());
    CHECK(build_nested_context(memory, smmu, 0x30U, 0x301U, 0x77U, kGeoA));
    CHECK(build_nested_context(memory, smmu, 0x31U, 0x302U, 0x77U, kGeoB));

    auto first = smmu.translate(0x30U, 0x1000U);
    auto second = smmu.translate(0x31U, 0x1000U);
    CHECK(first.ok);
    CHECK(second.ok);
    CHECK(first.pa == kGeoA.data_pa);
    CHECK(second.pa == kGeoB.data_pa);
    CHECK(!first.tlb_hit);
    CHECK(!second.tlb_hit);

    auto first_again = smmu.translate(0x30U, 0x1000U);
    auto second_again = smmu.translate(0x31U, 0x1000U);
    CHECK(first_again.tlb_hit);
    CHECK(second_again.tlb_hit);
    CHECK(first_again.pa == kGeoA.data_pa);
    CHECK(second_again.pa == kGeoB.data_pa);
    CHECK(smmu.tlb().size() == 2U);

    const TlbKey key_a{0x30U, 0x301U, 0x77U, 0x1000U};
    const TlbKey key_b{0x31U, 0x302U, 0x77U, 0x1000U};
    CHECK(smmu.tlb().contains(key_a));
    CHECK(smmu.tlb().contains(key_b));
    smmu.invalidate_nh_asid(0x301U, 0x77U);
    CHECK(!smmu.tlb().contains(key_a));
    CHECK(smmu.tlb().contains(key_b));

    Tlb direct{};
    const TlbKey same_stream_a{7U, 1U, 9U, 0x1000U};
    const TlbKey same_stream_b{7U, 2U, 9U, 0x1000U};
    TlbEntry entry_a{};
    entry_a.pa = 0xAAA000U;
    entry_a.effective = Permissions::all();
    TlbEntry entry_b{};
    entry_b.pa = 0xBBB000U;
    entry_b.effective = Permissions::all();
    direct.insert(same_stream_a, entry_a);
    direct.insert(same_stream_b, entry_b);
    TlbEntry observed{};
    CHECK(direct.lookup(same_stream_a, observed));
    CHECK(observed.pa == 0xAAA000U);
    CHECK(direct.lookup(same_stream_b, observed));
    CHECK(observed.pa == 0xBBB000U);
    CHECK(direct.invalidate_nh_asid(1U, 9U) == 1U);
    CHECK(!direct.contains(same_stream_a));
    CHECK(direct.contains(same_stream_b));
}

void test_cmdq_sync_barrier_and_cfgi() {
    FlatMemory memory(32U * 1024U * 1024U);
    Smmu smmu(memory, linear_config(4U));
    CHECK(build_nested_context(memory, smmu, 0x40U, 0x401U, 0x88U, kGeoA));
    CHECK(build_nested_context(memory, smmu, 0x41U, 0x402U, 0x88U, kGeoB));

    auto old_a = smmu.translate(0x40U, 0x1000U);
    auto old_b = smmu.translate(0x41U, 0x1000U);
    CHECK(old_a.ok);
    CHECK(old_b.ok);

    PageTableBuilder stage2(memory, kGeoA.s2_root, 0U, true);
    CHECK(stage2.map_page(0x220000U, 0x520000U, true, true, true));
    PageTableBuilder stage1(memory, kGeoA.s1_root, 0U, false);
    CHECK(stage1.map_page(0x1000U, 0x220000U, true, true, true));

    auto stale = smmu.translate(0x40U, 0x1000U);
    CHECK(stale.tlb_hit);
    CHECK(stale.pa == kGeoA.data_pa);

    CHECK(smmu.submit_command(Command::tlbi_nh_asid(0x401U, 0x88U)));
    auto processed = smmu.process_commands();
    CHECK(!processed.error);
    CHECK(processed.processed == 1U);
    CHECK(smmu.pending_invalidations() == 1U);
    auto still_stale = smmu.translate(0x40U, 0x1000U);
    CHECK(still_stale.tlb_hit);
    CHECK(still_stale.pa == kGeoA.data_pa);

    CHECK(smmu.submit_command(Command::sync()));
    processed = smmu.process_commands();
    CHECK(!processed.error);
    CHECK(smmu.pending_invalidations() == 0U);
    CHECK(smmu.sync_count() == 1U);

    auto refreshed = smmu.translate(0x40U, 0x1000U);
    CHECK(refreshed.ok);
    CHECK(!refreshed.tlb_hit);
    CHECK(refreshed.pa == 0x520000U);
    auto other_vmid = smmu.translate(0x41U, 0x1000U);
    CHECK(other_vmid.tlb_hit);
    CHECK(other_vmid.pa == kGeoB.data_pa);

    CHECK(smmu.submit_command(Command::cfgi_ste(0x40U)));
    CHECK(smmu.submit_command(Command::sync()));
    processed = smmu.process_commands();
    CHECK(!processed.error);
    CHECK(processed.processed == 2U);
    CHECK(smmu.sync_count() == 2U);
    auto a_after_cfgi_ste = smmu.translate(0x40U, 0x1000U);
    CHECK(a_after_cfgi_ste.ok);
    CHECK(!a_after_cfgi_ste.tlb_hit);
    CHECK(a_after_cfgi_ste.pa == 0x520000U);

    CHECK(smmu.submit_command(Command::cfgi_cd(0x41U, 0U)));
    CHECK(smmu.submit_command(Command::sync()));
    processed = smmu.process_commands();
    CHECK(!processed.error);
    CHECK(smmu.sync_count() == 3U);
    auto after_cfgi_cd = smmu.translate(0x41U, 0x1000U);
    CHECK(after_cfgi_cd.ok);
    CHECK(!after_cfgi_cd.tlb_hit);
    CHECK(after_cfgi_cd.pa == kGeoB.data_pa);
    auto a_after_cfgi_cd = smmu.translate(0x40U, 0x1000U);
    CHECK(a_after_cfgi_cd.tlb_hit);
    CHECK(a_after_cfgi_cd.pa == 0x520000U);

    CHECK(smmu.submit_command(Command::tlbi_s12_vmall(0x402U)));
    CHECK(smmu.submit_command(Command::sync()));
    processed = smmu.process_commands();
    CHECK(!processed.error);
    CHECK(smmu.sync_count() == 4U);
    auto after_vmall = smmu.translate(0x41U, 0x1000U);
    CHECK(after_vmall.ok);
    CHECK(!after_vmall.tlb_hit);
    CHECK(after_vmall.pa == kGeoB.data_pa);
    auto a_after_vmall = smmu.translate(0x40U, 0x1000U);
    CHECK(a_after_vmall.tlb_hit);
    CHECK(a_after_vmall.pa == 0x520000U);

    for (int i = 0; i < 4; ++i) {
        CHECK(smmu.submit_command(Command::sync()));
        processed = smmu.process_commands();
        CHECK(!processed.error);
        CHECK(processed.processed == 1U);
    }
    CHECK(smmu.command_queue().prod().wrap);
    CHECK(smmu.command_queue().cons().wrap);
    CHECK(smmu.command_queue().empty());
}

void test_cmdq_illegal_command() {
    FlatMemory memory(16U * 1024U * 1024U);
    Smmu smmu(memory, linear_config(4U));

    Command bad{};
    bad.opcode = static_cast<smmuv3::CmdOpcode>(0x7EU);
    CHECK(smmu.submit_command(bad));
    const auto result = smmu.process_commands();
    CHECK(result.error);
    CHECK(result.paused);
    CHECK(smmu.command_queue().cons_err());
    CHECK(smmu.command_queue().paused());
    CHECK(!smmu.command_queue().empty());

    Event event{};
    CHECK(smmu.event_queue().pop(event));
    CHECK(event.type == EventType::C_BAD_CMDQ);
    CHECK(event.reason == EventReason::IllegalCommand);
}

void test_eventq_records_translation_faults() {
    FlatMemory memory(16U * 1024U * 1024U);
    SmmuConfig config = linear_config();
    config.eventq_base = 0x100000U;
    config.eventq_entries = 16U;
    Smmu smmu(memory, config);

    const auto result = smmu.translate(0x55U, 0x1000U);
    CHECK(!result.ok);
    CHECK(result.event.type == EventType::C_BAD_STE);
    CHECK(smmu.event_queue().uses_memory());

    Event event{};
    CHECK(smmu.event_queue().pop(event));
    CHECK(event.type == EventType::C_BAD_STE);
    CHECK(event.stream_id == 0x55U);

    Event direct{};
    direct.type = EventType::F_TRANSLATION;
    direct.reason = EventReason::InvalidDescriptor;
    direct.cls = FaultClass::TT;
    direct.s2 = true;
    direct.ipa_valid = true;
    direct.stream_id = 0x1234U;
    direct.vmid = 0xBEEFU;
    direct.addr = 0xCAFE0000U;
    direct.va = 0xFEED0000U;
    CHECK(smmu.event_queue().push(direct));
    CHECK(smmu.event_queue().pop(event));
    CHECK(event.type == EventType::F_TRANSLATION);
    CHECK(event.cls == FaultClass::TT);
    CHECK(event.s2);
    CHECK(event.ipa_valid);
    CHECK(event.stream_id == 0x1234U);
    CHECK(event.vmid == 0xBEEFU);
    CHECK(event.addr == 0xCAFE0000U);
    CHECK(event.va == 0xFEED0000U);
}

void test_16k_and_64k_granules() {
    FlatMemory memory(32U * 1024U * 1024U);
    Smmu smmu(memory, linear_config());

    PageTableBuilder stage1_16k(memory, 0x100000U, 0x104000U, false,
                                Granule::G16K);
    CHECK(stage1_16k.map_page(0x1000U, 0x500000U, true, true, true));
    ContextDescriptor cd16 = make_cd(0x91U, 0x100000U);
    cd16.tg0 = Granule::G16K;
    CHECK(write_cd(memory, 0x600000U, cd16));
    StreamTableEntry ste16{};
    ste16.valid = true;
    ste16.config = SteConfig::Stage1Only;
    ste16.s1_granule = Granule::G16K;
    ste16.vmid = 0x501U;
    ste16.cd_table = 0x600000U;
    CHECK(write_ste(memory, kStreamTableBase + 0x50U * 64U, ste16));
    auto result = smmu.translate(0x50U, 0x1000U);
    CHECK(result.ok);
    CHECK(result.pa == 0x501000U);

    PageTableBuilder stage1_64k(memory, 0x200000U, 0x210000U, false,
                                Granule::G64K);
    CHECK(stage1_64k.map_page(0x1000U, 0x520000U, true, true, true));
    ContextDescriptor cd64 = make_cd(0x92U, 0x200000U);
    cd64.tg0 = Granule::G64K;
    CHECK(write_cd(memory, 0x610000U, cd64));
    StreamTableEntry ste64{};
    ste64.valid = true;
    ste64.config = SteConfig::Stage1Only;
    ste64.s1_granule = Granule::G64K;
    ste64.vmid = 0x502U;
    ste64.cd_table = 0x610000U;
    CHECK(write_ste(memory, kStreamTableBase + 0x51U * 64U, ste64));
    result = smmu.translate(0x51U, 0x1000U);
    CHECK(result.ok);
    CHECK(result.pa == 0x521000U);
}

void test_ste_cd_roundtrip_and_invalid_config() {
    StreamTableEntry ste{};
    ste.valid = true;
    ste.config = SteConfig::Nested;
    ste.s1_granule = Granule::G16K;
    ste.s1cdmax = 7U;
    ste.vmid = 0xBEEFU;
    ste.cd_table = 0x12340000U;
    ste.s2 = make_s2(0x56780000U);
    ste.s2.granule = Granule::G64K;
    ste.s2.t0sz = 20U;
    std::array<std::uint8_t, smmuv3::kSteBytes> raw{};
    CHECK(smmuv3::encode_ste(ste, raw.data()));
    StreamTableEntry decoded{};
    Event event{};
    CHECK(smmuv3::decode_ste(raw.data(), decoded, event));
    CHECK(decoded.valid);
    CHECK(decoded.config == SteConfig::Nested);
    CHECK(decoded.s1_granule == Granule::G16K);
    CHECK(decoded.s1cdmax == 7U);
    CHECK(decoded.vmid == 0xBEEFU);
    CHECK(decoded.cd_table == 0x12340000U);
    CHECK(decoded.s2.ttb == 0x56780000U);
    CHECK(decoded.s2.granule == Granule::G64K);
    CHECK(decoded.s2.t0sz == 20U);

    std::uint64_t word0 = smmuv3::detail::load_le64(raw.data());
    word0 &= ~(0x7ULL << 1U);
    word0 |= 0x1ULL << 1U;
    smmuv3::detail::store_le64(raw.data(), word0);
    CHECK(!smmuv3::decode_ste(raw.data(), decoded, event));
    CHECK(event.type == EventType::C_BAD_STE);

    ContextDescriptor cd{};
    cd.valid = true;
    cd.asid = 0xCAFEU;
    cd.ttbr0 = 0x100000U;
    cd.ttbr1 = 0x200000U;
    cd.t0sz = 16U;
    cd.t1sz = 24U;
    cd.tg0 = Granule::G4K;
    cd.tg1 = Granule::G16K;
    cd.epd0 = false;
    cd.epd1 = true;
    std::array<std::uint8_t, smmuv3::kCdBytes> cd_raw{};
    CHECK(smmuv3::encode_cd(cd, cd_raw.data()));
    ContextDescriptor cd_out{};
    CHECK(smmuv3::decode_cd(cd_raw.data(), cd_out, event));
    CHECK(cd_out.asid == 0xCAFEU);
    CHECK(cd_out.ttbr0 == 0x100000U);
    CHECK(cd_out.ttbr1 == 0x200000U);
    CHECK(cd_out.t0sz == 16U);
    CHECK(cd_out.t1sz == 24U);
    CHECK(cd_out.epd1);
}

} // namespace

int main() {
    test_l1std_span_validation();
    test_config_routing_modes();
    test_nested_translation_and_permission_intersection();
    test_nested_stage1_table_stage2_faults();
    test_tlb_vmid_asid_isolation();
    test_cmdq_sync_barrier_and_cfgi();
    test_cmdq_illegal_command();
    test_eventq_records_translation_faults();
    test_16k_and_64k_granules();
    test_ste_cd_roundtrip_and_invalid_config();

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "all smmuv3 tests passed\n";
    return 0;
}
