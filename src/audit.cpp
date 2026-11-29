#include "rviommu/audit.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rviommu {

const char* to_string(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok:
            return "Ok";
        case ErrorCode::InvalidConfig:
            return "InvalidConfig";
        case ErrorCode::InvalidRegion:
            return "InvalidRegion";
        case ErrorCode::DdtpUnsupportedMode:
            return "DdtpUnsupportedMode";
        case ErrorCode::DdtpReservedBits:
            return "DdtpReservedBits";
        case ErrorCode::DdtReadFailed:
            return "DdtReadFailed";
        case ErrorCode::DdteReservedBits:
            return "DdteReservedBits";
        case ErrorCode::DdtPageAlias:
            return "DdtPageAlias";
        case ErrorCode::DeviceNotWhitelisted:
            return "DeviceNotWhitelisted";
        case ErrorCode::DcReservedBits:
            return "DcReservedBits";
        case ErrorCode::FirstStageModeUnsupported:
            return "FirstStageModeUnsupported";
        case ErrorCode::IohgatpUnsupportedMode:
            return "IohgatpUnsupportedMode";
        case ErrorCode::IohgatpBareForbidden:
            return "IohgatpBareForbidden";
        case ErrorCode::IohgatpRootMisaligned:
            return "IohgatpRootMisaligned";
        case ErrorCode::IohgatpGscidConflict:
            return "IohgatpGscidConflict";
        case ErrorCode::IohgatpGscidTableMismatch:
            return "IohgatpGscidTableMismatch";
        case ErrorCode::AtsForbidden:
            return "AtsForbidden";
        case ErrorCode::PdtpUnsupportedMode:
            return "PdtpUnsupportedMode";
        case ErrorCode::PdtReservedBits:
            return "PdtReservedBits";
        case ErrorCode::PdtReadFailed:
            return "PdtReadFailed";
        case ErrorCode::PdteReservedBits:
            return "PdteReservedBits";
        case ErrorCode::PdtPageAlias:
            return "PdtPageAlias";
        case ErrorCode::PcReservedBits:
            return "PcReservedBits";
        case ErrorCode::PcFirstStageModeInvalid:
            return "PcFirstStageModeInvalid";
        case ErrorCode::PcFirstStageAlias:
            return "PcFirstStageAlias";
        case ErrorCode::GstageReadFailed:
            return "GstageReadFailed";
        case ErrorCode::GstagePteReservedBits:
            return "GstagePteReservedBits";
        case ErrorCode::GstageIllegalRw:
            return "GstageIllegalRw";
        case ErrorCode::GstageUserBitMissing:
            return "GstageUserBitMissing";
        case ErrorCode::GstageLeafInvalid:
            return "GstageLeafInvalid";
        case ErrorCode::GstageHugePageMisaligned:
            return "GstageHugePageMisaligned";
        case ErrorCode::GstagePageAlias:
            return "GstagePageAlias";
        case ErrorCode::DmaOutsideAuthorizedSpa:
            return "DmaOutsideAuthorizedSpa";
        case ErrorCode::DmaOverlapsHostProtected:
            return "DmaOverlapsHostProtected";
        case ErrorCode::DmaOverlapsMetadata:
            return "DmaOverlapsMetadata";
        case ErrorCode::DmaCrossGroupOverlap:
            return "DmaCrossGroupOverlap";
        case ErrorCode::MetadataOutsideProtected:
            return "MetadataOutsideProtected";
        case ErrorCode::MetadataAlias:
            return "MetadataAlias";
        case ErrorCode::MsiPtpUnsupportedMode:
            return "MsiPtpUnsupportedMode";
        case ErrorCode::MsiPtpReservedBits:
            return "MsiPtpReservedBits";
        case ErrorCode::MsiAddrInvalid:
            return "MsiAddrInvalid";
        case ErrorCode::MsiPteReservedBits:
            return "MsiPteReservedBits";
        case ErrorCode::MsiPteBadMode:
            return "MsiPteBadMode";
        case ErrorCode::MsiTargetUnauthorized:
            return "MsiTargetUnauthorized";
        case ErrorCode::MsiTargetOtherGroup:
            return "MsiTargetOtherGroup";
        case ErrorCode::MsiTargetHostImsic:
            return "MsiTargetHostImsic";
        case ErrorCode::MsiTargetHostProtected:
            return "MsiTargetHostProtected";
        case ErrorCode::MsiTargetMetadata:
            return "MsiTargetMetadata";
        case ErrorCode::WalkLimitExceeded:
            return "WalkLimitExceeded";
    }
    return "Unknown";
}

bool AuditReport::has(ErrorCode code) const noexcept {
    for (const auto& issue : issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

namespace {

constexpr std::uint64_t kPageMask = ~(kPageSize - 1);
constexpr std::uint64_t kPpn44Mask = (std::uint64_t{1} << 44) - 1;
constexpr std::uint64_t kPtePpnMask = kPpn44Mask << 10;
constexpr std::uint64_t kReservedHighPteMask = ((std::uint64_t{1} << 10) - 1) << 54;

constexpr std::uint64_t kDcTcAllowed = 0x7FF;
constexpr std::uint64_t kDcTaAllowed = 0xFFFFF000;
constexpr std::uint64_t kPcTaAllowed = 0xFFFFF007;
constexpr std::uint64_t kDcTcEnAts = std::uint64_t{1} << 1;
constexpr std::uint64_t kDcTcPdtv = std::uint64_t{1} << 5;

constexpr std::uint64_t kDdtpModeMask = 0xF;
constexpr std::uint64_t kDdtpReservedMask = 0x3F0;
constexpr std::uint64_t kPdtpReservedMask = 0x3FF | (((std::uint64_t{1} << 6) - 1) << 54);
constexpr std::uint64_t kAtpReservedMask = ((std::uint64_t{1} << 16) - 1) << 44;
constexpr std::uint64_t kDirectoryEntryReservedMask = 0x3FE;

constexpr std::uint64_t kMsiPtpReservedMask = ((std::uint64_t{1} << 16) - 1) << 44;
constexpr std::uint64_t kMsiPteAllowedBasic = 0x7 | kPtePpnMask;
constexpr std::uint64_t kMsiPteAllowedMrif = 0x7 | (std::uint64_t{0x7} << 7) | kPtePpnMask;
constexpr std::uint64_t kMsiSecondAllowedMrif = (std::uint64_t{1} << 60) | ((std::uint64_t{1} << 54) - 1);

std::uint64_t field(std::uint64_t value, unsigned hi, unsigned lo) {
    const unsigned width = hi - lo + 1U;
    return (value >> lo) & ((std::uint64_t{1} << width) - 1U);
}

std::uint64_t load_le64(const std::uint8_t* p) {
    return (std::uint64_t{p[0]} << 0) | (std::uint64_t{p[1]} << 8) |
           (std::uint64_t{p[2]} << 16) | (std::uint64_t{p[3]} << 24) |
           (std::uint64_t{p[4]} << 32) | (std::uint64_t{p[5]} << 40) |
           (std::uint64_t{p[6]} << 48) | (std::uint64_t{p[7]} << 56);
}

struct Span {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
};

bool region_to_span(const Region& region, Span& span) {
    if (region.size == 0) {
        return false;
    }
    if (region.base > std::numeric_limits<std::uint64_t>::max() - region.size) {
        return false;
    }
    span.begin = region.base;
    span.end = region.base + region.size;
    return true;
}

bool page_to_span(std::uint64_t page, Span& span) {
    if ((page & (kPageSize - 1)) != 0) {
        return false;
    }
    span.begin = page;
    span.end = page + kPageSize;
    return true;
}

bool spans_overlap(const Span& a, const Span& b) {
    return a.begin < b.end && b.begin < a.end;
}

bool span_contains(const Span& outer, const Span& inner) {
    return outer.begin <= inner.begin && inner.end <= outer.end;
}

std::vector<Span> merge_spans(std::vector<Span> spans) {
    if (spans.empty()) {
        return spans;
    }
    std::sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) {
        if (a.begin != b.begin) {
            return a.begin < b.begin;
        }
        return a.end < b.end;
    });
    std::vector<Span> merged;
    for (const auto& span : spans) {
        if (merged.empty() || span.begin > merged.back().end) {
            merged.push_back(span);
        } else if (span.end > merged.back().end) {
            merged.back().end = span.end;
        }
    }
    return merged;
}

bool covered_by_union(const Span& target, const std::vector<Span>& merged) {
    std::uint64_t cursor = target.begin;
    for (const auto& span : merged) {
        if (span.end <= cursor) {
            continue;
        }
        if (span.begin > cursor) {
            return false;
        }
        if (span.end > cursor) {
            cursor = span.end;
        }
        if (cursor >= target.end) {
            return true;
        }
    }
    return cursor >= target.end;
}

bool span_overlaps_any(const Span& target, const std::vector<Span>& spans) {
    for (const auto& span : spans) {
        if (spans_overlap(target, span)) {
            return true;
        }
    }
    return false;
}

bool page_in_spans(std::uint64_t page, const std::vector<Span>& spans) {
    Span page_span;
    if (!page_to_span(page, page_span)) {
        return false;
    }
    for (const auto& span : spans) {
        if (span_contains(span, page_span)) {
            return true;
        }
    }
    return false;
}

class PageReader {
public:
    explicit PageReader(const PhysReadFn& read) : read_(read) {}

    const std::uint8_t* page(std::uint64_t page_base) {
        const std::uint64_t aligned = page_base & kPageMask;
        const auto cached = pages_.find(aligned);
        if (cached != pages_.end()) {
            return cached->second.data();
        }
        if (failed_.find(aligned) != failed_.end()) {
            return nullptr;
        }

        std::array<std::uint8_t, kPageSize> buffer{};
        if (!read_ || !read_(aligned, buffer.data(), buffer.size())) {
            failed_.insert(aligned);
            return nullptr;
        }
        const auto inserted = pages_.emplace(aligned, buffer);
        return inserted.first->second.data();
    }

private:
    const PhysReadFn& read_;
    std::unordered_map<std::uint64_t, std::array<std::uint8_t, kPageSize>> pages_;
    std::unordered_set<std::uint64_t> failed_;
};

bool read_u64(PageReader& reader, std::uint64_t pa, std::uint64_t& value) {
    const std::uint8_t* page = reader.page(pa);
    if (page == nullptr) {
        return false;
    }
    const std::size_t offset = static_cast<std::size_t>(pa & (kPageSize - 1));
    if (offset + sizeof(std::uint64_t) > kPageSize) {
        return false;
    }
    value = load_le64(page + offset);
    return true;
}

bool read_block(PageReader& reader, std::uint64_t pa, std::uint8_t* destination, std::size_t length) {
    std::size_t done = 0;
    while (done < length) {
        const std::uint8_t* page = reader.page(pa + done);
        if (page == nullptr) {
            return false;
        }
        const std::size_t offset = static_cast<std::size_t>((pa + done) & (kPageSize - 1));
        const std::size_t available = static_cast<std::size_t>(kPageSize) - offset;
        const std::size_t chunk = std::min(available, length - done);
        std::memcpy(destination + done, page + offset, chunk);
        done += chunk;
    }
    return true;
}

enum class MetaRole {
    Ddt,
    Pdt,
    Gstage,
    Msi
};

struct PreparedGroup {
    std::uint32_t id = 0;
    std::vector<Span> authorized_spa;
    std::set<std::uint64_t> imsic_pages;
};

struct DeviceSpans {
    std::uint32_t device_id = 0;
    std::uint32_t isolation_group = 0;
    std::vector<Span> spans;
};

struct MsiTargetRecord {
    std::uint32_t device_id = 0;
    std::uint32_t isolation_group = 0;
    std::uint64_t page = 0;
};

struct FirstStageRootRecord {
    std::uint32_t device_id = 0;
    std::uint32_t isolation_group = 0;
    std::uint64_t page = 0;
};

class Auditor {
public:
    Auditor(const AuditConfig& config, const PhysReadFn& read)
        : config_(config), reader_(read) {}

    AuditReport run() {
        if (!prepare_config()) {
            return report_;
        }
        if (!walk_ddt()) {
            return report_;
        }
        finish_cross_checks();
        return report_;
    }

private:
    void add_issue(ErrorCode code, std::uint32_t device_id, std::uint32_t isolation_group,
                   std::uint64_t address, std::string detail) {
        if (config_.max_issues != 0 && report_.issues.size() >= config_.max_issues) {
            return;
        }
        AuditIssue issue;
        issue.code = code;
        issue.device_id = device_id;
        issue.isolation_group = isolation_group;
        issue.address = address;
        issue.detail = std::move(detail);
        report_.issues.push_back(std::move(issue));
    }

    bool prepare_config() {
        std::vector<Span> metadata_regions;
        for (const auto& region : config_.host_metadata_regions) {
            Span span;
            if (!region_to_span(region, span)) {
                add_issue(ErrorCode::InvalidRegion, 0, 0, region.base,
                          "host_metadata_regions contains an empty or overflowing region");
                return false;
            }
            metadata_regions.push_back(span);
        }
        if (metadata_regions.empty()) {
            add_issue(ErrorCode::InvalidConfig, 0, 0, 0,
                      "host_metadata_regions must not be empty");
            return false;
        }
        metadata_regions_ = merge_spans(std::move(metadata_regions));

        std::vector<Span> protected_regions;
        for (const auto& region : config_.host_protected_regions) {
            Span span;
            if (!region_to_span(region, span)) {
                add_issue(ErrorCode::InvalidRegion, 0, 0, region.base,
                          "host_protected_regions contains an empty or overflowing region");
                return false;
            }
            protected_regions.push_back(span);
        }
        protected_regions_ = merge_spans(std::move(protected_regions));

        for (const auto page : config_.host_imsic_pages) {
            if ((page & (kPageSize - 1)) != 0) {
                add_issue(ErrorCode::InvalidConfig, 0, 0, page,
                          "host_imsic_pages contains a non-4KiB-aligned address");
                return false;
            }
            host_imsic_.insert(page);
        }

        std::set<std::uint32_t> group_ids;
        for (const auto& group : config_.isolation_groups) {
            if (!group_ids.insert(group.id).second) {
                add_issue(ErrorCode::InvalidConfig, 0, group.id, 0,
                          "duplicate isolation group id");
                return false;
            }

            PreparedGroup prepared;
            prepared.id = group.id;
            std::vector<Span> authorized;
            for (const auto& region : group.authorized_spa) {
                Span span;
                if (!region_to_span(region, span)) {
                    add_issue(ErrorCode::InvalidRegion, 0, group.id, region.base,
                              "authorized_spa contains an empty or overflowing region");
                    return false;
                }
                authorized.push_back(span);
            }
            prepared.authorized_spa = merge_spans(std::move(authorized));

            for (const auto page : group.authorized_imsic_pages) {
                if ((page & (kPageSize - 1)) != 0) {
                    add_issue(ErrorCode::InvalidConfig, 0, group.id, page,
                              "authorized IMSIC page is not 4KiB aligned");
                    return false;
                }
                if (host_imsic_.find(page) != host_imsic_.end()) {
                    add_issue(ErrorCode::InvalidConfig, 0, group.id, page,
                              "host IMSIC page is also authorized for a guest group");
                    return false;
                }
                const auto owner = imsic_owner_.find(page);
                if (owner != imsic_owner_.end() && owner->second != group.id) {
                    add_issue(ErrorCode::InvalidConfig, 0, group.id, page,
                              "IMSIC page is authorized for more than one isolation group");
                    return false;
                }
                imsic_owner_[page] = group.id;
                prepared.imsic_pages.insert(page);
            }
            groups_.emplace(group.id, std::move(prepared));
        }

        for (const auto& device : config_.devices) {
            if (!devices_.emplace(device.device_id, device).second) {
                add_issue(ErrorCode::InvalidConfig, device.device_id, device.isolation_group, 0,
                          "duplicate device policy");
                return false;
            }
            if (groups_.find(device.isolation_group) == groups_.end()) {
                add_issue(ErrorCode::InvalidConfig, device.device_id, device.isolation_group, 0,
                          "device references an unknown isolation group");
                return false;
            }
        }
        return true;
    }

    bool enter_directory_page(std::uint64_t page, MetaRole role, std::uint32_t device_id,
                              std::uint32_t isolation_group) {
        if ((page & (kPageSize - 1)) != 0) {
            add_issue(ErrorCode::InvalidConfig, device_id, isolation_group, page,
                      "directory page is not 4KiB aligned");
            return false;
        }

        if (role == MetaRole::Ddt) {
            if (pdt_pages_.find(page) != pdt_pages_.end()) {
                add_issue(ErrorCode::DdtPageAlias, device_id, isolation_group, page,
                          "DDT page aliases a PDT page");
                return false;
            }
            if (!ddt_pages_.insert(page).second) {
                add_issue(ErrorCode::DdtPageAlias, device_id, isolation_group, page,
                          "DDT page is reachable through more than one directory entry");
                return false;
            }
        } else if (role == MetaRole::Pdt) {
            if (ddt_pages_.find(page) != ddt_pages_.end()) {
                add_issue(ErrorCode::PdtPageAlias, device_id, isolation_group, page,
                          "PDT page aliases a DDT page");
                return false;
            }
            if (!pdt_pages_.insert(page).second) {
                add_issue(ErrorCode::PdtPageAlias, device_id, isolation_group, page,
                          "PDT page is reachable through more than one directory entry");
                return false;
            }
        }

        register_metadata(page, role, device_id, isolation_group);
        return true;
    }

    void register_metadata(std::uint64_t page, MetaRole role, std::uint32_t device_id,
                           std::uint32_t isolation_group) {
        const std::uint64_t aligned = page & kPageMask;
        if (reported_metadata_outside_.find(aligned) == reported_metadata_outside_.end() &&
            !page_in_spans(aligned, metadata_regions_)) {
            reported_metadata_outside_.insert(aligned);
            add_issue(ErrorCode::MetadataOutsideProtected, device_id, isolation_group, aligned,
                      "IOMMU metadata page is outside the host metadata region");
        }

        const auto existing = metadata_role_.find(aligned);
        if (existing != metadata_role_.end()) {
            if (existing->second != role &&
                reported_metadata_alias_.insert(aligned).second) {
                add_issue(ErrorCode::MetadataAlias, device_id, isolation_group, aligned,
                          "IOMMU page is used for more than one metadata role");
            }
            return;
        }

        metadata_role_.emplace(aligned, role);
        report_.stats.metadata_pages = static_cast<std::uint32_t>(metadata_role_.size());
    }

    bool bump_directory_entries(std::uint64_t count, std::uint32_t device_id,
                                std::uint32_t isolation_group) {
        if (walk_limit_hit_) {
            return false;
        }
        if (config_.max_directory_entries != 0 &&
            (count > config_.max_directory_entries ||
             report_.stats.directory_entries >
                 config_.max_directory_entries - count)) {
            walk_limit_hit_ = true;
            add_issue(ErrorCode::WalkLimitExceeded, device_id, isolation_group, 0,
                      "directory walk exceeded max_directory_entries");
            return false;
        }
        report_.stats.directory_entries += count;
        return true;
    }

    unsigned ddi_leaf_bits() const {
        return config_.extended_dc ? 6U : 7U;
    }

    unsigned ddi_shift(unsigned level) const {
        if (level == 0U) {
            return 0U;
        }
        if (level == 1U) {
            return ddi_leaf_bits();
        }
        return ddi_leaf_bits() + 9U;
    }

    std::uint64_t ddi_entries(unsigned level) const {
        if (level == 0U) {
            return config_.extended_dc ? 64U : 128U;
        }
        if (level == 1U) {
            return 512U;
        }
        return config_.extended_dc ? 512U : 256U;
    }

    bool walk_ddt() {
        const std::uint64_t mode = config_.ddtp & kDdtpModeMask;
        if (mode != 2U && mode != 3U && mode != 4U) {
            add_issue(ErrorCode::DdtpUnsupportedMode, 0, 0, config_.ddtp,
                      "ddtp.iommu_mode must be 2 (1LVL), 3 (2LVL), or 4 (3LVL)");
            return false;
        }
        if ((config_.ddtp & kDdtpReservedMask) != 0 ||
            (config_.ddtp & kReservedHighPteMask) != 0) {
            add_issue(ErrorCode::DdtpReservedBits, 0, 0, config_.ddtp,
                      "ddtp reserved bits are non-zero");
            return false;
        }

        const std::uint64_t root_ppn = (config_.ddtp >> 10) & kPpn44Mask;
        const std::uint64_t root = root_ppn << 12;
        const unsigned levels = static_cast<unsigned>(mode - 1U);
        return walk_ddt_level(root, levels - 1U, 0U);
    }

    bool walk_ddt_level(std::uint64_t table_pa, unsigned level, std::uint32_t device_prefix) {
        if (!enter_directory_page(table_pa, MetaRole::Ddt, 0U, 0U)) {
            return false;
        }

        const std::uint64_t entries = ddi_entries(level);
        if (!bump_directory_entries(entries, 0U, 0U)) {
            return false;
        }
        const unsigned shift = ddi_shift(level);

        for (std::uint64_t index = 0; index < entries; ++index) {
            if (index >= (std::uint64_t{1} << (32U - shift))) {
                break;
            }
            const std::uint32_t device_id =
                device_prefix | static_cast<std::uint32_t>(index << shift);

            if (level == 0U) {
                const std::uint64_t dc_size = config_.extended_dc ? 64U : 32U;
                std::array<std::uint8_t, 64> dc{};
                const std::uint64_t pa = table_pa + index * dc_size;
                if (!read_block(reader_, pa, dc.data(), static_cast<std::size_t>(dc_size))) {
                    add_issue(ErrorCode::DdtReadFailed, device_id, 0, pa,
                              "failed to read device context");
                    return false;
                }
                const std::uint64_t tc = load_le64(dc.data());
                if ((tc & 1U) == 0U) {
                    continue;
                }
                process_dc(device_id, dc.data());
            } else {
                const std::uint64_t pa = table_pa + index * 8U;
                std::uint64_t ddte = 0;
                if (!read_u64(reader_, pa, ddte)) {
                    add_issue(ErrorCode::DdtReadFailed, 0, 0, pa,
                              "failed to read non-leaf DDT entry");
                    return false;
                }
                if ((ddte & 1U) == 0U) {
                    continue;
                }
                if ((ddte & kDirectoryEntryReservedMask) != 0U ||
                    (ddte & kReservedHighPteMask) != 0) {
                    add_issue(ErrorCode::DdteReservedBits, 0, 0, pa,
                              "non-leaf DDTE has non-zero reserved bits");
                    continue;
                }
                const std::uint64_t next = ((ddte >> 10) & kPpn44Mask) << 12;
                if (!walk_ddt_level(next, level - 1U, device_id)) {
                    return false;
                }
            }
        }
        return true;
    }

    void process_dc(std::uint32_t device_id, const std::uint8_t* raw) {
        report_.stats.valid_dcs++;

        const std::uint64_t tc = load_le64(raw);
        const std::uint64_t iohgatp = load_le64(raw + 8);
        const std::uint64_t ta = load_le64(raw + 16);
        const std::uint64_t fsc = load_le64(raw + 24);
        std::uint64_t msiptp = 0;
        std::uint64_t msi_mask = 0;
        std::uint64_t msi_pattern = 0;
        std::uint64_t extended_reserved = 0;
        if (config_.extended_dc) {
            msiptp = load_le64(raw + 32);
            msi_mask = load_le64(raw + 40);
            msi_pattern = load_le64(raw + 48);
            extended_reserved = load_le64(raw + 56);
        }

        const auto policy_it = devices_.find(device_id);
        const bool listed = policy_it != devices_.end() && policy_it->second.whitelisted;
        if (!listed) {
            const std::uint64_t io_mode = field(iohgatp, 63, 60);
            if (config_.scan_unlisted_devices || policy_it != devices_.end()) {
                add_issue(ErrorCode::DeviceNotWhitelisted, device_id, 0, 0,
                          "valid device context exists for a non-whitelisted device");
                if (io_mode == 0U) {
                    add_issue(ErrorCode::IohgatpBareForbidden, device_id, 0, iohgatp,
                              "non-whitelisted device requests Bare iohgatp");
                }
            }
            return;
        }

        const DevicePolicy& policy = policy_it->second;
        const std::uint32_t group_id = policy.isolation_group;
        const auto group_it = groups_.find(group_id);
        if (group_it == groups_.end()) {
            return;
        }
        const PreparedGroup& group = group_it->second;

        if ((tc & ~kDcTcAllowed) != 0) {
            add_issue(ErrorCode::DcReservedBits, device_id, group_id, tc,
                      "DC.tc has non-zero reserved bits");
        }
        if ((ta & ~kDcTaAllowed) != 0) {
            add_issue(ErrorCode::DcReservedBits, device_id, group_id, ta,
                      "DC.ta has non-zero reserved bits");
        }
        if (config_.extended_dc && extended_reserved != 0) {
            add_issue(ErrorCode::DcReservedBits, device_id, group_id, extended_reserved,
                      "extended DC reserved word is non-zero");
        }
        if ((tc & kDcTcEnAts) != 0U && !policy.trusted) {
            add_issue(ErrorCode::AtsForbidden, device_id, group_id, tc,
                      "untrusted device has DC.tc.EN_ATS set");
        }

        const bool pdtv = (tc & kDcTcPdtv) != 0U;
        if (!check_fsc(device_id, group_id, fsc, pdtv)) {
            // Keep auditing the rest of the DC even if the first-stage context
            // is malformed; the issue has already been recorded.
        } else if (pdtv) {
            walk_pdt(device_id, group_id, fsc);
        }

        const std::uint64_t io_mode = field(iohgatp, 63, 60);
        const std::uint64_t gscid = field(iohgatp, 59, 44);
        const std::uint64_t root_ppn = iohgatp & kPpn44Mask;

        if (io_mode == 0U) {
            if (!policy.allow_bare_iohgatp) {
                add_issue(ErrorCode::IohgatpBareForbidden, device_id, group_id, iohgatp,
                          "Bare iohgatp bypasses DMA isolation");
            }
            if (config_.extended_dc && field(msiptp, 63, 60) != 0U) {
                add_issue(ErrorCode::MsiPtpUnsupportedMode, device_id, group_id, msiptp,
                          "msiptp must be Off when iohgatp is Bare");
            }
            return;
        }

        if (io_mode != 8U && io_mode != 9U) {
            add_issue(ErrorCode::IohgatpUnsupportedMode, device_id, group_id, iohgatp,
                      "iohgatp.MODE must be Sv39x4 (8) or Sv48x4 (9)");
            return;
        }
        if ((root_ppn & 0x3U) != 0U) {
            add_issue(ErrorCode::IohgatpRootMisaligned, device_id, group_id, iohgatp,
                      "iohgatp root table is not 16 KiB aligned");
        } else {
            record_gscid(device_id, group_id, gscid, io_mode, root_ppn);
            walk_gstage(device_id, group_id, io_mode, root_ppn << 12);
        }

        if (config_.extended_dc) {
            process_msi(device_id, group_id, group, msiptp, msi_mask, msi_pattern, io_mode);
        }
    }

    bool check_fsc(std::uint32_t device_id, std::uint32_t group_id, std::uint64_t fsc,
                   bool pdtv) {
        const std::uint64_t mode = field(fsc, 63, 60);
        if (pdtv) {
            if (mode != 1U && mode != 2U && mode != 3U) {
                add_issue(ErrorCode::PdtpUnsupportedMode, device_id, group_id, fsc,
                          "fsc.pdtp.MODE must be 1LVL, 2LVL, or 3LVL");
                return false;
            }
            if ((fsc & kPdtpReservedMask) != 0) {
                add_issue(ErrorCode::PdtReservedBits, device_id, group_id, fsc,
                          "fsc.pdtp has non-zero reserved bits");
                return false;
            }
            return true;
        }

        if ((fsc & kAtpReservedMask) != 0) {
            add_issue(ErrorCode::DcReservedBits, device_id, group_id, fsc,
                      "fsc.iosatp has non-zero reserved bits");
            return false;
        }
        if (mode != 0U && mode != 8U && mode != 9U && mode != 10U) {
            add_issue(ErrorCode::FirstStageModeUnsupported, device_id, group_id, fsc,
                      "fsc.iosatp.MODE must be Bare, Sv39, Sv48, or Sv57");
            return false;
        }
        if (mode != 0U) {
            FirstStageRootRecord record;
            record.device_id = device_id;
            record.isolation_group = group_id;
            record.page = (fsc & kPpn44Mask) << 12;
            first_stage_roots_.push_back(record);
        }
        return true;
    }

    void record_gscid(std::uint32_t device_id, std::uint32_t group_id, std::uint64_t gscid,
                      std::uint64_t mode, std::uint64_t root_ppn) {
        gscid_groups_[gscid].insert(group_id);
        const std::pair<std::uint64_t, std::uint64_t> table{mode, root_ppn};
        const auto inserted = gscid_tables_.emplace(gscid, table);
        if (!inserted.second && inserted.first->second != table) {
            add_issue(ErrorCode::IohgatpGscidTableMismatch, device_id, group_id, gscid,
                      "devices sharing a GSCID use different second-stage tables");
        }
    }

    unsigned pdi_entries(unsigned level) const {
        if (level == 0U) {
            return 256U;
        }
        if (level == 1U) {
            return 512U;
        }
        return 8U;
    }

    void walk_pdt(std::uint32_t device_id, std::uint32_t group_id, std::uint64_t pdtp) {
        const std::uint64_t mode = field(pdtp, 63, 60);
        const unsigned levels = static_cast<unsigned>(mode);
        const std::uint64_t root = ((pdtp >> 10) & kPpn44Mask) << 12;
        walk_pdt_level(device_id, group_id, root, levels - 1U);
    }

    void walk_pdt_level(std::uint32_t device_id, std::uint32_t group_id, std::uint64_t table_pa,
                        unsigned level) {
        if (!enter_directory_page(table_pa, MetaRole::Pdt, device_id, group_id)) {
            return;
        }

        const std::uint64_t entries = pdi_entries(level);
        if (!bump_directory_entries(entries, device_id, group_id)) {
            return;
        }
        for (std::uint64_t index = 0; index < entries; ++index) {
            const std::uint64_t pa = table_pa + index * (level == 0U ? 16U : 8U);
            if (level == 0U) {
                std::array<std::uint8_t, 16> pc{};
                if (!read_block(reader_, pa, pc.data(), pc.size())) {
                    add_issue(ErrorCode::PdtReadFailed, device_id, group_id, pa,
                              "failed to read process context");
                    return;
                }
                const std::uint64_t ta = load_le64(pc.data());
                if ((ta & 1U) == 0U) {
                    continue;
                }
                process_pc(device_id, group_id, ta, load_le64(pc.data() + 8));
            } else {
                std::uint64_t pdte = 0;
                if (!read_u64(reader_, pa, pdte)) {
                    add_issue(ErrorCode::PdtReadFailed, device_id, group_id, pa,
                              "failed to read non-leaf PDT entry");
                    return;
                }
                if ((pdte & 1U) == 0U) {
                    continue;
                }
                if ((pdte & kDirectoryEntryReservedMask) != 0U ||
                    (pdte & kReservedHighPteMask) != 0) {
                    add_issue(ErrorCode::PdteReservedBits, device_id, group_id, pa,
                              "non-leaf PDTE has non-zero reserved bits");
                    continue;
                }
                const std::uint64_t next = ((pdte >> 10) & kPpn44Mask) << 12;
                walk_pdt_level(device_id, group_id, next, level - 1U);
            }
        }
    }

    void process_pc(std::uint32_t device_id, std::uint32_t group_id, std::uint64_t ta,
                    std::uint64_t fsc) {
        report_.stats.valid_pcs++;
        if ((ta & ~kPcTaAllowed) != 0) {
            add_issue(ErrorCode::PcReservedBits, device_id, group_id, ta,
                      "PC.ta has non-zero reserved bits");
        }
        if ((fsc & kAtpReservedMask) != 0) {
            add_issue(ErrorCode::PcReservedBits, device_id, group_id, fsc,
                      "PC.fsc has non-zero reserved bits");
        }
        const std::uint64_t mode = field(fsc, 63, 60);
        if (mode != 0U && mode != 8U && mode != 9U && mode != 10U) {
            add_issue(ErrorCode::PcFirstStageModeInvalid, device_id, group_id, fsc,
                      "PC.fsc.iosatp.MODE is not Bare/Sv39/Sv48/Sv57");
            return;
        }
        if (mode != 0U) {
            FirstStageRootRecord record;
            record.device_id = device_id;
            record.isolation_group = group_id;
            record.page = (fsc & kPpn44Mask) << 12;
            first_stage_roots_.push_back(record);
        }
    }

    void walk_gstage(std::uint32_t device_id, std::uint32_t group_id, std::uint64_t mode,
                     std::uint64_t root) {
        const unsigned levels = mode == 8U ? 3U : 4U;
        std::unordered_set<std::uint64_t> visited;
        for (unsigned i = 0; i < 4U; ++i) {
            const std::uint64_t page = root + static_cast<std::uint64_t>(i) * kPageSize;
            visited.insert(page);
            register_metadata(page, MetaRole::Gstage, device_id, group_id);
        }
        walk_gstage_level(device_id, group_id, root, levels - 1U, levels, visited);
    }

    void walk_gstage_level(std::uint32_t device_id, std::uint32_t group_id,
                           std::uint64_t table_pa, unsigned level, unsigned levels,
                           std::unordered_set<std::uint64_t>& visited) {
        const std::uint64_t entries = level + 1U == levels ? 2048U : 512U;
        if (!bump_directory_entries(entries, device_id, group_id)) {
            return;
        }

        for (std::uint64_t index = 0; index < entries; ++index) {
            const std::uint64_t pa = table_pa + index * 8U;
            std::uint64_t pte = 0;
            if (!read_u64(reader_, pa, pte)) {
                add_issue(ErrorCode::GstageReadFailed, device_id, group_id, pa,
                          "failed to read second-stage PTE");
                return;
            }
            if ((pte & 1U) == 0U) {
                continue;
            }
            if ((pte & kReservedHighPteMask) != 0) {
                add_issue(ErrorCode::GstagePteReservedBits, device_id, group_id, pte,
                          "second-stage PTE has non-zero reserved bits");
                continue;
            }

            const bool readable = (pte & (std::uint64_t{1} << 1)) != 0U;
            const bool writable = (pte & (std::uint64_t{1} << 2)) != 0U;
            const bool executable = (pte & (std::uint64_t{1} << 3)) != 0U;
            const bool user = (pte & (std::uint64_t{1} << 4)) != 0U;

            if (!readable && writable) {
                add_issue(ErrorCode::GstageIllegalRw, device_id, group_id, pte,
                          "second-stage PTE has R=0,W=1");
                continue;
            }

            if (!readable && !writable && !executable) {
                if (level == 0U) {
                    add_issue(ErrorCode::GstageLeafInvalid, device_id, group_id, pte,
                              "non-leaf encoding at the last second-stage level");
                    continue;
                }
                if (user) {
                    add_issue(ErrorCode::GstagePteReservedBits, device_id, group_id, pte,
                              "non-leaf second-stage PTE has U=1");
                    continue;
                }
                const std::uint64_t next = ((pte >> 10) & kPpn44Mask) << 12;
                if (visited.find(next) != visited.end()) {
                    add_issue(ErrorCode::GstagePageAlias, device_id, group_id, next,
                              "second-stage table page is cyclic or aliased");
                    continue;
                }
                visited.insert(next);
                register_metadata(next, MetaRole::Gstage, device_id, group_id);
                walk_gstage_level(device_id, group_id, next, level - 1U, levels, visited);
                continue;
            }

            if (!user) {
                add_issue(ErrorCode::GstageUserBitMissing, device_id, group_id, pte,
                          "guest-accessible second-stage leaf must have U=1");
            }

            const std::uint64_t ppn = (pte >> 10) & kPpn44Mask;
            if (level > 0U) {
                const unsigned alignment_bits = 9U * level;
                const std::uint64_t alignment = (std::uint64_t{1} << alignment_bits) - 1U;
                if ((ppn & alignment) != 0U) {
                    add_issue(ErrorCode::GstageHugePageMisaligned, device_id, group_id,
                              ppn << 12,
                              "huge-page PPN is not naturally aligned");
                    continue;
                }
            }

            const unsigned size_bits = 12U + 9U * level;
            const std::uint64_t size = std::uint64_t{1} << size_bits;
            const std::uint64_t base = ppn << 12;
            if (base > std::numeric_limits<std::uint64_t>::max() - size) {
                add_issue(ErrorCode::GstageLeafInvalid, device_id, group_id, base,
                          "second-stage leaf range overflows physical address space");
                continue;
            }

            Span span;
            span.begin = base;
            span.end = base + size;
            add_device_span(device_id, group_id, span);
            report_.stats.gstage_leaves++;
        }
    }

    void add_device_span(std::uint32_t device_id, std::uint32_t group_id, const Span& span) {
        auto it = std::find_if(device_spans_.begin(), device_spans_.end(),
                               [device_id](const DeviceSpans& entry) {
                                   return entry.device_id == device_id;
                               });
        if (it == device_spans_.end()) {
            DeviceSpans entry;
            entry.device_id = device_id;
            entry.isolation_group = group_id;
            entry.spans.push_back(span);
            device_spans_.push_back(std::move(entry));
        } else {
            it->spans.push_back(span);
        }
        group_spans_[group_id].push_back(span);
    }

    void process_msi(std::uint32_t device_id, std::uint32_t group_id, const PreparedGroup& group,
                     std::uint64_t msiptp, std::uint64_t msi_mask, std::uint64_t msi_pattern,
                     std::uint64_t io_mode) {
        const std::uint64_t mode = field(msiptp, 63, 60);
        if (mode == 0U) {
            return;
        }
        if (mode != 1U) {
            add_issue(ErrorCode::MsiPtpUnsupportedMode, device_id, group_id, msiptp,
                      "msiptp.MODE must be Flat (1) or Off (0)");
            return;
        }
        if ((msiptp & kMsiPtpReservedMask) != 0) {
            add_issue(ErrorCode::MsiPtpReservedBits, device_id, group_id, msiptp,
                      "msiptp has non-zero reserved bits");
            return;
        }

        const std::uint64_t ppn = msiptp & kPpn44Mask;
        const std::uint64_t table = ppn << 12;
        register_metadata(table, MetaRole::Msi, device_id, group_id);
        register_metadata(table + kPageSize, MetaRole::Msi, device_id, group_id);

        const unsigned gpa_width = io_mode == 8U ? 41U : 50U;
        const unsigned msi_field_bits = gpa_width - 12U;
        const std::uint64_t msi_field_mask = (std::uint64_t{1} << msi_field_bits) - 1U;
        if ((msi_mask & ~msi_field_mask) != 0U || (msi_pattern & ~msi_field_mask) != 0U) {
            add_issue(ErrorCode::MsiAddrInvalid, device_id, group_id,
                      (msi_mask & ~msi_field_mask) | (msi_pattern & ~msi_field_mask),
                      "msi_addr_mask/pattern use bits beyond the supported GPA width");
        }

        for (std::uint64_t index = 0; index < 512U; ++index) {
            const std::uint64_t pa = table + index * 16U;
            std::array<std::uint8_t, 16> entry{};
            if (!read_block(reader_, pa, entry.data(), entry.size())) {
                add_issue(ErrorCode::GstageReadFailed, device_id, group_id, pa,
                          "failed to read MSI PTE");
                return;
            }
            const std::uint64_t pte = load_le64(entry.data());
            if ((pte & 1U) == 0U) {
                continue;
            }
            report_.stats.msi_ptes++;

            const std::uint64_t msi_mode = field(pte, 2, 1);
            if (msi_mode != 1U && msi_mode != 3U) {
                add_issue(ErrorCode::MsiPteBadMode, device_id, group_id, pte,
                          "MSI PTE M field is neither MRIF (1) nor basic (3)");
                continue;
            }

            const std::uint64_t allowed =
                msi_mode == 3U ? kMsiPteAllowedBasic : kMsiPteAllowedMrif;
            if ((pte & ~allowed) != 0U) {
                add_issue(ErrorCode::MsiPteReservedBits, device_id, group_id, pte,
                          "MSI PTE has non-zero reserved bits");
                continue;
            }
            if (msi_mode == 1U) {
                const std::uint64_t second = load_le64(entry.data() + 8);
                if ((second & ~kMsiSecondAllowedMrif) != 0U) {
                    add_issue(ErrorCode::MsiPteReservedBits, device_id, group_id, second,
                              "MRIF MSI PTE second doubleword has reserved bits set");
                    continue;
                }
            }

            const std::uint64_t target = ((pte >> 10) & kPpn44Mask) << 12;
            check_msi_target(device_id, group_id, group, target);
        }
    }

    void check_msi_target(std::uint32_t device_id, std::uint32_t group_id,
                          const PreparedGroup& group, std::uint64_t target) {
        MsiTargetRecord record;
        record.device_id = device_id;
        record.isolation_group = group_id;
        record.page = target;
        msi_targets_.push_back(record);

        if (host_imsic_.find(target) != host_imsic_.end()) {
            add_issue(ErrorCode::MsiTargetHostImsic, device_id, group_id, target,
                      "MSI PTE targets a host IMSIC interrupt-file page");
            return;
        }
        const auto owner = imsic_owner_.find(target);
        if (owner != imsic_owner_.end() && owner->second != group_id) {
            add_issue(ErrorCode::MsiTargetOtherGroup, device_id, group_id, target,
                      "MSI PTE targets another isolation group's IMSIC page");
            return;
        }
        if (group.imsic_pages.find(target) == group.imsic_pages.end()) {
            add_issue(ErrorCode::MsiTargetUnauthorized, device_id, group_id, target,
                      "MSI PTE target is not in this group's IMSIC whitelist");
        }

        Span page_span;
        if (page_to_span(target, page_span) &&
            span_overlaps_any(page_span, protected_regions_)) {
            add_issue(ErrorCode::MsiTargetHostProtected, device_id, group_id, target,
                      "MSI PTE targets host-protected memory");
        }
    }

    void finish_cross_checks() {
        std::vector<Span> metadata_spans;
        metadata_spans.reserve(metadata_role_.size());
        for (const auto& entry : metadata_role_) {
            Span span;
            if (page_to_span(entry.first, span)) {
                metadata_spans.push_back(span);
            }
        }
        metadata_spans = merge_spans(std::move(metadata_spans));

        for (const auto& device : device_spans_) {
            const auto group_it = groups_.find(device.isolation_group);
            if (group_it == groups_.end()) {
                continue;
            }
            for (const auto& span : device.spans) {
                if (span_overlaps_any(span, metadata_spans)) {
                    add_issue(ErrorCode::DmaOverlapsMetadata, device.device_id,
                              device.isolation_group, span.begin,
                              "device DMA range overlaps IOMMU metadata");
                }
                if (span_overlaps_any(span, protected_regions_)) {
                    add_issue(ErrorCode::DmaOverlapsHostProtected, device.device_id,
                              device.isolation_group, span.begin,
                              "device DMA range overlaps host-protected memory");
                }
                if (!covered_by_union(span, group_it->second.authorized_spa)) {
                    add_issue(ErrorCode::DmaOutsideAuthorizedSpa, device.device_id,
                              device.isolation_group, span.begin,
                              "device DMA range is not fully covered by the group SPA whitelist");
                }
            }
        }

        for (auto left = group_spans_.begin(); left != group_spans_.end(); ++left) {
            for (auto right = std::next(left); right != group_spans_.end(); ++right) {
                if (left->first == right->first) {
                    continue;
                }
                for (const auto& a : left->second) {
                    for (const auto& b : right->second) {
                        if (spans_overlap(a, b)) {
                            add_issue(ErrorCode::DmaCrossGroupOverlap, 0, left->first,
                                      std::max(a.begin, b.begin),
                                      "DMA ranges from different isolation groups overlap");
                        }
                    }
                }
            }
        }

        for (const auto& entry : gscid_groups_) {
            if (entry.second.size() > 1U) {
                add_issue(ErrorCode::IohgatpGscidConflict, 0, 0, entry.first,
                          "GSCID is shared by more than one isolation group");
            }
        }

        for (const auto& root : first_stage_roots_) {
            if (metadata_role_.find(root.page) != metadata_role_.end()) {
                add_issue(ErrorCode::PcFirstStageAlias, root.device_id, root.isolation_group,
                          root.page,
                          "first-stage page-table root aliases an IOMMU metadata page");
            }
        }

        for (const auto& target : msi_targets_) {
            if (metadata_role_.find(target.page) != metadata_role_.end()) {
                add_issue(ErrorCode::MsiTargetMetadata, target.device_id,
                          target.isolation_group, target.page,
                          "MSI PTE target aliases an IOMMU metadata page");
            }
        }
    }

    const AuditConfig& config_;
    PageReader reader_;
    AuditReport report_;

    std::vector<Span> metadata_regions_;
    std::vector<Span> protected_regions_;
    std::set<std::uint64_t> host_imsic_;
    std::map<std::uint64_t, std::uint32_t> imsic_owner_;
    std::map<std::uint32_t, PreparedGroup> groups_;
    std::map<std::uint32_t, DevicePolicy> devices_;

    std::map<std::uint64_t, MetaRole> metadata_role_;
    std::set<std::uint64_t> ddt_pages_;
    std::set<std::uint64_t> pdt_pages_;
    std::set<std::uint64_t> reported_metadata_outside_;
    std::set<std::uint64_t> reported_metadata_alias_;

    std::vector<DeviceSpans> device_spans_;
    std::map<std::uint32_t, std::vector<Span>> group_spans_;
    std::map<std::uint64_t, std::set<std::uint32_t>> gscid_groups_;
    std::map<std::uint64_t, std::pair<std::uint64_t, std::uint64_t>> gscid_tables_;
    std::vector<MsiTargetRecord> msi_targets_;
    std::vector<FirstStageRootRecord> first_stage_roots_;

    bool walk_limit_hit_ = false;
};

}  // namespace

AuditReport audit(const AuditConfig& config, const PhysReadFn& read) {
    Auditor auditor(config, read);
    return auditor.run();
}

}  // namespace rviommu
