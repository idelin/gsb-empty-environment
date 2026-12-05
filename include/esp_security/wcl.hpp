#pragma once

#include "esp_security/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace esp_security {

inline constexpr std::size_t kWorldEntryCount = 13;

enum class WclFault : std::uint8_t {
    None = 0,
    EntryCheckRejected,
    InvalidEntry,
    InvalidEntryMask,
    InvalidWorld,
    UnpreparedWorldSwitch,
    TriggerAddressMismatch,
    ReverseOrderViolation,
    StatusStackOverflow,
    StatusStackUnderflow,
    ConfigurationLocked,
};

struct WclResult {
    bool accepted{false};
    WclFault fault{WclFault::None};

    explicit constexpr operator bool() const noexcept { return accepted; }
    [[nodiscard]] constexpr bool isViolation() const noexcept {
        return !accepted;
    }

    static constexpr WclResult success() noexcept {
        return WclResult{true, WclFault::None};
    }

    static constexpr WclResult reject(WclFault reason) noexcept {
        return WclResult{false, reason};
    }
};

/**
 * One entry of STATUSTABLE. It records the world and the active entry that
 * existed immediately before the corresponding shadow-stack push.
 */
struct WclStatusRecord {
    World from_world{World::World0};
    std::uint8_t from_entry{0};
};

struct WorldEntry {
    Address address{0};
    bool check_enabled{false};
    bool configured{false};
};

/**
 * Hardware model of the WCL world-switch gate.
 *
 * WORLD_1 -> WORLD_0 is accepted only by an exact, enabled ENTRY address.
 * WORLD_0 -> WORLD_1 requires a matching WORLD_PREPARE write and execution
 * at the exact WORLD_TRIGGER_ADDR. Exits always restore the top
 * STATUSTABLE record; no public API can mutate that table directly.
 */
class WorldController {
public:
    explicit WorldController(World reset_world = World::World0) noexcept;

    [[nodiscard]] World currentWorld() const noexcept { return current_world_; }
    [[nodiscard]] std::size_t statusDepth() const noexcept { return status_depth_; }
    [[nodiscard]] std::size_t activeEntry() const noexcept { return active_entry_; }
    [[nodiscard]] WclFault lastFault() const noexcept { return last_fault_; }
    [[nodiscard]] bool worldUpdateLocked() const noexcept { return configuration_locked_; }
    [[nodiscard]] bool triggerConfigured() const noexcept { return trigger_configured_; }
    [[nodiscard]] Address triggerAddress() const noexcept { return trigger_address_; }
    [[nodiscard]] std::optional<World> preparedWorld() const noexcept;

    [[nodiscard]] WorldEntry entry(std::size_t entry_number) const noexcept;
    [[nodiscard]] std::uint16_t entryCheckMask() const noexcept;
    [[nodiscard]] std::optional<WclStatusRecord>
    statusRecord(std::size_t depth) const noexcept;

    /**
     * Program WCL_CORE_0_ENTRY_n_ADDR and its ENTRY_CHECK bit.
     * Entry numbers are one-based, in the inclusive range 1..13.
     */
    WclResult configureEntry(std::size_t entry_number, Address address,
                             bool check_enabled);

    /** Update the complete 13-bit ENTRY_CHECK bitmap. Bit 0 is ENTRY_1. */
    WclResult setEntryCheckMask(std::uint16_t mask);

    /** Program WORLD_TRIGGER_ADDR. */
    WclResult setTriggerAddress(Address address);

    /** Write the one-way WCL_CORE_0_WORLD_UPDATE lock bit. */
    WclResult lockWorldUpdate();

    /**
     * Enter WORLD_0 through an exact entry address. This also models nested
     * WORLD_0 interrupts: every accepted entry pushes STATUSTABLE.
     */
    WclResult enterWorld0(Address entry_address);

    /** Write WORLD_PREPARE with the world that must be restored next. */
    WclResult prepare(World target_world);

    /** Execute the instruction at WORLD_TRIGGER_ADDR and commit a prepared exit. */
    WclResult trigger(Address instruction_address);

    /**
     * Instruction-fetch gate. instruction_world is the world that owns the
     * fetched instruction page. A cross-world fetch is committed atomically
     * only if all WCL conditions hold.
     */
    WclResult fetch(Address instruction_address, World instruction_world);

    /** Hardware cold reset: clears the lock, entries, trigger and shadow stack. */
    void coldReset(World reset_world = World::World0) noexcept;

private:
    struct Slot {
        Address address{0};
        bool check_enabled{false};
        bool configured{false};
    };

    [[nodiscard]] std::size_t findEntry(Address address) const noexcept;
    [[nodiscard]] bool entryMaskIsValid(std::uint16_t mask) const noexcept;
    WclResult reject(WclFault fault) noexcept;
    WclResult pushAndEnter(std::size_t entry_index) noexcept;

    World current_world_{World::World0};
    World prepared_world_{World::World0};
    bool prepared_{false};
    Address trigger_address_{0};
    bool trigger_configured_{false};
    bool configuration_locked_{false};
    std::size_t active_entry_{0};
    std::size_t status_depth_{0};
    std::array<Slot, kWorldEntryCount> entries_{};
    std::array<WclStatusRecord, kWorldEntryCount> statustable_{};
    std::uint16_t entry_check_mask_{0};
    WclFault last_fault_{WclFault::None};
};

} // namespace esp_security
