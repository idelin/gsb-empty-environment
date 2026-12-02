#ifndef VMSA_AUDIT_HPP
#define VMSA_AUDIT_HPP

#include <array>
#include <cstddef>
#include <cstdint>

namespace vmsa {

inline constexpr std::size_t kTableEntries = 512U;
inline constexpr std::size_t kContiguousEntries = 16U;
inline constexpr std::uint64_t kPageSize = 4096ULL;
inline constexpr std::uint64_t kDescriptorOaMask = 0x0000FFFFFFFFF000ULL;

inline constexpr std::uint64_t kDescriptorTypeMask = 0x3ULL;
inline constexpr std::uint64_t kDescriptorTypeInvalid = 0x0ULL;
inline constexpr std::uint64_t kDescriptorTypeBlock = 0x1ULL;
inline constexpr std::uint64_t kDescriptorTypeReserved = 0x2ULL;
inline constexpr std::uint64_t kDescriptorTypeTableOrPage = 0x3ULL;

inline constexpr std::uint64_t kContiguousBit = 1ULL << 52U;
inline constexpr std::uint64_t kPxnBit = 1ULL << 53U;
inline constexpr std::uint64_t kUxnBit = 1ULL << 54U;
inline constexpr std::uint64_t kPxnTableBit = 1ULL << 59U;
inline constexpr std::uint64_t kUxnTableBit = 1ULL << 60U;

enum class Level : std::uint8_t { L0 = 0U, L1 = 1U, L2 = 2U, L3 = 3U };
enum class DescriptorKind : std::uint8_t {
    Invalid,
    Block,
    Table,
    Page,
    Reserved
};

enum class DescriptorError : std::uint8_t {
    None,
    ReservedType,
    BlockAtUnsupportedLevel,
    TableAtUnsupportedLevel,
    MisalignedOutputAddress
};

enum class WalkStatus : std::uint8_t {
    Ok,
    Unmapped,
    MalformedDescriptor,
    TableUnavailable
};

enum class AuditLayer : std::uint8_t { Stage1, Stage2, Nested };

enum class ViolationCode : std::uint8_t {
    ReservedDescriptor,
    IllegalDescriptorLevel,
    MisalignedOutputAddress,
    TableUnavailable,
    ContiguousUnsupportedLevel,
    ContiguousGroupIncomplete,
    ContiguousGroupMisaligned,
    ContiguousAddressNotSequential,
    ContiguousAttributeMismatch,
    Ret2Usr,
    WriteExecute,
    ProtectedMemoryExposure
};

enum class ProtectedKind : std::uint8_t { HostReserved, Mmio };

constexpr unsigned level_shift(Level level) noexcept {
    switch (level) {
    case Level::L0:
        return 39U;
    case Level::L1:
        return 30U;
    case Level::L2:
        return 21U;
    case Level::L3:
        return 12U;
    }
    return 12U;
}

constexpr std::uint64_t level_size(Level level) noexcept {
    return std::uint64_t{1} << level_shift(level);
}

struct TableView {
    const std::uint64_t* entries{nullptr};
    std::size_t count{0U};
    std::uint64_t physical_base{0U};

    bool valid() const noexcept {
        return entries != nullptr && count == kTableEntries;
    }
};

using TableLookupFn = bool (*)(void*, std::uint64_t, TableView&) noexcept;

struct TableResolver {
    void* context{nullptr};
    TableLookupFn lookup{nullptr};

    bool resolve(std::uint64_t table_base, TableView& out) const noexcept {
        return lookup != nullptr && lookup(context, table_base, out);
    }
};

struct AddressSpace {
    TableView root{};
    TableResolver resolver{};
};

struct Stage1Descriptor {
    std::uint64_t raw{0U};
    Level level{Level::L0};
    DescriptorKind kind{DescriptorKind::Invalid};
    std::uint64_t output_address{0U};

    bool read_only{false};
    bool user_access{false};
    bool pxn{false};
    bool uxn{false};
    bool af{false};
    bool contiguous{false};
    bool not_global{false};
    std::uint8_t attr_index{0U};
    std::uint8_t shareability{0U};

    std::uint8_t ap_table{0U};
    std::uint8_t xn_table{0U};
    bool uxn_table{false};
    bool pxn_table{false};
    bool ns_table{false};

    bool is_leaf() const noexcept {
        return kind == DescriptorKind::Block || kind == DescriptorKind::Page;
    }
};

struct Stage2Descriptor {
    std::uint64_t raw{0U};
    Level level{Level::L0};
    DescriptorKind kind{DescriptorKind::Invalid};
    std::uint64_t output_address{0U};

    std::uint8_t mem_attr{0U};
    std::uint8_t s2ap{0U};
    std::uint8_t shareability{0U};
    bool af{false};
    bool contiguous{false};
    std::uint8_t xn{0U};
    std::uint8_t xn_table{0U};

    bool is_leaf() const noexcept {
        return kind == DescriptorKind::Block || kind == DescriptorKind::Page;
    }

    bool s2_read_allowed() const noexcept {
        return (s2ap & 0x1U) != 0U;
    }

    bool s2_write_allowed() const noexcept {
        return (s2ap & 0x2U) != 0U;
    }

    bool el1_execute_allowed() const noexcept {
        return (xn & 0x2U) == 0U;
    }

    bool el0_execute_allowed() const noexcept {
        return (xn & 0x1U) == 0U;
    }
};

template <typename Descriptor>
struct ParseResult {
    Descriptor descriptor{};
    DescriptorError error{DescriptorError::None};

    bool ok() const noexcept {
        return error == DescriptorError::None;
    }
};

using Stage1ParseResult = ParseResult<Stage1Descriptor>;
using Stage2ParseResult = ParseResult<Stage2Descriptor>;

Stage1ParseResult parse_stage1(std::uint64_t raw, Level level) noexcept;
Stage2ParseResult parse_stage2(std::uint64_t raw, Level level) noexcept;

struct AccessMatrix {
    bool el1_read{false};
    bool el1_write{false};
    bool el1_execute{false};
    bool el0_read{false};
    bool el0_write{false};
    bool el0_execute{false};

    bool writable() const noexcept {
        return el1_write || el0_write;
    }

    bool executable() const noexcept {
        return el1_execute || el0_execute;
    }
};

struct Stage2Permissions {
    bool read{false};
    bool write{false};
    bool el1_execute{false};
    bool el0_execute{false};
};

struct Stage1Restrictions {
    std::uint8_t ap_table{0U};
    bool uxn_table{false};
    bool pxn_table{false};
};

struct Stage2Restrictions {
    std::uint8_t xn_table{0U};
};

struct Stage1WalkResult {
    WalkStatus status{WalkStatus::Unmapped};
    DescriptorError descriptor_error{DescriptorError::None};
    std::uint64_t virtual_address{0U};
    std::uint64_t intermediate_physical_address{0U};
    std::uint64_t mapping_base{0U};
    std::uint64_t mapping_size{0U};
    Level leaf_level{Level::L3};
    std::uint64_t descriptor_address{0U};
    std::uint64_t descriptor{0U};
    Stage1Descriptor leaf{};
    Stage1Restrictions restrictions{};
    AccessMatrix access{};
    bool user_accessible{false};
    bool read_only{false};
    bool pxn{false};
    bool uxn{false};
    TableView leaf_table{};
    std::size_t leaf_index{0U};

    bool valid() const noexcept {
        return status == WalkStatus::Ok;
    }
};

struct Stage2WalkResult {
    WalkStatus status{WalkStatus::Unmapped};
    DescriptorError descriptor_error{DescriptorError::None};
    std::uint64_t intermediate_physical_address{0U};
    std::uint64_t physical_address{0U};
    std::uint64_t mapping_base{0U};
    std::uint64_t mapping_size{0U};
    Level leaf_level{Level::L3};
    std::uint64_t descriptor_address{0U};
    std::uint64_t descriptor{0U};
    Stage2Descriptor leaf{};
    Stage2Restrictions restrictions{};
    Stage2Permissions access{};
    TableView leaf_table{};
    std::size_t leaf_index{0U};

    bool valid() const noexcept {
        return status == WalkStatus::Ok;
    }
};

struct NestedWalkResult {
    WalkStatus status{WalkStatus::Unmapped};
    Stage1WalkResult stage1{};
    Stage2WalkResult stage2{};
    AccessMatrix access{};

    bool valid() const noexcept {
        return status == WalkStatus::Ok;
    }
};

struct ProtectedRange {
    std::uint64_t base{0U};
    std::uint64_t size{0U};
    ProtectedKind kind{ProtectedKind::HostReserved};
};

struct AuditPolicy {
    const ProtectedRange* protected_ranges{nullptr};
    std::size_t protected_range_count{0U};
    bool enforce_ret2usr{true};
    bool enforce_wx{true};
};

struct Violation {
    ViolationCode code{ViolationCode::TableUnavailable};
    AuditLayer layer{AuditLayer::Stage1};
    Level level{Level::L0};
    std::uint64_t descriptor_address{0U};
    std::uint64_t input_address{0U};
    std::uint64_t output_address{0U};
    std::uint64_t descriptor{0U};
};

class AuditReport {
public:
    static constexpr std::size_t capacity = 256U;

    void add(const Violation& violation) noexcept {
        if (size_ < capacity) {
            violations_[size_] = violation;
            ++size_;
        } else {
            truncated_ = true;
        }
    }

    void append(const AuditReport& other) noexcept {
        for (std::size_t i = 0U; i < other.size_; ++i) {
            add(other.violations_[i]);
        }
        if (other.truncated_) {
            truncated_ = true;
        }
    }

    bool clean() const noexcept {
        return size_ == 0U && !truncated_;
    }

    bool truncated() const noexcept {
        return truncated_;
    }

    std::size_t size() const noexcept {
        return size_;
    }

    const Violation* data() const noexcept {
        return violations_.data();
    }

    const Violation& operator[](std::size_t index) const noexcept {
        return violations_[index];
    }

    bool contains(ViolationCode code) const noexcept {
        for (std::size_t i = 0U; i < size_; ++i) {
            if (violations_[i].code == code) {
                return true;
            }
        }
        return false;
    }

private:
    std::array<Violation, capacity> violations_{};
    std::size_t size_{0U};
    bool truncated_{false};
};

class DescriptorArena {
public:
    DescriptorArena(const std::uint64_t* words,
                    std::size_t word_count,
                    std::uint64_t physical_base) noexcept;

    bool resolve(std::uint64_t table_base, TableView& out) const noexcept;

    static bool lookup(void* context,
                       std::uint64_t table_base,
                       TableView& out) noexcept;

    TableResolver resolver() const noexcept;

private:
    const std::uint64_t* words_;
    std::size_t word_count_;
    std::uint64_t physical_base_;
};

class Auditor {
public:
    Auditor(AddressSpace stage1,
            AddressSpace stage2,
            AuditPolicy policy = AuditPolicy{}) noexcept;

    Stage1WalkResult walk_stage1(std::uint64_t virtual_address) const noexcept;
    Stage2WalkResult walk_stage2(std::uint64_t intermediate_physical_address) const noexcept;
    NestedWalkResult walk(std::uint64_t virtual_address) const noexcept;

    AuditReport audit_address(std::uint64_t virtual_address) const;
    AuditReport audit_stage1_tables() const;
    AuditReport audit_stage2_tables() const;
    AuditReport audit_tables() const;
    AuditReport audit() const;

private:
    AddressSpace stage1_;
    AddressSpace stage2_;
    AuditPolicy policy_;
};

const char* to_string(DescriptorError error) noexcept;
const char* to_string(WalkStatus status) noexcept;
const char* to_string(ViolationCode code) noexcept;
const char* to_string(AuditLayer layer) noexcept;

} // namespace vmsa

#endif
