#include "vtd_static_verify.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::uint64_t kHostBase = 0x01000000ULL;
constexpr std::uint64_t kContextBase = kHostBase + 0x1000ULL;
constexpr std::uint64_t kPasidDirectoryBase = kHostBase + 0x2000ULL;
constexpr std::uint64_t kPasidTableBase = kHostBase + 0x3000ULL;
constexpr std::uint64_t kFirstHostTable = kHostBase + 0x4000ULL;
constexpr std::uint64_t kGuestBase = 0x40000000ULL;
constexpr std::uint64_t kGpaToHpaOffset = 0x40000000ULL;
constexpr std::uint64_t kTargetVmId = 7U;
constexpr std::uint64_t kSlpteRead = 1U;
constexpr std::uint64_t kSlpteWrite = 2U;
constexpr std::uint64_t kSlpteLargePage = 0x80U;
constexpr std::uint64_t kFlpteRead = 1U;
constexpr std::uint64_t kFlpteWrite = 2U;

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& description) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << description << '\n';
    }
}

void put_le64(std::uint8_t* destination, std::uint64_t value) {
    for (std::uint32_t index = 0U; index < 8U; ++index) {
        destination[index] =
            static_cast<std::uint8_t>((value >> (index * 8U)) & 0xFFU);
    }
}

[[nodiscard]] bool has_error(const std::vector<vtd::Diagnostic>& diagnostics,
                             vtd::ErrorCode code) {
    for (const vtd::Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.level == vtd::DiagnosticLevel::Error &&
            diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool has_warning(
    const std::vector<vtd::Diagnostic>& diagnostics, vtd::ErrorCode code) {
    for (const vtd::Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.level == vtd::DiagnosticLevel::Warning &&
            diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] const vtd::DmaMapping* find_mapping(
    const vtd::VerificationResult& result, std::uint64_t gpa) {
    for (const vtd::DmaMapping& mapping : result.mappings) {
        if (mapping.gpa == gpa) {
            return &mapping;
        }
    }
    return nullptr;
}

class TestMemory final : public vtd::MemoryReader {
public:
    struct Segment {
        std::uint64_t base = 0U;
        std::vector<std::uint8_t> bytes;
    };

    void add_segment(std::uint64_t base, std::size_t size) {
        Segment segment;
        segment.base = base;
        segment.bytes.resize(size, 0U);
        segments_.push_back(std::move(segment));
    }

    [[nodiscard]] bool read(std::uint64_t hpa, void* destination,
                            std::size_t size) const override {
        for (const Segment& segment : segments_) {
            if (hpa < segment.base) {
                continue;
            }
            const std::uint64_t offset = hpa - segment.base;
            if (offset > segment.bytes.size() ||
                size > segment.bytes.size() -
                           static_cast<std::size_t>(offset)) {
                continue;
            }
            std::memcpy(destination,
                        segment.bytes.data() +
                            static_cast<std::size_t>(offset),
                        size);
            return true;
        }
        return false;
    }

    [[nodiscard]] bool write_u64(std::uint64_t hpa, std::uint64_t value) {
        Segment* segment = find_segment(hpa);
        if (segment == nullptr) {
            return false;
        }
        const std::uint64_t offset = hpa - segment->base;
        if (offset > segment->bytes.size() ||
            8U > segment->bytes.size() -
                     static_cast<std::size_t>(offset)) {
            return false;
        }
        put_le64(segment->bytes.data() + static_cast<std::size_t>(offset),
                 value);
        return true;
    }

    void clear_u64(std::uint64_t hpa, std::size_t words) {
        for (std::size_t index = 0U; index < words; ++index) {
            static_cast<void>(write_u64(hpa + index * 8U, 0U));
        }
    }

private:
    [[nodiscard]] Segment* find_segment(std::uint64_t hpa) {
        for (Segment& segment : segments_) {
            if (hpa < segment.base) {
                continue;
            }
            const std::uint64_t offset = hpa - segment.base;
            if (offset < segment.bytes.size()) {
                return &segment;
            }
        }
        return nullptr;
    }

    std::vector<Segment> segments_;
};

class Fixture {
public:
    Fixture() {
        memory.add_segment(kHostBase, 0x20000U);
        memory.add_segment(kGuestBase, 0x400000U);
        static_cast<void>(
            ownership.add_region({kGuestBase, 0x40000000ULL,
                                  vtd::HpaKind::TargetVm, kTargetVmId}));
        config.root_table_hpa = kHostBase;
        config.mgaw = 52U;
        config.target_vm_id = kTargetVmId;
    }

    [[nodiscard]] std::uint64_t allocate_host_page() {
        const std::uint64_t page = host_next_;
        host_next_ += 0x1000U;
        return page;
    }

    [[nodiscard]] std::uint64_t allocate_guest_page() {
        const std::uint64_t page = guest_next_;
        guest_next_ += 0x1000U;
        return page;
    }

    void write_root() {
        static_cast<void>(memory.write_u64(kHostBase, 1U | kContextBase));
        static_cast<void>(memory.write_u64(kHostBase + 8U, 0U));
    }

    void write_root_raw(std::uint64_t word0) {
        static_cast<void>(memory.write_u64(kHostBase, word0));
        static_cast<void>(memory.write_u64(kHostBase + 8U, 0U));
    }

    void write_context(std::uint8_t devfn, std::uint64_t pasid_directory,
                       std::uint8_t pdts, std::uint32_t rid_pasid) {
        const std::uint64_t address =
            kContextBase + static_cast<std::uint64_t>(devfn) * 32U;
        memory.clear_u64(address, 4U);
        const std::uint64_t word0 =
            1U | (std::uint64_t{1} << 2U) |
            (static_cast<std::uint64_t>(pdts) << 9U) | pasid_directory;
        static_cast<void>(memory.write_u64(address, word0));
        static_cast<void>(memory.write_u64(address + 8U, rid_pasid));
    }

    void write_pasid_directory(std::uint32_t pasid,
                               std::uint64_t pasid_table) {
        const std::uint64_t address =
            kPasidDirectoryBase +
            static_cast<std::uint64_t>(pasid >> 6U) * 8U;
        static_cast<void>(memory.write_u64(address, 1U | pasid_table));
    }

    void write_pasid_entry(std::uint32_t pasid, vtd::AddressWidth aw,
                           vtd::TranslationMode mode, std::uint16_t did,
                           std::uint64_t slpt, std::uint64_t flpt) {
        const std::uint64_t address =
            kPasidTableBase + static_cast<std::uint64_t>(pasid) * 64U;
        memory.clear_u64(address, 8U);
        const std::uint64_t aw_bits =
            static_cast<std::uint64_t>(static_cast<std::uint8_t>(aw));
        const std::uint64_t pgtt_bits =
            static_cast<std::uint64_t>(static_cast<std::uint8_t>(mode));
        static_cast<void>(memory.write_u64(
            address, 1U | (aw_bits << 2U) | (pgtt_bits << 6U) | slpt));
        static_cast<void>(memory.write_u64(address + 8U,
                                           static_cast<std::uint64_t>(did)));
        static_cast<void>(memory.write_u64(address + 16U, flpt));
    }

    void setup(std::uint32_t pasid, vtd::AddressWidth aw,
               vtd::TranslationMode mode, std::uint16_t did,
               std::uint64_t slpt, std::uint64_t flpt,
               std::uint8_t pdts = 0U) {
        write_root();
        write_context(0U, kPasidDirectoryBase, pdts, pasid);
        write_pasid_directory(pasid, kPasidTableBase);
        write_pasid_entry(pasid, aw, mode, did, slpt, flpt);
    }

    void enable_peer_context(std::uint8_t devfn) {
        write_context(devfn, kPasidDirectoryBase, 0U, 0U);
    }

    void link_slpt_leaf(std::uint64_t root, std::uint64_t gpa,
                        std::uint64_t hpa, unsigned leaf_level, bool read,
                        bool write, bool large_page, vtd::AddressWidth aw) {
        const unsigned top = aw == vtd::AddressWidth::Bits57 ? 4U : 3U;
        std::uint64_t table = root;
        for (unsigned level = top; level > leaf_level; --level) {
            const std::uint64_t child = allocate_host_page();
            write_slpte(table, level, gpa,
                        child | kSlpteRead | kSlpteWrite);
            table = child;
        }
        std::uint64_t raw = hpa;
        if (read) {
            raw |= kSlpteRead;
        }
        if (write) {
            raw |= kSlpteWrite;
        }
        if (large_page) {
            raw |= kSlpteLargePage;
        }
        write_slpte(table, leaf_level, gpa, raw);
    }

    [[nodiscard]] std::uint64_t build_flpt(std::uint64_t gva,
                                           std::uint64_t leaf_gpa,
                                           bool read, bool write,
                                           unsigned levels) {
        const std::uint64_t root_gpa = allocate_guest_page();
        std::uint64_t table_gpa = root_gpa;
        for (unsigned level = levels - 1U; level > 0U; --level) {
            const std::uint64_t child = allocate_guest_page();
            write_flpte(table_gpa, level, gva,
                        child | kFlpteRead | kFlpteWrite);
            table_gpa = child;
        }
        std::uint64_t leaf = leaf_gpa;
        if (read) {
            leaf |= kFlpteRead;
        }
        if (write) {
            leaf |= kFlpteWrite;
        }
        write_flpte(table_gpa, 0U, gva, leaf);
        return root_gpa;
    }

    TestMemory memory;
    vtd::HpaOwnershipMap ownership;
    vtd::VerificationConfig config;

private:
    [[nodiscard]] static std::uint64_t index_for(std::uint64_t address,
                                                 unsigned level) {
        const unsigned shift = 12U + 9U * level;
        return (address >> shift) & 0x1FFU;
    }

    void write_slpte(std::uint64_t table_hpa, unsigned level,
                     std::uint64_t gpa, std::uint64_t raw) {
        const std::uint64_t address =
            table_hpa + index_for(gpa, level) * 8U;
        static_cast<void>(memory.write_u64(address, raw));
    }

    void write_flpte(std::uint64_t table_gpa, unsigned level,
                     std::uint64_t gva, std::uint64_t raw) {
        const std::uint64_t address =
            table_gpa + kGpaToHpaOffset + index_for(gva, level) * 8U;
        static_cast<void>(memory.write_u64(address, raw));
    }

    std::uint64_t host_next_ = kFirstHostTable;
    std::uint64_t guest_next_ = 0x00200000ULL;
};

void test_parsers_and_reserved_bits() {
    std::array<std::uint8_t, vtd::kRootEntryBytes> root_bytes{};
    put_le64(root_bytes.data(), 1U | 0x00100000ULL);
    put_le64(root_bytes.data() + 8U, 0U);
    const auto root =
        vtd::parse_root_entry(root_bytes.data(), root_bytes.size());
    check(root.ok(), "legal root entry parses");
    check(root.value.present, "root present bit");
    check(root.value.context_table_pointer == 0x00100000ULL,
          "root CTP extraction");

    put_le64(root_bytes.data(), 1U | 0x00100000ULL | 0x2U);
    const auto bad_root =
        vtd::parse_root_entry(root_bytes.data(), root_bytes.size());
    check(!bad_root.ok(), "reserved root bit is rejected");
    check(has_error(bad_root.diagnostics, vtd::ErrorCode::ReservedBitSet),
          "reserved root diagnostic code");

    std::array<std::uint8_t, vtd::kContextEntryBytes> context_bytes{};
    const std::uint64_t context_word0 =
        1U | (std::uint64_t{1} << 2U) |
        (static_cast<std::uint64_t>(2U) << 9U) | 0x00200000ULL;
    put_le64(context_bytes.data(), context_word0);
    put_le64(context_bytes.data() + 8U, 0x12345U);
    const auto context = vtd::parse_context_entry(context_bytes.data(),
                                                  context_bytes.size());
    check(context.ok(), "legal context entry parses");
    check(context.value.dte, "DTE extraction");
    check(context.value.pdts == 2U, "PDTS extraction");
    check(context.value.rid_pasid == 0x12345U, "RID_PASID extraction");
    put_le64(context_bytes.data() + 24U, 1U);
    const auto bad_context = vtd::parse_context_entry(context_bytes.data(),
                                                      context_bytes.size());
    check(!bad_context.ok(), "reserved context upper word is rejected");

    std::array<std::uint8_t, vtd::kPasidDirectoryEntryBytes> pd_bytes{};
    put_le64(pd_bytes.data(), 1U | 0x00300000ULL);
    const auto pd = vtd::parse_pasid_directory_entry(pd_bytes.data(),
                                                    pd_bytes.size());
    check(pd.ok(), "legal PASID directory entry parses");
    put_le64(pd_bytes.data(), 1U | 0x00300000ULL | 0x4U);
    const auto bad_pd = vtd::parse_pasid_directory_entry(pd_bytes.data(),
                                                        pd_bytes.size());
    check(!bad_pd.ok(), "reserved PASID-directory bit is rejected");

    std::array<std::uint8_t, vtd::kPasidTableEntryBytes> pte_bytes{};
    const std::uint64_t pte_word0 =
        1U | (static_cast<std::uint64_t>(
                  static_cast<std::uint8_t>(vtd::AddressWidth::Bits48))
              << 2U) |
        (static_cast<std::uint64_t>(
             static_cast<std::uint8_t>(vtd::TranslationMode::Nested))
         << 6U) |
        0x00400000ULL;
    put_le64(pte_bytes.data(), pte_word0);
    put_le64(pte_bytes.data() + 8U, 0x42U);
    put_le64(pte_bytes.data() + 16U, 0x00500000ULL);
    const auto pte =
        vtd::parse_pasid_table_entry(pte_bytes.data(), pte_bytes.size());
    check(pte.ok(), "legal PASID table entry parses");
    check(pte.value.mode == vtd::TranslationMode::Nested,
          "PGTT nested extraction");
    check(pte.value.address_width == vtd::AddressWidth::Bits48,
          "AW 4-level extraction");
    check(pte.value.did == 0x42U, "DID extraction");
    check(pte.value.slpt_pointer == 0x00400000ULL,
          "SLPTPTR extraction");
    check(pte.value.flpt_pointer == 0x00500000ULL,
          "FLPTPTR extraction");
    put_le64(pte_bytes.data(), pte_word0 | (std::uint64_t{1} << 9U));
    const auto bad_pte =
        vtd::parse_pasid_table_entry(pte_bytes.data(), pte_bytes.size());
    check(!bad_pte.ok(), "reserved PASID table bit is rejected");

    put_le64(pte_bytes.data() + 24U, 1U);
    const auto bad_pte_upper =
        vtd::parse_pasid_table_entry(pte_bytes.data(), pte_bytes.size());
    check(!bad_pte_upper.ok(), "reserved PASID table upper words are rejected");
}

void test_second_level_four_levels() {
    Fixture fixture;
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::SecondLevel, 0x11U, slpt_root, 0U);
    fixture.link_slpt_leaf(slpt_root, 0U, 0x40000000ULL, 2U, true, true,
                           true, vtd::AddressWidth::Bits48);

    const auto result =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(result.passed(), "legal 4-level second-level translation passes");
    check(result.mode == vtd::TranslationMode::SecondLevel,
          "second-level mode reported");
    check(result.mappings.size() == 1U,
          "one second-level DMA mapping is enumerated");
    if (!result.mappings.empty()) {
        check(result.mappings.front().size == 0x40000000ULL,
              "1GB SLPT leaf size");
        check(result.mappings.front().read && result.mappings.front().write,
              "second-level R/W permissions");
        check(result.mappings.front().hpa == 0x40000000ULL,
              "second-level HPA mapping");
    }
}

void test_second_level_five_levels() {
    Fixture fixture;
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits57,
                  vtd::TranslationMode::SecondLevel, 0x21U, slpt_root, 0U);
    fixture.link_slpt_leaf(slpt_root, 0U, 0x40000000ULL, 2U, true, true,
                           true, vtd::AddressWidth::Bits57);

    const auto result =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(result.passed(), "legal 5-level second-level translation passes");
    check(result.mappings.size() == 1U,
          "5-level SLPT mapping is enumerated");
}

void test_nested_four_levels_permission_convergence() {
    Fixture fixture;
    const std::uint64_t flpt_root =
        fixture.build_flpt(0x12345000ULL, 0x00500000ULL, true, false, 4U);
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::Nested, 0x31U, slpt_root, flpt_root);
    fixture.link_slpt_leaf(slpt_root, 0U, 0x40000000ULL, 2U, true, true,
                           true, vtd::AddressWidth::Bits48);

    const auto result =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(result.passed(), "legal 4-level nested translation passes");
    check(result.mappings.size() == 1U,
          "one nested DMA mapping is enumerated");
    const vtd::DmaMapping* mapping = find_mapping(result, 0x00500000ULL);
    check(mapping != nullptr, "nested final GPA mapping exists");
    if (mapping != nullptr) {
        check(mapping->read, "nested read permission retained");
        check(!mapping->write,
              "FLPT write-cleared permission intersects SLPT write");
        check(mapping->hpa == 0x40500000ULL,
              "nested final HPA translated through SLPT");
        check(!mapping->first_stage_large_page,
              "4KB first-stage leaf is not marked large");
    }
}

void test_nested_five_levels() {
    Fixture fixture;
    const std::uint64_t flpt_root =
        fixture.build_flpt(0x0000010000000000ULL, 0x00600000ULL, true, true,
                           5U);
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits57,
                  vtd::TranslationMode::Nested, 0x41U, slpt_root, flpt_root);
    fixture.link_slpt_leaf(slpt_root, 0U, 0x40000000ULL, 2U, true, true,
                           true, vtd::AddressWidth::Bits57);

    const auto result =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(result.passed(), "legal 5-level nested translation passes");
    const vtd::DmaMapping* mapping = find_mapping(result, 0x00600000ULL);
    check(mapping != nullptr, "5-level nested final GPA exists");
    if (mapping != nullptr) {
        check(mapping->read && mapping->write,
              "5-level nested R/W permissions");
    }
}

void test_ad_updates_require_writable_flpt_pages() {
    Fixture fixture;
    const std::uint64_t flpt_root =
        fixture.build_flpt(0x12345000ULL, 0x00500000ULL, true, true, 4U);
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::Nested, 0x32U, slpt_root, flpt_root);
    fixture.link_slpt_leaf(slpt_root, 0U, 0x40000000ULL, 2U, true, false,
                           true, vtd::AddressWidth::Bits48);

    const auto without_ad =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(without_ad.passed(),
          "read-only SLPT page tables are valid when A/D is disabled");
    const vtd::DmaMapping* converged =
        find_mapping(without_ad, 0x00500000ULL);
    check(converged != nullptr && converged->read && !converged->write,
          "SLPT read-only permission clears FLPT write permission");

    fixture.config.ad_updates = true;
    const auto with_ad =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(!with_ad.passed(), "A/D updates require writable FLPT pages");
    check(has_error(with_ad.diagnostics,
                    vtd::ErrorCode::FlptPageWriteRequiredForAd),
          "A/D write-requirement diagnostic");

    Fixture missing_read;
    const std::uint64_t readable_flpt_root =
        missing_read.build_flpt(0x12345000ULL, 0x00500000ULL, true, true,
                                4U);
    const std::uint64_t readable_slpt_root =
        missing_read.allocate_host_page();
    missing_read.setup(0U, vtd::AddressWidth::Bits48,
                       vtd::TranslationMode::Nested, 0x33U,
                       readable_slpt_root, readable_flpt_root);
    missing_read.link_slpt_leaf(readable_slpt_root, 0U, 0x40000000ULL, 2U,
                                false, true, true,
                                vtd::AddressWidth::Bits48);
    const auto read_denied =
        vtd::verify_device(missing_read.memory, missing_read.ownership,
                           missing_read.config, 0U, 0U, 1U);
    check(!read_denied.passed(), "FLPT pages require SLPT read permission");
    check(has_error(read_denied.diagnostics,
                    vtd::ErrorCode::FlptPageReadRequired),
          "FLPT read-permission diagnostic");
}

void test_large_page_cross_vm_overflow() {
    Fixture fixture;
    fixture.ownership.clear();
    static_cast<void>(
        fixture.ownership.add_region({0x40000000ULL, 0x00100000ULL,
                                      vtd::HpaKind::TargetVm, kTargetVmId}));
    static_cast<void>(
        fixture.ownership.add_region({0x40100000ULL, 0x00100000ULL,
                                      vtd::HpaKind::OtherVm, 9U}));

    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::SecondLevel, 0x51U, slpt_root, 0U);
    fixture.link_slpt_leaf(slpt_root, 0U, 0x40000000ULL, 1U, true, true,
                           true, vtd::AddressWidth::Bits48);

    const auto result =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(!result.passed(), "2MB page crossing into neighbor VM is rejected");
    check(has_error(result.diagnostics, vtd::ErrorCode::LargePageOverflow),
          "large-page overflow diagnostic");
    check(has_error(result.diagnostics, vtd::ErrorCode::ForeignVmHpa),
          "neighbor-VM HPA diagnostic");
}

void test_pass_through_policy() {
    Fixture fixture;
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::PassThrough, 0x61U, 0U, 0U);
    const auto denied =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(!denied.passed(), "PGTT=100b is denied by default");
    check(denied.pass_through, "pass-through mode reported");
    check(has_error(denied.diagnostics, vtd::ErrorCode::PassThroughBypass),
          "pass-through bypass diagnostic");

    fixture.config.allow_pass_through = true;
    const auto allowed =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(allowed.passed(), "PGTT=100b can be explicitly allowed");
    check(has_warning(allowed.diagnostics, vtd::ErrorCode::PassThroughBypass),
          "allowed pass-through is auditable as a warning");
}

void test_reserved_bit_tamper_in_hierarchy() {
    Fixture fixture;
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::SecondLevel, 0x71U, slpt_root, 0U);
    fixture.write_root_raw(1U | kContextBase | 0x2U);
    const auto result =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(!result.passed(), "reserved root bit tamper blocks verification");
    check(has_error(result.diagnostics, vtd::ErrorCode::ReservedBitSet),
          "reserved root bit tamper diagnostic");
}

void test_slpt_hypervisor_page() {
    Fixture fixture;
    static_cast<void>(
        fixture.ownership.add_region({kHostBase, 0x1000U,
                                      vtd::HpaKind::Hypervisor, 0U}));
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::SecondLevel, 0x81U, slpt_root, 0U);
    fixture.link_slpt_leaf(slpt_root, 0U, kHostBase, 0U, true, true, false,
                           vtd::AddressWidth::Bits48);
    const auto result =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(!result.passed(), "SLPT leaf to hypervisor memory is rejected");
    check(has_error(result.diagnostics,
                    vtd::ErrorCode::HypervisorSensitiveHpa),
          "hypervisor-sensitive HPA diagnostic");
}

void test_slpt_foreign_vm_page() {
    Fixture fixture;
    static_cast<void>(
        fixture.ownership.add_region({0x80000000ULL, 0x2000U,
                                      vtd::HpaKind::OtherVm, 9U}));
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::SecondLevel, 0x91U, slpt_root, 0U);
    fixture.link_slpt_leaf(slpt_root, 0U, 0x80000000ULL, 0U, true, true,
                           false, vtd::AddressWidth::Bits48);
    const auto result =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(!result.passed(), "SLPT leaf to another VM is rejected");
    check(has_error(result.diagnostics, vtd::ErrorCode::ForeignVmHpa),
          "foreign-VM HPA diagnostic");
}

void test_pasid_index_out_of_range() {
    Fixture fixture;
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::SecondLevel, 0xA1U, slpt_root, 0U,
                  0U);
    const auto result =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 128U, 1U);
    check(!result.passed(), "PASID beyond 2^(PDTS+7)-1 is rejected");
    check(has_error(result.diagnostics,
                    vtd::ErrorCode::PasidIndexOutOfRange),
          "PASID range diagnostic");
}

void test_page_table_loop() {
    Fixture fixture;
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::SecondLevel, 0xB1U, slpt_root, 0U);
    static_cast<void>(
        fixture.memory.write_u64(slpt_root, slpt_root | kSlpteRead | kSlpteWrite));
    const auto result =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(!result.passed(), "SLPT loop is rejected");
    check(has_error(result.diagnostics, vtd::ErrorCode::PageTableLoop),
          "SLPT loop diagnostic");
}

void test_did_domain_conflict() {
    Fixture fixture;
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::SecondLevel, 0xC1U, slpt_root, 0U);
    fixture.link_slpt_leaf(slpt_root, 0U, 0x40000000ULL, 2U, true, true,
                           true, vtd::AddressWidth::Bits48);
    fixture.enable_peer_context(8U);

    const std::vector<vtd::DeviceBinding> peers = {{8U, 0U, 2U}};
    const auto conflict =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U, peers);
    check(!conflict.passed(), "different domains reusing one DID are rejected");
    check(has_error(conflict.diagnostics, vtd::ErrorCode::DidDomainConflict),
          "DID-domain conflict diagnostic");

    const std::vector<vtd::DeviceBinding> same_domain = {{8U, 0U, 1U}};
    const auto allowed =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U, same_domain);
    check(allowed.passed(), "same security domain may share a DID");
}

void test_mgaw_and_root_alignment_rejection() {
    Fixture fixture;
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::SecondLevel, 0xD1U, slpt_root, 0U);
    fixture.link_slpt_leaf(slpt_root, 0U, 0x40000000ULL, 2U, true, true,
                           true, vtd::AddressWidth::Bits48);

    fixture.config.mgaw = 48U;
    static_cast<void>(fixture.memory.write_u64(
        slpt_root, 0x0001000000000000ULL | kSlpteRead | kSlpteWrite));
    const auto out_of_range =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(!out_of_range.passed(), "SLPT address beyond MGAW is rejected");
    check(has_error(out_of_range.diagnostics,
                    vtd::ErrorCode::AddressExceedsMgaw),
          "MGAW address diagnostic");

    Fixture misaligned;
    misaligned.config.root_table_hpa = kHostBase + 1U;
    const auto bad_root =
        vtd::verify_device(misaligned.memory, misaligned.ownership,
                           misaligned.config, 0U, 0U, 1U);
    check(!bad_root.passed(), "unaligned root table is rejected");
    check(has_error(bad_root.diagnostics,
                    vtd::ErrorCode::MisalignedPageTableBase),
          "root alignment diagnostic");
}

void test_mmio_and_unmapped_hpa_policy() {
    Fixture fixture;
    static_cast<void>(
        fixture.ownership.add_region({0x90000000ULL, 0x1000U,
                                      vtd::HpaKind::Mmio, 0U}));
    const std::uint64_t slpt_root = fixture.allocate_host_page();
    fixture.setup(0U, vtd::AddressWidth::Bits48,
                  vtd::TranslationMode::SecondLevel, 0xE1U, slpt_root, 0U);
    fixture.link_slpt_leaf(slpt_root, 0U, 0x90000000ULL, 0U, true, true,
                           false, vtd::AddressWidth::Bits48);

    const auto mmio_denied =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(!mmio_denied.passed(), "MMIO target is denied by default");
    check(has_error(mmio_denied.diagnostics,
                    vtd::ErrorCode::MmioHpaRejected),
          "MMIO policy diagnostic");

    fixture.config.allow_mmio = true;
    const auto mmio_allowed =
        vtd::verify_device(fixture.memory, fixture.ownership, fixture.config,
                           0U, 0U, 1U);
    check(mmio_allowed.passed(), "MMIO target can be explicitly allowed");

    Fixture unmapped;
    const std::uint64_t unmapped_slpt = unmapped.allocate_host_page();
    unmapped.setup(0U, vtd::AddressWidth::Bits48,
                   vtd::TranslationMode::SecondLevel, 0xE2U, unmapped_slpt,
                   0U);
    unmapped.link_slpt_leaf(unmapped_slpt, 0U, 0xB0000000ULL, 0U, true,
                            true, false, vtd::AddressWidth::Bits48);
    const auto missing =
        vtd::verify_device(unmapped.memory, unmapped.ownership,
                           unmapped.config, 0U, 0U, 1U);
    check(!missing.passed(), "unmapped HPA is rejected");
    check(has_error(missing.diagnostics, vtd::ErrorCode::UnmappedHpa),
          "unmapped HPA diagnostic");
}

}  // namespace

int main() {
    test_parsers_and_reserved_bits();
    test_second_level_four_levels();
    test_second_level_five_levels();
    test_nested_four_levels_permission_convergence();
    test_nested_five_levels();
    test_ad_updates_require_writable_flpt_pages();
    test_large_page_cross_vm_overflow();
    test_pass_through_policy();
    test_reserved_bit_tamper_in_hierarchy();
    test_slpt_hypervisor_page();
    test_slpt_foreign_vm_page();
    test_pasid_index_out_of_range();
    test_page_table_loop();
    test_did_domain_conflict();
    test_mgaw_and_root_alignment_rejection();
    test_mmio_and_unmapped_hpa_policy();

    if (g_failures == 0) {
        std::cout << "PASS: " << g_checks << " checks\n";
        return 0;
    }
    std::cerr << "FAILED: " << g_failures << " of " << g_checks
              << " checks\n";
    return 1;
}
