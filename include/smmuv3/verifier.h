#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace smmuv3 {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// A half-open address interval [base, base + size).  Arithmetic is performed
// with 128-bit intermediates so a malicious size cannot wrap a 64-bit end
// address and accidentally pass an overlap check.
struct Range {
    u64 base{0};
    u64 size{0};

    [[nodiscard]] static Range make(u64 base, u64 size) noexcept;
    [[nodiscard]] bool empty() const noexcept { return size == 0; }
    [[nodiscard]] bool wraps() const noexcept;
    [[nodiscard]] u64 end_exclusive() const noexcept;
    [[nodiscard]] bool contains(u64 address) const noexcept;
    [[nodiscard]] bool contains(const Range& other) const noexcept;
    [[nodiscard]] bool overlaps(const Range& other) const noexcept;
    [[nodiscard]] Range intersect(const Range& other) const noexcept;
    [[nodiscard]] Range clamp(u64 limit) const noexcept;
};

[[nodiscard]] bool operator==(const Range& lhs, const Range& rhs) noexcept;

struct NamedRange {
    std::string name;
    Range range;
};

enum class Granule : u8 {
    Invalid = 0,
    G4K = 1,
    G16K = 2,
    G64K = 3,
};

[[nodiscard]] unsigned granule_page_shift(Granule granule) noexcept;

enum class Severity : u8 {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3,
};

enum class ViolationType : u16 {
    StreamTableBaseMisaligned = 1,
    StreamTableConfigInvalid,
    StreamTableSizeOverflow,
    StreamTableEntryReadFault,
    StreamIdOutOfRange,
    StreamTableEntryInvalid,
    StreamTableEntryReservedBits,
    SteConfigBypassForbidden,
    SteConfigInvalid,
    SteS1FormatInvalid,
    SteS1ContextPointerMisaligned,
    SteS1CdMaxOutOfRange,
    SteS2ConfigInvalid,
    SteS2GranuleInvalid,
    SteS2T0SzInvalid,
    SteS2TtbMisaligned,
    SteS2AddressWidthInvalid,
    SteS2ReservedBits,
    L1StdReadFault,
    L1StdSpanInvalid,
    L1StdL2PointerMisaligned,
    L1StdL2PointerOutOfRange,
    L2StreamTableReadFault,
    VmidCrossDomainConflict,
    CdTableBaseMisaligned,
    SsidOutOfRange,
    CdTableReadFault,
    CdL1DescriptorReadFault,
    CdL1DescriptorInvalid,
    CdL1PointerMisaligned,
    CdInvalid,
    CdReservedBits,
    CdEpd0Set,
    CdT0SzInvalid,
    CdTg0Invalid,
    CdTtb0Misaligned,
    CdIpsInvalid,
    CdIpsOutOfRange,
    PageTableReadFault,
    PageTableBaseMisaligned,
    PageTableDescriptorReservedBits,
    PageTableDescriptorInvalid,
    PageTableAccessFlagFault,
    PageTableBlockInvalid,
    PageTableContiguousInvalid,
    PageTableAddressOverflow,
    Stage1TableStage2Fault,
    Stage1TablePermissionFault,
    Stage1TableProtected,
    Stage2IpaOutOfRange,
    Stage2TranslationFault,
    Stage2PermissionFault,
    Stage2OutputAddressOutOfRange,
    Stage2TableProtected,
    PermissionWriteExecute,
    ProtectedMemoryOverlap,
    ProtectedIpaOverlap,
    UnauthorizedMmio,
    AddressWrap,
    WalkLimitExceeded,
    InternalError,
};

[[nodiscard]] const char* to_string(ViolationType type) noexcept;
[[nodiscard]] const char* to_string(Severity severity) noexcept;

struct DescriptorRef {
    u64 address{0};
    u64 ipa{0};
    bool has_ipa{false};
    unsigned level{0};
};

struct Permissions {
    bool read{false};
    bool write{false};
    bool execute{false};

    [[nodiscard]] static Permissions none() noexcept;
    [[nodiscard]] static Permissions rw() noexcept;
    [[nodiscard]] static Permissions rwx() noexcept;
    [[nodiscard]] Permissions operator&(const Permissions& other) const noexcept;
    [[nodiscard]] bool any() const noexcept { return read || write || execute; }
};

struct Diagnostic {
    ViolationType type{ViolationType::InternalError};
    Severity severity{Severity::Error};
    std::string message;
    u32 stream_id{0};
    u32 ssid{0};
    bool has_ssid{false};
    u32 security_domain{0};
    u64 stream_table_entry_address{0};
    u64 context_descriptor_address{0};
    Range va{};
    Range ipa{};
    Range pa{};
    std::vector<DescriptorRef> descriptors;
};

struct ReachableRange {
    u32 stream_id{0};
    u32 ssid{0};
    bool has_ssid{false};
    u32 security_domain{0};
    Range va{};
    Range ipa{};
    Range pa{};
    Permissions permissions{};
    bool nested{false};
    unsigned stage1_level{0};
    unsigned stage2_level{0};
    u64 stage1_descriptor_pa{0};
    u64 stage1_descriptor_ipa{0};
    u64 stage2_descriptor_pa{0};
};

struct Report {
    std::vector<Diagnostic> diagnostics;
    std::vector<ReachableRange> mappings;

    [[nodiscard]] bool ok() const noexcept;
    [[nodiscard]] bool has(ViolationType type) const noexcept;
    [[nodiscard]] std::size_t count(ViolationType type) const noexcept;
    [[nodiscard]] const Diagnostic* first(ViolationType type) const noexcept;
};

class MemoryReader {
public:
    virtual ~MemoryReader() = default;
    [[nodiscard]] virtual bool read(u64 address, void* destination,
                                    std::size_t size) const = 0;
};

// Sparse page-backed memory used by unit tests and by embedders that already
// keep SMMU tables in a flat buffer.  Reads from an unmapped page fail.
class SparseMemory final : public MemoryReader {
public:
    SparseMemory();
    explicit SparseMemory(u64 base, u64 size);
    ~SparseMemory() override;

    SparseMemory(const SparseMemory&) = delete;
    SparseMemory& operator=(const SparseMemory&) = delete;
    SparseMemory(SparseMemory&&) noexcept;
    SparseMemory& operator=(SparseMemory&&) noexcept;

    bool map(u64 base, u64 size);
    bool write(u64 address, const void* source, std::size_t size);
    bool fill(u64 address, u64 size, u8 value);
    [[nodiscard]] bool is_mapped(u64 address, std::size_t size) const;
    [[nodiscard]] bool read(u64 address, void* destination,
                            std::size_t size) const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct StreamTableGeometry {
    bool two_level{false};
    unsigned log2_size{0};
    unsigned split{0};
    u64 stream_count{0};
    u64 l1_entries{0};
    u64 l1_table_size{0};
    u64 required_alignment{0};
    u64 l2_table_size{0};
};

// Decode STRTAB_BASE/STRTAB_BASE_CFG.  FMT is bits [17:16], SPLIT is bits
// [10:6] and LOG2SIZE is bits [5:0].  LOG2SIZE is the log2 number of stream
// table entries, matching the architectural linear-table equivalent size.
[[nodiscard]] std::optional<StreamTableGeometry> decode_stream_table_config(
    u64 stream_table_base, u64 stream_table_base_cfg,
    std::string* error = nullptr);

using DescriptorBytes = std::array<u8, 64>;

struct StreamTableEntryFields {
    bool decode_ok{false};
    std::string error;
    bool valid{false};
    unsigned config{0};
    unsigned s1_format{0};
    unsigned s1_cd_max{0};
    u64 s1_context_ptr{0};
    u32 s2_vmid{0};
    u64 s2_ttb{0};
    unsigned s2_t0sz{0};
    Granule s2_granule{Granule::Invalid};
    unsigned s2_ps{0};
    bool s2_aa64{false};
    u64 raw[8]{};
};

[[nodiscard]] StreamTableEntryFields decode_ste(const DescriptorBytes& raw);

struct ContextDescriptorFields {
    bool decode_ok{false};
    std::string error;
    bool valid{false};
    bool epd0{false};
    bool epd1{false};
    unsigned t0sz{0};
    Granule tg0{Granule::Invalid};
    u16 asid{0};
    u64 ttb0{0};
    unsigned ips{0};
    unsigned ips_bits{0};
    bool aa64{false};
    u64 raw[8]{};
};

[[nodiscard]] ContextDescriptorFields decode_context_descriptor(
    const DescriptorBytes& raw);

struct StreamBinding {
    u32 stream_id{0};
    u32 security_domain{0};
};

struct SmmuVerifierConfig {
    u64 stream_table_base{0};
    u64 stream_table_base_cfg{0};

    std::vector<StreamBinding> stream_bindings;
    std::vector<NamedRange> protected_physical_regions;
    std::vector<NamedRange> protected_ipa_regions;
    std::vector<NamedRange> mmio_apertures;
    std::vector<NamedRange> authorized_mmio_regions;

    // If empty, run() scans 0 .. min(2^LOG2SIZE, stream_scan_limit)-1.
    std::vector<u32> streams_to_check;
    bool enumerate_all_streams{true};
    u32 stream_scan_limit{4096};

    unsigned max_pa_bits{52};
    unsigned max_ipa_bits{48};
    unsigned max_ssid_bits{20};
    bool forbid_write_execute{true};
    bool verify_all_ssids{true};

    std::size_t max_walk_entries{2'000'000};
    std::size_t max_diagnostics{8192};
};

class Verifier final {
public:
    Verifier(SmmuVerifierConfig config, const MemoryReader& memory);
    ~Verifier();

    Verifier(const Verifier&) = delete;
    Verifier& operator=(const Verifier&) = delete;
    Verifier(Verifier&&) noexcept;
    Verifier& operator=(Verifier&&) noexcept;

    [[nodiscard]] Report run() const;
    [[nodiscard]] Report verify_stream(u32 stream_id) const;
    [[nodiscard]] Report verify_stream(u32 stream_id, u32 ssid) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace smmuv3
