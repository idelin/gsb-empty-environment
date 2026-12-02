#include "raid5/raid5_array.hpp"

#include "raid5/crc32.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <utility>

namespace raid5 {

StrategyDecision select_stripe_strategy(std::size_t dirty_blocks,
                                       std::size_t total_data_blocks,
                                       std::size_t parity_rows,
                                       uint32_t data_members) {
    StrategyDecision decision;
    decision.dirty_ratio =
        total_data_blocks == 0 ? 0.0
                                : static_cast<double>(dirty_blocks) /
                                      static_cast<double>(total_data_blocks);
    decision.rmw_read_io = parity_rows + dirty_blocks;
    const std::size_t reconstructed_reads =
        parity_rows * static_cast<std::size_t>(data_members);
    decision.rcw_read_io =
        dirty_blocks >= reconstructed_reads ? 0 : reconstructed_reads - dirty_blocks;
    decision.strategy = decision.rmw_read_io <= decision.rcw_read_io
                            ? WriteStrategy::ReadModifyWrite
                            : WriteStrategy::ReconstructWrite;
    return decision;
}

Raid5Array::Raid5Array(RaidConfig config,
                       std::vector<std::shared_ptr<BlockDevice>> disks,
                       IJournal& journal, CrashInjector* crash)
    : config_(config),
      geometry_(config_),
      disks_(std::move(disks)),
      journal_(journal),
      crash_(crash) {
    config_.validate();
    if (disks_.size() != config_.member_count()) {
        throw RaidError("RAID-5 disk count must be data_members + 1");
    }
    for (const auto& device : disks_) {
        if (!device) {
            throw RaidError("RAID-5 contains a null member device");
        }
        if (device->block_size() != config_.block_size) {
            throw RaidError("all RAID-5 members must use the same block size");
        }
        if (device->block_count() != config_.member_block_count()) {
            throw RaidError("all RAID-5 members must have the same block count");
        }
        device->set_crash_injector(crash_);
    }
    recover();
}

std::shared_ptr<BlockDevice> Raid5Array::member(uint32_t index) const {
    std::shared_lock<std::shared_mutex> lock(topology_mutex_);
    if (index >= disks_.size()) {
        throw RaidError("member index is outside the array");
    }
    return disks_[index];
}

std::vector<uint32_t> Raid5Array::offline_members() const {
    auto disks = snapshot_disks();
    std::vector<uint32_t> result;
    for (uint32_t i = 0; i < disks.size(); ++i) {
        if (!disks[i]->is_online()) {
            result.push_back(i);
        }
    }
    return result;
}

std::vector<std::shared_ptr<BlockDevice>> Raid5Array::snapshot_disks() const {
    std::shared_lock<std::shared_mutex> lock(topology_mutex_);
    return disks_;
}

Bytes Raid5Array::read_device_block(const std::shared_ptr<BlockDevice>& device,
                                   uint64_t lba, std::size_t block_size) {
    Bytes block(block_size);
    device->read_block(lba, block.data());
    return block;
}

Bytes Raid5Array::reconstruct_missing_block(
    uint64_t stripe, uint32_t block_in_chunk, uint32_t missing_member,
    const std::vector<std::shared_ptr<BlockDevice>>& disks) const {
    const uint32_t parity_member = geometry_.parity_member(stripe);
    const uint64_t lba = geometry_.member_lba(stripe, block_in_chunk);

    Bytes result = read_device_block(disks.at(parity_member), lba,
                                     config_.block_size);
    for (uint32_t data_index = 0; data_index < config_.data_members; ++data_index) {
        const uint32_t member = geometry_.data_member(data_index, stripe);
        if (member == missing_member) {
            continue;
        }
        Bytes other = read_device_block(disks.at(member), lba, config_.block_size);
        geometry_.xor_into(result, other);
    }
    return result;
}

void Raid5Array::writeBlocks(uint64_t logical_lba, const Bytes& data, bool sync) {
    if (data.empty() || data.size() % config_.block_size != 0) {
        throw RaidError("write data must contain whole RAID blocks");
    }
    const uint64_t block_count = data.size() / config_.block_size;
    if (logical_lba > config_.logical_block_count() ||
        block_count > config_.logical_block_count() - logical_lba) {
        throw RaidError("write range is outside the logical RAID-5 volume");
    }

    std::vector<uint64_t> affected_stripes;
    affected_stripes.reserve(block_count);
    for (uint64_t i = 0; i < block_count; ++i) {
        const Location location = geometry_.locate(logical_lba + i);
        const uint8_t* block_data = data.data() + i * config_.block_size;
        cache_.merge(location.stripe, location.stripe_key, block_data,
                     config_.block_size);
        affected_stripes.push_back(location.stripe);
    }

    if (sync) {
        std::sort(affected_stripes.begin(), affected_stripes.end());
        affected_stripes.erase(std::unique(affected_stripes.begin(),
                                           affected_stripes.end()),
                               affected_stripes.end());
        for (uint64_t stripe : affected_stripes) {
            flushStripe(stripe);
        }
    }
}

void Raid5Array::writeBlock(uint64_t logical_lba, const Bytes& block) {
    if (block.size() != config_.block_size) {
        throw RaidError("writeBlock requires exactly one configured block");
    }
    writeBlocks(logical_lba, block, true);
}

Bytes Raid5Array::readBlocks(uint64_t logical_lba, uint64_t count) const {
    if (count == 0) {
        return {};
    }
    if (logical_lba > config_.logical_block_count() ||
        count > config_.logical_block_count() - logical_lba) {
        throw RaidError("read range is outside the logical RAID-5 volume");
    }

    Bytes result(static_cast<std::size_t>(count) * config_.block_size);
    const auto disks = snapshot_disks();

    for (uint64_t i = 0; i < count; ++i) {
        const Location location = geometry_.locate(logical_lba + i);
        uint8_t* output = result.data() + i * config_.block_size;

        auto entry = cache_.acquire(location.stripe);
        auto flush_lock = entry->lock_flush();
        Bytes cached;
        if (entry->find_dirty(location.stripe_key, cached)) {
            if (cached.size() != config_.block_size) {
                throw RaidError("cached stripe block has an invalid size");
            }
            std::memcpy(output, cached.data(), config_.block_size);
            continue;
        }

        const auto& target = disks.at(location.data_member);
        if (target->is_online()) {
            target->read_block(location.member_lba, output);
        } else {
            Bytes reconstructed = reconstruct_missing_block(
                location.stripe, location.block_in_chunk,
                location.data_member, disks);
            std::memcpy(output, reconstructed.data(), config_.block_size);
        }
    }
    return result;
}

Bytes Raid5Array::readBlock(uint64_t logical_lba) const {
    return readBlocks(logical_lba, 1);
}

void Raid5Array::flushAll() {
    for (uint64_t stripe : cache_.stripes()) {
        flushStripe(stripe);
    }
}

Raid5Array::RecoveryStats Raid5Array::recover() {
    std::lock_guard<std::mutex> recovery_lock(recovery_mutex_);
    journal_.repair();
    JournalRecovery recovery = journal_.scan();
    std::vector<JournalRecord> records = std::move(recovery.records);
    std::sort(records.begin(), records.end(),
              [](const JournalRecord& left, const JournalRecord& right) {
                  return left.seq < right.seq;
              });

    for (const JournalRecord& record : records) {
        apply_record(record);
    }

    RecoveryStats stats;
    stats.replayed_records = records.size();
    stats.checkpoint_sequence = recovery.checkpoint_seq;
    stats.ignored_tail_bytes = recovery.ignored_tail_bytes;
    stats.corrupt_frame = recovery.corrupt_frame;

    if (!records.empty()) {
        journal_.checkpoint(records.back().seq, nullptr);
        stats.checkpoint_sequence = records.back().seq;
    }
    return stats;
}

void Raid5Array::replaceMember(uint32_t index,
                              std::shared_ptr<BlockDevice> replacement) {
    if (!replacement) {
        throw RaidError("replacement member device is null");
    }
    std::unique_lock<std::shared_mutex> lock(topology_mutex_);
    if (index >= disks_.size()) {
        throw RaidError("member index is outside the array");
    }
    replacement->set_crash_injector(crash_);
    replacement->set_online(true);
    disks_[index] = std::move(replacement);
}

Raid5Array::RebuildStats Raid5Array::rebuildMember(uint32_t index) {
    std::lock_guard<std::mutex> rebuild_lock(rebuild_mutex_);
    const auto disks = snapshot_disks();
    if (index >= disks.size()) {
        throw RaidError("member index is outside the array");
    }
    const auto target = disks[index];
    target->set_online(true);

    const uint64_t member_blocks = config_.member_block_count();
    for (uint64_t physical_lba = 0; physical_lba < member_blocks; ++physical_lba) {
        const uint64_t stripe = physical_lba / config_.blocks_per_chunk;
        const uint32_t parity_member = geometry_.parity_member(stripe);
        Bytes rebuilt(config_.block_size, 0);

        if (index == parity_member) {
            for (uint32_t data_index = 0; data_index < config_.data_members;
                 ++data_index) {
                const uint32_t member = geometry_.data_member(data_index, stripe);
                Bytes chunk = read_device_block(disks.at(member), physical_lba,
                                                config_.block_size);
                geometry_.xor_into(rebuilt, chunk);
            }
        } else {
            int missing_data_index = -1;
            for (uint32_t data_index = 0; data_index < config_.data_members;
                 ++data_index) {
                if (geometry_.data_member(data_index, stripe) == index) {
                    missing_data_index = static_cast<int>(data_index);
                    break;
                }
            }
            if (missing_data_index < 0) {
                throw RaidError("rebuild target has an invalid RAID-5 role");
            }

            rebuilt = read_device_block(disks.at(parity_member), physical_lba,
                                         config_.block_size);
            for (uint32_t data_index = 0; data_index < config_.data_members;
                 ++data_index) {
                if (static_cast<int>(data_index) == missing_data_index) {
                    continue;
                }
                const uint32_t member = geometry_.data_member(data_index, stripe);
                Bytes chunk = read_device_block(disks.at(member), physical_lba,
                                                config_.block_size);
                geometry_.xor_into(rebuilt, chunk);
            }
        }

        target->write_block(physical_lba, rebuilt.data());
    }
    target->flush();
    return RebuildStats{index, member_blocks,
                         static_cast<std::size_t>(member_blocks) *
                             config_.block_size};
}

void Raid5Array::apply_record(const JournalRecord& record) {
    const auto disks = snapshot_disks();
    for (std::size_t i = 0; i < record.writes.size(); ++i) {
        write_journal_image(disks, record.writes[i], i);
    }
}

void Raid5Array::write_journal_image(
    const std::vector<std::shared_ptr<BlockDevice>>& disks,
    const JournalWrite& image, std::size_t write_index) {
    (void)write_index;
    if (image.member >= disks.size()) {
        throw RaidError("journal record references an unknown member");
    }
    if (image.new_image.size() != config_.block_size) {
        throw RaidError("journal image does not match the configured block size");
    }
    const auto& device = disks[image.member];
    if (!device->is_online()) {
        // A write to a currently absent member is represented by the parity
        // update and/or replayed after replacement; do not touch the dead disk.
        return;
    }
    device->write_block(image.lba, image.new_image.data());
    device->flush();
}

Raid5Array::FlushStats Raid5Array::flushStripe(uint64_t stripe) {
    auto entry = cache_.acquire(stripe);
    auto flush_lock = entry->lock_flush();
    std::unordered_map<uint64_t, Bytes> dirty_map = entry->drain_for_flush();
    if (dirty_map.empty()) {
        entry->mark_flush_complete();
        return FlushStats{stripe, 0, 0, WriteStrategy::ReadModifyWrite,
                           StrategyDecision{}, 0, 0};
    }

    try {
        std::vector<DirtyItem> items;
        items.reserve(dirty_map.size());
        for (auto& [key, block] : dirty_map) {
            Location location = geometry_.locate_stripe_key(stripe, key);
            items.push_back(DirtyItem{key, location, block});
        }
        std::sort(items.begin(), items.end(),
                  [](const DirtyItem& left, const DirtyItem& right) {
                      return left.key < right.key;
                  });

        const auto disks = snapshot_disks();
        std::vector<uint32_t> offline;
        for (uint32_t i = 0; i < disks.size(); ++i) {
            if (!disks[i]->is_online()) {
                offline.push_back(i);
            }
        }
        if (offline.size() > 1) {
            throw RaidError("RAID-5 cannot sustain more than one offline member");
        }
        const uint32_t offline_member =
            offline.empty() ? std::numeric_limits<uint32_t>::max() : offline[0];
        const uint32_t parity_member = geometry_.parity_member(stripe);
        const bool parity_offline = offline_member == parity_member;
        const bool dirty_target_offline =
            std::any_of(items.begin(), items.end(), [&](const DirtyItem& item) {
                return item.location.data_member == offline_member;
            });

        std::map<uint32_t, std::vector<DirtyItem*>> groups;
        for (DirtyItem& item : items) {
            groups[item.location.block_in_chunk].push_back(&item);
        }

        const std::size_t dirty_blocks = items.size();
        const std::size_t parity_rows = groups.size();
        const std::size_t total_data_blocks =
            static_cast<std::size_t>(config_.data_members) *
            config_.blocks_per_chunk;
        StrategyDecision decision = select_stripe_strategy(
            dirty_blocks, total_data_blocks, parity_rows, config_.data_members);
        WriteStrategy strategy = decision.strategy;
        if (parity_offline || dirty_target_offline) {
            // Missing parity cannot be used for a delta; a write to a missing
            // data member needs full reconstruction of the resulting parity.
            strategy = WriteStrategy::ReconstructWrite;
            decision.strategy = strategy;
        }

        JournalRecord record;
        record.stripe = stripe;
        record.strategy = static_cast<uint32_t>(strategy);
        record.block_size = static_cast<uint32_t>(config_.block_size);
        record.data_members = config_.data_members;
        record.member_count = config_.member_count();

        std::vector<JournalWrite> data_writes;
        std::vector<JournalWrite> parity_writes;
        auto make_write = [](uint32_t member, uint64_t lba,
                             JournalWriteKind kind, const Bytes& old_image,
                             const Bytes& new_image) {
            JournalWrite write;
            write.member = member;
            write.lba = lba;
            write.kind = kind;
            write.old_image = old_image;
            write.new_image = new_image;
            return write;
        };

        if (strategy == WriteStrategy::ReadModifyWrite) {
            for (const auto& [block_in_chunk, group] : groups) {
                const uint64_t parity_lba =
                    geometry_.member_lba(stripe, block_in_chunk);
                Bytes old_parity = read_device_block(
                    disks.at(parity_member), parity_lba, config_.block_size);
                Bytes new_parity = old_parity;

                for (DirtyItem* item : group) {
                    Bytes old_data = read_device_block(
                        disks.at(item->location.data_member),
                        item->location.member_lba, config_.block_size);
                    xor_byte_range(new_parity.data(), old_data.data(),
                                   config_.block_size);
                    xor_byte_range(new_parity.data(), item->data.data(),
                                   config_.block_size);
                    data_writes.push_back(make_write(
                        item->location.data_member, item->location.member_lba,
                        JournalWriteKind::Data, old_data, item->data));
                }
                parity_writes.push_back(make_write(
                    parity_member, parity_lba, JournalWriteKind::Parity,
                    old_parity, new_parity));
            }
        } else {
            for (const auto& [block_in_chunk, group] : groups) {
                const uint64_t parity_lba =
                    geometry_.member_lba(stripe, block_in_chunk);
                Bytes new_parity(config_.block_size, 0);

                for (uint32_t data_index = 0;
                     data_index < config_.data_members; ++data_index) {
                    const uint64_t key =
                        static_cast<uint64_t>(data_index) *
                            config_.blocks_per_chunk +
                        block_in_chunk;
                    DirtyItem* dirty = nullptr;
                    for (DirtyItem* item : group) {
                        if (item->key == key) {
                            dirty = item;
                            break;
                        }
                    }

                    const uint32_t member =
                        geometry_.data_member(data_index, stripe);
                    if (dirty != nullptr) {
                        xor_byte_range(new_parity.data(), dirty->data.data(),
                                       config_.block_size);
                    } else if (member == offline_member) {
                        Bytes old_chunk = reconstruct_missing_block(
                            stripe, block_in_chunk, offline_member, disks);
                        geometry_.xor_into(new_parity, old_chunk);
                    } else {
                        Bytes chunk = read_device_block(
                            disks.at(member), parity_lba, config_.block_size);
                        geometry_.xor_into(new_parity, chunk);
                    }
                }

                Bytes old_parity;
                if (disks.at(parity_member)->is_online()) {
                    old_parity = read_device_block(disks.at(parity_member),
                                                   parity_lba,
                                                   config_.block_size);
                } else {
                    old_parity.assign(config_.block_size, 0);
                    for (uint32_t data_index = 0;
                         data_index < config_.data_members; ++data_index) {
                        const uint32_t member =
                            geometry_.data_member(data_index, stripe);
                        Bytes old_chunk = read_device_block(
                            disks.at(member), parity_lba, config_.block_size);
                        geometry_.xor_into(old_parity, old_chunk);
                    }
                }

                for (DirtyItem* item : group) {
                    Bytes old_data;
                    if (disks.at(item->location.data_member)->is_online()) {
                        old_data = read_device_block(
                            disks.at(item->location.data_member),
                            item->location.member_lba, config_.block_size);
                    } else {
                        old_data = reconstruct_missing_block(
                            stripe, block_in_chunk,
                            item->location.data_member, disks);
                    }
                    data_writes.push_back(make_write(
                        item->location.data_member, item->location.member_lba,
                        JournalWriteKind::Data, old_data, item->data));
                }

                parity_writes.push_back(make_write(
                    parity_member, parity_lba, JournalWriteKind::Parity,
                    old_parity, new_parity));
            }
        }

        record.writes.reserve(data_writes.size() + parity_writes.size());
        record.writes.insert(record.writes.end(), data_writes.begin(),
                             data_writes.end());
        record.writes.insert(record.writes.end(), parity_writes.begin(),
                             parity_writes.end());

        Bytes parity_digest_input;
        for (const JournalWrite& parity_write : parity_writes) {
            parity_digest_input.insert(parity_digest_input.end(),
                                       parity_write.new_image.begin(),
                                       parity_write.new_image.end());
        }
        record.parity_digest = crc32(parity_digest_input);

        if (crash_ != nullptr) {
            crash_->hit(CrashPoint::BeforeJournalAppend, stripe);
        }
        const uint64_t sequence = journal_.append_record(record, crash_);

        for (std::size_t write_index = 0; write_index < record.writes.size();
             ++write_index) {
            if (crash_ != nullptr) {
                crash_->hit(CrashPoint::BeforeMemberWrite, write_index);
            }
            write_journal_image(disks, record.writes[write_index], write_index);
            if (crash_ != nullptr) {
                crash_->hit(CrashPoint::AfterMemberWrite, write_index);
            }
        }

        if (crash_ != nullptr) {
            crash_->hit(CrashPoint::AllMembersWritten, sequence);
        }
        journal_.checkpoint(sequence, crash_);
        entry->mark_flush_complete();

        return FlushStats{stripe, dirty_blocks, parity_rows, strategy, decision,
                          sequence, record.writes.size()};
    } catch (...) {
        entry->restore_generation(std::move(dirty_map));
        throw;
    }
}

}  // namespace raid5
