// rme_gpt core verification engine. See include/rme_gpt/rme_gpt.hpp.

#include "rme_gpt/rme_gpt.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace rme_gpt {

namespace {

std::string to_lower(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

std::string trim(const std::string& text) {
    const char* ws = " \t\r\n";
    std::size_t begin = text.find_first_not_of(ws);
    if (begin == std::string::npos) return {};
    std::size_t end = text.find_last_not_of(ws);
    return text.substr(begin, end - begin + 1);
}

std::string hex(std::uint64_t value) {
    static const char digits[] = "0123456789abcdef";
    std::string out = "0x";
    bool started = false;
    for (int shift = 60; shift >= 0; shift -= 4) {
        unsigned nibble = static_cast<unsigned>((value >> shift) & 0xFULL);
        if (nibble != 0 || started || shift == 0) {
            out.push_back(digits[nibble]);
            started = true;
        }
    }
    return out;
}

// Parse a size token such as "4K", "16KiB", "1G", "0x1000".
bool parse_size_token(const std::string& raw, std::uint64_t& out) {
    std::string text = trim(to_lower(raw));
    if (text.empty()) return false;
    std::uint64_t multiplier = 1;
    if (text.rfind("0x", 0) == 0) {
        char* end = nullptr;
        unsigned long long value = std::strtoull(text.c_str(), &end, 16);
        if (end == text.c_str() || *end != '\0') return false;
        out = static_cast<std::uint64_t>(value);
        return true;
    }
    std::size_t digit_end = 0;
    while (digit_end < text.size() &&
           std::isdigit(static_cast<unsigned char>(text[digit_end]))) {
        ++digit_end;
    }
    if (digit_end == 0) return false;
    std::uint64_t number = 0;
    for (std::size_t i = 0; i < digit_end; ++i) {
        number = number * 10 + static_cast<std::uint64_t>(text[i] - '0');
    }
    std::string suffix = text.substr(digit_end);
    if (suffix.empty() || suffix == "b") {
        multiplier = 1;
    } else if (suffix == "k" || suffix == "kb" || suffix == "kib") {
        multiplier = 1024ULL;
    } else if (suffix == "m" || suffix == "mb" || suffix == "mib") {
        multiplier = 1024ULL * 1024;
    } else if (suffix == "g" || suffix == "gb" || suffix == "gib") {
        multiplier = 1024ULL * 1024 * 1024;
    } else if (suffix == "t" || suffix == "tb" || suffix == "tib") {
        multiplier = 1024ULL * 1024 * 1024 * 1024;
    } else {
        return false;
    }
    out = number * multiplier;
    return true;
}

Issue make_issue(IssueCode code, Severity severity, std::string message,
                 std::uint64_t address = 0, std::uint64_t end = 0) {
    Issue issue;
    issue.code = code;
    issue.severity = severity;
    issue.message = std::move(message);
    issue.address = address;
    issue.end = end;
    return issue;
}

void sort_issues(Report& report) {
    std::sort(report.issues.begin(), report.issues.end(),
              [](const Issue& a, const Issue& b) {
                  int rank_a = static_cast<int>(a.severity);  // Error=0 first
                  int rank_b = static_cast<int>(b.severity);
                  if (rank_a != rank_b) return rank_a < rank_b;
                  if (a.address != b.address) return a.address < b.address;
                  return static_cast<std::uint32_t>(a.code) <
                         static_cast<std::uint32_t>(b.code);
              });
}

struct CoverageItem {
    std::uint64_t base = 0;
    std::uint64_t end = 0;
    Pas pas = Pas::Root;
    MappingAttrs attrs{};
    MappingLevel level = MappingLevel::Auto;
    std::uint64_t unit = 1;
    std::string location;
};

// Check that GPT table memory is exclusively owned by Root PAS.
void check_table_ranges(const std::vector<TableRange>& tables,
                       const std::vector<CoverageItem>& items,
                       const Policy& policy, Report& report) {
    if (!policy.enforce_table_root) return;
    for (const TableRange& table : tables) {
        if (table.size == 0 || table.base > UINT64_MAX - table.size) {
            report.issues.push_back(make_issue(
                IssueCode::InvalidRegion, Severity::Error,
                "GPT table memory range has an invalid size", table.base,
                table.base));
            continue;
        }
        const std::uint64_t table_end = table.base + table.size;
        bool covered = false;
        bool non_root_overlap = false;
        Pas intruder = Pas::Root;
        std::string intruder_location;
        for (const CoverageItem& item : items) {
            if (item.base < table_end && table.base < item.end) {
                covered = true;
                if (item.pas != Pas::Root) {
                    non_root_overlap = true;
                    intruder = item.pas;
                    intruder_location = item.location;
                }
            }
        }
        const std::string where =
            table.origin.empty() ? "GPT table memory" : table.origin;
        if (!covered) {
            report.issues.push_back(make_issue(
                IssueCode::TableMemoryViolation, Severity::Error,
                where + " at " + hex(table.base) + "-" + hex(table_end) +
                    " is not covered by any GPT mapping; GPT table pages must "
                    "be assigned GPI_ROOT",
                table.base, table_end));
        } else if (non_root_overlap) {
            Issue issue = make_issue(
                IssueCode::TableMemoryViolation, Severity::Error,
                where + " at " + hex(table.base) + "-" + hex(table_end) +
                    " overlaps " + pas_name(intruder) + " mapping '" +
                    intruder_location +
                    "'; GPT tables must reside in Root-PAS memory to prevent "
                    "table tampering and cross-domain aliasing",
                table.base, table_end);
            issue.has_pas_pair = true;
            issue.pas_a = Pas::Root;
            issue.pas_b = intruder;
            issue.where_a = where;
            issue.where_b = intruder_location;
            report.issues.push_back(std::move(issue));
        }
    }
}

// Sweep all coverage intervals and detect granule-level uniqueness violations.
void detect_overlaps(std::vector<CoverageItem>& items, const Geometry& geo,
                     const Policy& policy, Report& report) {
    std::sort(items.begin(), items.end(), [](const CoverageItem& a,
                                             const CoverageItem& b) {
        if (a.base != b.base) return a.base < b.base;
        return a.end < b.end;
    });

    const std::uint64_t granule = granule_bytes(geo.granule);
    const std::uint64_t granule_mask = granule - 1;

    for (std::size_t i = 0; i < items.size(); ++i) {
        for (std::size_t j = i + 1;
             j < items.size() && items[j].base < items[i].end; ++j) {
            const CoverageItem& a = items[i];
            const CoverageItem& b = items[j];
            const std::uint64_t overlap_lo = std::max(a.base, b.base);
            const std::uint64_t overlap_hi = std::min(a.end, b.end);
            if (overlap_lo >= overlap_hi) continue;

            ++report.overlap_pair_count;

            const std::uint64_t conflict_addr = overlap_lo & ~granule_mask;
            std::uint64_t conflict_end =
                (overlap_hi + granule_mask) & ~granule_mask;
            if (conflict_end < overlap_hi) conflict_end = overlap_hi;

            const bool cross_level =
                (a.level != b.level) || (a.unit != b.unit);

            if (a.pas != b.pas) {
                const IssueCode code = cross_level
                                           ? IssueCode::CrossLevelAlias
                                           : IssueCode::DomainOverlap;
                std::string message;
                if (cross_level) {
                    message =
                        "Cross-level / large-page-small-page alias at " +
                        hex(conflict_addr) + "-" + hex(conflict_end) +
                        ": " + mapping_level_name(a.level) + " descriptor '" +
                        a.location + "' assigns " + pas_name(a.pas) +
                        " while " + mapping_level_name(b.level) +
                        " descriptor '" + b.location + "' assigns " +
                        pas_name(b.pas) +
                        "; the same physical granule would be reachable in two "
                        "PAS domains";
                } else {
                    message =
                        "PAS domain overlap at " + hex(conflict_addr) + "-" +
                        hex(conflict_end) + ": '" + a.location +
                        " assigns " + pas_name(a.pas) + " and '" + b.location +
                        "' assigns " + pas_name(b.pas) +
                        "; a physical granule must have exactly one PAS owner";
                }
                Issue issue = make_issue(code, Severity::Error,
                                         std::move(message), conflict_addr,
                                         conflict_end);
                issue.has_pas_pair = true;
                issue.pas_a = a.pas;
                issue.pas_b = b.pas;
                issue.where_a = a.location;
                issue.where_b = b.location;
                report.issues.push_back(std::move(issue));
            } else if (cross_level) {
                Issue issue = make_issue(
                    IssueCode::HierarchyConflict, Severity::Error,
                    "Hierarchy conflict at " + hex(conflict_addr) + "-" +
                        hex(conflict_end) + ": L0 block mapping '" + a.location +
                        "' and fine-grained L1 mapping '" + b.location +
                        "' both cover the same L0 region; an L0 slot must be "
                        "either a block descriptor or a table descriptor, not "
                        "both",
                    conflict_addr, conflict_end);
                issue.has_pas_pair = true;
                issue.pas_a = a.pas;
                issue.pas_b = b.pas;
                issue.where_a = a.location;
                issue.where_b = b.location;
                report.issues.push_back(std::move(issue));
            } else if (policy.strict_uniqueness) {
                report.issues.push_back(make_issue(
                    IssueCode::DuplicateMapping, Severity::Error,
                    "Duplicate coverage of " + hex(conflict_addr) + "-" +
                        hex(conflict_end) + " by '" + a.location +
                        "' and '" + b.location + "' (both " +
                        pas_name(a.pas) +
                        "); the GPT must contain a single governing descriptor "
                        "per granule",
                    conflict_addr, conflict_end));
            } else {
                report.issues.push_back(make_issue(
                    IssueCode::DuplicateMapping, Severity::Warning,
                    "Redundant duplicate coverage of " +
                        hex(conflict_addr) + "-" + hex(conflict_end) +
                        " by '" + a.location + "' and '" + b.location +
                        "' (both " + pas_name(a.pas) + ")",
                    conflict_addr, conflict_end));
            }

            if (a.attrs != b.attrs) {
                Issue attr_issue = make_issue(
                    IssueCode::AttributeConflict, Severity::Error,
                    "Attribute conflict on aliased granule span " +
                        hex(conflict_addr) + "-" + hex(conflict_end) +
                        ": '" + a.location + "' attributes [" +
                        a.attrs.to_string() + "] vs '" + b.location +
                        "' attributes [" + b.attrs.to_string() + "]",
                    conflict_addr, conflict_end);
                attr_issue.where_a = a.location;
                attr_issue.where_b = b.location;
                report.issues.push_back(std::move(attr_issue));
            }
        }
    }
}

// Optional completeness check: every granule inside PPS should be covered.
void check_full_coverage(const std::vector<CoverageItem>& items,
                        const Geometry& geo, Report& report) {
    std::uint64_t cursor = 0;
    for (const CoverageItem& item : items) {
        if (item.base > cursor) {
            const std::uint64_t gap_end =
                std::min(item.base, geo.protected_bytes);
            if (cursor < gap_end) {
                report.issues.push_back(make_issue(
                    IssueCode::UncoveredGranules, Severity::Warning,
                    "Physical range " + hex(cursor) + "-" + hex(gap_end) +
                        " is not covered by any GPT mapping; granules without "
                        "a valid descriptor trigger Granule Protection faults",
                    cursor, gap_end));
            }
        }
        cursor = std::max(cursor, item.end);
        if (cursor >= geo.protected_bytes) break;
    }
    if (cursor < geo.protected_bytes) {
        report.issues.push_back(make_issue(
            IssueCode::UncoveredGranules, Severity::Warning,
            "Physical range " + hex(cursor) + "-" +
                hex(geo.protected_bytes) +
                " is not covered by any GPT mapping",
            cursor, geo.protected_bytes));
    }
}

void append_authorization(Report& report, const Policy& policy,
                           const std::vector<Region>& requests,
                           Principal caller) {
    if (!policy.enforce_authorization) return;
    for (const Region& request : requests) {
        if (!policy.may_assign(caller, request.pas)) {
            Issue issue = make_issue(
                IssueCode::AuthorizationDenied, Severity::Error,
                "Caller '" + std::string(principal_name(caller)) +
                    "' is not authorized to program " + pas_name(request.pas) +
                    " PAS mappings; GPT updates must be issued by the trusted "
                    "firmware monitor (EL3 Root)",
                request.base, request.base + request.size);
            issue.has_pas_pair = true;
            issue.pas_a = request.pas;
            issue.where_a = principal_name(caller);
            issue.where_b = request.origin.empty() ? "mapping request"
                                                   : request.origin;
            report.issues.push_back(std::move(issue));
        }
    }
    sort_issues(report);
}

void check_raw_slot(const L0Slot& slot, Report& report, std::string location) {
    if (!slot.has_raw) return;
    descriptor::Decoded decoded{};
    descriptor::decode(slot.raw, decoded);
    std::uint32_t expected = descriptor::kTypeInvalid;
    if (slot.kind == L0Slot::Kind::Block) expected = descriptor::kTypeL0Block;
    if (slot.kind == L0Slot::Kind::Table) expected = descriptor::kTypeL0Table;
    if (decoded.type != expected) {
        report.issues.push_back(make_issue(
            IssueCode::InvalidDescriptor, Severity::Error,
            location + " raw descriptor word " + hex(slot.raw) +
                " encodes type '" + descriptor::type_name(decoded.type) +
                "' but the modeled slot kind is '" +
                (slot.kind == L0Slot::Kind::Block
                     ? "block"
                     : slot.kind == L0Slot::Kind::Table ? "table" : "invalid") +
                "'",
            0, 0));
    } else if (slot.kind == L0Slot::Kind::Block &&
               decoded.pas != slot.block_pas) {
        report.issues.push_back(make_issue(
            IssueCode::InvalidDescriptor, Severity::Error,
            location + " raw block descriptor GPI " +
                pas_name(decoded.pas) + " disagrees with modeled PAS " +
                pas_name(slot.block_pas),
            0, 0));
    }
}

void check_raw_leaf(const L1Leaf& leaf, const std::string& location,
                    Report& report) {
    if (!leaf.has_raw) return;
    descriptor::Decoded decoded{};
    descriptor::decode(leaf.raw, decoded);
    if (decoded.type != descriptor::kTypeL1Granule) {
        report.issues.push_back(make_issue(
            IssueCode::InvalidDescriptor, Severity::Error,
            location + " raw word " + hex(leaf.raw) +
                " does not encode an L1 granule descriptor (type '" +
                descriptor::type_name(decoded.type) + "')",
            0, 0));
    } else if (decoded.pas != leaf.pas) {
        report.issues.push_back(make_issue(
            IssueCode::InvalidDescriptor, Severity::Error,
            location + " raw L1 descriptor GPI " + pas_name(decoded.pas) +
                " disagrees with modeled PAS " + pas_name(leaf.pas),
            0, 0));
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------

std::uint64_t granule_bytes(GranuleSize size) noexcept {
    return static_cast<std::uint64_t>(size);
}

unsigned granule_shift(GranuleSize size) noexcept {
    switch (size) {
        case GranuleSize::KB4: return 12;
        case GranuleSize::KB16: return 14;
        case GranuleSize::KB64: return 16;
    }
    return 12;
}

const char* granule_size_name(GranuleSize size) noexcept {
    switch (size) {
        case GranuleSize::KB4: return "4KiB";
        case GranuleSize::KB16: return "16KiB";
        case GranuleSize::KB64: return "64KiB";
    }
    return "unknown";
}

bool parse_granule_size(const std::string& text, GranuleSize& out) {
    std::uint64_t value = 0;
    if (!parse_size_token(text, value)) return false;
    switch (value) {
        case 0x1000ULL: out = GranuleSize::KB4; return true;
        case 0x4000ULL: out = GranuleSize::KB16; return true;
        case 0x10000ULL: out = GranuleSize::KB64; return true;
        default: return false;
    }
}

std::uint64_t l0_region_bytes(L0RegionSize size) noexcept {
    return static_cast<std::uint64_t>(size);
}

unsigned l0_region_shift(L0RegionSize size) noexcept {
    switch (size) {
        case L0RegionSize::GiB1: return 30;
        case L0RegionSize::GiB16: return 34;
        case L0RegionSize::GiB64: return 36;
        case L0RegionSize::GiB512: return 39;
    }
    return 30;
}

const char* l0_region_size_name(L0RegionSize size) noexcept {
    switch (size) {
        case L0RegionSize::GiB1: return "1GiB";
        case L0RegionSize::GiB16: return "16GiB";
        case L0RegionSize::GiB64: return "64GiB";
        case L0RegionSize::GiB512: return "512GiB";
    }
    return "unknown";
}

bool parse_l0_region_size(const std::string& text, L0RegionSize& out) {
    std::uint64_t value = 0;
    if (!parse_size_token(text, value)) return false;
    switch (value) {
        case (1ULL << 30): out = L0RegionSize::GiB1; return true;
        case (1ULL << 34): out = L0RegionSize::GiB16; return true;
        case (1ULL << 36): out = L0RegionSize::GiB64; return true;
        case (1ULL << 39): out = L0RegionSize::GiB512; return true;
        default: return false;
    }
}

std::uint64_t Geometry::granule_count_per_l0() const noexcept {
    return l0_region_bytes(l0_region) / granule_bytes(granule);
}

std::uint64_t Geometry::l0_entry_count() const noexcept {
    const std::uint64_t region = l0_region_bytes(l0_region);
    if (protected_bytes == 0) return 0;
    return (protected_bytes + region - 1) / region;
}

bool Geometry::is_valid() const noexcept {
    return protected_bytes != 0 &&
           l0_region_bytes(l0_region) <= protected_bytes;
}

// ---------------------------------------------------------------------------
// PAS
// ---------------------------------------------------------------------------

const char* pas_name(Pas pas) noexcept {
    switch (pas) {
        case Pas::Root: return "root";
        case Pas::Secure: return "secure";
        case Pas::NonSecure: return "non-secure";
        case Pas::Realm: return "realm";
    }
    return "unknown";
}

const char* pas_display_name(Pas pas) noexcept {
    switch (pas) {
        case Pas::Root: return "Root (GPI_ROOT)";
        case Pas::Secure: return "Secure (GPI_SECURE)";
        case Pas::NonSecure: return "Non-secure (GPI_NS)";
        case Pas::Realm: return "Realm (GPI_REALM)";
    }
    return "unknown";
}

bool parse_pas(const std::string& text, Pas& out) {
    const std::string t = trim(to_lower(text));
    if (t == "root" || t == "rt" || t == "gpi_root" || t == "root-pas" ||
        t == "根" || t == "根域") {
        out = Pas::Root;
        return true;
    }
    if (t == "secure" || t == "s" || t == "gpi_secure" || t == "secure-pas" ||
        t == "安全" || t == "安全域") {
        out = Pas::Secure;
        return true;
    }
    if (t == "non-secure" || t == "nonsecure" || t == "non_secure" ||
        t == "ns" || t == "gpi_ns" || t == "non-secure-pas" ||
        t == "非安全" || t == "非安全域") {
        out = Pas::NonSecure;
        return true;
    }
    if (t == "realm" || t == "rl" || t == "gpi_realm" || t == "realm-pas" ||
        t == "领域" || t == " Realm") {
        out = Pas::Realm;
        return true;
    }
    return false;
}

std::uint8_t gpi_encoding(Pas pas) noexcept {
    switch (pas) {
        case Pas::NonSecure: return 0b00;
        case Pas::Secure: return 0b01;
        case Pas::Root: return 0b10;
        case Pas::Realm: return 0b11;
    }
    return 0;
}

Pas pas_from_gpi(std::uint8_t encoding) noexcept {
    switch (encoding & 0x3U) {
        case 0b00: return Pas::NonSecure;
        case 0b01: return Pas::Secure;
        case 0b10: return Pas::Root;
        default: return Pas::Realm;
    }
}

// ---------------------------------------------------------------------------
// Attributes / levels / principals
// ---------------------------------------------------------------------------

const char* memory_type_name(MemoryType type) noexcept {
    return type == MemoryType::Device ? "device" : "normal";
}

bool parse_memory_type(const std::string& text, MemoryType& out) {
    const std::string t = trim(to_lower(text));
    if (t == "normal" || t == "n" || t == "wb") {
        out = MemoryType::Normal;
        return true;
    }
    if (t == "device" || t == "d" || t == "dev") {
        out = MemoryType::Device;
        return true;
    }
    return false;
}

const char* access_mode_name(AccessMode mode) noexcept {
    return mode == AccessMode::ReadOnly ? "ro" : "rw";
}

bool parse_access_mode(const std::string& text, AccessMode& out) {
    const std::string t = trim(to_lower(text));
    if (t == "ro" || t == "read-only" || t == "readonly" || t == "r") {
        out = AccessMode::ReadOnly;
        return true;
    }
    if (t == "rw" || t == "read-write" || t == "readwrite" || t == "rw") {
        out = AccessMode::ReadWrite;
        return true;
    }
    return false;
}

std::string MappingAttrs::to_string() const {
    std::ostringstream stream;
    stream << memory_type_name(memory) << "-" << access_mode_name(access)
           << (executable ? "-exec" : "-xn")
           << (shareable ? "-sh" : "-nsh");
    return stream.str();
}

const char* mapping_level_name(MappingLevel level) noexcept {
    switch (level) {
        case MappingLevel::Auto: return "auto";
        case MappingLevel::L0Block: return "l0-block";
        case MappingLevel::L1Page: return "l1-page";
    }
    return "unknown";
}

bool parse_mapping_level(const std::string& text, MappingLevel& out) {
    const std::string t = trim(to_lower(text));
    if (t == "auto" || t == "any" || t == "default") {
        out = MappingLevel::Auto;
        return true;
    }
    if (t == "l0" || t == "l0-block" || t == "block" || t == "huge" ||
        t == "large") {
        out = MappingLevel::L0Block;
        return true;
    }
    if (t == "l1" || t == "l1-page" || t == "page" || t == "granule" ||
        t == "fine") {
        out = MappingLevel::L1Page;
        return true;
    }
    return false;
}

const char* principal_name(Principal principal) noexcept {
    switch (principal) {
        case Principal::MonitorEl3: return "monitor-el3";
        case Principal::RootFirmware: return "root-firmware";
        case Principal::SecureWorld: return "secure-world";
        case Principal::RealmManager: return "realm-manager";
        case Principal::NonSecureWorld: return "non-secure-world";
    }
    return "unknown";
}

bool parse_principal(const std::string& text, Principal& out) {
    const std::string t = trim(to_lower(text));
    if (t == "monitor" || t == "monitor-el3" || t == "el3" || t == "root") {
        out = Principal::MonitorEl3;
        return true;
    }
    if (t == "root-firmware" || t == "rootfw") {
        out = Principal::RootFirmware;
        return true;
    }
    if (t == "secure" || t == "secure-world" || t == "s-el1") {
        out = Principal::SecureWorld;
        return true;
    }
    if (t == "rmm" || t == "realm" || t == "realm-manager") {
        out = Principal::RealmManager;
        return true;
    }
    if (t == "ns" || t == "non-secure" || t == "non-secure-world" ||
        t == "normal") {
        out = Principal::NonSecureWorld;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Issue codes and reports
// ---------------------------------------------------------------------------

const char* issue_code_name(IssueCode code) noexcept {
    switch (code) {
        case IssueCode::None: return "none";
        case IssueCode::GeometryError: return "geometry-error";
        case IssueCode::AlignmentError: return "alignment-error";
        case IssueCode::RangeError: return "range-error";
        case IssueCode::InvalidRegion: return "invalid-region";
        case IssueCode::DomainOverlap: return "domain-overlap";
        case IssueCode::CrossLevelAlias: return "cross-level-alias";
        case IssueCode::DuplicateMapping: return "duplicate-mapping";
        case IssueCode::HierarchyConflict: return "hierarchy-conflict";
        case IssueCode::StructuralError: return "structural-error";
        case IssueCode::AttributeConflict: return "attribute-conflict";
        case IssueCode::AttributePolicyViolation:
            return "attribute-policy-violation";
        case IssueCode::TableMemoryViolation:
            return "table-memory-violation";
        case IssueCode::AuthorizationDenied: return "authorization-denied";
        case IssueCode::InvalidDescriptor: return "invalid-descriptor";
        case IssueCode::ConfigurationEmpty: return "configuration-empty";
        case IssueCode::UncoveredGranules: return "uncovered-granules";
        case IssueCode::InternalError: return "internal-error";
    }
    return "unknown";
}

IssueCode issue_code_from_name(const std::string& name) {
    const std::string normalized = trim(to_lower(name));
    for (std::uint32_t code = 1;
         code <= static_cast<std::uint32_t>(IssueCode::UncoveredGranules);
         ++code) {
        const IssueCode value = static_cast<IssueCode>(code);
        if (normalized == issue_code_name(value)) return value;
    }
    return IssueCode::None;
}

const char* severity_name(Severity severity) noexcept {
    switch (severity) {
        case Severity::Error: return "ERROR";
        case Severity::Warning: return "WARNING";
        case Severity::Info: return "INFO";
    }
    return "?";
}

bool Report::ok() const noexcept { return !has_errors(); }

bool Report::has_errors() const noexcept {
    for (const Issue& issue : issues) {
        if (issue.severity == Severity::Error) return true;
    }
    return false;
}

std::size_t Report::error_count() const noexcept {
    std::size_t count = 0;
    for (const Issue& issue : issues) {
        if (issue.severity == Severity::Error) ++count;
    }
    return count;
}

std::size_t Report::warning_count() const noexcept {
    std::size_t count = 0;
    for (const Issue& issue : issues) {
        if (issue.severity == Severity::Warning) ++count;
    }
    return count;
}

std::vector<const Issue*> Report::errors() const {
    std::vector<const Issue*> result;
    for (const Issue& issue : issues) {
        if (issue.severity == Severity::Error) result.push_back(&issue);
    }
    return result;
}

std::string Report::format_text() const {
    std::ostringstream out;
    out << "rme_gpt verification report\n";
    out << "  descriptors checked : " << descriptor_count << '\n';
    out << "  overlapping pairs   : " << overlap_pair_count << '\n';
    out << "  issues              : " << error_count() << " error(s), "
        << warning_count() << " warning(s)\n";
    if (ok()) {
        out << "  RESULT              : PASS (configuration safe to commit)\n";
    } else {
        out << "  RESULT              : BLOCKED (configuration must not be "
               "applied)\n";
    }
    for (const Issue& issue : issues) {
        out << "[" << severity_name(issue.severity) << "] "
            << issue_code_name(issue.code) << '\n';
        out << "  " << issue.message << '\n';
        if (issue.address != 0 || issue.end != 0) {
            out << "  address: " << hex(issue.address) << " - "
                << hex(issue.end) << '\n';
        }
        if (issue.has_pas_pair) {
            out << "  PAS: " << pas_display_name(issue.pas_a) << "  <->  "
                << pas_display_name(issue.pas_b) << '\n';
        }
        if (!issue.where_a.empty()) out << "  where A: " << issue.where_a << '\n';
        if (!issue.where_b.empty()) out << "  where B: " << issue.where_b << '\n';
    }
    return out.str();
}

// ---------------------------------------------------------------------------
// Policy
// ---------------------------------------------------------------------------

Policy Policy::rme_default() {
    Policy policy;
    policy.allowed_pas = {
        {Principal::MonitorEl3,
         {Pas::Root, Pas::Secure, Pas::NonSecure, Pas::Realm}},
        {Principal::RootFirmware, {Pas::Root}},
        {Principal::SecureWorld, {}},
        {Principal::RealmManager, {}},
        {Principal::NonSecureWorld, {}},
    };
    return policy;
}

Policy& Policy::allow(Principal principal,
                      std::initializer_list<Pas> pas_set) {
    std::vector<Pas> values(pas_set.begin(), pas_set.end());
    for (auto& entry : allowed_pas) {
        if (entry.first == principal) {
            entry.second = std::move(values);
            return *this;
        }
    }
    allowed_pas.emplace_back(principal, std::move(values));
    return *this;
}

bool Policy::may_assign(Principal principal, Pas pas) const noexcept {
    for (const auto& entry : allowed_pas) {
        if (entry.first != principal) continue;
        for (Pas allowed : entry.second) {
            if (allowed == pas) return true;
        }
        return false;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Plan
// ---------------------------------------------------------------------------

void Plan::add_map(std::uint64_t base, std::uint64_t size, Pas pas,
                  MappingLevel level, MappingAttrs attrs,
                  std::string origin) {
    regions_.push_back(Region{base, size, pas, attrs, level, std::move(origin)});
}

void Plan::clear() {
    regions_.clear();
    table_ranges_.clear();
}

// ---------------------------------------------------------------------------
// Descriptor codec
// ---------------------------------------------------------------------------

namespace descriptor {

std::uint64_t encode_l0_block(Pas pas, MappingAttrs) noexcept {
    return kTypeL0Block |
           (static_cast<std::uint64_t>(gpi_encoding(pas)) << kGpiShift);
}

std::uint64_t encode_l0_table(std::uint64_t l1_base) noexcept {
    return kTypeL0Table | (l1_base & kAddressMask);
}

std::uint64_t encode_l1_granule(Pas pas, MappingAttrs) noexcept {
    return kTypeL1Granule |
           (static_cast<std::uint64_t>(gpi_encoding(pas)) << kGpiShift);
}

bool decode(std::uint64_t word, Decoded& out) noexcept {
    out.type = static_cast<std::uint32_t>(word & kTypeMask);
    const std::uint8_t gpi =
        static_cast<std::uint8_t>((word & kGpiMask) >> kGpiShift);
    out.pas = pas_from_gpi(gpi);
    out.address = word & kAddressMask;
    return true;
}

const char* type_name(std::uint32_t type) noexcept {
    switch (type & kTypeMask) {
        case kTypeInvalid: return "invalid";
        case kTypeL0Block: return "l0-block";
        case kTypeL0Table: return "l0-table";
        case kTypeL1Granule: return "l1-granule";
    }
    return "unknown";
}

}  // namespace descriptor

// ---------------------------------------------------------------------------
// Verifier: Plan
// ---------------------------------------------------------------------------

Report Verifier::verify(const Plan& plan) const {
    Report report;
    const Geometry& geo = plan.geometry();

    if (!geo.is_valid()) {
        report.issues.push_back(make_issue(
            IssueCode::GeometryError, Severity::Error,
            "Invalid GPT geometry: protected_bytes=" + hex(geo.protected_bytes) +
                " must be non-zero and at least the L0 region size " +
                std::string(l0_region_size_name(geo.l0_region))));
        return report;
    }

    std::vector<CoverageItem> items;
    items.reserve(plan.regions().size());
    report.descriptor_count = plan.regions().size();

    const std::uint64_t l0_bytes = l0_region_bytes(geo.l0_region);
    const std::uint64_t granule = granule_bytes(geo.granule);

    for (std::size_t i = 0; i < plan.regions().size(); ++i) {
        const Region& region = plan.regions()[i];
        const std::string location =
            region.origin.empty()
                ? ("map#" + std::to_string(i) + "(" +
                   mapping_level_name(region.level) + ")")
                : region.origin;

        const std::uint64_t unit =
            region.level == MappingLevel::L0Block ? l0_bytes : granule;

        if (region.size == 0 || region.base > UINT64_MAX - region.size) {
            report.issues.push_back(make_issue(
                IssueCode::InvalidRegion, Severity::Error,
                "Mapping '" + location +
                    "' has a zero or overflowing size at base " +
                    hex(region.base),
                region.base, region.base));
            continue;
        }
        const std::uint64_t region_end = region.base + region.size;

        if (policy_.enforce_alignment &&
            (region.base % unit != 0 || region.size % unit != 0)) {
            const std::string unit_description =
                region.level == MappingLevel::L0Block
                    ? std::string("L0 region (") +
                          l0_region_size_name(geo.l0_region) + ")"
                    : std::string("granule (") +
                          granule_size_name(geo.granule) + ")";
            report.issues.push_back(make_issue(
                IssueCode::AlignmentError, Severity::Error,
                "Mapping '" + location + "' range " + hex(region.base) + "-" +
                    hex(region_end) +
                    " is not aligned to its " +
                    unit_description,
                region.base, region_end));
        }

        if (policy_.enforce_bounds &&
            (region.base >= geo.protected_bytes ||
             region_end > geo.protected_bytes)) {
            report.issues.push_back(make_issue(
                IssueCode::RangeError, Severity::Error,
                "Mapping '" + location + "' range " + hex(region.base) + "-" +
                    hex(region_end) + " exceeds protected address space PPS=" +
                    hex(geo.protected_bytes),
                region.base, region_end));
        }

        if (policy_.enforce_device_xn &&
            region.attrs.memory == MemoryType::Device &&
            region.attrs.executable) {
            report.issues.push_back(make_issue(
                IssueCode::AttributePolicyViolation, Severity::Error,
                "Mapping '" + location + "' marks Device memory as executable; "
                "Device memory must be execute-never",
                region.base, region_end));
        }

        items.push_back(CoverageItem{region.base, region_end, region.pas,
                                     region.attrs, region.level, unit,
                                     location});
    }

    check_table_ranges(plan.table_ranges(), items, policy_, report);
    detect_overlaps(items, geo, policy_, report);
    if (policy_.check_full_coverage) {
        check_full_coverage(items, geo, report);
    }

    if (plan.regions().empty() && plan.table_ranges().empty()) {
        report.issues.push_back(make_issue(
            IssueCode::ConfigurationEmpty, Severity::Warning,
            "GPT configuration contains no mappings or table ranges"));
    }

    sort_issues(report);
    return report;
}

// ---------------------------------------------------------------------------
// Verifier: structured TableImage
// ---------------------------------------------------------------------------

Report Verifier::verify(const TableImage& image) const {
    Report report;
    const Geometry& geo = image.geometry;

    if (!geo.is_valid()) {
        report.issues.push_back(make_issue(
            IssueCode::GeometryError, Severity::Error,
            "Invalid GPT geometry in table image"));
        return report;
    }

    const std::uint64_t l0_bytes = l0_region_bytes(geo.l0_region);
    const std::uint64_t granule = granule_bytes(geo.granule);
    const std::uint64_t max_granules = geo.granule_count_per_l0();

    std::vector<CoverageItem> items;
    std::vector<TableRange> table_ranges;
    report.descriptor_count = image.l0_slots.size();

    if (!image.l0_slots.empty()) {
        table_ranges.push_back(TableRange{
            image.l0_base, image.l0_slots.size() * sizeof(std::uint64_t),
            "L0 GPT table"});
    }
    for (const TableRange& extra : image.extra_table_ranges) {
        table_ranges.push_back(extra);
    }

    std::set<std::uint32_t> referenced_l1;
    std::set<std::uint64_t> l1_bases;

    for (std::size_t slot_index = 0; slot_index < image.l0_slots.size();
         ++slot_index) {
        const L0Slot& slot = image.l0_slots[slot_index];
        const std::string slot_location =
            slot.origin.empty()
                ? ("L0[" + std::to_string(slot_index) + "]")
                : slot.origin;

        const std::uint64_t region_base = slot_index * l0_bytes;
        const std::uint64_t region_end = region_base + l0_bytes;

        if (region_base >= geo.protected_bytes) {
            report.issues.push_back(make_issue(
                IssueCode::RangeError, Severity::Error,
                slot_location + " covers L0 region " + hex(region_base) + "-" +
                    hex(region_end) + " beyond PPS=" +
                    hex(geo.protected_bytes),
                region_base, region_end));
            continue;
        }
        if (region_end > geo.protected_bytes) {
            report.issues.push_back(make_issue(
                IssueCode::RangeError, Severity::Warning,
                slot_location + " L0 region " + hex(region_base) + "-" +
                    hex(region_end) + " extends beyond PPS=" +
                    hex(geo.protected_bytes),
                region_base, geo.protected_bytes));
        }

        check_raw_slot(slot, report, slot_location);

        switch (slot.kind) {
            case L0Slot::Kind::Invalid:
                break;

            case L0Slot::Kind::Block: {
                items.push_back(CoverageItem{
                    region_base, region_end, slot.block_pas,
                    slot.block_attrs, MappingLevel::L0Block, l0_bytes,
                    slot_location + " block"});
                break;
            }

            case L0Slot::Kind::Table: {
                if (slot.l1_index == 0xFFFFFFFFu ||
                    slot.l1_index >= image.l1_tables.size()) {
                    report.issues.push_back(make_issue(
                        IssueCode::StructuralError, Severity::Error,
                        slot_location +
                            " is a table descriptor but references missing L1 "
                            "table index " +
                            std::to_string(slot.l1_index),
                        region_base, region_end));
                    break;
                }

                if (!referenced_l1.insert(slot.l1_index).second) {
                    report.issues.push_back(make_issue(
                        IssueCode::HierarchyConflict, Severity::Error,
                        slot_location + " and another L0 slot both reference "
                                         "L1 table index " +
                            std::to_string(slot.l1_index) +
                            "; sharing one L1 table between L0 regions aliases "
                            "distinct physical ranges",
                        region_base, region_end));
                }

                const L1Table& table = image.l1_tables[slot.l1_index];
                const std::string table_location =
                    table.origin.empty()
                        ? ("L1[" + std::to_string(slot.l1_index) + "]")
                        : table.origin;

                if (table.leaf.empty()) {
                    report.issues.push_back(make_issue(
                        IssueCode::StructuralError, Severity::Error,
                        table_location + " referenced by " + slot_location +
                                            " has no granule entries",
                        table.base, table.base));
                    break;
                }

                const std::uint64_t table_bytes =
                    table.leaf.size() * sizeof(std::uint64_t);
                if (policy_.enforce_alignment && table.base % table_bytes != 0) {
                    report.issues.push_back(make_issue(
                        IssueCode::StructuralError, Severity::Error,
                        table_location + " base " + hex(table.base) +
                            " is not aligned to its table size " +
                            std::to_string(table_bytes) + " bytes",
                        table.base, table.base + table_bytes));
                }
                if (!l1_bases.insert(table.base).second) {
                    report.issues.push_back(make_issue(
                        IssueCode::HierarchyConflict, Severity::Error,
                        table_location + " base " + hex(table.base) +
                            " duplicates another L1 table; overlapping table "
                            "memory corrupts the hierarchy",
                        table.base, table.base + table_bytes));
                }
                table_ranges.push_back(
                    TableRange{table.base, table_bytes, table_location});

                for (std::size_t k = 0; k < table.leaf.size(); ++k) {
                    const std::optional<L1Leaf>& leaf = table.leaf[k];
                    if (!leaf.has_value()) continue;
                    if (static_cast<std::uint64_t>(k) >= max_granules) {
                        report.issues.push_back(make_issue(
                            IssueCode::StructuralError, Severity::Error,
                            table_location + " entry " + std::to_string(k) +
                                " exceeds the " +
                                std::to_string(max_granules) +
                                " granules per L0 region for PGS=" +
                                granule_size_name(geo.granule),
                            0, 0));
                        continue;
                    }
                    const std::uint64_t granule_base =
                        region_base + static_cast<std::uint64_t>(k) * granule;
                    const std::string leaf_location =
                        slot_location + " -> " + table_location + "[" +
                        std::to_string(k) + "]";
                    check_raw_leaf(*leaf, leaf_location, report);
                    items.push_back(CoverageItem{
                        granule_base, granule_base + granule, leaf->pas,
                        leaf->attrs, MappingLevel::L1Page, granule,
                        leaf_location});
                    ++report.descriptor_count;
                }
                break;
            }
        }
    }

    check_table_ranges(table_ranges, items, policy_, report);
    detect_overlaps(items, geo, policy_, report);
    if (policy_.check_full_coverage) {
        check_full_coverage(items, geo, report);
    }

    if (image.l0_slots.empty()) {
        report.issues.push_back(make_issue(
            IssueCode::ConfigurationEmpty, Severity::Warning,
            "Table image has no L0 slots"));
    }

    sort_issues(report);
    return report;
}

Report Verifier::verify_submission(const Plan& active,
                                  const std::vector<Region>& requests,
                                  Principal caller) const {
    Plan candidate = active;
    for (const Region& request : requests) candidate.add_region(request);
    Report report = verify(candidate);
    append_authorization(report, policy_, requests, caller);
    return report;
}

Report Verifier::verify_activation(const Plan& candidate,
                                 Principal caller) const {
    Report report = verify(candidate);
    append_authorization(report, policy_, candidate.regions(), caller);
    return report;
}

// ---------------------------------------------------------------------------
// Monitor gate
// ---------------------------------------------------------------------------

Decision MonitorGate::activate(const Plan& candidate, Principal caller) {
    Decision decision;
    decision.report = verifier_.verify_activation(candidate, caller);
    if (!decision.report.ok()) {
        decision.accepted = false;
        return decision;
    }

    std::string commit_error;
    const bool committed = sink_ ? sink_(candidate, commit_error) : true;
    if (!committed) {
        decision.report.issues.push_back(make_issue(
            IssueCode::InternalError, Severity::Error,
            "Firmware commit sink rejected the configuration: " +
                commit_error));
        sort_issues(decision.report);
        decision.accepted = false;
        return decision;
    }

    committed_ = candidate;
    has_committed_ = true;
    decision.accepted = true;
    return decision;
}

Decision MonitorGate::submit(const Region& request, Principal caller) {
    Decision decision;
    if (!has_committed_) {
        decision.report.issues.push_back(make_issue(
            IssueCode::InternalError, Severity::Error,
            "Monitor gate has no committed configuration; activate() the "
            "baseline GPT before accepting runtime submissions"));
        decision.accepted = false;
        return decision;
    }

    decision.report =
        verifier_.verify_submission(committed_, {request}, caller);
    if (!decision.report.ok()) {
        decision.accepted = false;
        return decision;
    }

    Plan candidate = committed_;
    candidate.add_region(request);

    std::string commit_error;
    const bool committed = sink_ ? sink_(candidate, commit_error) : true;
    if (!committed) {
        decision.report.issues.push_back(make_issue(
            IssueCode::InternalError, Severity::Error,
            "Firmware commit sink rejected the submission: " + commit_error));
        sort_issues(decision.report);
        decision.accepted = false;
        return decision;
    }

    committed_ = std::move(candidate);
    decision.accepted = true;
    return decision;
}

// ---------------------------------------------------------------------------
// Convenience entry point
// ---------------------------------------------------------------------------

Report verify_mappings(const Geometry& geometry,
                       const std::vector<Region>& regions,
                       const Policy& policy) {
    Plan plan(geometry);
    for (const Region& region : regions) plan.add_region(region);
    return Verifier(policy).verify(plan);
}

}  // namespace rme_gpt
