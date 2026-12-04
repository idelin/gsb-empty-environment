#include "writecache/writecache.hpp"

#include "cache_format.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

namespace writecache {

constexpr uint32_t kMaximumSlotCount = 1'000'000U;

WriteCacheEngine::WriteCacheEngine(Config config,
                                   std::shared_ptr<IBlockDevice> backing_device,
                                   std::shared_ptr<ICacheMedia> cache_media)
    : config_(config),
      backing_(std::move(backing_device)),
      cache_(std::move(cache_media)),
      slots_(config.slot_count) {}

WriteCacheEngine::~WriteCacheEngine() = default;

const Config& WriteCacheEngine::config() const {
    return config_;
}

Stats WriteCacheEngine::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

RecoveryInfo WriteCacheEngine::recoveryInfo() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return recovery_;
}

uint64_t WriteCacheEngine::currentEpoch() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_epoch_;
}

uint64_t WriteCacheEngine::sequenceCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return next_seq_;
}

uint32_t WriteCacheEngine::mappingCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<uint32_t>(latest_map_.size());
}

uint32_t WriteCacheEngine::freeSlotCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    uint32_t count = 0;
    for (const Slot& slot : slots_) {
        if (!slot.present || slot.record.state == SlotState::Free) {
            ++count;
        }
    }
    return count;
}

uint32_t WriteCacheEngine::reusableSlotCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    uint32_t count = 0;
    for (const Slot& slot : slots_) {
        if (!slot.present || slot.record.state == SlotState::Free ||
            slot.record.state == SlotState::Obsolete) {
            ++count;
        }
    }
    return count;
}

SlotInfo WriteCacheEngine::inspect(uint64_t lba) const {
    std::lock_guard<std::mutex> lock(mutex_);
    SlotInfo info;
    auto it = latest_map_.find(lba);
    if (it == latest_map_.end()) {
        return info;
    }
    const Slot& slot = slots_[it->second];
    info.found = true;
    info.index = it->second;
    info.lba = slot.record.lba;
    info.seq = slot.record.seq;
    info.epoch = slot.record.epoch;
    info.state = slot.record.state;
    return info;
}

Status WriteCacheEngine::initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (opened_) {
        return Status::Ok;
    }
    const Status validation = validateConfigLocked();
    if (validation != Status::Ok) {
        return validation;
    }
    const Status recovery = recoverLocked();
    if (recovery != Status::Ok) {
        return recovery;
    }
    opened_ = true;
    return Status::Ok;
}

Status WriteCacheEngine::validateConfigLocked() const {
    if (!backing_ || !cache_) {
        return Status::InvalidArgument;
    }
    if (config_.slot_count == 0U || config_.slot_count > kMaximumSlotCount) {
        return Status::InvalidArgument;
    }
    if (config_.high_watermark == 0U || config_.low_watermark == 0U ||
        config_.low_watermark > config_.high_watermark ||
        config_.high_watermark > config_.slot_count) {
        return Status::InvalidArgument;
    }
    if (cache_->size() < cacheMediaSize(config_)) {
        return Status::InvalidArgument;
    }
    if (backing_->sectorCount() == 0U) {
        return Status::InvalidArgument;
    }
    return Status::Ok;
}

Status WriteCacheEngine::writeHeaderLocked() {
    detail::CacheHeaderFields fields;
    fields.slot_count = config_.slot_count;
    fields.sector_size = kSectorSize;
    fields.frame_size = detail::kFrameSize;
    fields.next_seq = next_seq_;
    fields.current_epoch = current_epoch_;

    std::array<uint8_t, detail::kCacheHeaderSize> buffer{};
    detail::encodeCacheHeader(buffer.data(), fields);
    if (!cache_->writeBytes(0U, buffer.data(), buffer.size())) {
        return Status::IoError;
    }
    if (!cache_->flush()) {
        return Status::IoError;
    }
    stats_.cache_header_valid = true;
    recovery_.header_valid = true;
    return Status::Ok;
}

Status WriteCacheEngine::persistSlotFrameLocked(uint32_t slot_index) {
    if (slot_index >= slots_.size()) {
        return Status::InvalidArgument;
    }
    Slot& slot = slots_[slot_index];
    std::array<uint8_t, detail::kFrameSize> frame{};
    detail::encodeSlotFrame(frame.data(), slot.record, slot.data.data());
    const uint64_t offset = detail::slotOffset(slot_index);
    if (!cache_->writeBytes(offset, frame.data(), frame.size())) {
        return Status::IoError;
    }
    if (!cache_->flush()) {
        return Status::IoError;
    }
    return Status::Ok;
}

Status WriteCacheEngine::recoverLocked() {
    stats_ = Stats{};
    recovery_ = RecoveryInfo{};
    slots_.assign(config_.slot_count, Slot{});
    latest_map_.clear();
    next_seq_ = 1;
    current_epoch_ = 1;

    std::array<uint8_t, detail::kCacheHeaderSize> header_buffer{};
    detail::CacheHeaderFields header_fields;
    bool header_valid = false;
    if (cache_->readBytes(0U, header_buffer.data(), header_buffer.size())) {
        header_valid = detail::decodeCacheHeader(header_buffer.data(), header_fields);
        if (header_valid && header_fields.slot_count != config_.slot_count) {
            header_valid = false;
        }
    }
    recovery_.header_valid = header_valid;
    stats_.cache_header_valid = header_valid;
    if (header_valid) {
        next_seq_ = std::max<uint64_t>(1, header_fields.next_seq);
        current_epoch_ = std::max<uint64_t>(1, header_fields.current_epoch);
    }

    std::vector<uint32_t> valid_indices;
    valid_indices.reserve(config_.slot_count);
    std::array<uint8_t, detail::kFrameSize> frame{};
    uint64_t maximum_seq = 0;
    uint64_t maximum_epoch = 0;

    for (uint32_t index = 0; index < config_.slot_count; ++index) {
        ++recovery_.slots_scanned;
        ++stats_.recovery_slots_scanned;

        const uint64_t offset = detail::slotOffset(index);
        if (!cache_->readBytes(offset, frame.data(), frame.size())) {
            ++recovery_.torn_discarded;
            ++stats_.recovery_torn_discarded;
            continue;
        }

        bool frame_is_empty = true;
        for (uint8_t byte : frame) {
            if (byte != 0U) {
                frame_is_empty = false;
                break;
            }
        }
        if (frame_is_empty) {
            continue;
        }

        SlotRecord record;
        std::array<uint8_t, kSectorSize> data{};
        if (!detail::decodeSlotFrame(frame.data(), record, data.data())) {
            ++recovery_.torn_discarded;
            ++stats_.recovery_torn_discarded;
            continue;
        }
        if (record.state == SlotState::Free) {
            continue;
        }
        if (record.state == SlotState::Obsolete) {
            ++recovery_.superseded;
            ++stats_.recovery_superseded;
            continue;
        }

        slots_[index].present = true;
        slots_[index].record = record;
        slots_[index].data = data;
        valid_indices.push_back(index);
        ++recovery_.frames_valid;
        ++stats_.recovery_frames_valid;
        maximum_seq = std::max(maximum_seq, record.seq);
        maximum_epoch = std::max(maximum_epoch, record.epoch);
    }

    std::sort(valid_indices.begin(), valid_indices.end(),
              [this](uint32_t left, uint32_t right) {
                  const SlotRecord& left_record = slots_[left].record;
                  const SlotRecord& right_record = slots_[right].record;
                  if (left_record.seq != right_record.seq) {
                      return left_record.seq < right_record.seq;
                  }
                  return left < right;
              });

    for (uint32_t index : valid_indices) {
        latest_map_[slots_[index].record.lba] = index;
    }

    for (uint32_t index : valid_indices) {
        const uint64_t lba = slots_[index].record.lba;
        auto it = latest_map_.find(lba);
        if (it == latest_map_.end() || it->second != index) {
            slots_[index].record.state = SlotState::Obsolete;
            ++recovery_.superseded;
            ++stats_.recovery_superseded;
        }
    }

    next_seq_ = std::max(next_seq_, maximum_seq + 1U);
    current_epoch_ = std::max(current_epoch_, maximum_epoch);

    return writeHeaderLocked();
}

uint32_t WriteCacheEngine::allocateSlotLocked() {
    uint32_t obsolete_index = kInvalidSlot;
    for (uint32_t index = 0; index < slots_.size(); ++index) {
        const Slot& slot = slots_[index];
        if (!slot.present || slot.record.state == SlotState::Free) {
            return index;
        }
        if (slot.record.state == SlotState::Obsolete &&
            obsolete_index == kInvalidSlot) {
            obsolete_index = index;
        }
    }
    return obsolete_index;
}

uint32_t WriteCacheEngine::dirtyMappingCountLocked() const {
    return static_cast<uint32_t>(latest_map_.size());
}

WriteResult WriteCacheEngine::write(uint64_t lba,
                                   const void* data,
                                   uint32_t sector_count,
                                   WriteOptions options) {
    std::lock_guard<std::mutex> lock(mutex_);
    WriteResult result;
    if (!opened_) {
        result.status = Status::NotOpen;
        return result;
    }
    if (data == nullptr || sector_count == 0U) {
        result.status = Status::InvalidArgument;
        return result;
    }
    if (lba >= backing_->sectorCount() ||
        static_cast<uint64_t>(sector_count) > backing_->sectorCount() - lba) {
        result.status = Status::InvalidArgument;
        return result;
    }

    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    for (uint32_t sector = 0; sector < sector_count; ++sector) {
        const uint64_t current_lba = lba + static_cast<uint64_t>(sector);
        const uint8_t* sector_data = bytes + static_cast<size_t>(sector) * kSectorSize;
        const Status status = writeSectorLocked(current_lba, sector_data,
                                               options.fua, result);
        if (status != Status::Ok) {
            result.status = status;
            return result;
        }
    }

    ++stats_.host_writes;
    stats_.host_write_sectors += static_cast<uint64_t>(sector_count);

    if (options.fua) {
        const Status status = drainAllLocked();
        if (status != Status::Ok) {
            result.status = status;
            return result;
        }
    }

    result.status = Status::Ok;
    return result;
}

Status WriteCacheEngine::writeSectorLocked(uint64_t lba,
                                           const uint8_t* sector,
                                           bool fua,
                                           WriteResult& result) {
    uint32_t slot_index = allocateSlotLocked();
    if (slot_index == kInvalidSlot) {
        ++stats_.full_reclaim_calls;
        Status status = writebackLocked(0U, nullptr);
        if (status != Status::Ok) {
            return status;
        }
        slot_index = allocateSlotLocked();
        if (slot_index == kInvalidSlot) {
            return Status::NoSpace;
        }
    }

    const uint64_t seq = next_seq_;
    ++next_seq_;
    const uint64_t epoch = current_epoch_;

    SlotRecord record;
    record.state = SlotState::Dirty;
    record.lba = lba;
    record.seq = seq;
    record.epoch = epoch;
    record.flags = fua ? 1U : 0U;

    Slot& slot = slots_[slot_index];
    slot.present = true;
    slot.record = record;
    std::memcpy(slot.data.data(), sector, kSectorSize);

    Status status = persistSlotFrameLocked(slot_index);
    if (status != Status::Ok) {
        return status;
    }

    auto old_it = latest_map_.find(lba);
    if (old_it != latest_map_.end()) {
        const uint32_t old_index = old_it->second;
        if (old_index != slot_index) {
            slots_[old_index].record.state = SlotState::Obsolete;
            ++stats_.obsolete_versions;
            const Status obsolete_status = persistSlotFrameLocked(old_index);
            if (obsolete_status != Status::Ok) {
                return obsolete_status;
            }
        }
    }
    latest_map_[lba] = slot_index;

    result.status = Status::Ok;
    result.seq = seq;
    result.epoch = epoch;
    result.slot_index = slot_index;

    if (dirtyMappingCountLocked() >= config_.high_watermark) {
        ++stats_.watermark_triggers;
        status = writebackToLowWatermarkLocked();
        if (status != Status::Ok) {
            return status;
        }
    }
    return Status::Ok;
}

Status WriteCacheEngine::read(uint64_t lba, void* buffer, uint32_t sector_count) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!opened_) {
        return Status::NotOpen;
    }
    if (buffer == nullptr || sector_count == 0U) {
        return Status::InvalidArgument;
    }
    if (lba >= backing_->sectorCount() ||
        static_cast<uint64_t>(sector_count) > backing_->sectorCount() - lba) {
        return Status::InvalidArgument;
    }

    uint8_t* output = static_cast<uint8_t*>(buffer);
    for (uint32_t sector = 0; sector < sector_count; ++sector) {
        const uint64_t current_lba = lba + static_cast<uint64_t>(sector);
        uint8_t* destination = output + static_cast<size_t>(sector) * kSectorSize;
        auto cache_it = latest_map_.find(current_lba);
        if (cache_it != latest_map_.end()) {
            const Slot& slot = slots_[cache_it->second];
            if (!slot.present) {
                return Status::InternalError;
            }
            std::memcpy(destination, slot.data.data(), kSectorSize);
            ++stats_.read_hits;
            continue;
        }
        if (!backing_->readSectors(current_lba, destination, 1U)) {
            return Status::IoError;
        }
        ++stats_.read_misses;
    }
    return Status::Ok;
}

Status WriteCacheEngine::recordFlushBarrier() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!opened_) {
        return Status::NotOpen;
    }
    return recordBarrierLocked();
}

Status WriteCacheEngine::recordBarrierLocked() {
    for (const auto& entry : latest_map_) {
        const uint32_t slot_index = entry.second;
        if (slots_[slot_index].present) {
            slots_[slot_index].record.state = SlotState::Committed;
        }
    }

    ++current_epoch_;
    const Status status = writeHeaderLocked();
    if (status != Status::Ok) {
        return status;
    }
    ++stats_.flush_barriers;
    return Status::Ok;
}

Status WriteCacheEngine::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!opened_) {
        return Status::NotOpen;
    }
    if (!cache_->flush()) {
        return Status::IoError;
    }
    Status status = recordBarrierLocked();
    if (status != Status::Ok) {
        return status;
    }
    return writebackLocked(0U, nullptr);
}

Status WriteCacheEngine::writebackAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!opened_) {
        return Status::NotOpen;
    }
    return writebackLocked(0U, nullptr);
}

Status WriteCacheEngine::writeback(uint32_t max_slots, uint32_t* written) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!opened_) {
        return Status::NotOpen;
    }
    uint32_t local_written = 0;
    const Status status = writebackLocked(max_slots, &local_written);
    if (written != nullptr) {
        *written = local_written;
    }
    return status;
}

Status WriteCacheEngine::writebackToLowWatermarkLocked() {
    uint32_t progress_guard = 0;
    while (dirtyMappingCountLocked() > config_.low_watermark) {
        const uint32_t before = dirtyMappingCountLocked();
        uint32_t written = 0;
        Status status = writebackLocked(config_.max_writeback_slots, &written);
        if (status != Status::Ok) {
            return status;
        }
        if (written == 0U || dirtyMappingCountLocked() >= before) {
            return Status::InternalError;
        }
        ++progress_guard;
        if (progress_guard > config_.slot_count + 1U) {
            return Status::InternalError;
        }
    }
    return Status::Ok;
}

Status WriteCacheEngine::writebackLocked(uint32_t max_slots, uint32_t* written) {
    ++stats_.writeback_calls;
    uint32_t total_written = 0;
    if (written != nullptr) {
        *written = 0;
    }
    const bool unlimited = (max_slots == 0U);
    auto compare_candidates = [ordering = config_.ordering](const Candidate& left,
                                                           const Candidate& right) {
        if (ordering == OrderingMode::StrictEpoch && left.epoch != right.epoch) {
            return left.epoch < right.epoch;
        }
        if (left.lba != right.lba) {
            return left.lba < right.lba;
        }
        if (left.seq != right.seq) {
            return left.seq < right.seq;
        }
        return left.slot_index < right.slot_index;
    };

    while (true) {
        std::vector<Candidate> candidates;
        candidates.reserve(latest_map_.size());
        for (const auto& entry : latest_map_) {
            const uint32_t slot_index = entry.second;
            const Slot& slot = slots_[slot_index];
            if (!slot.present) {
                continue;
            }
            if (slot.record.state == SlotState::Free ||
                slot.record.state == SlotState::Obsolete) {
                continue;
            }
            candidates.push_back(Candidate{slot_index, slot.record.epoch,
                                           entry.first, slot.record.seq});
        }
        if (candidates.empty()) {
            break;
        }

        if (config_.ordering == OrderingMode::StrictEpoch) {
            std::sort(candidates.begin(), candidates.end(), compare_candidates);
            const uint64_t oldest_epoch = candidates.front().epoch;
            std::vector<Candidate> epoch_group;
            epoch_group.reserve(candidates.size());
            for (const Candidate& candidate : candidates) {
                if (candidate.epoch != oldest_epoch) {
                    break;
                }
                epoch_group.push_back(candidate);
            }

            uint32_t take = static_cast<uint32_t>(epoch_group.size());
            if (!unlimited) {
                const uint32_t remaining = max_slots - total_written;
                take = std::min(take, remaining);
            }
            std::vector<Candidate> batch(epoch_group.begin(),
                                         epoch_group.begin() + take);
            const Status status = processBatchLocked(batch);
            if (status != Status::Ok) {
                return status;
            }
            total_written += take;
            if (written != nullptr) {
                *written = total_written;
            }
            if (!unlimited && total_written >= max_slots) {
                break;
            }
        } else {
            std::sort(candidates.begin(), candidates.end(), compare_candidates);
            uint32_t take = static_cast<uint32_t>(candidates.size());
            if (!unlimited) {
                take = std::min(take, max_slots - total_written);
            }
            std::vector<Candidate> batch(candidates.begin(), candidates.begin() + take);
            const Status status = processBatchLocked(batch);
            if (status != Status::Ok) {
                return status;
            }
            total_written += take;
            if (written != nullptr) {
                *written = total_written;
            }
            if (!unlimited && total_written >= max_slots) {
                break;
            }
        }
    }
    return Status::Ok;
}

Status WriteCacheEngine::processBatchLocked(const std::vector<Candidate>& batch) {
    if (batch.empty()) {
        return Status::Ok;
    }
    ++stats_.writeback_batches;

    for (const Candidate& candidate : batch) {
        slots_[candidate.slot_index].record.state = SlotState::Writeback;
    }

    for (const Candidate& candidate : batch) {
        const Slot& slot = slots_[candidate.slot_index];
        if (!backing_->writeSectors(candidate.lba, slot.data.data(), 1U)) {
            return Status::IoError;
        }
    }

    if (!backing_->flush()) {
        return Status::IoError;
    }
    ++stats_.main_flushes;

    for (const Candidate& candidate : batch) {
        Slot& slot = slots_[candidate.slot_index];
        slot.record.state = SlotState::Free;
        const Status status = persistSlotFrameLocked(candidate.slot_index);
        if (status != Status::Ok) {
            slot.record.state = SlotState::Writeback;
            return status;
        }
        latest_map_.erase(candidate.lba);
        slot.present = false;
        ++stats_.writeback_slots;
    }
    return Status::Ok;
}

Status WriteCacheEngine::drainAllLocked() {
    return writebackLocked(0U, nullptr);
}

} // namespace writecache
