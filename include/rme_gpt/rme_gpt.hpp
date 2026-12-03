// SPDX-License-Identifier: Apache-2.0
//
// rme_gpt - Embeddable C++17 verification library for ARM RME
// Granule Protection Tables (GPT).
//
// The library models the two-level GPT hierarchy defined by the Arm Realm
// Management Extension (FEAT_RME / DDI 0615):
//
//   * Physical Granule Size (PGS)  : 4 KiB / 16 KiB / 64 KiB
//   * Level 0 region size (L0GPTSZ): 1 GiB / 16 GiB / 64 GiB / 512 GiB
//   * Four Physical Address Spaces (PAS / GPI):
//       Root, Realm, Secure, Non-secure
//   * L0 entries are either block descriptors (one PAS for the whole L0
//     region) or table descriptors pointing at an L1 table that assigns
//     individual granules.
//
// The verifier enforces the central RME integrity invariant: every physical
// granule is governed by exactly one effective PAS mapping. It rejects
// cross-domain overlap, L0-block/L1-page aliasing (huge-page vs small-page),
// duplicated coverage, attribute conflicts, alignment/bounds violations,
// non-Root resident GPT table memory and unauthorized monitor callers.
//
// The core API never throws and is free of platform dependencies so it can be
// embedded in a trusted firmware monitor (EL3) as well as host tooling.

#ifndef RME_GPT_RME_GPT_HPP
#define RME_GPT_RME_GPT_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rme_gpt {

constexpr const char* kLibraryVersion = "1.0.0";

// ---------------------------------------------------------------------------
// Geometry (GPCCR_EL3.PGS / L0GPTSZ / PPS)
// ---------------------------------------------------------------------------

enum class GranuleSize : std::uint64_t {
    KB4 = 0x1000ULL,
    KB16 = 0x4000ULL,
    KB64 = 0x10000ULL,
};

std::uint64_t granule_bytes(GranuleSize size) noexcept;
unsigned granule_shift(GranuleSize size) noexcept;  // 12, 14 or 16
const char* granule_size_name(GranuleSize size) noexcept;
bool parse_granule_size(const std::string& text, GranuleSize& out);

enum class L0RegionSize : std::uint64_t {
    GiB1 = (1ULL << 30),
    GiB16 = (1ULL << 34),
    GiB64 = (1ULL << 36),
    GiB512 = (1ULL << 39),
};

std::uint64_t l0_region_bytes(L0RegionSize size) noexcept;
unsigned l0_region_shift(L0RegionSize size) noexcept;  // 30, 34, 36 or 39
const char* l0_region_size_name(L0RegionSize size) noexcept;
bool parse_l0_region_size(const std::string& text, L0RegionSize& out);

struct Geometry {
    GranuleSize granule = GranuleSize::KB4;
    L0RegionSize l0_region = L0RegionSize::GiB1;
    // Protected Physical Address Size (PPS), the span the GPT protects.
    // Defaults to the largest GPCCR_EL3.PPS encoding (48 bits = 256 TiB).
    std::uint64_t protected_bytes = (1ULL << 48);

    std::uint64_t granule_count_per_l0() const noexcept;  // L0 region / PGS
    std::uint64_t l0_entry_count() const noexcept;        // ceil(PPS / L0GPTSZ)
    bool is_valid() const noexcept;                       // coherent geometry
};

// ---------------------------------------------------------------------------
// Physical Address Spaces (GPT Granule Protection Indicator)
// ---------------------------------------------------------------------------

enum class Pas : std::uint8_t {
    Root = 0,
    Secure = 1,
    NonSecure = 2,
    Realm = 3,
};

const char* pas_name(Pas pas) noexcept;       // stable lowercase identifier
const char* pas_display_name(Pas pas) noexcept;
bool parse_pas(const std::string& text, Pas& out);

// Architectural 2-bit GPI encoding stored in GPT descriptors
// (GPI_NS=0b00, GPI_S=0b01, GPI_ROOT=0b10, GPI_REALM=0b11).
std::uint8_t gpi_encoding(Pas pas) noexcept;
Pas pas_from_gpi(std::uint8_t encoding) noexcept;

// ---------------------------------------------------------------------------
// Mapping attributes and monitor principals
// ---------------------------------------------------------------------------

enum class MemoryType : std::uint8_t { Normal, Device };
const char* memory_type_name(MemoryType type) noexcept;
bool parse_memory_type(const std::string& text, MemoryType& out);

enum class AccessMode : std::uint8_t { ReadOnly, ReadWrite };
const char* access_mode_name(AccessMode mode) noexcept;
bool parse_access_mode(const std::string& text, AccessMode& out);

struct MappingAttrs {
    MemoryType memory = MemoryType::Normal;
    AccessMode access = AccessMode::ReadWrite;
    bool executable = true;
    bool shareable = true;

    bool operator==(const MappingAttrs& other) const noexcept {
        return memory == other.memory && access == other.access &&
               executable == other.executable && shareable == other.shareable;
    }
    bool operator!=(const MappingAttrs& other) const noexcept {
        return !(*this == other);
    }
    std::string to_string() const;
};

// At which table granularity a mapping is expressed.
enum class MappingLevel : std::uint8_t {
    Auto = 0,      // resolved to L1 granule granularity
    L0Block = 1,   // one L0 block descriptor covering a whole L0 region
    L1Page = 2,    // L1 granule descriptors (PGS sized)
};

const char* mapping_level_name(MappingLevel level) noexcept;
bool parse_mapping_level(const std::string& text, MappingLevel& out);

// Security-state context that invokes the monitor verification entry point.
enum class Principal : std::uint8_t {
    MonitorEl3 = 0,     // Trusted firmware monitor / EL3 Root firmware
    RootFirmware = 1,   // Other Root-PAS firmware components
    SecureWorld = 2,    // Secure world (S-EL1 / Secure EL1)
    RealmManager = 3,   // RMM / Realm world
    NonSecureWorld = 4, // Normal world
};

const char* principal_name(Principal principal) noexcept;
bool parse_principal(const std::string& text, Principal& out);

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------

enum class IssueCode : std::uint32_t {
    None = 0,
    GeometryError = 1,
    AlignmentError = 2,
    RangeError = 3,
    InvalidRegion = 4,
    DomainOverlap = 5,        // Different PAS claim the same granule span
    CrossLevelAlias = 6,      // L0 block vs L1 page / mixed granularity alias
    DuplicateMapping = 7,     // Same PAS coverage repeated
    HierarchyConflict = 8,     // Inconsistent L0/L1 structure
    StructuralError = 9,      // Missing L1, bad alignment/index/pointer
    AttributeConflict = 10,    // Conflicting attributes on aliased coverage
    AttributePolicyViolation = 11,
    TableMemoryViolation = 12, // GPT table memory not exclusively Root
    AuthorizationDenied = 13, // Caller may not program the target PAS
    InvalidDescriptor = 14,    // Malformed raw descriptor word
    ConfigurationEmpty = 15,
    InternalError = 16,
        UncoveredGranules = 17,    // PPS range lacks any governing entry
};

const char* issue_code_name(IssueCode code) noexcept;  // stable snake_case id
IssueCode issue_code_from_name(const std::string& name);  // None if unknown

enum class Severity : std::uint8_t { Error = 0, Warning = 1, Info = 2 };
const char* severity_name(Severity severity) noexcept;

struct Issue {
    IssueCode code = IssueCode::None;
    Severity severity = Severity::Error;
    std::string message;

    // Physical span (granule aligned when derived from a conflict).
    std::uint64_t address = 0;
    std::uint64_t end = 0;  // exclusive

    // PAS pair involved in an overlap/alias.
    Pas pas_a = Pas::Root;
    Pas pas_b = Pas::Root;
    bool has_pas_pair = false;

    // Human-readable descriptor locations, e.g. "L0[7] block" / "map#2".
    std::string where_a;
    std::string where_b;
};

struct Report {
    std::vector<Issue> issues;
    std::size_t descriptor_count = 0;
    std::size_t overlap_pair_count = 0;

    bool ok() const noexcept;            // No Error-severity issues
    bool has_errors() const noexcept;
    std::size_t error_count() const noexcept;
    std::size_t warning_count() const noexcept;
    std::vector<const Issue*> errors() const;

    // Multi-line human readable report (stable, tool-friendly).
    std::string format_text() const;
};

// ---------------------------------------------------------------------------
// Policy
// ---------------------------------------------------------------------------

struct Policy {
    bool strict_uniqueness = true;             // Same-PAS duplicate -> Error
    bool enforce_alignment = true;
    bool enforce_bounds = true;
    bool enforce_table_root = true;
    bool enforce_device_xn = true;
    bool enforce_authorization = true;
    bool check_full_coverage = false;         // Report uncovered PPS granules

    // Per-principal allowed target PAS set.
    std::vector<std::pair<Principal, std::vector<Pas>>> allowed_pas;

    // RME-safe default: only the EL3 monitor may program any PAS.
    static Policy rme_default();

    Policy& allow(Principal principal, std::initializer_list<Pas> pas_set);
    bool may_assign(Principal principal, Pas pas) const noexcept;
};

// ---------------------------------------------------------------------------
// High-level plan model (range/descriptor oriented)
// ---------------------------------------------------------------------------

struct Region {
    std::uint64_t base = 0;
    std::uint64_t size = 0;
    Pas pas = Pas::NonSecure;
    MappingAttrs attrs{};
    MappingLevel level = MappingLevel::Auto;
    std::string origin;  // Optional descriptor label for diagnostics
};

// Physical range occupied by GPT L0/L1 table memory. In RME the tables
// themselves must reside in Root-PAS memory.
struct TableRange {
    std::uint64_t base = 0;
    std::uint64_t size = 0;
    std::string origin;
};

class Plan {
public:
    Plan(Geometry geometry = Geometry{}) : geometry_(geometry) {}

    const Geometry& geometry() const noexcept { return geometry_; }
    void set_geometry(const Geometry& geometry) { geometry_ = geometry; }

    void add_region(Region region) { regions_.push_back(std::move(region)); }
    void add_table_range(TableRange range) {
        table_ranges_.push_back(std::move(range));
    }
    void add_map(std::uint64_t base, std::uint64_t size, Pas pas,
                 MappingLevel level = MappingLevel::Auto,
                 MappingAttrs attrs = MappingAttrs{},
                 std::string origin = {});

    const std::vector<Region>& regions() const noexcept { return regions_; }
    const std::vector<TableRange>& table_ranges() const noexcept {
        return table_ranges_;
    }
    void clear();

private:
    Geometry geometry_;
    std::vector<Region> regions_;
    std::vector<TableRange> table_ranges_;
};

// ---------------------------------------------------------------------------
// Structured two-level table image (mirrors the hardware GPT)
// ---------------------------------------------------------------------------

struct L1Leaf {
    Pas pas = Pas::Root;
    MappingAttrs attrs{};
    std::uint64_t raw = 0;
    bool has_raw = false;
};

struct L1Table {
    std::uint64_t base = 0;  // Physical base address of the L1 table
    // One entry per logical granule in the parent L0 region. Empty vectors
    // are rejected as structural errors.
    std::vector<std::optional<L1Leaf>> leaf;
    std::string origin;
};

struct L0Slot {
    enum class Kind : std::uint8_t { Invalid = 0, Block = 1, Table = 2 };

    Kind kind = Kind::Invalid;
    Pas block_pas = Pas::Root;
    MappingAttrs block_attrs{};
    std::uint32_t l1_index = 0xFFFFFFFFu;  // Index into TableImage::l1_tables
    std::uint64_t raw = 0;
    bool has_raw = false;
    std::string origin;
};

struct TableImage {
    Geometry geometry;
    std::uint64_t l0_base = 0;  // Physical base of the L0 table
    std::vector<L0Slot> l0_slots;
    std::vector<L1Table> l1_tables;
    // Additional explicitly declared GPT table memory ranges (the L0/L1 bases
    // above are derived automatically).
    std::vector<TableRange> extra_table_ranges;
};

// ---------------------------------------------------------------------------
// Raw 64-bit descriptor codec (RME-style layout)
// ---------------------------------------------------------------------------

namespace descriptor {

// Descriptor type field in bits [1:0].
constexpr std::uint64_t kTypeInvalid = 0b00ULL;
constexpr std::uint64_t kTypeL0Block = 0b01ULL;
constexpr std::uint64_t kTypeL0Table = 0b10ULL;
constexpr std::uint64_t kTypeL1Granule = 0b11ULL;

constexpr unsigned kTypeShift = 0;
constexpr std::uint64_t kTypeMask = 0x3ULL;
constexpr unsigned kGpiShift = 2;
constexpr std::uint64_t kGpiMask = (0x3ULL << kGpiShift);
constexpr unsigned kAddressShift = 12;
constexpr std::uint64_t kAddressMask = ~0xFFFULL;

std::uint64_t encode_l0_block(Pas pas, MappingAttrs attrs = {}) noexcept;
std::uint64_t encode_l0_table(std::uint64_t l1_base) noexcept;
std::uint64_t encode_l1_granule(Pas pas, MappingAttrs attrs = {}) noexcept;

struct Decoded {
    std::uint32_t type = kTypeInvalid;
    Pas pas = Pas::Root;
    std::uint64_t address = 0;  // Address field (bits [63:12])
};

bool decode(std::uint64_t word, Decoded& out) noexcept;
const char* type_name(std::uint32_t type) noexcept;

}  // namespace descriptor

// ---------------------------------------------------------------------------
// Verifier
// ---------------------------------------------------------------------------

class Verifier {
public:
    explicit Verifier(const Policy& policy = Policy::rme_default())
        : policy_(policy) {}

    const Policy& policy() const noexcept { return policy_; }

    // Verify a range/plan configuration (boot-time image or staged requests).
    Report verify(const Plan& plan) const;

    // Walk a structured L0/L1 table image exactly like the GPC walk and
    // verify the resulting granule ownership.
    Report verify(const TableImage& image) const;

    // Verify an incremental monitor submission: candidate = active + requests
    // plus caller authorization for every requested PAS assignment.
    Report verify_submission(const Plan& active,
                             const std::vector<Region>& requests,
                             Principal caller) const;

    // Verify a full candidate activation and authorize every region against
    // the invoking principal.
    Report verify_activation(const Plan& candidate, Principal caller) const;

private:
    Policy policy_;
};

// ---------------------------------------------------------------------------
// Trusted firmware monitor gate
// ---------------------------------------------------------------------------

struct Decision {
    bool accepted = false;
    Report report;
};

// Sink invoked only after a candidate configuration passes verification.
// Returns false (and fills error) if the hardware commit fails; the gate
// then keeps the previously committed configuration.
using CommitSink =
    std::function<bool(const Plan& candidate, std::string& error)>;

class MonitorGate {
public:
    MonitorGate(Geometry geometry, Policy policy, CommitSink sink)
        : geometry_(geometry), verifier_(policy), sink_(std::move(sink)),
          committed_(geometry) {}

    // Activate a complete configuration (e.g. before enabling GPC / GPCCR).
    // The candidate is verified as a whole; on success the sink commits it.
    Decision activate(const Plan& candidate,
                      Principal caller = Principal::MonitorEl3);

    // Submit one mapping change against the committed configuration.
    Decision submit(const Region& request,
                    Principal caller = Principal::MonitorEl3);

    const Plan& committed() const noexcept { return committed_; }
    bool has_committed() const noexcept { return has_committed_; }

private:
    Geometry geometry_;
    Verifier verifier_;
    CommitSink sink_;
    Plan committed_;
    bool has_committed_ = false;
};

// ---------------------------------------------------------------------------
// Convenience one-shot entry point
// ---------------------------------------------------------------------------

// Verify a list of raw mappings with the default RME policy.
Report verify_mappings(const Geometry& geometry,
                       const std::vector<Region>& regions,
                       const Policy& policy = Policy::rme_default());

}  // namespace rme_gpt

#endif  // RME_GPT_RME_GPT_HPP
