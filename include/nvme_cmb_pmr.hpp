#ifndef NVME_CMB_PMR_HPP
#define NVME_CMB_PMR_HPP

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace nvme {

inline constexpr std::uint64_t kPageSize = 4096U;

namespace detail {

inline constexpr std::uint64_t u64_max = std::numeric_limits<std::uint64_t>::max();

constexpr bool is_power_of_two(std::uint64_t value) noexcept {
    return value != 0U && (value & (value - 1U)) == 0U;
}

constexpr std::optional<std::uint64_t> checked_add(std::uint64_t lhs,
                                                   std::uint64_t rhs) noexcept {
    if (lhs > u64_max - rhs) {
        return std::nullopt;
    }
    return lhs + rhs;
}

constexpr std::optional<std::uint64_t> align_up(std::uint64_t value,
                                                std::uint64_t alignment) noexcept {
    if (!is_power_of_two(alignment)) {
        return std::nullopt;
    }
    const std::uint64_t mask = alignment - 1U;
    if (value > u64_max - mask) {
        return std::nullopt;
    }
    return (value + mask) & ~mask;
}

struct Span {
    std::uint64_t begin{0U};
    std::uint64_t end{0U};

    constexpr std::uint64_t size() const noexcept {
        return end - begin;
    }
};

class SpanAllocator {
public:
    explicit SpanAllocator(std::uint64_t capacity) : capacity_(capacity) {
        if (capacity != 0U) {
            free_.push_back(Span{0U, capacity});
        }
    }

    std::optional<Span> allocate(std::uint64_t bytes, std::uint64_t alignment) {
        if (bytes == 0U || !is_power_of_two(alignment)) {
            return std::nullopt;
        }

        for (std::size_t index = 0U; index < free_.size(); ++index) {
            const std::optional<std::uint64_t> candidate =
                align_up(free_[index].begin, alignment);
            if (!candidate.has_value()) {
                continue;
            }
            if (*candidate > free_[index].end ||
                bytes > free_[index].end - *candidate) {
                continue;
            }

            const Span span{*candidate, *candidate + bytes};
            const Span old = free_[index];
            free_.erase(free_.begin() + static_cast<std::ptrdiff_t>(index));
            if (old.begin < span.begin) {
                free_.push_back(Span{old.begin, span.begin});
            }
            if (span.end < old.end) {
                free_.push_back(Span{span.end, old.end});
            }
            coalesce();
            used_ += bytes;
            return span;
        }
        return std::nullopt;
    }

    bool release(Span span) {
        if (span.begin >= span.end || span.end > capacity_) {
            return false;
        }
        free_.push_back(span);
        coalesce();
        used_ -= span.size();
        return true;
    }

    std::uint64_t capacity() const noexcept {
        return capacity_;
    }

    std::uint64_t used() const noexcept {
        return used_;
    }

    std::uint64_t free_bytes() const noexcept {
        return capacity_ - used_;
    }

    std::size_t free_span_count() const noexcept {
        return free_.size();
    }

    std::uint64_t largest_free_span() const noexcept {
        std::uint64_t largest = 0U;
        for (const Span& span : free_) {
            if (span.size() > largest) {
                largest = span.size();
            }
        }
        return largest;
    }

private:
    void coalesce() {
        if (free_.size() < 2U) {
            return;
        }

        for (std::size_t outer = 0U; outer + 1U < free_.size(); ++outer) {
            for (std::size_t inner = outer + 1U; inner < free_.size(); ++inner) {
                if (free_[inner].begin < free_[outer].begin) {
                    std::swap(free_[outer], free_[inner]);
                }
            }
        }

        std::vector<Span> merged;
        merged.reserve(free_.size());
        for (const Span& span : free_) {
            if (merged.empty() || merged.back().end < span.begin) {
                merged.push_back(span);
            } else if (span.end > merged.back().end) {
                merged.back().end = span.end;
            }
        }
        free_.swap(merged);
    }

    std::uint64_t capacity_{0U};
    std::uint64_t used_{0U};
    std::vector<Span> free_;
};

}  // namespace detail

enum class CmbUsage : std::uint8_t {
    SubmissionQueue,
    CompletionQueue,
    List,
    ReadData,
    WriteData
};

inline constexpr CmbUsage CMB_SQ = CmbUsage::SubmissionQueue;
inline constexpr CmbUsage CMB_CQ = CmbUsage::CompletionQueue;
inline constexpr CmbUsage CMB_LIST = CmbUsage::List;
inline constexpr CmbUsage CMB_READ_DATA = CmbUsage::ReadData;
inline constexpr CmbUsage CMB_WRITE_DATA = CmbUsage::WriteData;

enum class CmbError : std::uint8_t {
    None,
    Disabled,
    InvalidCapabilities,
    InvalidUsage,
    PermissionDenied,
    InvalidSize,
    InvalidAlignment,
    Overflow,
    OutOfMemory,
    InvalidLease,
    MixedMemoryUnsupported,
    DiscontiguousUnsupported,
    IndependentLocationUnsupported,
    MetadataMixedUnsupported
};

constexpr const char* to_string(CmbError error) noexcept {
    switch (error) {
        case CmbError::None:
            return "none";
        case CmbError::Disabled:
            return "CMB disabled";
        case CmbError::InvalidCapabilities:
            return "invalid CMB capabilities";
        case CmbError::InvalidUsage:
            return "invalid CMB usage";
        case CmbError::PermissionDenied:
            return "CMB usage not permitted";
        case CmbError::InvalidSize:
            return "invalid allocation size";
        case CmbError::InvalidAlignment:
            return "invalid alignment";
        case CmbError::Overflow:
            return "arithmetic overflow";
        case CmbError::OutOfMemory:
            return "CMB space exhausted";
        case CmbError::InvalidLease:
            return "invalid or released lease";
        case CmbError::MixedMemoryUnsupported:
            return "mixed CMB/host memory unsupported";
        case CmbError::DiscontiguousUnsupported:
            return "physically discontiguous queue unsupported";
        case CmbError::IndependentLocationUnsupported:
            return "independent list location unsupported";
        case CmbError::MetadataMixedUnsupported:
            return "mixed data/metadata location unsupported";
    }
    return "unknown CMB error";
}

struct CmbLoc {
    std::uint32_t raw{0U};
    std::uint8_t bir{0U};
    bool cqmms{false};
    bool cqpds{false};
    bool cdpmls{false};
    bool cdpcils{false};
    bool cdmmms{false};
    bool cqda{false};
    std::uint32_t offset_4k{0U};
    std::uint64_t offset_bytes{0U};
    bool reserved_clear{true};

    static constexpr CmbLoc decode(std::uint32_t raw) noexcept {
        CmbLoc result;
        result.raw = raw;
        result.bir = static_cast<std::uint8_t>(raw & 0x7U);
        result.cqmms = (raw & (1U << 3U)) != 0U;
        result.cqpds = (raw & (1U << 4U)) != 0U;
        result.cdpmls = (raw & (1U << 5U)) != 0U;
        result.cdpcils = (raw & (1U << 6U)) != 0U;
        result.cdmmms = (raw & (1U << 7U)) != 0U;
        result.cqda = (raw & (1U << 8U)) != 0U;
        result.offset_4k = raw >> 12U;
        result.offset_bytes = static_cast<std::uint64_t>(result.offset_4k) << 12U;
        result.reserved_clear = ((raw >> 9U) & 0x7U) == 0U;
        return result;
    }

    constexpr bool valid() const noexcept {
        const bool valid_bir = bir == 0U || (bir >= 2U && bir <= 5U);
        return reserved_clear && valid_bir;
    }
};

struct CmbSz {
    std::uint32_t raw{0U};
    bool sqs{false};
    bool cqs{false};
    bool lists{false};
    bool rds{false};
    bool wds{false};
    std::uint8_t szu{0U};
    std::uint32_t size_units{0U};
    std::uint64_t unit_bytes{0U};
    std::uint64_t total_bytes{0U};
    bool reserved_clear{true};
    bool arithmetic_valid{true};

    static constexpr CmbSz decode(std::uint32_t raw) noexcept {
        CmbSz result;
        result.raw = raw;
        result.sqs = (raw & (1U << 0U)) != 0U;
        result.cqs = (raw & (1U << 1U)) != 0U;
        result.lists = (raw & (1U << 2U)) != 0U;
        result.rds = (raw & (1U << 3U)) != 0U;
        result.wds = (raw & (1U << 4U)) != 0U;
        result.szu = static_cast<std::uint8_t>((raw >> 8U) & 0xFU);
        result.size_units = raw >> 12U;
        result.reserved_clear = ((raw >> 5U) & 0x7U) == 0U;

        if (result.szu <= 6U) {
            const unsigned shift = 12U + 4U * static_cast<unsigned>(result.szu);
            result.unit_bytes = std::uint64_t{1U} << shift;
            if (result.size_units >
                detail::u64_max / result.unit_bytes) {
                result.arithmetic_valid = false;
                result.total_bytes = 0U;
            } else {
                result.total_bytes =
                    static_cast<std::uint64_t>(result.size_units) *
                    result.unit_bytes;
            }
        }
        return result;
    }

    constexpr bool valid_encoding() const noexcept {
        return reserved_clear && szu <= 6U && arithmetic_valid;
    }

    constexpr bool present() const noexcept {
        return valid_encoding() && size_units != 0U && total_bytes != 0U;
    }
};

struct MemorySpaceControl {
    std::uint64_t raw{0U};
    bool cre{false};
    bool space_enable{false};
    std::uint64_t controller_base_address{0U};
    bool reserved_clear{true};

    static constexpr MemorySpaceControl decode(std::uint64_t raw) noexcept {
        MemorySpaceControl result;
        result.raw = raw;
        result.cre = (raw & 0x1U) != 0U;
        result.space_enable = (raw & 0x2U) != 0U;
        result.controller_base_address = raw & ~std::uint64_t{0xFFFU};
        result.reserved_clear = (raw & 0xFFCU) == 0U;
        return result;
    }

    constexpr bool dual_enabled() const noexcept {
        return cre && space_enable;
    }

    constexpr bool valid() const noexcept {
        return reserved_clear;
    }
};

struct CmbConfig {
    CmbLoc location{};
    CmbSz size{};
    MemorySpaceControl space{};

    static constexpr CmbConfig from_registers(std::uint32_t cmbloc,
                                              std::uint32_t cmbsz,
                                              std::uint64_t cmbmsc) noexcept {
        return CmbConfig{CmbLoc::decode(cmbloc), CmbSz::decode(cmbsz),
                         MemorySpaceControl::decode(cmbmsc)};
    }
};

struct CmbGeometry {
    std::uint64_t bar_offset{0U};
    std::uint64_t size{0U};
    std::uint64_t bar_end{0U};
    std::uint64_t host_base{0U};
    bool range_valid{true};
};

struct CmbLease {
    std::uint64_t id{0U};
    std::uint64_t token{0U};

    constexpr bool valid() const noexcept {
        return id != 0U && token != 0U;
    }
};

struct CmbAllocation {
    CmbLease lease{};
    CmbUsage usage{CmbUsage::SubmissionQueue};
    std::uint64_t offset{0U};
    std::uint64_t bar_offset{0U};
    std::uint64_t host_address{0U};
    std::uint64_t size{0U};
    std::uint64_t alignment{0U};
};

struct CmbAllocationResult {
    CmbError error{CmbError::None};
    CmbAllocation allocation{};
    bool host_fallback{false};

    constexpr bool ok() const noexcept {
        return error == CmbError::None;
    }

    explicit constexpr operator bool() const noexcept {
        return ok();
    }
};

class CmbAllocator {
public:
    explicit CmbAllocator(const CmbConfig& config)
        : config_(config),
          geometry_(make_geometry(config)),
          ranges_(geometry_.range_valid ? geometry_.size : 0U) {
        validate_configuration();
    }

    CmbAllocator(std::uint32_t cmbloc, std::uint32_t cmbsz, std::uint64_t cmbmsc)
        : CmbAllocator(CmbConfig::from_registers(cmbloc, cmbsz, cmbmsc)) {}

    bool enabled() const noexcept {
        return config_.space.dual_enabled();
    }

    CmbError configuration_error() const noexcept {
        if (!enabled()) {
            return CmbError::Disabled;
        }
        return configuration_error_;
    }

    const CmbConfig& config() const noexcept {
        return config_;
    }

    const CmbGeometry& geometry() const noexcept {
        return geometry_;
    }

    bool supports(CmbUsage usage) const noexcept {
        switch (usage) {
            case CmbUsage::SubmissionQueue:
                return config_.size.sqs;
            case CmbUsage::CompletionQueue:
                return config_.size.cqs;
            case CmbUsage::List:
                return config_.size.lists;
            case CmbUsage::ReadData:
                return config_.size.rds;
            case CmbUsage::WriteData:
                return config_.size.wds;
        }
        return false;
    }

    CmbAllocationResult allocate(CmbUsage usage, std::uint64_t bytes,
                                 std::uint64_t alignment = kPageSize) {
        if (!enabled()) {
            return failure(CmbError::Disabled, true);
        }
        if (configuration_error_ != CmbError::None) {
            return failure(configuration_error_, true);
        }
        if (bytes == 0U) {
            return failure(CmbError::InvalidSize, false);
        }
        if (!detail::is_power_of_two(alignment)) {
            return failure(CmbError::InvalidAlignment, false);
        }
        if (!supports(usage)) {
            return failure(CmbError::PermissionDenied, true);
        }

        const std::uint64_t effective_alignment =
            alignment < kPageSize ? kPageSize : alignment;
        if (bytes > detail::u64_max - effective_alignment) {
            return failure(CmbError::Overflow, true);
        }
        const std::optional<detail::Span> span =
            ranges_.allocate(bytes, effective_alignment);
        if (!span.has_value()) {
            return failure(CmbError::OutOfMemory, true);
        }

        const std::optional<std::uint64_t> bar_offset =
            detail::checked_add(geometry_.bar_offset, span->begin);
        const std::optional<std::uint64_t> host_address =
            detail::checked_add(geometry_.host_base, span->begin);
        if (!bar_offset.has_value() || !host_address.has_value() ||
            next_id_ == detail::u64_max || next_token_ == detail::u64_max) {
            static_cast<void>(ranges_.release(*span));
            return failure(CmbError::Overflow, true);
        }

        CmbAllocation allocation;
        allocation.lease = CmbLease{next_id_++, next_token_++};
        allocation.usage = usage;
        allocation.offset = span->begin;
        allocation.bar_offset = *bar_offset;
        allocation.host_address = *host_address;
        allocation.size = span->size();
        allocation.alignment = effective_alignment;
        leases_.emplace(allocation.lease.id,
                        LeaseRecord{allocation.lease.token, *span});

        CmbAllocationResult result;
        result.allocation = allocation;
        return result;
    }

    CmbError release(const CmbLease& lease) {
        if (!lease.valid()) {
            return CmbError::InvalidLease;
        }
        const auto iterator = leases_.find(lease.id);
        if (iterator == leases_.end() || iterator->second.token != lease.token) {
            return CmbError::InvalidLease;
        }
        const LeaseRecord record = iterator->second;
        leases_.erase(iterator);
        if (!ranges_.release(record.span)) {
            return CmbError::InvalidLease;
        }
        return CmbError::None;
    }

    CmbError validate_queue_layout(CmbUsage usage, bool mixed_memory,
                                   bool physically_discontiguous) const noexcept {
        if (!enabled()) {
            return CmbError::Disabled;
        }
        if (configuration_error_ != CmbError::None) {
            return configuration_error_;
        }
        if (usage != CmbUsage::SubmissionQueue &&
            usage != CmbUsage::CompletionQueue) {
            return CmbError::InvalidUsage;
        }
        if (!supports(usage)) {
            return CmbError::PermissionDenied;
        }
        if (mixed_memory && !config_.location.cqmms) {
            return CmbError::MixedMemoryUnsupported;
        }
        if (physically_discontiguous && !config_.location.cqpds) {
            return CmbError::DiscontiguousUnsupported;
        }
        return CmbError::None;
    }

    CmbError validate_list_layout(bool mixed_memory,
                                  bool independent_from_command,
                                  bool mixed_data_metadata) const noexcept {
        if (!enabled()) {
            return CmbError::Disabled;
        }
        if (configuration_error_ != CmbError::None) {
            return configuration_error_;
        }
        if (!config_.size.lists) {
            return CmbError::PermissionDenied;
        }
        if (mixed_memory && !config_.location.cdpmls) {
            return CmbError::MixedMemoryUnsupported;
        }
        if (independent_from_command && !config_.location.cdpcils) {
            return CmbError::IndependentLocationUnsupported;
        }
        if (mixed_data_metadata && !config_.location.cdmmms) {
            return CmbError::MetadataMixedUnsupported;
        }
        return CmbError::None;
    }

    std::size_t active_lease_count() const noexcept {
        return leases_.size();
    }

    std::uint64_t free_bytes() const noexcept {
        return ranges_.free_bytes();
    }

    std::uint64_t allocated_bytes() const noexcept {
        return ranges_.used();
    }

    std::size_t free_span_count() const noexcept {
        return ranges_.free_span_count();
    }

    std::uint64_t largest_free_span() const noexcept {
        return ranges_.largest_free_span();
    }

private:
    struct LeaseRecord {
        std::uint64_t token{0U};
        detail::Span span{};
    };

    static CmbGeometry make_geometry(const CmbConfig& config) noexcept {
        CmbGeometry geometry;
        geometry.bar_offset = config.location.offset_bytes;
        geometry.size = config.size.total_bytes;
        geometry.host_base = config.space.controller_base_address;
        const std::optional<std::uint64_t> end =
            detail::checked_add(geometry.bar_offset, geometry.size);
        if (!end.has_value()) {
            geometry.range_valid = false;
            geometry.bar_end = detail::u64_max;
        } else {
            geometry.bar_end = *end;
        }
        return geometry;
    }

    void validate_configuration() noexcept {
        if (!config_.location.valid() ||
            !config_.size.valid_encoding() ||
            !config_.size.present() ||
            !config_.space.valid()) {
            configuration_error_ = CmbError::InvalidCapabilities;
            return;
        }
        if (!geometry_.range_valid) {
            configuration_error_ = CmbError::Overflow;
            return;
        }
        if (geometry_.size == 0U) {
            configuration_error_ = CmbError::InvalidCapabilities;
            return;
        }
        configuration_error_ = CmbError::None;
    }

    static CmbAllocationResult failure(CmbError error, bool host_fallback) noexcept {
        CmbAllocationResult result;
        result.error = error;
        result.host_fallback = host_fallback;
        return result;
    }

    CmbConfig config_{};
    CmbGeometry geometry_{};
    CmbError configuration_error_{CmbError::None};
    detail::SpanAllocator ranges_;
    std::map<std::uint64_t, LeaseRecord> leases_;
    std::uint64_t next_id_{1U};
    std::uint64_t next_token_{1U};
};

enum class PmrHealth : std::uint8_t {
    Normal,
    ReadOnly,
    RestoreError,
    Unreliable,
    Unavailable
};

constexpr const char* to_string(PmrHealth health) noexcept {
    switch (health) {
        case PmrHealth::Normal:
            return "normal";
        case PmrHealth::ReadOnly:
            return "read-only";
        case PmrHealth::RestoreError:
            return "restore error";
        case PmrHealth::Unreliable:
            return "unreliable";
        case PmrHealth::Unavailable:
            return "unavailable";
    }
    return "unknown PMR health";
}

struct PmrCap {
    std::uint32_t raw{0U};
    bool rds{false};
    bool wds{false};
    std::uint8_t bir{0U};
    std::uint8_t pmrtu{0U};
    std::uint8_t pmrwbm{0U};
    std::uint8_t pmrto{0U};
    bool cmss{false};
    bool reserved_clear{true};

    static constexpr PmrCap decode(std::uint32_t raw) noexcept {
        PmrCap result;
        result.raw = raw;
        result.rds = (raw & (1U << 3U)) != 0U;
        result.wds = (raw & (1U << 4U)) != 0U;
        result.bir = static_cast<std::uint8_t>((raw >> 5U) & 0x7U);
        result.pmrtu = static_cast<std::uint8_t>((raw >> 8U) & 0x3U);
        result.pmrwbm = static_cast<std::uint8_t>((raw >> 10U) & 0xFU);
        result.pmrto = static_cast<std::uint8_t>((raw >> 16U) & 0xFFU);
        result.cmss = (raw & (1U << 24U)) != 0U;
        const bool low_reserved_clear = (raw & 0x7U) == 0U;
        const bool high_reserved_clear = (raw & 0xFE000000U) == 0U;
        result.reserved_clear = low_reserved_clear && high_reserved_clear;
        result.reserved_clear =
            result.reserved_clear && (raw & 0xC000U) == 0U;
        return result;
    }

    constexpr bool valid() const noexcept {
        const bool valid_bir = bir == 0U || (bir >= 2U && bir <= 5U);
        return reserved_clear && valid_bir && pmrtu <= 1U;
    }
};

struct PmrCtl {
    std::uint32_t raw{0U};
    bool enable{false};
    bool reserved_clear{true};

    static constexpr PmrCtl decode(std::uint32_t raw) noexcept {
        PmrCtl result;
        result.raw = raw;
        result.enable = (raw & 0x1U) != 0U;
        result.reserved_clear = (raw & 0xFFFFFFFEU) == 0U;
        return result;
    }
};

struct PmrSts {
    std::uint32_t raw{0U};
    std::uint8_t error{0U};
    bool not_ready{false};
    std::uint8_t hsts{0U};
    bool controller_base_address_invalid{false};
    bool reserved_clear{true};

    static constexpr PmrSts decode(std::uint32_t raw) noexcept {
        PmrSts result;
        result.raw = raw;
        result.error = static_cast<std::uint8_t>(raw & 0xFFU);
        result.not_ready = (raw & (1U << 8U)) != 0U;
        result.hsts = static_cast<std::uint8_t>((raw >> 9U) & 0x7U);
        result.controller_base_address_invalid = (raw & (1U << 12U)) != 0U;
        result.reserved_clear = (raw & 0xFFFFE000U) == 0U;
        return result;
    }

    constexpr PmrHealth health() const noexcept {
        switch (hsts) {
            case 0U:
                return PmrHealth::Normal;
            case 1U:
                return PmrHealth::RestoreError;
            case 2U:
                return PmrHealth::ReadOnly;
            case 3U:
                return PmrHealth::Unreliable;
            default:
                return PmrHealth::Unavailable;
        }
    }

    constexpr bool valid() const noexcept {
        return reserved_clear && hsts <= 3U;
    }
};

struct PmrEbs {
    std::uint32_t raw{0U};
    std::uint8_t pmrszu{0U};
    bool read_bypass_behavior{false};
    std::uint32_t pmrwbz{0U};
    std::uint64_t unit_bytes{0U};
    std::uint64_t total_bytes{0U};
    bool reserved_clear{true};

    static constexpr PmrEbs decode(std::uint32_t raw) noexcept {
        PmrEbs result;
        result.raw = raw;
        result.pmrszu = static_cast<std::uint8_t>(raw & 0xFU);
        result.read_bypass_behavior = (raw & (1U << 4U)) != 0U;
        result.pmrwbz = (raw >> 8U) & 0xFFFFFFU;
        result.reserved_clear = (raw & 0xE0U) == 0U;

        switch (result.pmrszu) {
            case 0U:
                result.unit_bytes = 1U;
                break;
            case 1U:
                result.unit_bytes = 1024U;
                break;
            case 2U:
                result.unit_bytes = std::uint64_t{1U} << 20U;
                break;
            case 3U:
                result.unit_bytes = std::uint64_t{1U} << 30U;
                break;
            default:
                result.unit_bytes = 0U;
                break;
        }
        if (result.unit_bytes != 0U) {
            result.total_bytes =
                static_cast<std::uint64_t>(result.pmrwbz) * result.unit_bytes;
        }
        return result;
    }

    constexpr bool valid_encoding() const noexcept {
        return reserved_clear && pmrszu <= 3U;
    }
};

enum class PmrState : std::uint8_t {
    Disabled,
    Enabling,
    Enabled,
    Disabling
};

constexpr const char* to_string(PmrState state) noexcept {
    switch (state) {
        case PmrState::Disabled:
            return "disabled";
        case PmrState::Enabling:
            return "enabling";
        case PmrState::Enabled:
            return "enabled";
        case PmrState::Disabling:
            return "disabling";
    }
    return "unknown PMR state";
}

enum class PmrAccess : std::uint8_t {
    Read,
    Write
};

enum class PmrError : std::uint8_t {
    None,
    InvalidRegister,
    InvalidCapabilities,
    WrongState,
    Disabled,
    NotEnabled,
    Busy,
    NotReady,
    ControllerBaseAddressInvalid,
    ReadUnsupported,
    WriteUnsupported,
    HealthReadOnly,
    HealthUnavailable,
    BarrierPending,
    InvalidBarrier,
    InvalidGeneration,
    InvalidLease,
    InvalidSize,
    InvalidAlignment,
    Overflow,
    OutOfMemory
};

constexpr const char* to_string(PmrError error) noexcept {
    switch (error) {
        case PmrError::None:
            return "none";
        case PmrError::InvalidRegister:
            return "invalid PMR register";
        case PmrError::InvalidCapabilities:
            return "invalid PMR capabilities";
        case PmrError::WrongState:
            return "invalid PMR state transition";
        case PmrError::Disabled:
            return "PMR disabled";
        case PmrError::NotEnabled:
            return "PMR not enabled";
        case PmrError::Busy:
            return "PMR has in-flight handles";
        case PmrError::NotReady:
            return "PMR not ready";
        case PmrError::ControllerBaseAddressInvalid:
            return "PMR base address invalid";
        case PmrError::ReadUnsupported:
            return "PMR read unsupported";
        case PmrError::WriteUnsupported:
            return "PMR write unsupported";
        case PmrError::HealthReadOnly:
            return "PMR health is read-only";
        case PmrError::HealthUnavailable:
            return "PMR health is unavailable";
        case PmrError::BarrierPending:
            return "write barrier has in-flight writes";
        case PmrError::InvalidBarrier:
            return "no active write barrier";
        case PmrError::InvalidGeneration:
            return "invalid PMR generation";
        case PmrError::InvalidLease:
            return "invalid or released PMR lease";
        case PmrError::InvalidSize:
            return "invalid PMR allocation size";
        case PmrError::InvalidAlignment:
            return "invalid PMR alignment";
        case PmrError::Overflow:
            return "PMR arithmetic overflow";
        case PmrError::OutOfMemory:
            return "PMR space exhausted";
    }
    return "unknown PMR error";
}

enum class PmrBarrierStatus : std::uint8_t {
    Complete,
    Pending,
    Invalid
};

constexpr const char* to_string(PmrBarrierStatus status) noexcept {
    switch (status) {
        case PmrBarrierStatus::Complete:
            return "complete";
        case PmrBarrierStatus::Pending:
            return "pending";
        case PmrBarrierStatus::Invalid:
            return "invalid";
    }
    return "unknown barrier status";
}

struct PmrConfig {
    PmrCap capabilities{};
    PmrEbs elasticity_buffer{};
    PmrSts status{};
    std::uint64_t region_bytes{0U};
};

struct PmrLease {
    std::uint64_t id{0U};
    std::uint64_t token{0U};
    PmrAccess access{PmrAccess::Read};
    std::uint64_t generation{0U};
    std::uint64_t offset{0U};
    std::uint64_t size{0U};
    std::uint64_t alignment{0U};

    constexpr bool valid() const noexcept {
        return id != 0U && token != 0U;
    }
};

struct PmrLeaseResult {
    PmrError error{PmrError::None};
    PmrLease lease{};

    constexpr bool ok() const noexcept {
        return error == PmrError::None;
    }

    explicit constexpr operator bool() const noexcept {
        return ok();
    }
};

class PmrRegion {
public:
    explicit PmrRegion(const PmrConfig& config)
        : config_(config),
          capacity_(config.region_bytes != 0U
                        ? config.region_bytes
                        : config.elasticity_buffer.total_bytes),
          ranges_(capacity_),
          status_(config.status),
          health_(health_from_status(config.status)) {
        validate_configuration();
    }

    PmrState state() const noexcept {
        return state_;
    }

    PmrHealth health() const noexcept {
        return health_;
    }

    PmrError configuration_error() const noexcept {
        return configuration_error_;
    }

    std::uint64_t capacity() const noexcept {
        return capacity_;
    }

    std::uint64_t generation() const noexcept {
        return generation_;
    }

    const PmrConfig& config() const noexcept {
        return config_;
    }

    const PmrSts& status() const noexcept {
        return status_;
    }

    PmrCtl control() const noexcept {
        PmrCtl result;
        result.enable = state_ == PmrState::Enabling || state_ == PmrState::Enabled;
        result.raw = result.enable ? 1U : 0U;
        return result;
    }

    PmrError begin_enable() noexcept {
        if (configuration_error_ != PmrError::None) {
            return configuration_error_;
        }
        if (state_ != PmrState::Disabled) {
            return PmrError::WrongState;
        }
        state_ = PmrState::Enabling;
        return PmrError::None;
    }

    PmrError complete_enable() noexcept {
        if (state_ != PmrState::Enabling) {
            return PmrError::WrongState;
        }
        if (status_.not_ready) {
            return PmrError::NotReady;
        }
        if (status_.controller_base_address_invalid) {
            return PmrError::ControllerBaseAddressInvalid;
        }
        if (health_ == PmrHealth::Unavailable) {
            return PmrError::HealthUnavailable;
        }
        if (generation_ == detail::u64_max) {
            return PmrError::Overflow;
        }
        ++generation_;
        state_ = PmrState::Enabled;
        return PmrError::None;
    }

    PmrError begin_disable() noexcept {
        if (state_ != PmrState::Enabled) {
            return PmrError::WrongState;
        }
        if (active_writes_ != 0U) {
            return PmrError::Busy;
        }
        if (barrier_armed_) {
            return PmrError::Busy;
        }
        state_ = PmrState::Disabling;
        return PmrError::None;
    }

    PmrError complete_disable() noexcept {
        if (state_ != PmrState::Disabling) {
            return PmrError::WrongState;
        }
        if (active_writes_ != 0U || active_reads_ != 0U) {
            return PmrError::Busy;
        }
        state_ = PmrState::Disabled;
        return PmrError::None;
    }

    PmrError set_control(const PmrCtl& control) noexcept {
        if (!control.reserved_clear) {
            return PmrError::InvalidRegister;
        }
        if (control.enable) {
            switch (state_) {
                case PmrState::Disabled:
                    return begin_enable();
                case PmrState::Enabling:
                case PmrState::Enabled:
                    return PmrError::None;
                case PmrState::Disabling:
                    return PmrError::WrongState;
            }
        }
        switch (state_) {
            case PmrState::Disabled:
            case PmrState::Disabling:
                return PmrError::None;
            case PmrState::Enabled:
                return begin_disable();
            case PmrState::Enabling:
                return PmrError::WrongState;
        }
        return PmrError::WrongState;
    }

    PmrError apply_status(const PmrSts& status) noexcept {
        if (!status.valid()) {
            return PmrError::InvalidRegister;
        }
        status_ = status;
        config_.status = status;
        health_ = health_from_status(status);
        return PmrError::None;
    }

    PmrError apply_capabilities(const PmrCap& capabilities) noexcept {
        if (!capabilities.valid()) {
            return PmrError::InvalidRegister;
        }
        config_.capabilities = capabilities;
        validate_configuration();
        return configuration_error_;
    }

    PmrLeaseResult acquire(PmrAccess access, std::uint64_t bytes,
                           std::uint64_t alignment = 1U) {
        const PmrError access_error = check_access(access);
        if (access_error != PmrError::None) {
            return failure(access_error);
        }
        if (bytes == 0U) {
            return failure(PmrError::InvalidSize);
        }
        if (!detail::is_power_of_two(alignment)) {
            return failure(PmrError::InvalidAlignment);
        }
        if (bytes > detail::u64_max - alignment) {
            return failure(PmrError::Overflow);
        }
        if (bytes > capacity_) {
            return failure(PmrError::OutOfMemory);
        }
        if (next_id_ == detail::u64_max || next_token_ == detail::u64_max) {
            return failure(PmrError::Overflow);
        }

        const std::optional<detail::Span> span = ranges_.allocate(bytes, alignment);
        if (!span.has_value()) {
            return failure(PmrError::OutOfMemory);
        }

        PmrLease lease;
        lease.id = next_id_++;
        lease.token = next_token_++;
        lease.access = access;
        lease.generation = generation_;
        lease.offset = span->begin;
        lease.size = span->size();
        lease.alignment = alignment;
        leases_.emplace(lease.id, LeaseRecord{lease.token, *span, access,
                                              lease.generation});

        if (access == PmrAccess::Read) {
            ++active_reads_;
        } else {
            if (latest_write_sequence_ == detail::u64_max) {
                static_cast<void>(ranges_.release(*span));
                leases_.erase(lease.id);
                next_id_ -= 1U;
                next_token_ -= 1U;
                return failure(PmrError::Overflow);
            }
            ++active_writes_;
            latest_write_sequence_ += 1U;
            leases_.at(lease.id).sequence = latest_write_sequence_;
        }

        PmrLeaseResult result;
        result.lease = lease;
        return result;
    }

    PmrError release(const PmrLease& lease) {
        if (!lease.valid()) {
            return PmrError::InvalidLease;
        }
        const auto iterator = leases_.find(lease.id);
        if (iterator == leases_.end() || iterator->second.token != lease.token ||
            iterator->second.access != lease.access ||
            iterator->second.generation != lease.generation) {
            return PmrError::InvalidLease;
        }
        const LeaseRecord record = iterator->second;
        leases_.erase(iterator);
        if (!ranges_.release(record.span)) {
            return PmrError::InvalidLease;
        }
        if (record.access == PmrAccess::Read) {
            --active_reads_;
        } else {
            --active_writes_;
        }
        return PmrError::None;
    }

    PmrError begin_write_barrier() noexcept {
        if (state_ != PmrState::Enabled) {
            return state_ == PmrState::Disabled ? PmrError::Disabled
                                                : PmrError::NotEnabled;
        }
        if (barrier_armed_) {
            return PmrError::Busy;
        }
        barrier_armed_ = true;
        barrier_generation_ = generation_;
        barrier_sequence_ = latest_write_sequence_;
        return PmrError::None;
    }

    PmrBarrierStatus poll_write_barrier() const noexcept {
        if (!barrier_armed_) {
            return PmrBarrierStatus::Invalid;
        }
        for (const auto& entry : leases_) {
            const LeaseRecord& record = entry.second;
            if (record.access == PmrAccess::Write &&
                (record.generation < barrier_generation_ ||
                 (record.generation == barrier_generation_ &&
                  record.sequence <= barrier_sequence_))) {
                return PmrBarrierStatus::Pending;
            }
        }
        return PmrBarrierStatus::Complete;
    }

    PmrError end_write_barrier() noexcept {
        if (!barrier_armed_) {
            return PmrError::InvalidBarrier;
        }
        if (poll_write_barrier() != PmrBarrierStatus::Complete) {
            return PmrError::BarrierPending;
        }
        barrier_armed_ = false;
        return PmrError::None;
    }

    PmrBarrierStatus barrier(std::uint64_t generation) const noexcept {
        if (generation == 0U || generation > generation_) {
            return PmrBarrierStatus::Invalid;
        }
        for (const auto& entry : leases_) {
            const LeaseRecord& record = entry.second;
            if (record.access == PmrAccess::Write &&
                record.generation <= generation) {
                return PmrBarrierStatus::Pending;
            }
        }
        return PmrBarrierStatus::Complete;
    }

    std::size_t active_read_handles() const noexcept {
        return active_reads_;
    }

    std::size_t active_write_handles() const noexcept {
        return active_writes_;
    }

    std::uint64_t used_bytes() const noexcept {
        return ranges_.used();
    }

    std::uint64_t free_bytes() const noexcept {
        return ranges_.free_bytes();
    }

    std::size_t free_span_count() const noexcept {
        return ranges_.free_span_count();
    }

private:
    struct LeaseRecord {
        std::uint64_t token{0U};
        detail::Span span{};
        PmrAccess access{PmrAccess::Read};
        std::uint64_t generation{0U};
        std::uint64_t sequence{0U};
    };

    static constexpr PmrHealth health_from_status(const PmrSts& status) noexcept {
        if (status.controller_base_address_invalid || !status.reserved_clear) {
            return PmrHealth::Unavailable;
        }
        return status.health();
    }

    void validate_configuration() noexcept {
        if (!config_.capabilities.valid() ||
            !config_.elasticity_buffer.valid_encoding() ||
            !status_.valid()) {
            configuration_error_ = PmrError::InvalidRegister;
            return;
        }
        if (!config_.capabilities.rds && !config_.capabilities.wds) {
            configuration_error_ = PmrError::InvalidCapabilities;
            return;
        }
        if (capacity_ == 0U) {
            configuration_error_ = PmrError::InvalidCapabilities;
            return;
        }
        configuration_error_ = PmrError::None;
    }

    PmrError check_access(PmrAccess access) const noexcept {
        switch (state_) {
            case PmrState::Disabled:
                return PmrError::Disabled;
            case PmrState::Enabling:
                return PmrError::NotEnabled;
            case PmrState::Disabling:
                return PmrError::Busy;
            case PmrState::Enabled:
                break;
        }
        if (status_.not_ready) {
            return PmrError::NotReady;
        }
        if (status_.controller_base_address_invalid) {
            return PmrError::ControllerBaseAddressInvalid;
        }
        if (access == PmrAccess::Write) {
            if (!config_.capabilities.wds) {
                return PmrError::WriteUnsupported;
            }
            if (barrier_armed_) {
                return PmrError::BarrierPending;
            }
            if (health_ == PmrHealth::ReadOnly) {
                return PmrError::HealthReadOnly;
            }
            if (health_ != PmrHealth::Normal) {
                return PmrError::HealthUnavailable;
            }
            return PmrError::None;
        }
        if (!config_.capabilities.rds) {
            return PmrError::ReadUnsupported;
        }
        if (health_ == PmrHealth::RestoreError ||
            health_ == PmrHealth::Unreliable ||
            health_ == PmrHealth::Unavailable) {
            return PmrError::HealthUnavailable;
        }
        return PmrError::None;
    }

    static PmrLeaseResult failure(PmrError error) noexcept {
        PmrLeaseResult result;
        result.error = error;
        return result;
    }

    PmrConfig config_{};
    std::uint64_t capacity_{0U};
    detail::SpanAllocator ranges_;
    PmrState state_{PmrState::Disabled};
    PmrSts status_{};
    PmrHealth health_{PmrHealth::Normal};
    PmrError configuration_error_{PmrError::None};
    std::map<std::uint64_t, LeaseRecord> leases_;
    std::uint64_t next_id_{1U};
    std::uint64_t next_token_{1U};
    std::uint64_t generation_{0U};
    std::uint64_t latest_write_sequence_{0U};
    std::size_t active_reads_{0U};
    std::size_t active_writes_{0U};
    bool barrier_armed_{false};
    std::uint64_t barrier_generation_{0U};
    std::uint64_t barrier_sequence_{0U};
};

}  // namespace nvme

#endif  // NVME_CMB_PMR_HPP
