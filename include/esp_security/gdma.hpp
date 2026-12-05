#pragma once

#include "esp_security/pms.hpp"
#include "esp_security/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace esp_security {

inline constexpr std::size_t kGdmaChannelCount = 8;
inline constexpr std::size_t kPeripheralCount = 16;

enum class GdmaStage : std::uint8_t {
    None = 0,
    Descriptor,
    Source,
    Destination,
    Peripheral,
};

enum class GdmaFault : std::uint8_t {
    None = 0,
    InvalidChannel,
    ChannelDisabled,
    InvalidConfiguration,
    InvalidTransfer,
    InvalidPeripheral,
    WorldMismatch,
    BusFault,
};

struct GdmaResult {
    bool accepted{false};
    bool aborted{false};
    GdmaFault fault{GdmaFault::None};
    GdmaStage stage{GdmaStage::None};
    PmsFault pms_fault{PmsFault::None};
    Address fault_address{0};
    RegionId fault_region{RegionId::Count};

    explicit constexpr operator bool() const noexcept { return accepted; }

    static constexpr GdmaResult success() noexcept {
        return GdmaResult{true, false, GdmaFault::None, GdmaStage::None,
                          PmsFault::None, 0, RegionId::Count};
    }

    static constexpr GdmaResult reject(GdmaFault reason,
                                       GdmaStage stage = GdmaStage::None) noexcept {
        return GdmaResult{false, true, reason, stage, PmsFault::None, 0,
                          RegionId::Count};
    }

    static constexpr GdmaResult busFault(GdmaStage stage,
                                         PmsFault pms_reason,
                                         Address address,
                                         RegionId region) noexcept {
        return GdmaResult{false, true, GdmaFault::BusFault, stage, pms_reason,
                          address, region};
    }
};

struct GdmaChannelConfig {
    World world{World::World0};
    RegionMask sram_mask{0};
    bool enabled{false};
};

struct PeripheralBinding {
    World world{World::World0};
    RegionMask sram_mask{0};
    bool enabled{false};
};

struct GdmaTransfer {
    Address descriptor{0};
    std::size_t descriptor_bytes{0};
    Address source{0};
    Address destination{0};
    std::size_t length{0};
};

/**
 * GDMA and peripheral-bus world arbitration. A transfer is fully validated
 * before it is counted as complete; any denied descriptor/source/destination
 * range aborts the entire transfer with a bus fault.
 */
class GdmaController {
public:
    explicit GdmaController(PermissionManager &pms) noexcept;

    [[nodiscard]] GdmaChannelConfig channel(std::size_t channel) const noexcept;
    [[nodiscard]] PeripheralBinding peripheral(std::size_t peripheral) const noexcept;
    [[nodiscard]] std::size_t completedTransfers() const noexcept {
        return completed_transfers_;
    }
    [[nodiscard]] GdmaResult lastResult() const noexcept { return last_result_; }

    GdmaResult configureChannel(std::size_t channel_index, World world,
                                RegionMask sram_mask, bool enabled = true);
    GdmaResult bindPeripheral(std::size_t peripheral_index, World world,
                              RegionMask sram_mask, bool enabled = true);

    /** Validate a descriptor range, source range and destination range. */
    GdmaResult transfer(std::size_t channel_index, const GdmaTransfer &request);

    GdmaResult transfer(std::size_t channel_index, Address descriptor,
                        std::size_t descriptor_bytes, Address source,
                        Address destination, std::size_t length);

    /**
     * Validate a contiguous descriptor table owned by a channel. For linked
     * lists the emulator can call this once per node with each node's address.
     */
    GdmaResult validateDescriptorChain(std::size_t channel_index,
                                       Address first_descriptor,
                                       std::size_t descriptor_bytes,
                                       std::size_t descriptor_count);

    /** Route a peripheral-bus access through GDMA world ownership checks. */
    GdmaResult peripheralAccess(std::size_t channel_index,
                                std::size_t peripheral_index, Address address,
                                std::size_t size, AccessType access);

private:
    [[nodiscard]] static bool validWorld(World world) noexcept;
    [[nodiscard]] static bool validMask(RegionMask mask) noexcept;
    GdmaResult validateRange(World world, RegionMask mask, Address address,
                             std::size_t size, AccessType access,
                             GdmaStage stage);
    void publish(const GdmaResult &result) noexcept { last_result_ = result; }

    PermissionManager &pms_;
    std::array<GdmaChannelConfig, kGdmaChannelCount> channels_{};
    std::array<PeripheralBinding, kPeripheralCount> peripherals_{};
    std::size_t completed_transfers_{0};
    GdmaResult last_result_{};
};

} // namespace esp_security
