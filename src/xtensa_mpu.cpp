#include "xtensa_mpu/xtensa_mpu.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace xtensa_mpu {
namespace {

bool ringAllows(RingAccess mode, AccessKind access) noexcept {
    switch (access) {
        case AccessKind::Read:
            return mode != RingAccess::None;
        case AccessKind::Write:
            return mode == RingAccess::ReadWrite ||
                   mode == RingAccess::ReadWriteExecute;
        case AccessKind::Execute:
            return mode == RingAccess::ReadWriteExecute;
    }
    return false;
}

AccessFault deniedFault(AccessKind access) noexcept {
    switch (access) {
        case AccessKind::Read:
            return AccessFault::ReadDenied;
        case AccessKind::Write:
            return AccessFault::WriteDenied;
        case AccessKind::Execute:
            return AccessFault::ExecuteDenied;
    }
    return AccessFault::ReadDenied;
}

void addCut(std::array<std::uint64_t, kMaxAccessSpans + 2>& cuts,
            std::size_t& count, std::uint64_t value) noexcept {
    if (count >= cuts.size()) {
        return;
    }
    cuts[count++] = value;
}

}  // namespace

const char* updateErrorText(UpdateError error) noexcept {
    switch (error) {
        case UpdateError::None:
            return "ok";
        case UpdateError::IndexOutOfRange:
            return "segment index out of range";
        case UpdateError::MisalignedAddress:
            return "segment start address is not aligned";
        case UpdateError::ReservedAccessRights:
            return "access-rights field uses reserved bits";
        case UpdateError::ReservedMemoryType:
            return "memory-type field uses reserved bits";
        case UpdateError::LockedEntry:
            return "segment entry is locked";
        case UpdateError::LockedNextStart:
            return "start of a segment following a locked entry is immutable";
        case UpdateError::NonMonotonicAddress:
            return "valid segment starts are not monotonic";
        case UpdateError::InvalidBackgroundMap:
            return "background map is not a complete ordered map";
    }
    return "unknown update error";
}

const char* accessFaultText(AccessFault fault) noexcept {
    switch (fault) {
        case AccessFault::None:
            return "ok";
        case AccessFault::InvalidSize:
            return "access size is zero";
        case AccessFault::AddressOverflow:
            return "access wraps the 32-bit address space";
        case AccessFault::InvalidBackgroundMap:
            return "background map is invalid";
        case AccessFault::ReadDenied:
            return "read permission denied";
        case AccessFault::WriteDenied:
            return "write permission denied";
        case AccessFault::ExecuteDenied:
            return "execute permission denied";
    }
    return "unknown access fault";
}

MpuEngine::MpuEngine() noexcept : MpuEngine(kDefaultBackgroundMap) {}

MpuEngine::MpuEngine(const BackgroundMap& background) noexcept
    : background_(background), background_map_valid_(validBackgroundMap(background)) {}

bool MpuEngine::isBackgroundMapValid() const noexcept {
    return background_map_valid_;
}

const BackgroundMap& MpuEngine::backgroundMap() const noexcept {
    return background_;
}

SegmentSnapshot MpuEngine::segment(std::size_t index) const noexcept {
    if (index >= segments_.size()) {
        return {};
    }

    const Segment& entry = segments_[index];
    return SegmentSnapshot{entry.start_address, entry.valid, entry.locked,
                           entry.access_rights, entry.memory_type};
}

bool MpuEngine::hasSegment(std::size_t index) const noexcept {
    return index < segments_.size();
}

UpdateResult MpuEngine::writeSegment(std::size_t index,
                                     const SegmentDescriptor& descriptor) noexcept {
    if (index >= segments_.size()) {
        return {UpdateError::IndexOutOfRange, index};
    }
    if (!background_map_valid_) {
        return {UpdateError::InvalidBackgroundMap, index};
    }
    if ((descriptor.start_address & (kSegmentStartAlignment - 1u)) != 0u) {
        return {UpdateError::MisalignedAddress, index};
    }
    if (descriptor.access_rights > kAccessRightsMask) {
        return {UpdateError::ReservedAccessRights, index};
    }
    if (descriptor.memory_type > kMemoryTypeMask) {
        return {UpdateError::ReservedMemoryType, index};
    }

    Segment& current = segments_[index];
    if (current.locked) {
        return {UpdateError::LockedEntry, index};
    }
    if (index != 0u && segments_[index - 1u].locked &&
        descriptor.start_address != current.start_address) {
        return {UpdateError::LockedNextStart, index};
    }

    auto candidate = segments_;
    candidate[index].start_address = descriptor.start_address;
    candidate[index].valid = descriptor.valid;
    candidate[index].access_rights = descriptor.access_rights;
    candidate[index].memory_type = descriptor.memory_type;

    if (!validOrder(candidate)) {
        return {UpdateError::NonMonotonicAddress, index};
    }

    segments_ = candidate;
    return {};
}

UpdateResult MpuEngine::lockSegment(std::size_t index) noexcept {
    if (index >= segments_.size()) {
        return {UpdateError::IndexOutOfRange, index};
    }
    segments_[index].locked = true;
    return {};
}

std::uint32_t MpuEngine::enabledMask() const noexcept {
    return enabled_mask_;
}

void MpuEngine::setEnabledMask(std::uint32_t mask) noexcept {
    enabled_mask_ = mask;
}

AccessReport MpuEngine::check(std::uint32_t address, std::uint32_t size,
                              AccessKind access, PrivilegeRing ring) const noexcept {
    AccessReport report;
    report.access = access;
    report.ring = ring;
    report.address = address;
    report.size = size;

    if (size == 0u) {
        report.fault = AccessFault::InvalidSize;
        return report;
    }

    const std::uint64_t begin = address;
    const std::uint64_t end = begin + size;
    report.end_exclusive = end;
    if (end > kAddressSpaceEnd) {
        report.fault = AccessFault::AddressOverflow;
        return report;
    }
    if (!background_map_valid_) {
        report.fault = AccessFault::InvalidBackgroundMap;
        return report;
    }

    std::array<std::uint64_t, kMaxAccessSpans + 2> cuts{};
    std::size_t cut_count = 0;
    addCut(cuts, cut_count, begin);
    addCut(cuts, cut_count, end);

    for (std::size_t i = 0; i < segments_.size(); ++i) {
        if (!segments_[i].valid) {
            continue;
        }
        const std::uint64_t start = segments_[i].start_address;
        if (start > begin && start < end) {
            addCut(cuts, cut_count, start);
        }
    }

    for (std::size_t i = 1; i < background_.size(); ++i) {
        const std::uint64_t start = background_[i].start_address;
        if (start <= begin || start >= end) {
            continue;
        }

        // A background boundary inside an enabled foreground interval does
        // not change the effective protection source.
        const std::size_t owner = ownerOf(start);
        const bool covered_by_foreground =
            owner < segments_.size() &&
            (enabled_mask_ & (1u << static_cast<std::uint32_t>(owner))) != 0u;
        if (!covered_by_foreground) {
            addCut(cuts, cut_count, start);
        }
    }

    std::sort(cuts.begin(), cuts.begin() + static_cast<std::ptrdiff_t>(cut_count));
    std::size_t unique_count = 0;
    for (std::size_t i = 0; i < cut_count; ++i) {
        if (unique_count == 0u || cuts[i] != cuts[unique_count - 1u]) {
            cuts[unique_count++] = cuts[i];
        }
    }

    bool all_allowed = true;
    bool first_denial = true;
    std::uint64_t cursor = begin;

    for (std::size_t i = 0; i + 1u < unique_count; ++i) {
        const std::uint64_t chunk_begin = cuts[i];
        const std::uint64_t chunk_end = cuts[i + 1u];
        if (chunk_begin >= chunk_end) {
            continue;
        }

        bool foreground = false;
        std::size_t segment_index = kNoSegment;
        std::uint8_t rights = 0;
        std::uint16_t memory_type = 0;

        const std::size_t owner = ownerOf(chunk_begin);
        const bool owner_enabled =
            owner < segments_.size() &&
            (enabled_mask_ & (1u << static_cast<std::uint32_t>(owner))) != 0u;

        if (owner_enabled) {
            const Segment& entry = segments_[owner];
            foreground = true;
            segment_index = owner;
            rights = entry.access_rights;
            memory_type = entry.memory_type;
        } else {
            const std::size_t region =
                backgroundRegionOf(static_cast<std::uint32_t>(chunk_begin));
            if (region >= background_.size()) {
                if (first_denial) {
                    report.fault = AccessFault::InvalidBackgroundMap;
                    report.denied_address = static_cast<std::uint32_t>(chunk_begin);
                    report.denied_span = report.span_count;
                    first_denial = false;
                }
                all_allowed = false;
                continue;
            }
            rights = background_[region].access_rights;
            memory_type = background_[region].memory_type;
        }

        const RingAccess mode = accessModeForRing(rights, ring);
        const bool permitted = ringAllows(mode, access);

        AccessSpan span;
        span.begin = chunk_begin;
        span.end = chunk_end;
        span.foreground = foreground;
        span.segment = static_cast<std::uint8_t>(segment_index);
        span.access_rights = rights;
        span.memory_type = memory_type;
        span.allowed = permitted;

        if (report.span_count < report.spans.size()) {
            report.spans[report.span_count] = span;
        }
        if (!permitted) {
            if (first_denial) {
                report.fault = deniedFault(access);
                report.denied_address = static_cast<std::uint32_t>(chunk_begin);
                report.denied_segment = static_cast<std::uint8_t>(segment_index);
                report.denied_span = report.span_count;
                first_denial = false;
            }
            all_allowed = false;
        }

        ++report.span_count;
        cursor = chunk_end;
    }

    report.allowed = all_allowed && report.span_count != 0u &&
                     cursor == end;
    report.crossed_boundary = report.span_count > 1u;
    return report;
}

AccessReport MpuEngine::checkRead(std::uint32_t address, std::uint32_t size,
                                  PrivilegeRing ring) const noexcept {
    return check(address, size, AccessKind::Read, ring);
}

AccessReport MpuEngine::checkWrite(std::uint32_t address, std::uint32_t size,
                                   PrivilegeRing ring) const noexcept {
    return check(address, size, AccessKind::Write, ring);
}

AccessReport MpuEngine::checkFetch(std::uint32_t address, std::uint32_t size,
                                   PrivilegeRing ring) const noexcept {
    return check(address, size, AccessKind::Execute, ring);
}

bool MpuEngine::validBackgroundMap(const BackgroundMap& background) noexcept {
    if (background.empty() || background[0].start_address != 0u) {
        return false;
    }

    for (std::size_t i = 0; i < background.size(); ++i) {
        const BackgroundRegion& region = background[i];
        if (region.start_address > region.end_address ||
            region.access_rights > kAccessRightsMask ||
            region.memory_type > kMemoryTypeMask) {
            return false;
        }
        if (i != 0u) {
            const std::uint32_t previous_end = background[i - 1u].end_address;
            if (previous_end == 0xffff'ffffu ||
                previous_end + 1u != region.start_address) {
                return false;
            }
        }
    }

    return background.back().end_address == 0xffff'ffffu;
}

bool MpuEngine::validOrder(
    const std::array<Segment, kForegroundSegmentCount>& table) noexcept {
    bool have_previous = false;
    std::uint32_t previous_start = 0;

    for (const Segment& entry : table) {
        if (!entry.valid) {
            continue;
        }
        if (have_previous && entry.start_address < previous_start) {
            return false;
        }
        previous_start = entry.start_address;
        have_previous = true;
    }
    return true;
}

std::size_t MpuEngine::ownerOf(std::uint64_t address) const noexcept {
    std::size_t owner = kNoSegment;
    for (std::size_t i = 0; i < segments_.size(); ++i) {
        if (!segments_[i].valid) {
            continue;
        }
        if (segments_[i].start_address <= address) {
            owner = i;
        } else {
            break;
        }
    }
    return owner;
}

std::size_t MpuEngine::backgroundRegionOf(std::uint32_t address) const noexcept {
    for (std::size_t i = 0; i < background_.size(); ++i) {
        if (address >= background_[i].start_address &&
            address <= background_[i].end_address) {
            return i;
        }
    }
    return kNoSegment;
}

}  // namespace xtensa_mpu
