#include "zns/engine.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace zns {

ZnsEngine::WriteLease::WriteLease(ZnsEngine& engine, uint32_t zone_id)
    : engine_(&engine), zone_id_(zone_id), active_(true) {
    engine.zoneAt(zone_id);
    ++engine.zones_[zone_id_].in_flight_writes;
}

ZnsEngine::WriteLease::~WriteLease() {
    release();
}

ZnsEngine::WriteLease::WriteLease(WriteLease&& other) noexcept
    : engine_(other.engine_), zone_id_(other.zone_id_),
      active_(other.active_) {
    other.active_ = false;
}

ZnsEngine::WriteLease& ZnsEngine::WriteLease::operator=(WriteLease&& other) noexcept {
    if (this != &other) {
        release();
        engine_ = other.engine_;
        zone_id_ = other.zone_id_;
        active_ = other.active_;
        other.active_ = false;
    }
    return *this;
}

void ZnsEngine::WriteLease::release() noexcept {
    if (active_ && engine_ != nullptr) {
        --engine_->zones_[zone_id_].in_flight_writes;
        active_ = false;
    }
}

std::unique_ptr<ZnsEngine> ZnsEngine::create(
    const Geometry& geometry,
    std::shared_ptr<BlockDevice> data_device,
    std::shared_ptr<BlockDevice> metadata_device) {
    auto engine = std::unique_ptr<ZnsEngine>(
        new ZnsEngine(geometry, std::move(data_device),
                      std::move(metadata_device)));
    engine->metadata_log_ =
        MetadataLog::initialize(engine->geometry_, engine->metadata_device_);
    engine->checkInvariants();
    return engine;
}

std::unique_ptr<ZnsEngine> ZnsEngine::open(
    const Geometry& geometry,
    std::shared_ptr<BlockDevice> data_device,
    std::shared_ptr<BlockDevice> metadata_device) {
    auto engine = std::unique_ptr<ZnsEngine>(
        new ZnsEngine(geometry, std::move(data_device),
                      std::move(metadata_device)));
    engine->metadata_log_ = MetadataLog::open(
        geometry, engine->metadata_device_,
        [&engine](const TransactionRecord& transaction) {
            engine->applyReplayedTransaction(transaction);
        });
    engine->frame_sequence_ = engine->metadata_log_->lastSequence();
    engine->rebuildValidBitmaps();
    engine->checkInvariants();
    return engine;
}

ZnsEngine::ZnsEngine(Geometry geometry,
                     std::shared_ptr<BlockDevice> data_device,
                     std::shared_ptr<BlockDevice> metadata_device)
    : geometry_(geometry),
      data_device_(std::move(data_device)),
      metadata_device_(std::move(metadata_device)) {
    geometry_.validate();
    if (!data_device_ || !metadata_device_) {
        throwError(ErrorCode::InvalidArgument, "block devices must be non-null");
    }
    if (data_device_->sectorSize() != geometry_.sector_size ||
        metadata_device_->sectorSize() != geometry_.sector_size) {
        throwError(ErrorCode::GeometryMismatch,
                   "device sector size does not match geometry");
    }
    validateDevices();
    zones_.reserve(geometry_.zone_count);
    for (uint32_t zone_id = 0; zone_id < geometry_.zone_count; ++zone_id) {
        zones_.emplace_back(zone_id, geometry_.blocks_per_zone());
    }
}

void ZnsEngine::validateDevices() const {
    if (data_device_->sectorCount() < geometry_.data_sector_count()) {
        throwError(ErrorCode::OutOfRange, "data device is too small");
    }
    if (metadata_device_->sectorCount() < geometry_.metadata_sector_count()) {
        throwError(ErrorCode::OutOfRange, "metadata device is too small");
    }
}

Zone& ZnsEngine::zoneAt(uint32_t zone_id) {
    if (zone_id >= zones_.size()) {
        throwError(ErrorCode::ZoneNotFound,
                   "zone id is outside configured zone count");
    }
    return zones_[zone_id];
}

const Zone& ZnsEngine::zoneAt(uint32_t zone_id) const {
    if (zone_id >= zones_.size()) {
        throwError(ErrorCode::ZoneNotFound,
                   "zone id is outside configured zone count");
    }
    return zones_[zone_id];
}

uint64_t ZnsEngine::openZoneCount() const noexcept {
    uint64_t count = 0;
    for (const Zone& zone : zones_) {
        if (zone.isOpen()) {
            ++count;
        }
    }
    return count;
}

uint64_t ZnsEngine::activeZoneCount() const noexcept {
    uint64_t count = 0;
    for (const Zone& zone : zones_) {
        if (zone.isActive()) {
            ++count;
        }
    }
    return count;
}

uint64_t ZnsEngine::mappingCount() const noexcept {
    return mappings_.size();
}

uint64_t ZnsEngine::operationCount() const noexcept {
    return operation_count_;
}

uint64_t ZnsEngine::syncedSequence() const noexcept {
    return metadata_log_ ? metadata_log_->lastSequence() : 0;
}

uint64_t ZnsEngine::superblockGeneration() const noexcept {
    return metadata_log_ ? metadata_log_->generation() : 0;
}

ZoneInfo ZnsEngine::makeZoneInfo(const Zone& zone) const {
    ZoneInfo info;
    info.id = zone.id;
    info.state = zone.state;
    info.wp_sectors = zone.wp_sectors;
    info.capacity_sectors = geometry_.zone_capacity_sectors;
    info.valid_blocks = zone.validBlocks();
    info.blocks_per_zone = geometry_.blocks_per_zone();
    info.in_flight_writes = zone.in_flight_writes;
    info.write_count = zone.write_count;
    info.reset_count = zone.reset_count;
    info.valid_bitmap = zone.valid_bitmap;
    return info;
}

ZoneInfo ZnsEngine::zoneInfo(uint32_t zone_id) const {
    return makeZoneInfo(zoneAt(zone_id));
}

std::vector<ZoneInfo> ZnsEngine::zoneInfos() const {
    std::vector<ZoneInfo> result;
    result.reserve(zones_.size());
    for (const Zone& zone : zones_) {
        result.push_back(makeZoneInfo(zone));
    }
    return result;
}

std::optional<MappingEntry> ZnsEngine::mappingInfo(uint64_t lba) const {
    const MappingEntry* entry = mappings_.find(lba);
    if (entry == nullptr) {
        return std::nullopt;
    }
    return *entry;
}

std::vector<MappingEntry> ZnsEngine::mappingInfos() const {
    return mappings_.entries();
}

void ZnsEngine::sync() {
    data_device_->sync();
    metadata_log_->commit();
    metadata_device_->sync();
}

std::optional<std::vector<uint8_t>> ZnsEngine::readBlock(
    uint64_t lba) const {
    const MappingEntry* entry = mappings_.find(lba);
    if (entry == nullptr) {
        return std::nullopt;
    }
    const PhysicalLocation& location = entry->location;
    std::vector<uint8_t> result(geometry_.block_size, 0);
    const uint64_t absolute_lba =
        static_cast<uint64_t>(location.zone_id) *
            geometry_.zone_capacity_sectors +
        location.sector;
    data_device_->readSectors(absolute_lba, result.data(),
                              location.block_sectors);
    return result;
}

void ZnsEngine::writeBlock(uint64_t lba, ByteSpan data) {
    if (data.size() != static_cast<std::size_t>(geometry_.block_size)) {
        throwError(ErrorCode::InvalidArgument,
                   "writeBlock requires exactly one logical block");
    }
    const uint32_t zone_id = chooseAutoZone();
    writeBlockInternal(zone_id, lba, data);
}

void ZnsEngine::writeToZone(uint32_t zone_id, uint64_t lba, ByteSpan data) {
    if (data.size() != static_cast<std::size_t>(geometry_.block_size)) {
        throwError(ErrorCode::InvalidArgument,
                   "writeToZone requires exactly one logical block");
    }
    writeBlockInternal(zone_id, lba, data);
}

uint32_t ZnsEngine::chooseAutoZone() const {
    const uint32_t block_sectors = geometry_.block_sectors();
    if (preferred_zone_.has_value()) {
        const Zone& preferred = zoneAt(*preferred_zone_);
        if (isWritableZoneState(preferred.state) &&
            preferred.hasCapacityFor(block_sectors,
                                     geometry_.zone_capacity_sectors)) {
            return preferred.id;
        }
    }
    for (const Zone& zone : zones_) {
        if (isWritableZoneState(zone.state) &&
            zone.hasCapacityFor(block_sectors,
                                geometry_.zone_capacity_sectors)) {
            return zone.id;
        }
    }
    for (const Zone& zone : zones_) {
        if (zone.state == ZoneState::Empty) {
            return zone.id;
        }
    }
    throwError(ErrorCode::NoEvictableZone,
               "no writable or empty zone is available");
    return geometry_.zone_count;
}

uint32_t ZnsEngine::selectEvictionCandidate(uint32_t excluded_zone) const {
    uint32_t best = geometry_.zone_count;
    for (uint32_t zone_id = 0; zone_id < zones_.size(); ++zone_id) {
        const Zone& zone = zones_[zone_id];
        if (zone_id == excluded_zone ||
            zone.state != ZoneState::ImplicitlyOpen ||
            zone.in_flight_writes != 0U) {
            continue;
        }
        if (best == geometry_.zone_count ||
            zone.validBlocks() < zones_[best].validBlocks() ||
            (zone.validBlocks() == zones_[best].validBlocks() &&
             zone_id < best)) {
            best = zone_id;
        }
    }
    return best;
}

void ZnsEngine::closeEvictionCandidate(TransactionRecord& transaction,
                                      uint32_t candidate) {
    if (candidate == geometry_.zone_count || candidate >= zones_.size()) {
        throwError(ErrorCode::NoEvictableZone,
                   "invalid eviction candidate selected");
    }
    recordTransition(transaction, zones_[candidate], ZoneState::Closed);
}

void ZnsEngine::recordTransition(TransactionRecord& transaction, Zone& zone,
                                 ZoneState next_state) {
    if (!canTransitionZone(zone.state, next_state)) {
        std::string message = "illegal zone transition: ";
        message += zoneStateName(zone.state);
        message += " -> ";
        message += zoneStateName(next_state);
        throwError(ErrorCode::ZoneStateConflict, message);
    }
    ZoneEventRecord event;
    event.zone_id = zone.id;
    event.old_state = zone.state;
    event.new_state = next_state;
    event.wp_sectors_after = zone.wp_sectors;
    event.valid_blocks_after = zone.validBlocks();
    transaction.zone_events.push_back(event);
    zone.state = next_state;
}

void ZnsEngine::writeDataToLocation(const PhysicalLocation& location,
                                   ByteSpan data) const {
    const uint64_t absolute_lba =
        static_cast<uint64_t>(location.zone_id) *
            geometry_.zone_capacity_sectors +
        location.sector;
    data_device_->writeSectors(absolute_lba, data.data(),
                              location.block_sectors);
}

void ZnsEngine::clearValidBit(const PhysicalLocation& location) {
    Zone& zone = zoneAt(location.zone_id);
    const uint32_t slot = location.sector / geometry_.block_sectors();
    if (slot < zone.valid_bitmap.size()) {
        zone.valid_bitmap[slot] = 0U;
    }
}

void ZnsEngine::setValidBit(const PhysicalLocation& location) {
    Zone& zone = zoneAt(location.zone_id);
    const uint32_t slot = location.sector / geometry_.block_sectors();
    if (slot >= zone.valid_bitmap.size()) {
        throwError(ErrorCode::InvariantViolation, "valid bitmap slot out of range");
    }
    zone.valid_bitmap[slot] = 1U;
}

void ZnsEngine::writeBlockInternal(uint32_t zone_id, uint64_t lba,
                                   ByteSpan data) {
    Zone& zone = zoneAt(zone_id);
    const uint32_t block_sectors = geometry_.block_sectors();
    const std::size_t expected_bytes =
        static_cast<std::size_t>(block_sectors) * geometry_.sector_size;
    if (data.size() != expected_bytes) {
        throwError(ErrorCode::InvalidArgument,
                   "data size does not match configured logical block size");
    }

    TransactionRecord transaction;
    transaction.sequence = ++frame_sequence_;
    ++zone.in_flight_writes;
    struct InFlightGuard {
        Zone& zone_ref;
        ~InFlightGuard() { --zone_ref.in_flight_writes; }
    } guard{zone};

    if (!zone.hasCapacityFor(block_sectors,
                             geometry_.zone_capacity_sectors)) {
        throwError(ErrorCode::ZoneFull,
                   "write pointer would cross zone capacity");
    }
    if (zone.state != ZoneState::Empty &&
        !isWritableZoneState(zone.state)) {
        throwError(ErrorCode::ZoneStateConflict,
                   "target zone is not in an open writable state");
    }

    const uint32_t sentinel = geometry_.zone_count;
    uint32_t open_victim = sentinel;
    if (zone.state == ZoneState::Empty &&
        openZoneCount() >= geometry_.max_open_zones) {
        open_victim = selectEvictionCandidate();
        if (open_victim == sentinel) {
            throwError(ErrorCode::NoEvictableZone,
                       "open zone limit reached without an implicit victim");
        }
    }
    if (zone.state == ZoneState::Empty &&
        activeZoneCount() + 1U > geometry_.max_active_zones) {
        throwError(ErrorCode::ActiveZoneLimit,
                   "max_active_zones reached; finish or reset an active zone");
    }

    if (open_victim != sentinel) {
        closeEvictionCandidate(transaction, open_victim);
    }
    if (zone.state == ZoneState::Empty) {
        recordTransition(transaction, zone, ZoneState::ImplicitlyOpen);
    }

    PhysicalLocation location;
    location.zone_id = zone_id;
    location.sector = static_cast<uint32_t>(zone.wp_sectors);
    location.block_sectors = block_sectors;

    ++allocation_sequence_;
    writeDataToLocation(location, data);
    const std::optional<MappingEntry> previous =
        mappings_.put(lba, location, transaction.sequence,
                      allocation_sequence_);
    if (previous.has_value()) {
        clearValidBit(previous->location);
    }
    setValidBit(location);

    MappingDeltaRecord delta;
    delta.lba = lba;
    delta.deleted = false;
    delta.location = location;
    delta.allocation_sequence = allocation_sequence_;
    transaction.mappings.push_back(delta);

    zone.wp_sectors += static_cast<uint64_t>(block_sectors);
    ++zone.write_count;
    if (zone.wp_sectors >= geometry_.zone_capacity_sectors) {
        recordTransition(transaction, zone, ZoneState::Full);
    }

    appendTransaction(transaction);
    ++operation_count_;
    preferred_zone_ = zone_id;
}

bool ZnsEngine::eraseBlock(uint64_t lba) {
    const MappingEntry* entry = mappings_.find(lba);
    if (entry == nullptr) {
        return false;
    }

    TransactionRecord transaction;
    transaction.sequence = ++frame_sequence_;
    MappingDeltaRecord delta;
    delta.lba = lba;
    delta.deleted = true;
    delta.location = entry->location;
    delta.allocation_sequence = entry->allocation_sequence;
    transaction.mappings.push_back(delta);

    clearValidBit(entry->location);
    mappings_.erase(lba);
    appendTransaction(transaction);
    ++operation_count_;
    return true;
}

void ZnsEngine::openZone(uint32_t zone_id, ZoneOpenMode mode) {
    Zone& zone = zoneAt(zone_id);
    TransactionRecord transaction;
    transaction.sequence = ++frame_sequence_;

    if (mode == ZoneOpenMode::Explicit) {
        if (zone.state == ZoneState::ExplicitlyOpen) {
            return;
        }
        if (zone.state != ZoneState::Empty &&
            zone.state != ZoneState::Closed) {
            throwError(ErrorCode::ZoneStateConflict,
                       "only Empty or Closed zones can be explicitly opened");
        }
        if (openZoneCount() >= geometry_.max_open_zones) {
            throwError(ErrorCode::OpenZoneLimit, "max_open_zones reached");
        }
        if (zone.state == ZoneState::Empty &&
            activeZoneCount() + 1U > geometry_.max_active_zones) {
            throwError(ErrorCode::ActiveZoneLimit, "max_active_zones reached");
        }
        recordTransition(transaction, zone, ZoneState::ExplicitlyOpen);
    } else {
        if (zone.state == ZoneState::ImplicitlyOpen) {
            return;
        }
        if (zone.state != ZoneState::Empty) {
            throwError(ErrorCode::ZoneStateConflict,
                       "only Empty zones can be implicitly opened");
        }
        if (openZoneCount() >= geometry_.max_open_zones) {
            throwError(ErrorCode::OpenZoneLimit, "max_open_zones reached");
        }
        if (activeZoneCount() + 1U > geometry_.max_active_zones) {
            throwError(ErrorCode::ActiveZoneLimit, "max_active_zones reached");
        }
        recordTransition(transaction, zone, ZoneState::ImplicitlyOpen);
    }

    appendTransaction(transaction);
    ++operation_count_;
}

void ZnsEngine::closeZone(uint32_t zone_id) {
    Zone& zone = zoneAt(zone_id);
    if (zone.in_flight_writes != 0U) {
        throwError(ErrorCode::ZoneBusy, "zone has an in-flight write");
    }
    if (!zone.isOpen()) {
        throwError(ErrorCode::ZoneStateConflict, "only open zones can close");
    }
    TransactionRecord transaction;
    transaction.sequence = ++frame_sequence_;
    recordTransition(transaction, zone, ZoneState::Closed);
    appendTransaction(transaction);
    ++operation_count_;
}

void ZnsEngine::finishZone(uint32_t zone_id) {
    Zone& zone = zoneAt(zone_id);
    if (zone.in_flight_writes != 0U) {
        throwError(ErrorCode::ZoneBusy, "zone has an in-flight write");
    }
    if (!zone.isOpen() && zone.state != ZoneState::Closed) {
        throwError(ErrorCode::ZoneStateConflict,
                   "only open or closed zones can finish");
    }
    TransactionRecord transaction;
    transaction.sequence = ++frame_sequence_;
    recordTransition(transaction, zone, ZoneState::Full);
    appendTransaction(transaction);
    ++operation_count_;
}

void ZnsEngine::resetZone(uint32_t zone_id, bool force) {
    Zone& zone = zoneAt(zone_id);
    if (zone.state == ZoneState::Offline) {
        throwError(ErrorCode::ZoneStateConflict, "Offline zones cannot reset");
    }
    if (zone.in_flight_writes != 0U) {
        throwError(ErrorCode::ZoneBusy, "zone has an in-flight write");
    }
    if (zone.validBlocks() != 0U && !force) {
        throwError(ErrorCode::ZoneHasValidData,
                   "reset would discard zones with valid mappings");
    }

    TransactionRecord transaction;
    transaction.sequence = ++frame_sequence_;
    if (zone.validBlocks() != 0U) {
        const std::vector<MappingEntry> current = mappings_.entries();
        for (const MappingEntry& entry : current) {
            if (entry.location.zone_id != zone_id) {
                continue;
            }
            MappingDeltaRecord delta;
            delta.lba = entry.lba;
            delta.deleted = true;
            delta.location = entry.location;
            delta.allocation_sequence = entry.allocation_sequence;
            transaction.mappings.push_back(delta);
            mappings_.erase(entry.lba);
        }
    }

    std::fill(zone.valid_bitmap.begin(), zone.valid_bitmap.end(), 0U);
    zone.wp_sectors = 0;
    zone.in_flight_writes = 0;
    ++zone.reset_count;
    recordTransition(transaction, zone, ZoneState::Empty);
    appendTransaction(transaction);
    ++operation_count_;
}

void ZnsEngine::markZoneReadOnly(uint32_t zone_id) {
    Zone& zone = zoneAt(zone_id);
    if (zone.state == ZoneState::ReadOnly) {
        return;
    }
    TransactionRecord transaction;
    transaction.sequence = ++frame_sequence_;
    recordTransition(transaction, zone, ZoneState::ReadOnly);
    appendTransaction(transaction);
    ++operation_count_;
}

void ZnsEngine::markZoneOffline(uint32_t zone_id) {
    Zone& zone = zoneAt(zone_id);
    if (zone.state == ZoneState::Offline) {
        return;
    }
    TransactionRecord transaction;
    transaction.sequence = ++frame_sequence_;
    recordTransition(transaction, zone, ZoneState::Offline);
    appendTransaction(transaction);
    ++operation_count_;
}

ZnsEngine::WriteLease ZnsEngine::acquireWriteLease(uint32_t zone_id) {
    return WriteLease(*this, zone_id);
}

void ZnsEngine::appendTransaction(TransactionRecord& transaction) {
    metadata_log_->append(transaction);
}

void ZnsEngine::rebuildValidBitmaps() {
    for (Zone& zone : zones_) {
        std::fill(zone.valid_bitmap.begin(), zone.valid_bitmap.end(), 0U);
    }
    const uint32_t block_sectors = geometry_.block_sectors();
    for (const MappingEntry& entry : mappings_.entries()) {
        const PhysicalLocation& location = entry.location;
        Zone& zone = zoneAt(location.zone_id);
        const uint32_t slot = location.sector / block_sectors;
        if (slot >= zone.valid_bitmap.size()) {
            throwError(ErrorCode::InvariantViolation,
                       "rebuilt bitmap slot is out of range");
        }
        zone.valid_bitmap[slot] = 1U;
    }
}

void ZnsEngine::applyReplayedTransaction(
    const TransactionRecord& transaction) {
    frame_sequence_ = std::max(frame_sequence_, transaction.sequence);
    const uint32_t block_sectors = geometry_.block_sectors();

    for (const MappingDeltaRecord& delta : transaction.mappings) {
        if (delta.deleted) {
            mappings_.erase(delta.lba);
            continue;
        }
        if (delta.location.zone_id >= zones_.size() ||
            delta.location.block_sectors != block_sectors ||
            static_cast<uint64_t>(delta.location.sector) +
                    delta.location.block_sectors >
                geometry_.zone_capacity_sectors) {
            throwError(ErrorCode::CorruptMetadata,
                       "replayed mapping location is outside geometry");
        }
        mappings_.put(delta.lba, delta.location, transaction.sequence,
                      delta.allocation_sequence);
        allocation_sequence_ =
            std::max(allocation_sequence_, delta.allocation_sequence);
        Zone& zone = zones_[delta.location.zone_id];
        zone.wp_sectors =
            std::max(zone.wp_sectors,
                     static_cast<uint64_t>(delta.location.sector) +
                         delta.location.block_sectors);
    }

    for (const ZoneEventRecord& event : transaction.zone_events) {
        if (event.zone_id >= zones_.size()) {
            throwError(ErrorCode::CorruptMetadata,
                       "replayed zone event references unknown zone");
        }
        Zone& zone = zones_[event.zone_id];
        if (zone.state != event.old_state) {
            throwError(ErrorCode::CorruptMetadata,
                       "replayed zone event order does not match state");
        }
        if (!canTransitionZone(zone.state, event.new_state)) {
            throwError(ErrorCode::CorruptMetadata,
                       "replayed zone event is an illegal transition");
        }
        if (event.new_state == ZoneState::Empty &&
            event.old_state != ZoneState::Empty) {
            std::fill(zone.valid_bitmap.begin(), zone.valid_bitmap.end(), 0U);
            zone.wp_sectors = 0;
            zone.in_flight_writes = 0;
            ++zone.reset_count;
        }
        zone.state = event.new_state;
    }
}

void ZnsEngine::checkInvariants() const {
    geometry_.validate();
    const uint32_t block_sectors = geometry_.block_sectors();
    const uint32_t blocks_per_zone = geometry_.blocks_per_zone();

    uint64_t open_count = 0;
    uint64_t active_count = 0;
    for (const Zone& zone : zones_) {
        if (zone.valid_bitmap.size() != blocks_per_zone) {
            throwError(ErrorCode::InvariantViolation,
                       "zone bitmap size does not match geometry");
        }
        if (zone.wp_sectors > geometry_.zone_capacity_sectors ||
            zone.wp_sectors % block_sectors != 0U) {
            throwError(ErrorCode::InvariantViolation,
                       "zone write pointer is misaligned or out of capacity");
        }
        if (zone.validBlocks() !=
            static_cast<uint32_t>(
                std::count(zone.valid_bitmap.begin(),
                           zone.valid_bitmap.end(), 1U))) {
            throwError(ErrorCode::InvariantViolation,
                       "zone valid block count does not match bitmap");
        }
        if (zone.isOpen()) {
            ++open_count;
        }
        if (zone.isActive()) {
            ++active_count;
        }
    }
    if (open_count > geometry_.max_open_zones ||
        active_count > geometry_.max_active_zones) {
        throwError(ErrorCode::InvariantViolation,
                   "open or active zone limit is violated");
    }

    std::vector<std::vector<uint8_t>> occupied(
        zones_.size(), std::vector<uint8_t>(blocks_per_zone, 0U));
    for (const MappingEntry& entry : mappings_.entries()) {
        const PhysicalLocation& location = entry.location;
        if (location.zone_id >= zones_.size()) {
            throwError(ErrorCode::InvariantViolation,
                       "mapping references unknown zone");
        }
        if (location.block_sectors != block_sectors ||
            location.sector % block_sectors != 0U) {
            throwError(ErrorCode::InvariantViolation,
                       "mapping physical offset is not block aligned");
        }
        const uint64_t end_sector =
            static_cast<uint64_t>(location.sector) + location.block_sectors;
        if (end_sector > geometry_.zone_capacity_sectors) {
            throwError(ErrorCode::InvariantViolation,
                       "mapping crosses zone capacity");
        }
        const uint32_t slot = location.sector / block_sectors;
        const Zone& zone = zones_[location.zone_id];
        if (slot >= zone.valid_bitmap.size() ||
            zone.valid_bitmap[slot] == 0U) {
            throwError(ErrorCode::InvariantViolation,
                       "mapping is not marked in valid block bitmap");
        }
        if (occupied[location.zone_id][slot] != 0U) {
            throwError(ErrorCode::InvariantViolation,
                       "two logical blocks occupy the same physical slot");
        }
        occupied[location.zone_id][slot] = 1U;
    }

    for (uint32_t zone_id = 0; zone_id < zones_.size(); ++zone_id) {
        const Zone& zone = zones_[zone_id];
        for (uint32_t slot = 0; slot < blocks_per_zone; ++slot) {
            if ((zone.valid_bitmap[slot] != 0U) !=
                (occupied[zone_id][slot] != 0U)) {
                throwError(ErrorCode::InvariantViolation,
                           "valid bitmap and mapping occupancy disagree");
            }
        }
    }
}

}  // namespace zns
