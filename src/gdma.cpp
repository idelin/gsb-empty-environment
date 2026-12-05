#include "esp_security/gdma.hpp"

namespace esp_security {
namespace {

constexpr std::uint64_t kAddressSpaceEnd = std::uint64_t{1} << 32;

} // namespace

GdmaController::GdmaController(PermissionManager &pms) noexcept : pms_(pms) {}

GdmaChannelConfig
GdmaController::channel(std::size_t channel_index) const noexcept {
    if (channel_index >= kGdmaChannelCount) {
        return GdmaChannelConfig{};
    }
    return channels_[channel_index];
}

PeripheralBinding
GdmaController::peripheral(std::size_t peripheral_index) const noexcept {
    if (peripheral_index >= kPeripheralCount) {
        return PeripheralBinding{};
    }
    return peripherals_[peripheral_index];
}

GdmaResult GdmaController::configureChannel(std::size_t channel_index,
                                            World world, RegionMask sram_mask,
                                            bool enabled) {
    if (channel_index >= kGdmaChannelCount) {
        publish(GdmaResult::reject(GdmaFault::InvalidChannel));
        return last_result_;
    }
    if (!validWorld(world) || !validMask(sram_mask)) {
        publish(GdmaResult::reject(GdmaFault::InvalidConfiguration));
        return last_result_;
    }

    channels_[channel_index] = GdmaChannelConfig{world, sram_mask, enabled};
    publish(GdmaResult::success());
    return last_result_;
}

GdmaResult GdmaController::bindPeripheral(std::size_t peripheral_index,
                                          World world, RegionMask sram_mask,
                                          bool enabled) {
    if (peripheral_index >= kPeripheralCount) {
        publish(GdmaResult::reject(GdmaFault::InvalidPeripheral));
        return last_result_;
    }
    if (!validWorld(world) || !validMask(sram_mask)) {
        publish(GdmaResult::reject(GdmaFault::InvalidConfiguration));
        return last_result_;
    }

    peripherals_[peripheral_index] =
        PeripheralBinding{world, sram_mask, enabled};
    publish(GdmaResult::success());
    return last_result_;
}

GdmaResult GdmaController::transfer(std::size_t channel_index,
                                    const GdmaTransfer &request) {
    if (channel_index >= kGdmaChannelCount) {
        publish(GdmaResult::reject(GdmaFault::InvalidChannel));
        return last_result_;
    }
    if (!channels_[channel_index].enabled) {
        publish(GdmaResult::reject(GdmaFault::ChannelDisabled));
        return last_result_;
    }
    if (request.descriptor_bytes == 0 || request.length == 0) {
        publish(GdmaResult::reject(GdmaFault::InvalidTransfer));
        return last_result_;
    }

    const GdmaChannelConfig config = channels_[channel_index];
    const GdmaResult descriptor =
        validateRange(config.world, config.sram_mask, request.descriptor,
                      request.descriptor_bytes, AccessType::Read,
                      GdmaStage::Descriptor);
    if (!descriptor.accepted) {
        publish(descriptor);
        return last_result_;
    }

    const GdmaResult source =
        validateRange(config.world, config.sram_mask, request.source,
                      request.length, AccessType::Read, GdmaStage::Source);
    if (!source.accepted) {
        publish(source);
        return last_result_;
    }

    const GdmaResult destination =
        validateRange(config.world, config.sram_mask, request.destination,
                      request.length, AccessType::Write,
                      GdmaStage::Destination);
    if (!destination.accepted) {
        publish(destination);
        return last_result_;
    }

    ++completed_transfers_;
    publish(GdmaResult::success());
    return last_result_;
}

GdmaResult GdmaController::transfer(std::size_t channel_index,
                                    Address descriptor,
                                    std::size_t descriptor_bytes,
                                    Address source, Address destination,
                                    std::size_t length) {
    return transfer(channel_index,
                    GdmaTransfer{descriptor, descriptor_bytes, source,
                                 destination, length});
}

GdmaResult GdmaController::validateDescriptorChain(
    std::size_t channel_index, Address first_descriptor,
    std::size_t descriptor_bytes, std::size_t descriptor_count) {
    if (channel_index >= kGdmaChannelCount) {
        publish(GdmaResult::reject(GdmaFault::InvalidChannel));
        return last_result_;
    }
    if (!channels_[channel_index].enabled) {
        publish(GdmaResult::reject(GdmaFault::ChannelDisabled));
        return last_result_;
    }
    if (descriptor_bytes == 0 || descriptor_count == 0) {
        publish(GdmaResult::reject(GdmaFault::InvalidTransfer));
        return last_result_;
    }
    if (descriptor_count >
        static_cast<std::size_t>(kAddressSpaceEnd) / descriptor_bytes) {
        publish(GdmaResult::reject(GdmaFault::InvalidTransfer,
                                   GdmaStage::Descriptor));
        return last_result_;
    }

    const std::uint64_t total =
        static_cast<std::uint64_t>(descriptor_bytes) *
        static_cast<std::uint64_t>(descriptor_count);
    if (total > kAddressSpaceEnd - static_cast<std::uint64_t>(first_descriptor)) {
        publish(GdmaResult::reject(GdmaFault::InvalidTransfer,
                                   GdmaStage::Descriptor));
        return last_result_;
    }

    const GdmaChannelConfig config = channels_[channel_index];
    const GdmaResult result =
        validateRange(config.world, config.sram_mask, first_descriptor,
                      static_cast<std::size_t>(total), AccessType::Read,
                      GdmaStage::Descriptor);
    publish(result);
    return last_result_;
}

GdmaResult GdmaController::peripheralAccess(
    std::size_t channel_index, std::size_t peripheral_index, Address address,
    std::size_t size, AccessType access) {
    if (channel_index >= kGdmaChannelCount) {
        publish(GdmaResult::reject(GdmaFault::InvalidChannel,
                                   GdmaStage::Peripheral));
        return last_result_;
    }
    if (peripheral_index >= kPeripheralCount) {
        publish(GdmaResult::reject(GdmaFault::InvalidPeripheral,
                                   GdmaStage::Peripheral));
        return last_result_;
    }
    if (!channels_[channel_index].enabled ||
        !peripherals_[peripheral_index].enabled) {
        publish(GdmaResult::reject(GdmaFault::ChannelDisabled,
                                   GdmaStage::Peripheral));
        return last_result_;
    }

    const GdmaChannelConfig channel_config = channels_[channel_index];
    const PeripheralBinding peripheral_config =
        peripherals_[peripheral_index];
    if (channel_config.world != peripheral_config.world) {
        publish(GdmaResult::reject(GdmaFault::WorldMismatch,
                                   GdmaStage::Peripheral));
        return last_result_;
    }

    const RegionMask peripheral_mask =
        static_cast<RegionMask>(channel_config.sram_mask &
                                peripheral_config.sram_mask);
    const GdmaResult result =
        validateRange(channel_config.world, peripheral_mask, address, size,
                      access, GdmaStage::Peripheral);
    publish(result);
    return last_result_;
}

bool GdmaController::validWorld(World world) noexcept {
    return world == World::World0 || world == World::World1;
}

bool GdmaController::validMask(RegionMask mask) noexcept {
    return (mask & static_cast<RegionMask>(~kSramRegionMask)) == 0;
}

GdmaResult GdmaController::validateRange(World world, RegionMask mask,
                                         Address address, std::size_t size,
                                         AccessType access,
                                         GdmaStage stage) {
    const PmsResult check =
        pms_.checkAccess(world, address, size, access, mask);
    if (!check.accepted) {
        return GdmaResult::busFault(stage, check.fault, check.fault_address,
                                    check.fault_region);
    }
    return GdmaResult::success();
}

} // namespace esp_security
