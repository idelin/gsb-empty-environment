#include "vtd/sva_checker.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using vtd::Bdf;
using vtd::DiagnosticCode;
using vtd::HpaRange;
using vtd::Pasid;
using vtd::PhysAddr;
using vtd::Report;

constexpr PhysAddr kRootTable = 0x00100000ull;
constexpr PhysAddr kContextTable = 0x00101000ull;
constexpr PhysAddr kUpperContextTable = 0x00102000ull;
constexpr PhysAddr kPasidDirectory = 0x00110000ull;
constexpr PhysAddr kPasidTable = 0x00130000ull;
constexpr PhysAddr kFirstAllocatedTable = 0x00200000ull;
constexpr std::uint64_t kRead = 1ull << 0u;
constexpr std::uint64_t kWrite = 1ull << 1u;
constexpr std::uint64_t kRw = kRead | kWrite;
constexpr std::uint64_t kSuperPage = 1ull << 7u;

class TestMemory {
public:
    [[nodiscard]] bool read(PhysAddr address, std::uint8_t* destination,
                            std::size_t size) const {
        while (size > 0u) {
            const PhysAddr page = address & ~std::uint64_t{4095u};
            const std::size_t offset =
                static_cast<std::size_t>(address & std::uint64_t{4095u});
            const std::size_t count = std::min(size, 4096u - offset);
            const auto iterator = pages_.find(page);
            if (iterator == pages_.end()) {
                std::memset(destination, 0, count);
            } else {
                std::memcpy(destination, iterator->second.data() + offset,
                            count);
            }
            destination += count;
            address += static_cast<PhysAddr>(count);
            size -= count;
        }
        return true;
    }

    void write_bytes(PhysAddr address, const void* source, std::size_t size) {
        const auto* bytes = static_cast<const std::uint8_t*>(source);
        while (size > 0u) {
            const PhysAddr page = address & ~std::uint64_t{4095u};
            const std::size_t offset =
                static_cast<std::size_t>(address & std::uint64_t{4095u});
            const std::size_t count = std::min(size, 4096u - offset);
            auto& destination = pages_[page];
            std::memcpy(destination.data() + offset, bytes, count);
            bytes += count;
            address += static_cast<PhysAddr>(count);
            size -= count;
        }
    }

    void write_u64(PhysAddr address, std::uint64_t value) {
        std::array<std::uint8_t, 8> bytes{};
        for (std::size_t index = 0; index < bytes.size(); ++index) {
            bytes[index] =
                static_cast<std::uint8_t>((value >> (index * 8u)) & 0xffu);
        }
        write_bytes(address, bytes.data(), bytes.size());
    }

private:
    std::map<PhysAddr, std::array<std::uint8_t, 4096>> pages_;
};

class Fixture {
public:
    Fixture() {
        config.root_table_base = kRootTable;
        config.host_address_width = 52;
        config.devices.push_back(Bdf(0, 1, 0));
        config.read_memory = [this](PhysAddr address, std::uint8_t* destination,
                                    std::size_t size) {
            return memory.read(address, destination, size);
        };
    }

    void set_root(std::uint8_t bus, std::uint64_t lower,
                  std::uint64_t upper) {
        memory.write_u64(kRootTable + static_cast<PhysAddr>(bus) * 16ull,
                         lower);
        memory.write_u64(kRootTable + static_cast<PhysAddr>(bus) * 16ull + 8ull,
                         upper);
    }

    void set_context(PhysAddr table, Bdf bdf, PhysAddr directory,
                     Pasid rid_pasid, bool pre, std::uint8_t pdts,
                     std::uint64_t extra_low = 0u,
                     std::uint64_t extra_high = 0u) {
        const PhysAddr address =
            table + static_cast<PhysAddr>(bdf.devfn() & 0x7fu) * 32ull;
        const std::uint64_t val0 =
            1ull | (pre ? 0x10ull : 0ull) |
            (static_cast<std::uint64_t>(pdts) << 9u) |
            (directory & ~std::uint64_t{4095u}) | extra_low;
        const std::uint64_t val1 =
            static_cast<std::uint64_t>(rid_pasid) | extra_high;
        memory.write_u64(address, val0);
        memory.write_u64(address + 8ull, val1);
        memory.write_u64(address + 16ull, 0u);
        memory.write_u64(address + 24ull, 0u);
    }

    void set_pde(PhysAddr directory, Pasid pasid, PhysAddr table,
                 std::uint64_t extra = 0u) {
        const PhysAddr address =
            directory + static_cast<PhysAddr>(pasid >> 6u) * 8ull;
        memory.write_u64(address,
                         (table & ~std::uint64_t{4095u}) | 1ull | extra);
    }

    void set_pasid_entry(PhysAddr table, Pasid pasid, PhysAddr slpt,
                         std::uint16_t did, std::uint8_t aw = 2u,
                         std::uint8_t pgtt = 2u,
                         std::uint64_t extra_low = 0u,
                         std::uint64_t extra_high = 0u,
                         std::uint64_t extra_qword2 = 0u) {
        const PhysAddr address =
            table + static_cast<PhysAddr>(pasid & 0x3fu) * 64ull;
        const std::uint64_t val0 =
            1ull | (static_cast<std::uint64_t>(aw) << 2u) |
            (static_cast<std::uint64_t>(pgtt) << 6u) |
            (slpt & ~std::uint64_t{4095u}) | extra_low;
        memory.write_u64(address, val0);
        memory.write_u64(address + 8ull, static_cast<std::uint64_t>(did) |
                                             extra_high);
        memory.write_u64(address + 16ull, extra_qword2);
        for (std::size_t index = 3; index < 8u; ++index) {
            memory.write_u64(address + static_cast<PhysAddr>(index) * 8ull,
                             0u);
        }
    }

    [[nodiscard]] PhysAddr alloc_table() {
        const PhysAddr table = next_table_;
        next_table_ += 4096ull;
        return table;
    }

    void set_entry(PhysAddr table, std::uint64_t index,
                   std::uint64_t value) {
        memory.write_u64(table + index * 8ull, value);
    }

    [[nodiscard]] PhysAddr make_4k_range(PhysAddr hpa, std::uint64_t pages,
                                         int level_count = 4,
                                         std::uint64_t path_permissions = kRw,
                                         std::uint64_t leaf_permissions = kRw) {
        std::vector<PhysAddr> tables;
        tables.reserve(static_cast<std::size_t>(level_count));
        for (int level = 0; level < level_count; ++level) {
            tables.push_back(alloc_table());
        }
        for (int level = level_count; level >= 2; --level) {
            const int shift = 12 + (level - 1) * 9;
            const std::uint64_t index =
                (hpa >> static_cast<unsigned>(shift)) & 0x1ffull;
            const std::size_t table_index =
                static_cast<std::size_t>(level_count - level);
            set_entry(
                tables[table_index], index,
                (tables[table_index + 1u] & ~std::uint64_t{4095u}) |
                    path_permissions);
        }
        for (std::uint64_t page = 0; page < pages; ++page) {
            const PhysAddr page_hpa = hpa + page * 4096ull;
            const std::uint64_t index = (page_hpa >> 12u) & 0x1ffull;
            set_entry(tables.back(), index,
                      (page_hpa & ~std::uint64_t{4095u}) | leaf_permissions);
        }
        return tables.front();
    }

    [[nodiscard]] PhysAddr make_large_page(
        PhysAddr hpa, int leaf_level, int level_count = 4,
        std::uint64_t path_permissions = kRw,
        std::uint64_t leaf_permissions = kRw) {
        std::vector<PhysAddr> tables;
        tables.reserve(static_cast<std::size_t>(level_count));
        for (int level = 0; level < level_count; ++level) {
            tables.push_back(alloc_table());
        }
        for (int level = level_count; level > leaf_level; --level) {
            const int shift = 12 + (level - 1) * 9;
            const std::uint64_t index =
                (hpa >> static_cast<unsigned>(shift)) & 0x1ffull;
            const std::size_t table_index =
                static_cast<std::size_t>(level_count - level);
            set_entry(
                tables[table_index], index,
                (tables[table_index + 1u] & ~std::uint64_t{4095u}) |
                    path_permissions);
        }
        const int leaf_shift = 12 + (leaf_level - 1) * 9;
        const std::uint64_t leaf_index =
            (hpa >> static_cast<unsigned>(leaf_shift)) & 0x1ffull;
        const std::size_t leaf_table_index =
            static_cast<std::size_t>(level_count - leaf_level);
        set_entry(tables[leaf_table_index], leaf_index,
                  (hpa & ~std::uint64_t{4095u}) | leaf_permissions |
                      kSuperPage);
        return tables.front();
    }

    [[nodiscard]] static std::uint8_t pdts_for(Pasid pasid) {
        const std::uint64_t directory_index =
            static_cast<std::uint64_t>(pasid) >> 6u;
        std::uint8_t pdts = 0;
        while ((1ull << (7u + pdts)) <= directory_index) {
            ++pdts;
        }
        return pdts;
    }

    void configure_single_pasid(Bdf bdf, Pasid pasid, PhysAddr slpt,
                                std::uint16_t did = 0x42u) {
        set_root(bdf.bus(), (kContextTable & ~std::uint64_t{4095u}) | 1ull,
                 0ull);
        set_context(kContextTable, bdf, kPasidDirectory, 0u, true,
                    pdts_for(pasid));
        set_pde(kPasidDirectory, pasid, kPasidTable);
        set_pasid_entry(kPasidTable, pasid, slpt, did);
    }

    TestMemory memory;
    vtd::Config config;

private:
    PhysAddr next_table_{kFirstAllocatedTable};
};

bool has_code(const Report& report, DiagnosticCode code) {
    return std::any_of(
        report.diagnostics.begin(), report.diagnostics.end(),
        [code](const vtd::Diagnostic& diagnostic) {
            return diagnostic.code == code;
        });
}

const vtd::PasidMapping* find_mapping(const Report& report, Bdf bdf,
                                      Pasid pasid) {
    const auto iterator =
        std::find_if(report.mappings.begin(), report.mappings.end(),
                     [bdf, pasid](const vtd::PasidMapping& mapping) {
                         return mapping.bdf == bdf && mapping.pasid == pasid;
                     });
    return iterator == report.mappings.end() ? nullptr : &*iterator;
}

int failures = 0;

void check(bool condition, const char* expression, const char* file,
           int line) {
    if (!condition) {
        std::cerr << file << ":" << line << ": check failed: " << expression
                  << "\n";
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

void test_basic_4k_mapping_and_merge() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 3;
    const PhysAddr hpa = 0x01000000ull;
    const PhysAddr slpt = fixture.make_4k_range(hpa, 2u);
    fixture.configure_single_pasid(bdf, pasid, slpt, 0x77u);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(report.ok());
    const auto* mapping = find_mapping(report, bdf, pasid);
    CHECK(mapping != nullptr);
    if (mapping != nullptr) {
        CHECK(mapping->domain_id == 0x77u);
        CHECK(mapping->address_width == 48u);
        CHECK(mapping->pgtt == vtd::Pgtt::second_stage_only);
        CHECK(mapping->ranges.size() == 1u);
        if (mapping->ranges.size() == 1u) {
            CHECK(mapping->ranges[0].start == hpa);
            CHECK(mapping->ranges[0].end == hpa + 0x2000ull);
            CHECK(mapping->ranges[0].readable);
            CHECK(mapping->ranges[0].writable);
        }
    }
}

void test_multilevel_pasid_table() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 0x12345u;
    const PhysAddr hpa = 0x01100000ull;
    const PhysAddr slpt = fixture.make_4k_range(hpa, 1u);
    fixture.configure_single_pasid(bdf, pasid, slpt, 0x55u);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    if (!report.ok()) {
        for (const auto& diagnostic : report.diagnostics) {
            std::cerr << "multilevel: " << vtd::to_string(diagnostic.code)
                      << " @ " << vtd::to_string(diagnostic.bdf) << " "
                      << diagnostic.detail << "\n";
        }
    }
    CHECK(report.ok());
    CHECK(find_mapping(report, bdf, pasid) != nullptr);
}

void test_five_level_second_stage() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 9;
    const PhysAddr hpa = 0x02000000ull;
    const PhysAddr slpt = fixture.make_4k_range(hpa, 1u, 5);
    fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 1ull, 0ull);
    fixture.set_context(kContextTable, bdf, kPasidDirectory, 0u, true,
                        Fixture::pdts_for(pasid));
    fixture.set_pde(kPasidDirectory, pasid, kPasidTable);
    fixture.set_pasid_entry(kPasidTable, pasid, slpt, 0x10u, 3u);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(report.ok());
    const auto* mapping = find_mapping(report, bdf, pasid);
    CHECK(mapping != nullptr);
    if (mapping != nullptr) {
        CHECK(mapping->address_width == 57u);
        CHECK(mapping->ranges.size() == 1u);
    }
}

void test_two_mib_superpage() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 10;
    const PhysAddr hpa = 0x08000000ull;
    const PhysAddr slpt = fixture.make_large_page(hpa, 2);
    fixture.configure_single_pasid(bdf, pasid, slpt, 0x15u);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(report.ok());
    const auto* mapping = find_mapping(report, bdf, pasid);
    CHECK(mapping != nullptr);
    if (mapping != nullptr && mapping->ranges.size() == 1u) {
        CHECK(mapping->ranges[0].start == hpa);
        CHECK(mapping->ranges[0].end == hpa + 0x200000ull);
    }
}

void test_upper_context_table_half() {
    Fixture fixture;
    const Bdf bdf(0, 16, 0);
    const Pasid pasid = 1;
    const PhysAddr hpa = 0x03000000ull;
    const PhysAddr slpt = fixture.make_4k_range(hpa, 1u);
    fixture.set_root(
        0, 0ull,
        (kUpperContextTable & ~std::uint64_t{4095u}) | 1ull);
    fixture.set_context(kUpperContextTable, bdf, kPasidDirectory, 0u, true,
                        Fixture::pdts_for(pasid));
    fixture.set_pde(kPasidDirectory, pasid, kPasidTable);
    fixture.set_pasid_entry(kPasidTable, pasid, slpt, 0x20u);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(report.ok());
    CHECK(find_mapping(report, bdf, pasid) != nullptr);
}

void test_pgtt_passthrough_is_rejected() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 7;
    fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 1ull, 0ull);
    fixture.set_context(kContextTable, bdf, kPasidDirectory, 0u, true,
                        Fixture::pdts_for(pasid));
    fixture.set_pde(kPasidDirectory, pasid, kPasidTable);
    fixture.set_pasid_entry(kPasidTable, pasid, 0u, 0x33u, 2u, 4u);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(!report.ok());
    CHECK(has_code(report, DiagnosticCode::pgtt_pass_through_forbidden));
    CHECK(find_mapping(report, bdf, pasid) == nullptr);
}

void test_domain_id_alias_across_tenants() {
    Fixture fixture;
    const Bdf first(0, 1, 0);
    const Bdf second(0, 2, 0);
    const Pasid pasid = 1;
    const PhysAddr first_slpt = fixture.make_4k_range(0x04000000ull, 1u);
    const PhysAddr second_slpt = fixture.make_4k_range(0x05000000ull, 1u);

    fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 1ull, 0ull);
    fixture.set_context(kContextTable, first, kPasidDirectory, 0u, true,
                        Fixture::pdts_for(pasid));
    fixture.set_context(kContextTable, second, 0x00140000ull, 0u, true,
                        Fixture::pdts_for(pasid));
    fixture.set_pde(kPasidDirectory, pasid, kPasidTable);
    fixture.set_pasid_entry(kPasidTable, pasid, first_slpt, 0x99u);
    fixture.set_pde(0x00140000ull, pasid, 0x00150000ull);
    fixture.set_pasid_entry(0x00150000ull, pasid, second_slpt, 0x99u);

    fixture.config.devices = {first, second};
    fixture.config.device_tenants = {
        vtd::DeviceTenant{first, 1u}, vtd::DeviceTenant{second, 2u}};
    fixture.config.owned_regions = {
        vtd::MemoryRegion{0x04000000ull, 0x04001000ull, 1u, true, true},
        vtd::MemoryRegion{0x05000000ull, 0x05001000ull, 2u, true, true}};

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate();
    CHECK(!report.ok());
    CHECK(has_code(report, DiagnosticCode::domain_id_conflict));
}

void test_sub_pasid_domain_alias() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid first_pasid = 1;
    const Pasid second_pasid = 2;
    const PhysAddr first_slpt = fixture.make_4k_range(0x04100000ull, 1u);
    const PhysAddr second_slpt = fixture.make_4k_range(0x05100000ull, 1u);
    fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 1ull, 0ull);
    fixture.set_context(kContextTable, bdf, kPasidDirectory, 0u, true,
                        Fixture::pdts_for(second_pasid));
    fixture.set_pde(kPasidDirectory, first_pasid, kPasidTable);
    fixture.set_pasid_entry(kPasidTable, first_pasid, first_slpt, 0xa5u);
    fixture.set_pasid_entry(kPasidTable, second_pasid, second_slpt, 0xa5u);

    fixture.config.pasid_tenants = {
        vtd::PasidTenant{bdf, first_pasid, 1u},
        vtd::PasidTenant{bdf, second_pasid, 2u}};
    fixture.config.owned_regions = {
        vtd::MemoryRegion{0x04100000ull, 0x04101000ull, 1u, true, true},
        vtd::MemoryRegion{0x05100000ull, 0x05101000ull, 2u, true, true}};

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(!report.ok());
    CHECK(has_code(report, DiagnosticCode::domain_id_conflict));
}

void test_one_gib_superpage_crosses_tenant_boundary() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 11;
    const PhysAddr hpa = 0x40000000ull;
    const PhysAddr slpt = fixture.make_large_page(hpa, 3);
    fixture.configure_single_pasid(bdf, pasid, slpt, 0x44u);
    fixture.config.device_tenants = {vtd::DeviceTenant{bdf, 1u}};
    fixture.config.owned_regions = {
        vtd::MemoryRegion{0x40000000ull, 0x50000000ull, 1u, true, true},
        vtd::MemoryRegion{0x50000000ull, 0x80000000ull, 2u, true, true}};

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(!report.ok());
    CHECK(has_code(report, DiagnosticCode::tenant_permission_violation));
    const auto* mapping = find_mapping(report, bdf, pasid);
    CHECK(mapping != nullptr);
    if (mapping != nullptr) {
        CHECK(mapping->ranges.size() == 1u);
        if (mapping->ranges.size() == 1u) {
            CHECK(mapping->ranges[0].start == hpa);
            CHECK(mapping->ranges[0].end == hpa + 0x40000000ull);
        }
    }
}

void test_superpage_host_reserved_overlap() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 12;
    const PhysAddr hpa = 0x80000000ull;
    const PhysAddr slpt = fixture.make_large_page(hpa, 3);
    fixture.configure_single_pasid(bdf, pasid, slpt, 0x45u);
    fixture.config.reserved_regions = {
        vtd::PhysRange{0x90000000ull, 0x90001000ull}};

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(!report.ok());
    CHECK(has_code(report, DiagnosticCode::host_reserved_overlap));
}

void test_write_permission_exceeds_tenant_region() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 13;
    const PhysAddr hpa = 0x0a000000ull;
    const PhysAddr slpt = fixture.make_4k_range(hpa, 1u);
    fixture.configure_single_pasid(bdf, pasid, slpt);
    fixture.config.device_tenants = {vtd::DeviceTenant{bdf, 1u}};
    fixture.config.owned_regions = {
        vtd::MemoryRegion{hpa, hpa + 0x1000ull, 1u, true, false}};

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(!report.ok());
    CHECK(has_code(report, DiagnosticCode::tenant_permission_violation));
}

void test_reserved_bits_and_snoop_tm() {
    {
        Fixture fixture;
        const Bdf bdf(0, 1, 0);
        const Pasid pasid = 1;
        const PhysAddr slpt = fixture.make_4k_range(0x06000000ull, 1u);
        fixture.configure_single_pasid(bdf, pasid, slpt);
        fixture.set_pasid_entry(kPasidTable, pasid, slpt, 0x42u, 2u, 2u,
                                1ull << 5u);
        vtd::Validator validator(fixture.config);
        const Report report = validator.validate_device(bdf);
        CHECK(!report.ok());
        CHECK(has_code(report, DiagnosticCode::pasid_entry_reserved_bits));
    }
    {
        Fixture fixture;
        const Bdf bdf(0, 1, 0);
        const Pasid pasid = 2;
        const PhysAddr slpt = fixture.make_4k_range(0x06100000ull, 1u);
        fixture.configure_single_pasid(bdf, pasid, slpt);
        fixture.set_pasid_entry(kPasidTable, pasid, slpt, 0x42u, 2u, 2u, 0u,
                                1ull << 24u);
        vtd::Validator validator(fixture.config);
        const Report report = validator.validate_device(bdf);
        CHECK(!report.ok());
        CHECK(has_code(report, DiagnosticCode::pasid_entry_reserved_bits));
    }
    {
        Fixture fixture;
        const Bdf bdf(0, 1, 0);
        const Pasid pasid = 3;
        const PhysAddr hpa = 0x06200000ull;
        const PhysAddr l4 = fixture.alloc_table();
        const PhysAddr l3 = fixture.alloc_table();
        const PhysAddr leaf_table = fixture.alloc_table();
        fixture.set_entry(l4, (hpa >> 39u) & 0x1ffull,
                          (l3 & ~std::uint64_t{4095u}) | kRw);
        fixture.set_entry(l3, (hpa >> 30u) & 0x1ffull,
                          (leaf_table & ~std::uint64_t{4095u}) | kRw);
        fixture.set_entry(leaf_table, (hpa >> 21u) & 0x1ffull,
                          hpa | kRw | kSuperPage | (1ull << 62u));
        fixture.configure_single_pasid(bdf, pasid, l4);
        vtd::Validator validator(fixture.config);
        const Report report = validator.validate_device(bdf);
        CHECK(!report.ok());
        CHECK(has_code(report, DiagnosticCode::second_level_transient_mapping));
    }
}

void test_snoop_bit_is_rejected() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 5;
    const PhysAddr hpa = 0x06500000ull;
    const PhysAddr l4 = fixture.alloc_table();
    const PhysAddr l3 = fixture.alloc_table();
    const PhysAddr l2 = fixture.alloc_table();
    const PhysAddr l1 = fixture.alloc_table();
    fixture.set_entry(l4, (hpa >> 39u) & 0x1ffull,
                      (l3 & ~std::uint64_t{4095u}) | kRw);
    fixture.set_entry(l3, (hpa >> 30u) & 0x1ffull,
                      (l2 & ~std::uint64_t{4095u}) | kRw);
    fixture.set_entry(l2, (hpa >> 21u) & 0x1ffull,
                      (l1 & ~std::uint64_t{4095u}) | kRw);
    fixture.set_entry(l1, (hpa >> 12u) & 0x1ffull,
                      (hpa & ~std::uint64_t{4095u}) | kRw | (1ull << 11u));
    fixture.configure_single_pasid(bdf, pasid, l4);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(!report.ok());
    CHECK(has_code(report, DiagnosticCode::second_level_snoop_disallowed));
}

void test_page_table_cycle() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 6;
    const PhysAddr loop_table = fixture.alloc_table();
    fixture.set_entry(loop_table, 0u,
                      (loop_table & ~std::uint64_t{4095u}) | kRw);
    fixture.configure_single_pasid(bdf, pasid, loop_table);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(!report.ok());
    CHECK(has_code(report, DiagnosticCode::page_table_cycle));
    const auto* mapping = find_mapping(report, bdf, pasid);
    CHECK(mapping != nullptr);
    if (mapping != nullptr) {
        CHECK(mapping->ranges.empty());
    }
}

void test_pre_and_rid_pasid_constraints() {
    {
        Fixture fixture;
        const Bdf bdf(0, 1, 0);
        const Pasid pasid = 1;
        fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 1ull,
                         0ull);
        fixture.set_context(kContextTable, bdf, kPasidDirectory, 0u, false,
                            Fixture::pdts_for(pasid));
        vtd::Validator validator(fixture.config);
        const Report report = validator.validate_device(bdf);
        CHECK(!report.ok());
        CHECK(has_code(report, DiagnosticCode::context_pre_missing));
    }
    {
        Fixture fixture;
        const Bdf bdf(0, 1, 0);
        const Pasid pasid = 2;
        fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 1ull,
                         0ull);
        fixture.set_context(kContextTable, bdf, kPasidDirectory, 9u, true,
                            Fixture::pdts_for(pasid));
        fixture.config.require_rid_pasid = true;
        vtd::Validator validator(fixture.config);
        const Report report = validator.validate_device(bdf);
        CHECK(!report.ok());
        CHECK(has_code(report,
                       DiagnosticCode::context_rid_pasid_entry_missing));
    }
}

void test_pointer_haw_and_alignment_rejections() {
    {
        Fixture fixture;
        const Bdf bdf(0, 1, 0);
        fixture.set_root(
            0,
            (kContextTable & ~std::uint64_t{4095u}) | (1ull << 52u) | 1ull,
            0ull);
        vtd::Validator validator(fixture.config);
        const Report report = validator.validate_device(bdf);
        CHECK(!report.ok());
        CHECK(has_code(report, DiagnosticCode::root_pointer_out_of_range));
    }
    {
        Fixture fixture;
        const Bdf bdf(0, 1, 0);
        fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 0x800ull |
                                1ull,
                         0ull);
        vtd::Validator validator(fixture.config);
        const Report report = validator.validate_device(bdf);
        CHECK(!report.ok());
        CHECK(has_code(report, DiagnosticCode::root_pointer_misaligned));
    }
    {
        Fixture fixture;
        const Bdf bdf(0, 1, 0);
        const Pasid pasid = 1;
        fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 1ull,
                         0ull);
        fixture.set_context(kContextTable, bdf,
                            kPasidDirectory | (1ull << 52u), 0u, true,
                            Fixture::pdts_for(pasid));
        vtd::Validator validator(fixture.config);
        const Report report = validator.validate_device(bdf);
        CHECK(!report.ok());
        CHECK(has_code(report,
                       DiagnosticCode::context_pointer_out_of_range));
    }
}

void test_read_write_path_intersection() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 2;
    const PhysAddr hpa = 0x07000000ull;
    const PhysAddr slpt =
        fixture.make_4k_range(hpa, 1u, 4, kRead, kRw);
    fixture.configure_single_pasid(bdf, pasid, slpt);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(report.ok());
    const auto* mapping = find_mapping(report, bdf, pasid);
    CHECK(mapping != nullptr);
    if (mapping != nullptr && mapping->ranges.size() == 1u) {
        CHECK(mapping->ranges[0].readable);
        CHECK(!mapping->ranges[0].writable);
    }
}

void test_write_without_read_is_rejected() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 3;
    const PhysAddr hpa = 0x07100000ull;
    const PhysAddr slpt =
        fixture.make_4k_range(hpa, 1u, 4, kRw, kWrite);
    fixture.configure_single_pasid(bdf, pasid, slpt);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(!report.ok());
    CHECK(has_code(report, DiagnosticCode::write_without_read));
}

void test_pasid_directory_reserved_bits() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 4;
    const PhysAddr slpt = fixture.make_4k_range(0x07200000ull, 1u);
    fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 1ull, 0ull);
    fixture.set_context(kContextTable, bdf, kPasidDirectory, 0u, true,
                        Fixture::pdts_for(pasid));
    fixture.set_pde(kPasidDirectory, pasid, kPasidTable, 1ull << 2u);
    fixture.set_pasid_entry(kPasidTable, pasid, slpt, 0x42u);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(!report.ok());
    CHECK(has_code(report,
                   DiagnosticCode::pasid_directory_reserved_bits));
    CHECK(find_mapping(report, bdf, pasid) == nullptr);
}

void test_context_reserved_bits() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 7;
    const PhysAddr slpt = fixture.make_4k_range(0x07500000ull, 1u);
    fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 1ull, 0ull);
    fixture.set_context(kContextTable, bdf, kPasidDirectory, 0u, true,
                        Fixture::pdts_for(pasid), 1ull << 5u);
    fixture.set_pde(kPasidDirectory, pasid, kPasidTable);
    fixture.set_pasid_entry(kPasidTable, pasid, slpt, 0x42u);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(!report.ok());
    CHECK(has_code(report, DiagnosticCode::context_reserved_bits));
    CHECK(find_mapping(report, bdf, pasid) == nullptr);
}

void test_aw_mismatch_is_rejected() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid pasid = 5;
    const PhysAddr slpt = fixture.make_4k_range(0x07300000ull, 1u);
    fixture.configure_single_pasid(bdf, pasid, slpt);
    fixture.set_pasid_entry(kPasidTable, pasid, slpt, 0x42u, 1u);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_device(bdf);
    CHECK(!report.ok());
    CHECK(has_code(report, DiagnosticCode::address_width_invalid));
}

void test_targeted_pasid_validation() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    const Pasid wanted = 0x2345u;
    const PhysAddr slpt = fixture.make_4k_range(0x07400000ull, 1u);
    fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 1ull, 0ull);
    fixture.set_context(kContextTable, bdf, kPasidDirectory, 0u, true,
                        Fixture::pdts_for(wanted));
    fixture.set_pde(kPasidDirectory, wanted, kPasidTable);
    fixture.set_pasid_entry(kPasidTable, wanted, slpt, 0x42u);

    vtd::Validator validator(fixture.config);
    const Report report = validator.validate_pasid(bdf, wanted);
    CHECK(report.ok());
    CHECK(report.mappings.size() == 1u);
    CHECK(find_mapping(report, bdf, wanted) != nullptr);
}

void test_diagnostics_are_deterministic() {
    Fixture fixture;
    const Bdf bdf(0, 1, 0);
    fixture.set_root(0, (kContextTable & ~std::uint64_t{4095u}) | 0x800ull |
                            1ull,
                     0ull);
    vtd::Validator validator(fixture.config);
    const Report first = validator.validate_device(bdf);
    const Report second = validator.validate_device(bdf);
    CHECK(first.diagnostics.size() == second.diagnostics.size());
    if (first.diagnostics.size() == second.diagnostics.size()) {
        for (std::size_t index = 0; index < first.diagnostics.size(); ++index) {
            CHECK(first.diagnostics[index].code ==
                  second.diagnostics[index].code);
            CHECK(first.diagnostics[index].bdf ==
                  second.diagnostics[index].bdf);
            CHECK(first.diagnostics[index].address ==
                  second.diagnostics[index].address);
        }
    }
}

}  // namespace

int main() {
    test_basic_4k_mapping_and_merge();
    test_multilevel_pasid_table();
    test_five_level_second_stage();
    test_two_mib_superpage();
    test_upper_context_table_half();
    test_pgtt_passthrough_is_rejected();
    test_domain_id_alias_across_tenants();
    test_sub_pasid_domain_alias();
    test_one_gib_superpage_crosses_tenant_boundary();
    test_superpage_host_reserved_overlap();
    test_write_permission_exceeds_tenant_region();
    test_reserved_bits_and_snoop_tm();
    test_snoop_bit_is_rejected();
    test_page_table_cycle();
    test_pre_and_rid_pasid_constraints();
    test_pointer_haw_and_alignment_rejections();
    test_read_write_path_intersection();
    test_write_without_read_is_rejected();
    test_pasid_directory_reserved_bits();
    test_context_reserved_bits();
    test_aw_mismatch_is_rejected();
    test_targeted_pasid_validation();
    test_diagnostics_are_deterministic();

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "all vtd_sva_checker tests passed\n";
    return 0;
}
