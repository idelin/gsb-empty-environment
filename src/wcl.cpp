#include "esp_security/wcl.hpp"

namespace esp_security {
namespace {

constexpr std::size_t kNoEntry = static_cast<std::size_t>(-1);

bool validWorld(World world) noexcept {
    return world == World::World0 || world == World::World1;
}

} // namespace

WorldController::WorldController(World reset_world) noexcept {
    coldReset(reset_world);
}

std::optional<World> WorldController::preparedWorld() const noexcept {
    if (!prepared_) {
        return std::nullopt;
    }
    return prepared_world_;
}

WorldEntry WorldController::entry(std::size_t entry_number) const noexcept {
    if (entry_number < 1 || entry_number > kWorldEntryCount) {
        return WorldEntry{};
    }
    const Slot &slot = entries_[entry_number - 1];
    return WorldEntry{slot.address, slot.check_enabled, slot.configured};
}

std::uint16_t WorldController::entryCheckMask() const noexcept {
    return entry_check_mask_;
}

std::optional<WclStatusRecord>
WorldController::statusRecord(std::size_t depth) const noexcept {
    if (depth < 1 || depth > status_depth_) {
        return std::nullopt;
    }
    return statustable_[depth - 1];
}

WclResult WorldController::configureEntry(std::size_t entry_number,
                                          Address address,
                                          bool check_enabled) {
    if (configuration_locked_) {
        return reject(WclFault::ConfigurationLocked);
    }
    if (entry_number < 1 || entry_number > kWorldEntryCount) {
        return reject(WclFault::InvalidEntry);
    }

    if (check_enabled) {
        for (std::size_t index = 0; index < kWorldEntryCount; ++index) {
            if (index + 1 == entry_number) {
                continue;
            }
            const Slot &other = entries_[index];
            const bool other_enabled =
                other.configured && other.check_enabled &&
                (entry_check_mask_ &
                 static_cast<std::uint16_t>(std::uint16_t{1} << index)) != 0;
            if (other_enabled && other.address == address) {
                return reject(WclFault::InvalidEntry);
            }
        }
    }

    Slot &slot = entries_[entry_number - 1];
    slot.address = address;
    slot.configured = true;
    slot.check_enabled = check_enabled;

    const std::uint16_t bit = static_cast<std::uint16_t>(
        std::uint16_t{1} << (entry_number - 1));
    if (check_enabled) {
        entry_check_mask_ = static_cast<std::uint16_t>(
            entry_check_mask_ | bit);
    } else {
        entry_check_mask_ = static_cast<std::uint16_t>(
            entry_check_mask_ & static_cast<std::uint16_t>(~bit));
    }
    last_fault_ = WclFault::None;
    return WclResult::success();
}

WclResult WorldController::setEntryCheckMask(std::uint16_t mask) {
    if (configuration_locked_) {
        return reject(WclFault::ConfigurationLocked);
    }
    if (!entryMaskIsValid(mask)) {
        return reject(WclFault::InvalidEntryMask);
    }

    entry_check_mask_ = mask;
    for (std::size_t index = 0; index < kWorldEntryCount; ++index) {
        const std::uint16_t bit = static_cast<std::uint16_t>(
            std::uint16_t{1} << index);
        entries_[index].check_enabled = (mask & bit) != 0;
    }
    last_fault_ = WclFault::None;
    return WclResult::success();
}

WclResult WorldController::setTriggerAddress(Address address) {
    if (configuration_locked_) {
        return reject(WclFault::ConfigurationLocked);
    }
    trigger_address_ = address;
    trigger_configured_ = true;
    last_fault_ = WclFault::None;
    return WclResult::success();
}

WclResult WorldController::lockWorldUpdate() {
    configuration_locked_ = true;
    last_fault_ = WclFault::None;
    return WclResult::success();
}

WclResult WorldController::enterWorld0(Address entry_address) {
    const std::size_t index = findEntry(entry_address);
    if (index == kNoEntry) {
        return reject(WclFault::EntryCheckRejected);
    }

    if (status_depth_ >= kWorldEntryCount) {
        return reject(WclFault::StatusStackOverflow);
    }
    return pushAndEnter(index);
}

WclResult WorldController::prepare(World target_world) {
    if (!validWorld(target_world)) {
        return reject(WclFault::InvalidWorld);
    }
    if (status_depth_ == 0) {
        return reject(WclFault::StatusStackUnderflow);
    }
    const WclStatusRecord &top = statustable_[status_depth_ - 1];
    if (target_world != top.from_world) {
        return reject(WclFault::ReverseOrderViolation);
    }

    prepared_world_ = target_world;
    prepared_ = true;
    last_fault_ = WclFault::None;
    return WclResult::success();
}

WclResult WorldController::trigger(Address instruction_address) {
    if (!prepared_) {
        return reject(WclFault::UnpreparedWorldSwitch);
    }
    if (!trigger_configured_ || instruction_address != trigger_address_) {
        return reject(WclFault::TriggerAddressMismatch);
    }
    if (status_depth_ == 0) {
        return reject(WclFault::StatusStackUnderflow);
    }

    const WclStatusRecord top = statustable_[status_depth_ - 1];
    if (prepared_world_ != top.from_world) {
        return reject(WclFault::ReverseOrderViolation);
    }

    current_world_ = top.from_world;
    active_entry_ = top.from_entry;
    --status_depth_;
    prepared_ = false;
    last_fault_ = WclFault::None;
    return WclResult::success();
}

WclResult WorldController::fetch(Address instruction_address,
                                 World instruction_world) {
    if (!validWorld(instruction_world)) {
        return reject(WclFault::InvalidWorld);
    }

    if (instruction_world == current_world_) {
        if (current_world_ == World::World0 && status_depth_ > 0) {
            const std::size_t index = findEntry(instruction_address);
            if (index != kNoEntry && index + 1 != active_entry_) {
                return pushAndEnter(index);
            }
        }
        last_fault_ = WclFault::None;
        return WclResult::success();
    }

    if (current_world_ == World::World1 &&
        instruction_world == World::World0) {
        return enterWorld0(instruction_address);
    }

    if (current_world_ == World::World0 &&
        instruction_world == World::World1) {
        if (!prepared_) {
            return reject(WclFault::UnpreparedWorldSwitch);
        }
        if (!trigger_configured_ ||
            instruction_address != trigger_address_) {
            return reject(WclFault::TriggerAddressMismatch);
        }
        return trigger(instruction_address);
    }

    return reject(WclFault::InvalidWorld);
}

void WorldController::coldReset(World reset_world) noexcept {
    current_world_ = validWorld(reset_world) ? reset_world : World::World0;
    prepared_world_ = current_world_;
    prepared_ = false;
    trigger_address_ = 0;
    trigger_configured_ = false;
    configuration_locked_ = false;
    active_entry_ = 0;
    status_depth_ = 0;
    entry_check_mask_ = 0;
    entries_.fill(Slot{});
    statustable_.fill(WclStatusRecord{});
    last_fault_ = WclFault::None;
}

std::size_t WorldController::findEntry(Address address) const noexcept {
    for (std::size_t index = 0; index < kWorldEntryCount; ++index) {
        const Slot &slot = entries_[index];
        const std::uint16_t bit = static_cast<std::uint16_t>(
            std::uint16_t{1} << index);
        if (slot.configured && slot.check_enabled &&
            (entry_check_mask_ & bit) != 0 && slot.address == address) {
            return index;
        }
    }
    return kNoEntry;
}

bool WorldController::entryMaskIsValid(std::uint16_t mask) const noexcept {
    constexpr std::uint16_t kValidMask =
        static_cast<std::uint16_t>((std::uint16_t{1} << kWorldEntryCount) - 1U);
    if ((mask & static_cast<std::uint16_t>(~kValidMask)) != 0) {
        return false;
    }

    for (std::size_t index = 0; index < kWorldEntryCount; ++index) {
        const std::uint16_t bit = static_cast<std::uint16_t>(
            std::uint16_t{1} << index);
        if ((mask & bit) == 0) {
            continue;
        }
        if (!entries_[index].configured) {
            return false;
        }
        for (std::size_t other = index + 1; other < kWorldEntryCount; ++other) {
            const std::uint16_t other_bit = static_cast<std::uint16_t>(
                std::uint16_t{1} << other);
            if ((mask & other_bit) != 0 &&
                entries_[other].address == entries_[index].address) {
                return false;
            }
        }
    }
    return true;
}

WclResult WorldController::reject(WclFault fault) noexcept {
    last_fault_ = fault;
    return WclResult::reject(fault);
}

WclResult WorldController::pushAndEnter(std::size_t entry_index) noexcept {
    if (status_depth_ >= kWorldEntryCount) {
        last_fault_ = WclFault::StatusStackOverflow;
        return WclResult::reject(WclFault::StatusStackOverflow);
    }

    WclStatusRecord &record = statustable_[status_depth_];
    record.from_world = current_world_;
    record.from_entry = static_cast<std::uint8_t>(active_entry_);
    ++status_depth_;
    current_world_ = World::World0;
    active_entry_ = entry_index + 1;
    prepared_ = false;
    last_fault_ = WclFault::None;
    return WclResult::success();
}

} // namespace esp_security
