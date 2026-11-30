// SPDX-License-Identifier: MIT
//
// Implementation of the embeddable ZNS controller model.

#include "zns/zns.hpp"

#include <algorithm>
#include <limits>
#include <new>
#include <utility>

namespace zns {

namespace {

constexpr std::size_t kNoZone = std::numeric_limits<std::size_t>::max();

std::size_t bitmapBytes(std::uint64_t bits) {
    return static_cast<std::size_t>((bits + 7U) / 8U);
}

void bitmapSet(std::vector<std::uint8_t>& bitmap, std::uint64_t offset) {
    const std::size_t index = static_cast<std::size_t>(offset / 8U);
    const unsigned shift = static_cast<unsigned>(offset % 8U);
    bitmap[index] |= static_cast<std::uint8_t>(1U << shift);
}

// Returns the highest set bit, or kNoZone when the bitmap is all zeroes.
std::size_t bitmapHighestSet(const std::vector<std::uint8_t>& bitmap) {
    for (std::size_t i = bitmap.size(); i-- > 0U;) {
        const std::uint8_t byte = bitmap[i];
        if (byte == 0U) {
            continue;
        }
        for (unsigned bit = 7U; bit < 8U; --bit) {
            if ((byte & static_cast<std::uint8_t>(1U << bit)) != 0U) {
                return i * 8U + bit;
            }
        }
    }
    return kNoZone;
}

}  // namespace

struct ZnsController::Zone {
    std::uint64_t start_lba = 0;
    std::uint64_t zone_size = 0;  // ZSZE
    std::uint64_t capacity = 0;   // ZCAP
    std::uint64_t write_pointer = 0;
    ZoneState state = ZoneState::kEmpty;

    bool zrwa_active = false;
    std::uint64_t zrwa_base = 0;
    std::uint64_t zrwa_size = 0;
    std::vector<std::uint8_t> zrwa_dirty;

    std::uint64_t capacityEndLba() const { return start_lba + capacity; }
};

ZnsController::ZnsController(ControllerConfig config) : config_(config) {}

ZnsController::~ZnsController() = default;

bool ZnsController::isOpenState(ZoneState state) noexcept {
    return state == ZoneState::kImplicitlyOpened ||
           state == ZoneState::kExplicitlyOpened;
}

bool ZnsController::isActiveState(ZoneState state) noexcept {
    return isOpenState(state) || state == ZoneState::kClosed;
}

std::size_t ZnsController::findZoneIndexLocked(std::uint64_t lba) const {
    for (std::size_t i = 0; i < zones_.size(); ++i) {
        const Zone& zone = zones_[i];
        if (lba >= zone.start_lba &&
            lba < zone.start_lba + zone.zone_size) {
            return i;
        }
    }
    return kNoZone;
}

ZnsController::Zone* ZnsController::findZoneByStartLocked(
    std::uint64_t slba) {
    for (Zone& zone : zones_) {
        if (zone.start_lba == slba) {
            return &zone;
        }
    }
    return nullptr;
}

const ZnsController::Zone* ZnsController::findZoneByStartLocked(
    std::uint64_t slba) const {
    for (const Zone& zone : zones_) {
        if (zone.start_lba == slba) {
            return &zone;
        }
    }
    return nullptr;
}

void ZnsController::transitionLocked(Zone& zone, ZoneState target) {
    const bool was_open = isOpenState(zone.state);
    const bool was_active = isActiveState(zone.state);
    const bool becomes_open = isOpenState(target);
    const bool becomes_active = isActiveState(target);

    if (was_open && !becomes_open) {
        --open_count_;
    } else if (!was_open && becomes_open) {
        ++open_count_;
    }
    if (was_active && !becomes_active) {
        --active_count_;
    } else if (!was_active && becomes_active) {
        ++active_count_;
    }
    zone.state = target;
}

void ZnsController::terminateZrwaLocked(Zone& zone) noexcept {
    zone.zrwa_active = false;
    zone.zrwa_base = 0;
    zone.zrwa_size = 0;
    zone.zrwa_dirty.clear();
    zone.zrwa_dirty.shrink_to_fit();
}

// Moves an EMPTY/CLOSED zone to IMPLICITLY_OPENED while honoring MOR and
// MAR. A full MOR is relieved by closing exactly one implicitly opened
// zone that has no active ZRWA; explicitly opened zones are never touched.
ZnsStatus ZnsController::ensureOpenForWriteLocked(Zone& zone) {
    if (isOpenState(zone.state)) {
        return ZnsStatus::kSuccess;
    }

    const bool mor_limited = config_.max_open_resources != 0 &&
                             open_count_ >= config_.max_open_resources;
    if (mor_limited) {
        Zone* victim = nullptr;
        for (Zone& candidate : zones_) {
            if (candidate.state == ZoneState::kImplicitlyOpened &&
                !candidate.zrwa_active) {
                victim = &candidate;
                break;
            }
        }
        if (victim == nullptr) {
            return ZnsStatus::kTooManyOpenZones;
        }
        transitionLocked(*victim, ZoneState::kClosed);
    }

    if (zone.state == ZoneState::kEmpty) {
        const bool mar_limited = config_.max_active_resources != 0 &&
                                 active_count_ >=
                                     config_.max_active_resources;
        if (mar_limited) {
            return ZnsStatus::kTooManyActiveZones;
        }
    }

    transitionLocked(zone, ZoneState::kImplicitlyOpened);
    return ZnsStatus::kSuccess;
}

void ZnsController::applySequentialBytesLocked(Zone& zone,
                                               std::uint64_t num_lbas) {
    zone.write_pointer += num_lbas;

    if (zone.zrwa_active) {
        // Window blocks that are now sequentially written cease to be
        // pending ZRWA data.
        if (zone.write_pointer > zone.zrwa_base) {
            const std::uint64_t covered =
                zone.write_pointer - zone.zrwa_base;
            const std::uint64_t clear_up_to =
                covered < zone.zrwa_size ? covered : zone.zrwa_size;
            for (std::uint64_t offset = 0; offset < clear_up_to; ++offset) {
                const std::size_t index =
                    static_cast<std::size_t>(offset / 8U);
                const unsigned shift =
                    static_cast<unsigned>(offset % 8U);
                zone.zrwa_dirty[index] &=
                    static_cast<std::uint8_t>(~(1U << shift));
            }
        }
    }

    if (zone.write_pointer == zone.capacityEndLba()) {
        terminateZrwaLocked(zone);
        transitionLocked(zone, ZoneState::kFull);
    }
}

ZnsStatus ZnsController::addZone(const ZoneConfig& zone_config) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (zone_config.zone_size == 0 ||
        zone_config.capacity > zone_config.zone_size) {
        return ZnsStatus::kInvalidArgument;
    }
    if (zone_config.start_lba >
            std::numeric_limits<std::uint64_t>::max() -
                zone_config.zone_size ||
        zone_config.start_lba >
            std::numeric_limits<std::uint64_t>::max() -
                zone_config.capacity) {
        return ZnsStatus::kInvalidArgument;
    }
    if (!zones_.empty()) {
        const Zone& previous = zones_.back();
        if (zone_config.start_lba !=
            previous.start_lba + previous.zone_size) {
            return ZnsStatus::kInvalidArgument;
        }
    }

    Zone zone;
    zone.start_lba = zone_config.start_lba;
    zone.zone_size = zone_config.zone_size;
    zone.capacity = zone_config.capacity;
    zone.write_pointer = zone_config.start_lba;
    try {
        zones_.push_back(std::move(zone));
    } catch (const std::bad_alloc&) {
        return ZnsStatus::kNoMemory;
    }
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::write(std::uint64_t slba, std::uint64_t num_lbas) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (num_lbas == 0) {
        return ZnsStatus::kInvalidSize;
    }

    const std::size_t index = findZoneIndexLocked(slba);
    if (index == kNoZone) {
        return ZnsStatus::kInvalidLba;
    }
    Zone& zone = zones_[index];

    if (zone.state == ZoneState::kFull) {
        return ZnsStatus::kZoneIsFull;
    }
    if (zone.state == ZoneState::kReadOnly) {
        return ZnsStatus::kZoneIsReadOnly;
    }
    if (zone.state == ZoneState::kOffline) {
        return ZnsStatus::kZoneIsOffline;
    }
    if (slba != zone.write_pointer) {
        return ZnsStatus::kUnalignedWrite;
    }
    if (num_lbas > zone.capacityEndLba() - zone.write_pointer) {
        return ZnsStatus::kBoundaryError;
    }

    const ZnsStatus open_status = ensureOpenForWriteLocked(zone);
    if (open_status != ZnsStatus::kSuccess) {
        return open_status;
    }

    applySequentialBytesLocked(zone, num_lbas);
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::zoneAppend(std::uint64_t slba,
                                    std::uint64_t num_lbas,
                                    std::uint64_t& actual_lba) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (num_lbas == 0) {
        return ZnsStatus::kInvalidSize;
    }
    Zone* lookup = findZoneByStartLocked(slba);
    if (lookup == nullptr) {
        return ZnsStatus::kInvalidLba;
    }
    Zone& zone = *lookup;

    if (config_.max_zone_append_size_lbas != 0 &&
        num_lbas > config_.max_zone_append_size_lbas) {
        return ZnsStatus::kAppendTooLarge;
    }
    if (zone.state == ZoneState::kFull) {
        return ZnsStatus::kZoneIsFull;
    }
    if (zone.state == ZoneState::kReadOnly) {
        return ZnsStatus::kZoneIsReadOnly;
    }
    if (zone.state == ZoneState::kOffline) {
        return ZnsStatus::kZoneIsOffline;
    }
    if (num_lbas > zone.capacityEndLba() - zone.write_pointer) {
        return ZnsStatus::kBoundaryError;
    }

    const ZnsStatus open_status = ensureOpenForWriteLocked(zone);
    if (open_status != ZnsStatus::kSuccess) {
        return open_status;
    }

    actual_lba = zone.write_pointer;
    applySequentialBytesLocked(zone, num_lbas);
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::openZone(std::uint64_t slba) {
    std::lock_guard<std::mutex> lock(mutex_);

    Zone* zone = findZoneByStartLocked(slba);
    if (zone == nullptr) {
        return ZnsStatus::kInvalidLba;
    }
    if (zone->state == ZoneState::kReadOnly) {
        return ZnsStatus::kZoneIsReadOnly;
    }
    if (zone->state == ZoneState::kOffline) {
        return ZnsStatus::kZoneIsOffline;
    }
    if (isOpenState(zone->state)) {
        return ZnsStatus::kSuccess;
    }
    if (zone->state == ZoneState::kFull) {
        return ZnsStatus::kOpenRejected;
    }

    const bool mor_limited = config_.max_open_resources != 0 &&
                             open_count_ >= config_.max_open_resources;
    if (mor_limited) {
        Zone* victim = nullptr;
        for (Zone& candidate : zones_) {
            if (candidate.state == ZoneState::kImplicitlyOpened &&
                !candidate.zrwa_active) {
                victim = &candidate;
                break;
            }
        }
        if (victim == nullptr) {
            return ZnsStatus::kTooManyOpenZones;
        }
        transitionLocked(*victim, ZoneState::kClosed);
    }

    if (zone->state == ZoneState::kEmpty) {
        const bool mar_limited = config_.max_active_resources != 0 &&
                                 active_count_ >=
                                     config_.max_active_resources;
        if (mar_limited) {
            return ZnsStatus::kTooManyActiveZones;
        }
    }

    transitionLocked(*zone, ZoneState::kExplicitlyOpened);
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::closeZone(std::uint64_t slba) {
    std::lock_guard<std::mutex> lock(mutex_);

    Zone* zone = findZoneByStartLocked(slba);
    if (zone == nullptr) {
        return ZnsStatus::kInvalidLba;
    }
    if (!isOpenState(zone->state)) {
        return ZnsStatus::kCloseRejected;
    }
    if (zone->zrwa_active) {
        return ZnsStatus::kCloseRejected;
    }
    transitionLocked(*zone, ZoneState::kClosed);
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::resetZone(std::uint64_t slba) {
    std::lock_guard<std::mutex> lock(mutex_);

    Zone* zone = findZoneByStartLocked(slba);
    if (zone == nullptr) {
        return ZnsStatus::kInvalidLba;
    }
    if (zone->state == ZoneState::kReadOnly) {
        return ZnsStatus::kZoneIsReadOnly;
    }
    if (zone->state == ZoneState::kOffline) {
        return ZnsStatus::kZoneIsOffline;
    }

    terminateZrwaLocked(*zone);
    transitionLocked(*zone, ZoneState::kEmpty);
    zone->write_pointer = zone->start_lba;
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::resetAllZones(std::uint64_t* reset_count) {
    std::lock_guard<std::mutex> lock(mutex_);

    std::uint64_t count = 0;
    for (Zone& zone : zones_) {
        if (zone.state == ZoneState::kReadOnly ||
            zone.state == ZoneState::kOffline) {
            continue;
        }
        terminateZrwaLocked(zone);
        transitionLocked(zone, ZoneState::kEmpty);
        zone.write_pointer = zone.start_lba;
        ++count;
    }
    if (reset_count != nullptr) {
        *reset_count = count;
    }
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::finishZone(std::uint64_t slba) {
    std::lock_guard<std::mutex> lock(mutex_);

    Zone* zone = findZoneByStartLocked(slba);
    if (zone == nullptr) {
        return ZnsStatus::kInvalidLba;
    }
    if (zone->state == ZoneState::kReadOnly) {
        return ZnsStatus::kZoneIsReadOnly;
    }
    if (zone->state == ZoneState::kOffline) {
        return ZnsStatus::kZoneIsOffline;
    }
    if (zone->state == ZoneState::kFull) {
        return ZnsStatus::kSuccess;
    }
    if (zone->zrwa_active) {
        return ZnsStatus::kFinishRejected;
    }

    zone->write_pointer = zone->capacityEndLba();
    transitionLocked(*zone, ZoneState::kFull);
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::setReadOnly(std::uint64_t slba) {
    std::lock_guard<std::mutex> lock(mutex_);

    Zone* zone = findZoneByStartLocked(slba);
    if (zone == nullptr) {
        return ZnsStatus::kInvalidLba;
    }
    if (zone->state == ZoneState::kOffline) {
        return ZnsStatus::kZoneIsOffline;
    }
    terminateZrwaLocked(*zone);
    transitionLocked(*zone, ZoneState::kReadOnly);
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::setOffline(std::uint64_t slba) {
    std::lock_guard<std::mutex> lock(mutex_);

    Zone* zone = findZoneByStartLocked(slba);
    if (zone == nullptr) {
        return ZnsStatus::kInvalidLba;
    }
    terminateZrwaLocked(*zone);
    transitionLocked(*zone, ZoneState::kOffline);
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::enableZrwa(std::uint64_t slba,
                                    std::uint64_t window_lbas) {
    std::lock_guard<std::mutex> lock(mutex_);

    Zone* zone = findZoneByStartLocked(slba);
    if (zone == nullptr) {
        return ZnsStatus::kInvalidLba;
    }
    if (zone->state == ZoneState::kReadOnly) {
        return ZnsStatus::kZoneIsReadOnly;
    }
    if (zone->state == ZoneState::kOffline) {
        return ZnsStatus::kZoneIsOffline;
    }
    if (zone->state == ZoneState::kFull) {
        return ZnsStatus::kZoneIsFull;
    }
    if (zone->zrwa_active) {
        return ZnsStatus::kZrwaAlreadyEnabled;
    }
    if (window_lbas == 0) {
        return ZnsStatus::kZrwaSizeInvalid;
    }
    if (window_lbas > zone->capacityEndLba() - zone->write_pointer) {
        return ZnsStatus::kZrwaSizeInvalid;
    }

    const ZnsStatus open_status = ensureOpenForWriteLocked(*zone);
    if (open_status != ZnsStatus::kSuccess) {
        return open_status;
    }

    try {
        zone->zrwa_dirty.assign(bitmapBytes(window_lbas), 0U);
    } catch (const std::bad_alloc&) {
        return ZnsStatus::kNoMemory;
    }
    zone->zrwa_active = true;
    zone->zrwa_base = zone->write_pointer;
    zone->zrwa_size = window_lbas;
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::writeZrwa(std::uint64_t lba,
                                   std::uint64_t num_lbas) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (num_lbas == 0) {
        return ZnsStatus::kInvalidSize;
    }
    const std::size_t index = findZoneIndexLocked(lba);
    if (index == kNoZone) {
        return ZnsStatus::kInvalidLba;
    }
    Zone& zone = zones_[index];

    if (zone.state == ZoneState::kReadOnly) {
        return ZnsStatus::kZoneIsReadOnly;
    }
    if (zone.state == ZoneState::kOffline) {
        return ZnsStatus::kZoneIsOffline;
    }
    if (!zone.zrwa_active) {
        return ZnsStatus::kZrwaNotEnabled;
    }

    const std::uint64_t window_end = zone.zrwa_base + zone.zrwa_size;
    if (lba < zone.zrwa_base || lba >= window_end ||
        num_lbas > window_end - lba) {
        return ZnsStatus::kZrwaOutOfWindow;
    }
    if (num_lbas > std::numeric_limits<std::uint64_t>::max() - lba) {
        return ZnsStatus::kBoundaryError;
    }

    const std::uint64_t first_offset = lba - zone.zrwa_base;
    const std::uint64_t last_offset = first_offset + num_lbas - 1U;
    for (std::uint64_t offset = first_offset; offset <= last_offset;
         ++offset) {
        bitmapSet(zone.zrwa_dirty, offset);
    }
    return ZnsStatus::kSuccess;
}

ZnsStatus ZnsController::flushZrwa(std::uint64_t slba) {
    std::lock_guard<std::mutex> lock(mutex_);

    Zone* zone = findZoneByStartLocked(slba);
    if (zone == nullptr) {
        return ZnsStatus::kInvalidLba;
    }
    if (zone->state == ZoneState::kReadOnly) {
        return ZnsStatus::kZoneIsReadOnly;
    }
    if (zone->state == ZoneState::kOffline) {
        return ZnsStatus::kZoneIsOffline;
    }
    if (!zone->zrwa_active) {
        return ZnsStatus::kZrwaNotEnabled;
    }

    const std::size_t highest = bitmapHighestSet(zone->zrwa_dirty);
    if (highest != kNoZone) {
        const std::uint64_t candidate =
            zone->zrwa_base + static_cast<std::uint64_t>(highest) + 1U;
        if (candidate > zone->write_pointer) {
            zone->write_pointer = candidate;
        }
    }

    if (zone->write_pointer == zone->capacityEndLba()) {
        terminateZrwaLocked(*zone);
        transitionLocked(*zone, ZoneState::kFull);
    } else {
        // Flushed blocks stop being pending; the window itself stays valid.
        std::fill(zone->zrwa_dirty.begin(), zone->zrwa_dirty.end(), 0U);
    }
    return ZnsStatus::kSuccess;
}

bool ZnsController::getZoneInfo(std::uint64_t slba, ZoneInfo& out) const {
    std::lock_guard<std::mutex> lock(mutex_);

    const Zone* zone = findZoneByStartLocked(slba);
    if (zone == nullptr) {
        return false;
    }
    out.start_lba = zone->start_lba;
    out.write_pointer = zone->write_pointer;
    out.zone_size = zone->zone_size;
    out.capacity = zone->capacity;
    out.state = zone->state;
    out.zrwa_active = zone->zrwa_active;
    out.zrwa_window_lbas = zone->zrwa_size;
    return true;
}

std::size_t ZnsController::zoneCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return zones_.size();
}

std::uint32_t ZnsController::openCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return open_count_;
}

std::uint32_t ZnsController::activeCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_count_;
}

const char* ZnsController::statusString(ZnsStatus status) noexcept {
    switch (status) {
        case ZnsStatus::kSuccess:
            return "SUCCESS";
        case ZnsStatus::kInvalidArgument:
            return "INVALID_ARGUMENT";
        case ZnsStatus::kInvalidLba:
            return "INVALID_LBA";
        case ZnsStatus::kInvalidSize:
            return "INVALID_SIZE";
        case ZnsStatus::kUnalignedWrite:
            return "UNALIGNED_WRITE";
        case ZnsStatus::kBoundaryError:
            return "BOUNDARY_ERROR";
        case ZnsStatus::kZoneIsFull:
            return "ZONE_IS_FULL";
        case ZnsStatus::kZoneIsReadOnly:
            return "ZONE_IS_READ_ONLY";
        case ZnsStatus::kZoneIsOffline:
            return "ZONE_IS_OFFLINE";
        case ZnsStatus::kZoneNotWritable:
            return "ZONE_NOT_WRITABLE";
        case ZnsStatus::kTooManyOpenZones:
            return "TOO_MANY_OPEN_ZONES";
        case ZnsStatus::kTooManyActiveZones:
            return "TOO_MANY_ACTIVE_ZONES";
        case ZnsStatus::kOpenRejected:
            return "OPEN_REJECTED";
        case ZnsStatus::kCloseRejected:
            return "CLOSE_REJECTED";
        case ZnsStatus::kFinishRejected:
            return "FINISH_REJECTED";
        case ZnsStatus::kResetRejected:
            return "RESET_REJECTED";
        case ZnsStatus::kAppendTooLarge:
            return "APPEND_TOO_LARGE";
        case ZnsStatus::kZrwaNotEnabled:
            return "ZRWA_NOT_ENABLED";
        case ZnsStatus::kZrwaAlreadyEnabled:
            return "ZRWA_ALREADY_ENABLED";
        case ZnsStatus::kZrwaSizeInvalid:
            return "ZRWA_SIZE_INVALID";
        case ZnsStatus::kZrwaOutOfWindow:
            return "ZRWA_OUT_OF_WINDOW";
        case ZnsStatus::kNoMemory:
            return "NO_MEMORY";
        case ZnsStatus::kInternalError:
            return "INTERNAL_ERROR";
    }
    return "UNKNOWN_STATUS";
}

const char* ZnsController::stateString(ZoneState state) noexcept {
    switch (state) {
        case ZoneState::kEmpty:
            return "EMPTY";
        case ZoneState::kImplicitlyOpened:
            return "IMPLICITLY_OPENED";
        case ZoneState::kExplicitlyOpened:
            return "EXPLICITLY_OPENED";
        case ZoneState::kClosed:
            return "CLOSED";
        case ZoneState::kFull:
            return "FULL";
        case ZoneState::kReadOnly:
            return "READ_ONLY";
        case ZoneState::kOffline:
            return "OFFLINE";
    }
    return "UNKNOWN_STATE";
}

}  // namespace zns
