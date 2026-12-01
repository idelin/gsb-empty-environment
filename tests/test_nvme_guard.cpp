// Unit tests for nvme_guard. Zero external dependencies: a tiny
// CHECK-based harness plus a page-backed FakeDmaMemory. Build with the
// same strict flags as the library:
//   -std=c++17 -Wall -Wextra -Wconversion -Werror

#include "nvme_guard/nvme_guard.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace nvme_guard;

namespace {

int g_checks = 0;
int g_failures = 0;

#define NG_CHECK(condition)                                                  \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(condition)) {                                                 \
            ++g_failures;                                                    \
            std::printf("    [FAIL] %s:%d CHECK(%s)\n", __FILE__, __LINE__, \
                         #condition);                                        \
        }                                                                    \
    } while (0)

#define NG_CHECK_ERR(report, expected_error)                                 \
    do {                                                                     \
        const VerificationReport& ng_report_ = (report);                     \
        ++g_checks;                                                          \
        if (ng_report_.error != Error::expected_error) {                     \
            ++g_failures;                                                    \
            std::printf("    [FAIL] %s:%d expected %s, got %s | %s\n",       \
                         __FILE__, __LINE__, #expected_error,                \
                         error_string(ng_report_.error),                     \
                         ng_report_.message.c_str());                         \
        }                                                                    \
    } while (0)

#define NG_CHECK_OK(report) NG_CHECK_ERR(report, kOk)

// ---------------------------------------------------------------------------
// Fake guest-physical memory: 4KiB pages created on demand.
// ---------------------------------------------------------------------------
class FakeDmaMemory : public DmaMemory {
public:
    bool read(std::uint64_t gpa, void* destination, std::size_t size) const override {
        auto* out = static_cast<std::uint8_t*>(destination);
        std::size_t done = 0;
        while (done < size) {
            const std::uint64_t address = gpa + done;
            const std::uint64_t page_base = address & ~kPageMask;
            const auto offset = static_cast<std::uint32_t>(address - page_base);
            const auto it = pages_.find(page_base);
            if (it == pages_.end()) {
                return false;
            }
            const std::size_t available = kPageSize - offset;
            const std::size_t chunk = std::min(size - done, available);
            std::memcpy(out + done, it->second.data() + offset, chunk);
            done += chunk;
        }
        return true;
    }

    void write_bytes(std::uint64_t gpa, const void* data, std::size_t size) {
        const auto* src = static_cast<const std::uint8_t*>(data);
        std::size_t done = 0;
        while (done < size) {
            const std::uint64_t address = gpa + done;
            const std::uint64_t page_base = address & ~kPageMask;
            const auto offset = static_cast<std::uint32_t>(address - page_base);
            std::vector<std::uint8_t>& page = pages_[page_base];
            if (page.empty()) {
                page.assign(kPageSize, 0);
            }
            const std::size_t available = kPageSize - offset;
            const std::size_t chunk = std::min(size - done, available);
            std::memcpy(page.data() + offset, src + done, chunk);
            done += chunk;
        }
    }

    void write_u64(std::uint64_t gpa, std::uint64_t value) {
        std::uint8_t bytes[8] = {};
        for (int i = 0; i < 8; ++i) {
            bytes[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
        }
        write_bytes(gpa, bytes, sizeof(bytes));
    }

    void write_sgl_descriptor(std::uint64_t gpa, std::uint64_t address,
                              std::uint32_t length, std::uint8_t type,
                              std::uint8_t subtype = 0) {
        std::uint8_t descriptor[kSglDescSize] = {};
        for (int i = 0; i < 8; ++i) {
            descriptor[i] =
                static_cast<std::uint8_t>((address >> (8 * i)) & 0xFFu);
        }
        for (int i = 0; i < 4; ++i) {
            descriptor[8 + i] =
                static_cast<std::uint8_t>((length >> (8 * i)) & 0xFFu);
        }
        descriptor[15] = static_cast<std::uint8_t>(((type & 0x0Fu) << 4) |
                                                   (subtype & 0x0Fu));
        write_bytes(gpa, descriptor, kSglDescSize);
    }

private:
    static constexpr std::uint64_t kPageMask =
        static_cast<std::uint64_t>(kPageSize - 1);
    mutable std::map<std::uint64_t, std::vector<std::uint8_t>> pages_;
};

// ---------------------------------------------------------------------------
// Raw 64-byte SQE builder (little-endian, spec-accurate offsets).
// ---------------------------------------------------------------------------
class SqeBuilder {
public:
    SqeBuilder() { sqe_.fill(0); }

    void set_byte(std::size_t offset, std::uint8_t value) { sqe_[offset] = value; }

    void set_u16(std::size_t offset, std::uint16_t value) {
        for (int i = 0; i < 2; ++i) {
            sqe_[offset + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
        }
    }

    void set_u32(std::size_t offset, std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            sqe_[offset + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
        }
    }

    void set_u64(std::size_t offset, std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            sqe_[offset + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
        }
    }

    void opcode(std::uint8_t value) { sqe_[0] = value; }
    void fuse_psdt(std::uint8_t fuse, std::uint8_t psdt) {
        sqe_[1] = static_cast<std::uint8_t>((fuse & 0x03u) |
                                            ((psdt & 0x03u) << 6));
    }
    void nsid(std::uint32_t value) { set_u32(4, value); }
    void mptr(std::uint64_t value) { set_u64(16, value); }
    void prp1(std::uint64_t value) { set_u64(24, value); }
    void prp2(std::uint64_t value) { set_u64(32, value); }
    void slba(std::uint64_t value) {
        set_u32(40, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
        set_u32(44, static_cast<std::uint32_t>((value >> 32) & 0xFFFFFFFFu));
    }
    void nlb(std::uint16_t value) { set_u32(48, static_cast<std::uint32_t>(value)); }
    void cdw12(std::uint32_t value) { set_u32(48, value); }

    void sgl1(std::uint64_t address, std::uint32_t length, std::uint8_t type,
              std::uint8_t subtype = 0) {
        set_u64(24, address);
        set_u32(32, length);
        sqe_[39] = static_cast<std::uint8_t>(((type & 0x0Fu) << 4) |
                                             (subtype & 0x0Fu));
    }

    const std::uint8_t* data() const { return sqe_.data(); }
    const std::array<std::uint8_t, kSqeSize>& array() const { return sqe_; }

private:
    std::array<std::uint8_t, kSqeSize> sqe_{};
};

// Fluent policy builder.
class PolicyBuilder {
public:
    PolicyBuilder& tenant(std::uint32_t id) {
        policy_.tenant_id = id;
        return *this;
    }
    PolicyBuilder& namespace_policy(std::uint32_t nsid, std::uint32_t block_size,
                                   std::vector<LbaRange> ranges) {
        NamespacePolicy ns;
        ns.nsid = nsid;
        ns.block_size = block_size;
        ns.lba_ranges = std::move(ranges);
        policy_.namespaces.push_back(std::move(ns));
        return *this;
    }
    PolicyBuilder& dma_range(std::uint64_t base, std::uint64_t size) {
        policy_.dma_ranges.push_back(DmaRange{base, size});
        return *this;
    }
    PolicyBuilder& dma_page(std::uint64_t page_base) {
        policy_.dma_pages.push_back(page_base);
        return *this;
    }
    PolicyBuilder& allow_opcode(std::uint8_t opcode) {
        policy_.allowed_opcodes.push_back(opcode);
        return *this;
    }
    PolicyBuilder& max_prp_pages(std::uint32_t pages) {
        policy_.max_prp_list_pages = pages;
        return *this;
    }
    PolicyBuilder& max_sgl_depth(std::uint32_t depth) {
        policy_.max_sgl_chain_depth = depth;
        return *this;
    }
    PolicyBuilder& max_sgl_descriptors(std::uint32_t count) {
        policy_.max_sgl_descriptors = count;
        return *this;
    }
    TenantPolicy build() const { return policy_; }

private:
    TenantPolicy policy_;
};

SqeBuilder lba_sqe(std::uint8_t opcode, std::uint32_t nsid,
                   std::uint64_t slba, std::uint16_t nlb,
                   std::uint8_t psdt) {
    SqeBuilder sqe;
    sqe.opcode(opcode);
    sqe.fuse_psdt(0, psdt);
    sqe.nsid(nsid);
    sqe.slba(slba);
    sqe.nlb(nlb);
    return sqe;
}

// Builds the large chained-PRP-list fixture that forces a second list page
// (512 data pages needed; each list page carries 511 data slots plus the
// chain pointer in slot 511). `chain_slot_value` is written to list page A
// slot 511.
void build_big_prp_chain(FakeDmaMemory& memory, SqeBuilder& sqe,
                        TenantPolicy& policy, std::uint64_t chain_slot_value) {
    policy = PolicyBuilder()
                 .tenant(1001)
                 .namespace_policy(1, 4096,
                                   std::vector<LbaRange>{LbaRange{0, 1024}})
                 .dma_range(0x400000, 0x3000)   // PRP1 @0x402000 + list A/B
                 .dma_range(0x500000, 0x201000) // 512 data pages
                 .max_prp_pages(4)
                 .build();

    sqe = lba_sqe(static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 512,
                  static_cast<std::uint8_t>(Psdt::kPrp));
    sqe.prp1(0x402000); // page aligned, first page contributes 4096 bytes
    sqe.prp2(0x400000); // PRP list page A

    for (std::uint32_t i = 0; i < kPrpEntriesPerPage - 1U; ++i) {
        const std::uint64_t data_page =
            0x500000ULL + static_cast<std::uint64_t>(i) * kPageSize;
        memory.write_u64(0x400000ULL + static_cast<std::size_t>(i) * 8U,
                         data_page);
    }
    memory.write_u64(0x400000ULL +
                          static_cast<std::size_t>(kPrpEntriesPerPage - 1U) * 8U,
                      chain_slot_value);
    memory.write_u64(0x401000ULL, 0x700000ULL); // list B slot 0 -> last data page
}

// ---------------------------------------------------------------------------
// Test cases
// ---------------------------------------------------------------------------

void test_parse_sqe_layout() {
    SqeBuilder sqe;
    sqe.set_byte(0, 0x02);             // Read
    sqe.fuse_psdt(0b01, 0b10);         // FUSE=1, PSDT=2
    sqe.set_u16(2, 0x1234);            // CID
    sqe.nsid(0x00000007U);
    sqe.mptr(0xDEADBEEFCAFEBABEULL);
    sqe.prp1(0x1122334455667788ULL);
    sqe.prp2(0x8877665544332211ULL);
    sqe.set_u32(40, 0xAAAAAAAAU);      // CDW10 = SLBA low
    sqe.set_u32(44, 0xBBBBBBBBU);      // CDW11 = SLBA high
    sqe.cdw12(0x00001234U);            // NLB = 0x1234, control bits 0
    sqe.set_u32(52, 0xCCCCCCCCU);
    sqe.set_u32(56, 0xDDDDDDDDU);
    sqe.set_u32(60, 0xEEEEEEEEU);

    const ParsedSqe parsed = parse_sqe(sqe.data());
    NG_CHECK(parsed.opcode == 0x02);
    NG_CHECK(parsed.fuse == 0b01);
    NG_CHECK(parsed.psdt == 0b10);
    NG_CHECK(parsed.command_id == 0x1234);
    NG_CHECK(parsed.nsid == 7U);
    NG_CHECK(parsed.mptr == 0xDEADBEEFCAFEBABEULL);
    NG_CHECK(parsed.prp1 == 0x1122334455667788ULL);
    NG_CHECK(parsed.prp2 == 0x8877665544332211ULL);
    NG_CHECK(parsed.cdw10 == 0xAAAAAAAAU);
    NG_CHECK(parsed.cdw11 == 0xBBBBBBBBU);
    NG_CHECK(parsed.cdw12 == 0x00001234U);
    NG_CHECK(parsed.cdw13 == 0xCCCCCCCCU);
    NG_CHECK(parsed.cdw14 == 0xDDDDDDDDU);
    NG_CHECK(parsed.cdw15 == 0xEEEEEEEEU);
    NG_CHECK(parsed.slba() == 0xBBBBBBBBAAAAAAAAULL);
    NG_CHECK(parsed.nlb_raw() == 0x1234U);
    NG_CHECK(parsed.block_count() == 0x1235U); // NLB is 0-based
    NG_CHECK(kSqeSize == 64U);
    NG_CHECK(kSglDescSize == 16U);
}

void test_prp_lba_commands_ok() {
    FakeDmaMemory memory;
    TenantPolicy policy = PolicyBuilder()
                             .tenant(1)
                             .namespace_policy(1, 512,
                                               std::vector<LbaRange>{
                                                   LbaRange{0, 4096}})
                             .dma_range(0x200000, 0x3000) // PRP pages
                             .dma_page(0x300000)
                             .build();

    const std::uint8_t opcodes[] = {
        static_cast<std::uint8_t>(Opcode::kRead),
        static_cast<std::uint8_t>(Opcode::kWrite),
        static_cast<std::uint8_t>(Opcode::kCompare),
        static_cast<std::uint8_t>(Opcode::kWriteZeroes),
    };
    for (std::uint8_t opcode : opcodes) {
        // 8 blocks * 512 = 4096 bytes; PRP1 has 0x100 in-page offset so
        // the first page contributes 3840 bytes and PRP2 is one direct
        // aligned page covering the remaining 256 bytes.
        SqeBuilder sqe = lba_sqe(opcode, 1, 100, 7,
                                 static_cast<std::uint8_t>(Psdt::kPrp));
        sqe.prp1(0x200100ULL);
        sqe.prp2(0x201000ULL);
        VerificationReport report = verify_io_sqe(sqe.data(), policy, memory);
        NG_CHECK_OK(report);
        NG_CHECK(report.transfer_bytes == 4096ULL);
        NG_CHECK(report.lba_begin == 100ULL);
        NG_CHECK(report.lba_end_exclusive == 108ULL); // [100,108)
    }

    // Single block transfer entirely inside the aligned PRP1 page.
    SqeBuilder single = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kWrite), 1, 0, 0,
        static_cast<std::uint8_t>(Psdt::kPrp));
    single.prp1(0x300000ULL);
    single.prp2(0);
    VerificationReport report = verify_io_sqe(single.array(), policy, memory);
    NG_CHECK_OK(report);
    NG_CHECK(report.transfer_bytes == 512ULL);
}

void test_prp_chain_ok() {
    FakeDmaMemory memory;
    SqeBuilder sqe;
    TenantPolicy policy;
    build_big_prp_chain(memory, sqe, policy, 0x401000ULL);

    VerificationReport report = verify_io_sqe(sqe.data(), policy, memory);
    NG_CHECK_OK(report);
    NG_CHECK(report.transfer_bytes == 513ULL * 4096ULL);
    NG_CHECK(report.prp_list_pages_walked == 2U);
}

void test_prp_chain_cycle_blocked() {
    FakeDmaMemory memory;
    SqeBuilder sqe;
    TenantPolicy policy;
    // List page A's chain slot points back at A itself.
    build_big_prp_chain(memory, sqe, policy, 0x400000ULL);

    VerificationReport report = verify_io_sqe(sqe.data(), policy, memory);
    NG_CHECK_ERR(report, kPrpListCycle);
}

void test_prp_chain_unaligned_pointer_blocked() {
    FakeDmaMemory memory;
    SqeBuilder sqe;
    TenantPolicy policy;
    build_big_prp_chain(memory, sqe, policy, 0x401001ULL);

    VerificationReport report = verify_io_sqe(sqe.data(), policy, memory);
    NG_CHECK_ERR(report, kPrpAddressUnaligned);
}

void test_prp_chain_truncated_blocked() {
    FakeDmaMemory memory;
    SqeBuilder sqe;
    TenantPolicy policy;
    build_big_prp_chain(memory, sqe, policy, 0ULL);

    VerificationReport report = verify_io_sqe(sqe.data(), policy, memory);
    NG_CHECK_ERR(report, kPrpListTruncated);
}

void test_prp_chain_depth_blocked() {
    FakeDmaMemory memory;
    SqeBuilder sqe;
    TenantPolicy policy;
    // A valid two-page chain, but the policy allows only one list page.
    build_big_prp_chain(memory, sqe, policy, 0x401000ULL);
    policy.max_prp_list_pages = 1;

    VerificationReport report = verify_io_sqe(sqe.data(), policy, memory);
    NG_CHECK_ERR(report, kPrpListTooDeep);
}

void test_prp_page_outside_whitelist_blocked() {
    FakeDmaMemory memory;
    TenantPolicy policy = PolicyBuilder()
                             .tenant(1)
                             .namespace_policy(1, 512,
                                               std::vector<LbaRange>{
                                                   LbaRange{0, 4096}})
                             .dma_page(0x200000) // only PRP1 page registered
                             .build();
    SqeBuilder sqe = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 7,
        static_cast<std::uint8_t>(Psdt::kPrp));
    sqe.prp1(0x200000ULL); // aligned; first page covers 4096 of T=4096 -> R=0
    // Use a transfer that needs a direct PRP2 page.
    SqeBuilder sqe2 = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 15,
        static_cast<std::uint8_t>(Psdt::kPrp)); // 16*512 = 8192
    sqe2.prp1(0x200000ULL); // first page contributes 4096; remaining 4096
    sqe2.prp2(0x999000ULL); // not whitelisted

    VerificationReport first = verify_io_sqe(sqe.data(), policy, memory);
    NG_CHECK_OK(first); // exactly one page, PRP2 unused

    VerificationReport second = verify_io_sqe(sqe2.data(), policy, memory);
    NG_CHECK_ERR(second, kPrpPageNotAuthorized);
}

void test_lba_overflow_and_bounds() {
    FakeDmaMemory memory;
    TenantPolicy policy = PolicyBuilder()
                             .tenant(1)
                             .namespace_policy(1, 512,
                                               std::vector<LbaRange>{
                                                   LbaRange{0, 1024},
                                                   LbaRange{4096, 8192}})
                             .dma_range(0x100000, 0x10000)
                             .build();

    // SLBA = UINT64_MAX with NLB=0: naive wrapping end = 0 would bypass an
    // upper-bound check; the checked range math must reject overflow.
    SqeBuilder wrap0 = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, UINT64_MAX, 0,
        static_cast<std::uint8_t>(Psdt::kPrp));
    VerificationReport r0 = verify_io_sqe(wrap0.data(), policy, memory);
    NG_CHECK_ERR(r0, kLbaOverflow);

    // SLBA = UINT64_MAX with NLB = 0xFFFF (65535 -> 65536 blocks).
    SqeBuilder wrap1 = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kWrite), 1, UINT64_MAX, 0xFFFF,
        static_cast<std::uint8_t>(Psdt::kPrp));
    VerificationReport r1 = verify_io_sqe(wrap1.data(), policy, memory);
    NG_CHECK_ERR(r1, kLbaOverflow);

    // Near the top with a large NLB: SLBA + block_count wraps.
    SqeBuilder wrap2 = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, UINT64_MAX - 10, 100,
        static_cast<std::uint8_t>(Psdt::kPrp));
    VerificationReport r2 = verify_io_sqe(wrap2.data(), policy, memory);
    NG_CHECK_ERR(r2, kLbaOverflow);

    // Non-wrapping but entirely outside the granted partitions.
    SqeBuilder out = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 100000, 0,
        static_cast<std::uint8_t>(Psdt::kPrp));
    VerificationReport ro = verify_io_sqe(out.data(), policy, memory);
    NG_CHECK_ERR(ro, kLbaRangeDenied);

    // Partial overlap: [90, 111) escapes partition [0,1024)? No: 111 < 1024.
    // Use partition [0,100) style via a dedicated policy below.

    // Granular boundary math: exact end boundary is allowed.
    NamespacePolicy narrow;
    narrow.nsid = 1;
    narrow.block_size = 512;
    narrow.lba_ranges.push_back(LbaRange{0, 100});
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    NG_CHECK(check_lba_containment(narrow, 99, 1, &begin, &end) == Error::kOk);
    NG_CHECK(begin == 99U);
    NG_CHECK(end == 100U); // [99,100) exactly fills the partition
    NG_CHECK(check_lba_containment(narrow, 90, 20, &begin, &end) ==
             Error::kLbaRangeDenied); // [90,110) crosses 100
    NG_CHECK(check_lba_containment(narrow, 100, 1, &begin, &end) ==
             Error::kLbaRangeDenied); // first block past partition
    NG_CHECK(check_lba_containment(narrow, UINT64_MAX, 1, &begin, &end) ==
             Error::kLbaOverflow);

    // Full-SQE partial-overlap denial against the narrow partition.
    TenantPolicy narrow_policy = PolicyBuilder()
                                     .tenant(1)
                                     .namespace_policy(1, 512,
                                                       std::vector<LbaRange>{
                                                           LbaRange{0, 100}})
                                     .dma_range(0x100000, 0x10000)
                                     .build();
    SqeBuilder overlap = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kWrite), 1, 90, 19,
        static_cast<std::uint8_t>(Psdt::kPrp)); // 20 blocks -> [90,110)
    VerificationReport rr = verify_io_sqe(overlap.data(), narrow_policy, memory);
    NG_CHECK_ERR(rr, kLbaRangeDenied);
}

void test_cross_tenant_nsid_blocked() {
    FakeDmaMemory memory;
    TenantPolicy tenant_a = PolicyBuilder()
                                .tenant(1001)
                                .namespace_policy(1, 512,
                                                  std::vector<LbaRange>{
                                                      LbaRange{0, 4096}})
                                .dma_range(0x200000, 0x10000)
                                .build();

    // Tenant A submits a Read against NSID 2, which belongs to tenant B.
    SqeBuilder cross = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 2, 0, 0,
        static_cast<std::uint8_t>(Psdt::kPrp));
    cross.prp1(0x200000ULL);
    VerificationReport report = verify_io_sqe(cross.data(), tenant_a, memory);
    NG_CHECK_ERR(report, kNsidNotAuthorized);

    // Reserved NSID values are rejected even if policy is broad.
    SqeBuilder nsid0 = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 0, 0, 0,
        static_cast<std::uint8_t>(Psdt::kPrp));
    NG_CHECK_ERR(verify_io_sqe(nsid0.data(), tenant_a, memory), kNsidInvalid);
    SqeBuilder nsidff = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 0xFFFFFFFFU, 0, 0,
        static_cast<std::uint8_t>(Psdt::kPrp));
    NG_CHECK_ERR(verify_io_sqe(nsidff.data(), tenant_a, memory), kNsidInvalid);

    // Tenant B's own policy authorizes NSID 2 and the same shape passes.
    TenantPolicy tenant_b = PolicyBuilder()
                                .tenant(1002)
                                .namespace_policy(2, 512,
                                                  std::vector<LbaRange>{
                                                      LbaRange{0, 4096}})
                                .dma_range(0x200000, 0x10000)
                                .build();
    VerificationReport ok = verify_io_sqe(cross.data(), tenant_b, memory);
    NG_CHECK_OK(ok);
}

void test_admin_smuggle_and_vendor_blocked() {
    FakeDmaMemory memory;
    TenantPolicy policy = PolicyBuilder()
                             .tenant(1)
                             .namespace_policy(1, 512,
                                               std::vector<LbaRange>{
                                                   LbaRange{0, 4096}})
                             .dma_range(0x200000, 0x10000)
                             .build();

    const std::uint8_t dangerous[] = {
        static_cast<std::uint8_t>(Opcode::kFormatNvm),    // 0x80
        static_cast<std::uint8_t>(Opcode::kSanitize),     // 0x84
        static_cast<std::uint8_t>(Opcode::kFirmwareCommit), // 0x10
        static_cast<std::uint8_t>(Opcode::kDeviceSelfTest), // 0x14
        static_cast<std::uint8_t>(Opcode::kSecuritySend),   // 0x81
        static_cast<std::uint8_t>(Opcode::kSecurityReceive) // 0x82
    };
    for (std::uint8_t op : dangerous) {
        SqeBuilder sqe = lba_sqe(op, 1, 0, 0,
                                 static_cast<std::uint8_t>(Psdt::kPrp));
        VerificationReport report = verify_io_sqe(sqe.data(), policy, memory);
        NG_CHECK(report.error == Error::kOpcodeBlockedAdmin);
        if (report.error != Error::kOpcodeBlockedAdmin) {
            std::printf("    [FAIL] dangerous opcode 0x%02X reported %s\n",
                        op, error_string(report.error));
            ++g_failures;
        }
    }

    // The flagship required case: Sanitize (0x84) injected into an I/O SQ.
    SqeBuilder sanitize = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kSanitize), 1, 0, 0,
        static_cast<std::uint8_t>(Psdt::kPrp));
    VerificationReport san = verify_io_sqe(sanitize.data(), policy, memory);
    NG_CHECK_ERR(san, kOpcodeBlockedAdmin);

    // Even an explicit allow-list entry cannot override the admin block.
    TenantPolicy poisoned = PolicyBuilder()
                                .tenant(1)
                                .namespace_policy(1, 512,
                                                  std::vector<LbaRange>{
                                                      LbaRange{0, 4096}})
                                .allow_opcode(0x84)
                                .build();
    NG_CHECK_ERR(verify_io_sqe(sanitize.data(), poisoned, memory),
                 kOpcodeBlockedAdmin);

    // Vendor specific opcode not in the tenant whitelist is denied.
    SqeBuilder vendor = lba_sqe(0xC5, 1, 0, 0,
                                static_cast<std::uint8_t>(Psdt::kPrp));
    NG_CHECK_ERR(verify_io_sqe(vendor.data(), policy, memory),
                 kVendorOpcodeDenied);

    // A vendor opcode explicitly whitelisted by the tenant is accepted at
    // the gate (it is not one of the four LBA data commands).
    TenantPolicy vendor_allowed = PolicyBuilder()
                                      .tenant(1)
                                      .namespace_policy(1, 512,
                                                        std::vector<LbaRange>{
                                                            LbaRange{0, 4096}})
                                      .allow_opcode(0xC5)
                                      .build();
    NG_CHECK_OK(verify_io_sqe(vendor.data(), vendor_allowed, memory));

    // A plain unknown I/O opcode is denied by the default allow-set.
    SqeBuilder unknown = lba_sqe(0x1F, 1, 0, 0,
                                  static_cast<std::uint8_t>(Psdt::kPrp));
    NG_CHECK_ERR(verify_io_sqe(unknown.data(), policy, memory),
                 kOpcodeNotWhitelisted);

    // Reserved PSDT=0b11 is a strict parse failure.
    SqeBuilder bad_psdt = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 0, 0b11);
    NG_CHECK_ERR(verify_io_sqe(bad_psdt.data(), policy, memory), kReservedPsdt);
}

void test_sgl_inline_data_ok_and_length_mismatch() {
    FakeDmaMemory memory;
    TenantPolicy policy = PolicyBuilder()
                             .tenant(1)
                             .namespace_policy(1, 512,
                                               std::vector<LbaRange>{
                                                   LbaRange{0, 4096}})
                             .dma_range(0x700000, 0x1000)
                             .build();

    // PSDT=01, inline SGL1 is a single Data Block describing the whole
    // 4-block * 512 = 2048 byte transfer.
    SqeBuilder sqe = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 3,
        static_cast<std::uint8_t>(Psdt::kSglDataBlock));
    sqe.sgl1(0x700000ULL, 2048,
             static_cast<std::uint8_t>(SglType::kDataBlock));
    VerificationReport report = verify_io_sqe(sqe.data(), policy, memory);
    NG_CHECK_OK(report);
    NG_CHECK(report.sgl_descriptors_walked == 1U);
    NG_CHECK(report.transfer_bytes == 2048ULL);

    // Write direction with the same shape.
    SqeBuilder write_sqe = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kWrite), 1, 16, 3,
        static_cast<std::uint8_t>(Psdt::kSglDataBlock));
    write_sqe.sgl1(0x700000ULL, 2048,
                   static_cast<std::uint8_t>(SglType::kDataBlock));
    NG_CHECK_OK(verify_io_sqe(write_sqe.data(), policy, memory));

    // Total SGL length disagrees with (NLB+1)*block_size.
    SqeBuilder mismatch = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 3,
        static_cast<std::uint8_t>(Psdt::kSglDataBlock));
    mismatch.sgl1(0x700000ULL, 2000,
                  static_cast<std::uint8_t>(SglType::kDataBlock));
    NG_CHECK_ERR(verify_io_sqe(mismatch.data(), policy, memory),
                 kSglLengthMismatch);

    // PSDT=01 but SGL1 is a Segment descriptor: mode/type mismatch.
    SqeBuilder mode_mismatch = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 3,
        static_cast<std::uint8_t>(Psdt::kSglDataBlock));
    mode_mismatch.sgl1(0x700000ULL, 16,
                       static_cast<std::uint8_t>(SglType::kSegment));
    NG_CHECK_ERR(verify_io_sqe(mode_mismatch.data(), policy, memory),
                 kSglPsdtTypeMismatch);
}

void test_sgl_segment_chain_ok() {
    FakeDmaMemory memory;
    TenantPolicy policy = PolicyBuilder()
                             .tenant(1)
                             .namespace_policy(1, 512,
                                               std::vector<LbaRange>{
                                                   LbaRange{0, 4096}})
                             .dma_range(0x800000, 0x2000) // segment arrays
                             .dma_range(0x900000, 0x3000) // data buffers
                             .build();

    // Transfer: 4096 (Data) + 1024 (Bit Bucket) + 2048 (Data) = 7168
    // bytes = 14 * 512 -> NLB = 13.
    SqeBuilder sqe = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kWrite), 1, 64, 13,
        static_cast<std::uint8_t>(Psdt::kSglSegment));
    // Inline SGL1 = Segment -> SEG0 (one descriptor: Last Segment).
    sqe.sgl1(0x800000ULL, 16,
             static_cast<std::uint8_t>(SglType::kSegment));
    // SEG0 at 0x800000: Last Segment -> SEG1; the SEG1 array holds three
    // 16-byte descriptors, so its segment length is 48.
    memory.write_sgl_descriptor(
        0x800000ULL, 0x801000ULL, 48,
        static_cast<std::uint8_t>(SglType::kLastSegment));
    // SEG1 at 0x801000: three leaf descriptors (48 bytes).
    memory.write_sgl_descriptor(
        0x801000ULL, 0x900000ULL, 4096,
        static_cast<std::uint8_t>(SglType::kDataBlock));
    memory.write_sgl_descriptor(
        0x801000ULL + kSglDescSize, 0, 1024,
        static_cast<std::uint8_t>(SglType::kBitBucket));
    memory.write_sgl_descriptor(
        0x801000ULL + 2U * kSglDescSize, 0x901000ULL, 2048,
        static_cast<std::uint8_t>(SglType::kDataBlock));

    VerificationReport report = verify_io_sqe(sqe.data(), policy, memory);
    NG_CHECK_OK(report);
    NG_CHECK(report.transfer_bytes == 7168ULL);
    NG_CHECK(report.sgl_descriptors_walked == 5U); // inline + 1 + 3
    NG_CHECK(report.sgl_chain_depth == 2U);
    NG_CHECK(report.lba_begin == 64U);
    NG_CHECK(report.lba_end_exclusive == 78U); // [64,64+14)
}

void test_sgl_chain_cycle_blocked() {
    FakeDmaMemory memory;
    TenantPolicy policy = PolicyBuilder()
                             .tenant(1)
                             .namespace_policy(1, 512,
                                               std::vector<LbaRange>{
                                                   LbaRange{0, 4096}})
                             .dma_range(0xA00000, 0x40000) // covers A1/A2 pages
                             .build();

    // Self-loop: inline Segment points at SEG_C; SEG_C's only descriptor
    // is a Segment pointing back at SEG_C.
    SqeBuilder self_loop = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 0,
        static_cast<std::uint8_t>(Psdt::kSglSegment));
    self_loop.sgl1(0xA00000ULL, 16,
                   static_cast<std::uint8_t>(SglType::kSegment));
    memory.write_sgl_descriptor(
        0xA00000ULL, 0xA00000ULL, 16,
        static_cast<std::uint8_t>(SglType::kSegment));
    NG_CHECK_ERR(verify_io_sqe(self_loop.data(), policy, memory), kSglCycle);

    // Two-node cycle A -> B -> A.
    SqeBuilder two_node = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 0,
        static_cast<std::uint8_t>(Psdt::kSglSegment));
    two_node.sgl1(0xA10000ULL, 16,
                  static_cast<std::uint8_t>(SglType::kSegment));
    memory.write_sgl_descriptor(
        0xA10000ULL, 0xA20000ULL, 16,
        static_cast<std::uint8_t>(SglType::kSegment));
    memory.write_sgl_descriptor(
        0xA20000ULL, 0xA10000ULL, 16,
        static_cast<std::uint8_t>(SglType::kSegment));
    VerificationReport cycle2 = verify_io_sqe(two_node.data(), policy, memory);
    NG_CHECK(cycle2.error == Error::kSglCycle);
    if (cycle2.error != Error::kSglCycle) {
        std::printf("    [FAIL] two-node cycle got %s\n",
                    error_string(cycle2.error));
        ++g_failures;
    }
}

void test_sgl_host_physical_page_blocked() {
    FakeDmaMemory memory;
    // Tenant whitelist only covers tenant GPA pages; the host physical
    // page at 4GiB is deliberately absent (but present in the fake memory
    // map to prove the failure is authorization, not a read fault).
    memory.write_u64(0x100000000ULL, 0xDEADBEEFCAFEBABEULL);
    TenantPolicy policy = PolicyBuilder()
                             .tenant(1)
                             .namespace_policy(1, 512,
                                               std::vector<LbaRange>{
                                                   LbaRange{0, 4096}})
                             .dma_range(0x700000, 0x1000)
                             .build();

    SqeBuilder sqe = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 3, // T=2048
        static_cast<std::uint8_t>(Psdt::kSglDataBlock));
    sqe.sgl1(0x100000000ULL, 2048,
             static_cast<std::uint8_t>(SglType::kDataBlock));
    NG_CHECK_ERR(verify_io_sqe(sqe.data(), policy, memory),
                 kSglAddressUnauthorized);

    // Chained SGL whose data descriptor lands on a host physical page.
    TenantPolicy chain_policy = PolicyBuilder()
                                    .tenant(1)
                                    .namespace_policy(1, 512,
                                                      std::vector<LbaRange>{
                                                          LbaRange{0, 4096}})
                                    .dma_range(0xB00000, 0x1000) // segment only
                                    .build();
    SqeBuilder chain = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 0, // T=512
        static_cast<std::uint8_t>(Psdt::kSglSegment));
    chain.sgl1(0xB00000ULL, 16,
               static_cast<std::uint8_t>(SglType::kSegment));
    memory.write_sgl_descriptor(
        0xB00000ULL, 0x100001000ULL, 512,
        static_cast<std::uint8_t>(SglType::kDataBlock)); // host page + offset
    NG_CHECK_ERR(verify_io_sqe(chain.data(), chain_policy, memory),
                 kSglAddressUnauthorized);

    // The segment descriptor array itself on an unauthorized host page is
    // also blocked.
    SqeBuilder host_seg = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 0,
        static_cast<std::uint8_t>(Psdt::kSglSegment));
    host_seg.sgl1(0x100010000ULL, 16,
                  static_cast<std::uint8_t>(SglType::kSegment));
    memory.write_sgl_descriptor(
        0x100010000ULL, 0x700000ULL, 512,
        static_cast<std::uint8_t>(SglType::kDataBlock));
    NG_CHECK_ERR(verify_io_sqe(host_seg.data(), policy, memory),
                 kSglAddressUnauthorized);
}

void test_sgl_depth_limit_blocked() {
    FakeDmaMemory memory;
    TenantPolicy policy = PolicyBuilder()
                             .tenant(1)
                             .namespace_policy(1, 512,
                                               std::vector<LbaRange>{
                                                   LbaRange{0, 4096}})
                             .dma_range(0xB00000, 0x7000) // 6 segment pages
                             .dma_range(0xC00000, 0x1000) // final data page
                             .max_sgl_depth(3)
                             .build();

    // Linear chain: inline link + 6 segment pages, each page except the
    // last contains one Segment link; the last contains one Data block.
    SqeBuilder sqe = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 0, // T=512
        static_cast<std::uint8_t>(Psdt::kSglSegment));
    sqe.sgl1(0xB00000ULL, 16,
             static_cast<std::uint8_t>(SglType::kSegment));
    for (std::uint32_t page = 0; page < 5; ++page) {
        const std::uint64_t current = 0xB00000ULL + page * kPageSize;
        const std::uint64_t next = current + kPageSize;
        memory.write_sgl_descriptor(
            current, next, 16,
            static_cast<std::uint8_t>(SglType::kSegment));
    }
    memory.write_sgl_descriptor(
        0xB05000ULL, 0xC00000ULL, 512,
        static_cast<std::uint8_t>(SglType::kDataBlock));

    NG_CHECK_ERR(verify_io_sqe(sqe.data(), policy, memory), kSglTooDeep);
}

void test_sgl_bad_type_and_memory_fault() {
    FakeDmaMemory memory;
    TenantPolicy policy = PolicyBuilder()
                             .tenant(1)
                             .namespace_policy(1, 512,
                                               std::vector<LbaRange>{
                                                   LbaRange{0, 4096}})
                             .dma_range(0xD00000, 0x2000)
                             .build();

    // Reserved descriptor type 0x7 inside a segment.
    SqeBuilder bad_type = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 0,
        static_cast<std::uint8_t>(Psdt::kSglSegment));
    bad_type.sgl1(0xD00000ULL, 16,
                  static_cast<std::uint8_t>(SglType::kSegment));
    memory.write_sgl_descriptor(0xD00000ULL, 0, 0, 0x7); // type nibble 7
    NG_CHECK_ERR(verify_io_sqe(bad_type.data(), policy, memory), kSglBadType);

    // Segment length not a multiple of 16 -> truncated descriptor stream.
    SqeBuilder bad_len = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 0,
        static_cast<std::uint8_t>(Psdt::kSglSegment));
    bad_len.sgl1(0xD01000ULL, 12,
                 static_cast<std::uint8_t>(SglType::kSegment));
    NG_CHECK_ERR(verify_io_sqe(bad_len.data(), policy, memory),
                 kSglDescriptorTruncated);

    // Whitelisted segment GPA but the fake memory has no backing page.
    SqeBuilder fault = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 0,
        static_cast<std::uint8_t>(Psdt::kSglSegment));
    fault.sgl1(0xD02000ULL, 16,
               static_cast<std::uint8_t>(SglType::kSegment));
    // Policy range covers 0xD00000..0xD02000? size 0x2000 -> end 0xD02000,
    // which does NOT cover page 0xD02000. Widen via a second policy.
    TenantPolicy fault_policy = PolicyBuilder()
                                     .tenant(1)
                                     .namespace_policy(1, 512,
                                                       std::vector<LbaRange>{
                                                           LbaRange{0, 4096}})
                                     .dma_range(0xD00000, 0x4000)
                                     .build();
    NG_CHECK_ERR(verify_io_sqe(fault.data(), fault_policy, memory),
                 kDmaMemoryFault);
}

void test_policy_and_null_inputs() {
    FakeDmaMemory memory;
    SqeBuilder sqe = lba_sqe(
        static_cast<std::uint8_t>(Opcode::kRead), 1, 0, 0,
        static_cast<std::uint8_t>(Psdt::kPrp));

    TenantPolicy bad_block = PolicyBuilder()
                                 .tenant(1)
                                 .namespace_policy(1, 0,
                                                   std::vector<LbaRange>{
                                                       LbaRange{0, 100}})
                                 .build();
    NG_CHECK_ERR(verify_io_sqe(sqe.data(), bad_block, memory), kPolicyInvalid);

    TenantPolicy bad_range = PolicyBuilder()
                                 .tenant(1)
                                 .namespace_policy(1, 512,
                                                   std::vector<LbaRange>{
                                                       LbaRange{100, 50}})
                                 .build();
    NG_CHECK_ERR(verify_io_sqe(sqe.data(), bad_range, memory), kPolicyInvalid);

    TenantPolicy zero_limit = PolicyBuilder()
                                  .tenant(1)
                                  .namespace_policy(1, 512,
                                                    std::vector<LbaRange>{
                                                        LbaRange{0, 100}})
                                  .max_sgl_depth(0)
                                  .build();
    NG_CHECK_ERR(verify_io_sqe(sqe.data(), zero_limit, memory), kPolicyInvalid);

    TenantPolicy valid = PolicyBuilder()
                             .tenant(1)
                             .namespace_policy(1, 512,
                                               std::vector<LbaRange>{
                                                   LbaRange{0, 100}})
                             .dma_page(0x100000)
                             .build();
    NG_CHECK(verify_io_sqe(nullptr, valid, memory).error == Error::kNullSqe);

    NG_CHECK(std::string(error_string(Error::kOk)) == "ok");
    for (int code = 0; code <= static_cast<int>(Error::kSglAddressOverflow);
         ++code) {
        NG_CHECK(error_string(static_cast<Error>(code)) != nullptr);
    }
}

} // namespace

int main() {
    struct TestCase {
        const char* name;
        void (*fn)();
    };
    const TestCase tests[] = {
        {"parse_sqe_layout", test_parse_sqe_layout},
        {"prp_lba_commands_compliant", test_prp_lba_commands_ok},
        {"prp_list_chain_compliant", test_prp_chain_ok},
        {"prp_list_chain_cycle_blocked", test_prp_chain_cycle_blocked},
        {"prp_list_chain_unaligned_blocked", test_prp_chain_unaligned_pointer_blocked},
        {"prp_list_chain_truncated_blocked", test_prp_chain_truncated_blocked},
        {"prp_list_chain_depth_blocked", test_prp_chain_depth_blocked},
        {"prp_page_outside_whitelist_blocked", test_prp_page_outside_whitelist_blocked},
        {"lba_overflow_and_bounds", test_lba_overflow_and_bounds},
        {"cross_tenant_nsid_blocked", test_cross_tenant_nsid_blocked},
        {"admin_smuggle_and_vendor_blocked", test_admin_smuggle_and_vendor_blocked},
        {"sgl_inline_data_ok_and_length_mismatch", test_sgl_inline_data_ok_and_length_mismatch},
        {"sgl_segment_chain_compliant", test_sgl_segment_chain_ok},
        {"sgl_chain_cycle_blocked", test_sgl_chain_cycle_blocked},
        {"sgl_host_physical_page_blocked", test_sgl_host_physical_page_blocked},
        {"sgl_depth_limit_blocked", test_sgl_depth_limit_blocked},
        {"sgl_bad_type_and_memory_fault", test_sgl_bad_type_and_memory_fault},
        {"policy_and_null_inputs", test_policy_and_null_inputs},
    };

    std::printf("nvme_guard unit tests (%zu cases)\n",
                sizeof(tests) / sizeof(tests[0]));
    for (const TestCase& test : tests) {
        const int before = g_failures;
        std::printf("[ RUN  ] %s\n", test.name);
        test.fn();
        if (g_failures == before) {
            std::printf("[ PASS ] %s\n", test.name);
        } else {
            std::printf("[ FAIL ] %s\n", test.name);
        }
    }

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    if (g_failures == 0) {
        std::printf("ALL TESTS PASSED\n");
        return 0;
    }
    std::printf("TESTS FAILED\n");
    return 1;
}
