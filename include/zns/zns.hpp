// SPDX-License-Identifier: MIT
//
// zns.hpp - Embeddable NVMe Zoned Namespace (ZNS) controller model.
//
// Zero external dependencies: the public surface only requires the C++17
// standard library. All operations are serialized internally and are safe
// to invoke concurrently from multiple host command submission threads.
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace zns {

// The seven NVMe ZNS zone states (TP 4053, figure "Zone State Machine").
enum class ZoneState : std::uint8_t {
    kEmpty = 0,
    kImplicitlyOpened,
    kExplicitlyOpened,
    kClosed,
    kFull,
    kReadOnly,
    kOffline,
};

// Command completion status. kSuccess is zero; every other value denotes a
// rejected command whose side effects must be fully rolled back.
enum class ZnsStatus : std::uint16_t {
    kSuccess = 0,
    kInvalidArgument,
    kInvalidLba,
    kInvalidSize,
    kUnalignedWrite,
    kBoundaryError,           // access crosses SLBA + ZCAP
    kZoneIsFull,
    kZoneIsReadOnly,
    kZoneIsOffline,
    kZoneNotWritable,
    kTooManyOpenZones,        // MOR exhausted, no implicit victim available
    kTooManyActiveZones,      // MAR exhausted
    kOpenRejected,
    kCloseRejected,
    kFinishRejected,
    kResetRejected,
    kAppendTooLarge,          // Zone Append exceeds ZASL
    kZrwaNotEnabled,
    kZrwaAlreadyEnabled,
    kZrwaSizeInvalid,
    kZrwaOutOfWindow,
    kNoMemory,
    kInternalError,
};

// Static geometry of a single zone.
//
// zone_size (ZSZE) is the LBA span of the zone. capacity (ZCAP) is the
// number of writable LBAs starting at start_lba. The region
// [start_lba + capacity, start_lba + zone_size) exists in the address map
// but can never be written.
struct ZoneConfig {
    std::uint64_t start_lba = 0;
    std::uint64_t zone_size = 0;  // ZSZE
    std::uint64_t capacity = 0;   // ZCAP, must be <= zone_size
};

// Controller-wide identify limits. A zero quota field means "unlimited",
// matching the convention used by the MAR/MOR identify fields.
struct ControllerConfig {
    std::uint32_t max_active_resources = 0;       // MAR, 0 = unlimited
    std::uint32_t max_open_resources = 0;         // MOR, 0 = unlimited
    std::uint32_t max_zone_append_size_lbas = 0;  // ZASL, 0 = unlimited
};

// Read-only snapshot of a zone, returned by getZoneInfo().
struct ZoneInfo {
    std::uint64_t start_lba = 0;
    std::uint64_t write_pointer = 0;
    std::uint64_t zone_size = 0;
    std::uint64_t capacity = 0;
    ZoneState state = ZoneState::kEmpty;
    bool zrwa_active = false;
    std::uint64_t zrwa_window_lbas = 0;
};

class ZnsController {
public:
    explicit ZnsController(ControllerConfig config);
    ~ZnsController();

    ZnsController(const ZnsController&) = delete;
    ZnsController& operator=(const ZnsController&) = delete;

    // Registers a contiguous zone. Zones must be added in ascending LBA
    // order and must be tightly packed: start_lba must equal the previous
    // zone's start_lba + zone_size.
    ZnsStatus addZone(const ZoneConfig& zone_config);

    // ---- Data path commands -------------------------------------------------

    // Sequential Write: num_lbas LBAs starting at slba, which must equal the
    // zone write pointer. Implicitly opens EMPTY/CLOSED zones subject to
    // MAR/MOR (with the spec-mandated implicit-zone eviction).
    ZnsStatus write(std::uint64_t slba, std::uint64_t num_lbas);

    // Zone Append: appends num_lbas to the zone whose starting LBA is slba.
    // The controller atomically picks the starting LBA (the current write
    // pointer) and reports it through actual_lba. Rejected when num_lbas
    // exceeds ZASL or when the append would cross SLBA + ZCAP.
    ZnsStatus zoneAppend(std::uint64_t slba,
                         std::uint64_t num_lbas,
                         std::uint64_t& actual_lba);

    // ---- Zone management commands ------------------------------------------

    // Explicit Open Zone. EMPTY/CLOSED zones become EXPLICITLY_OPENED; an
    // MOR shortage triggers implicit-zone eviction, never explicit closure.
    ZnsStatus openZone(std::uint64_t slba);

    // Close Zone. Only IMPLICITLY_OPENED/EXPLICITLY_OPENED zones may be
    // closed. A zone with an active ZRWA must be flushed first.
    ZnsStatus closeZone(std::uint64_t slba);

    // Reset one zone to EMPTY. READ_ONLY/OFFLINE zones cannot be reset.
    ZnsStatus resetZone(std::uint64_t slba);

    // Zone Reset with SelectAll: every zone except READ_ONLY/OFFLINE ones is
    // reset. The number of reset zones is reported when reset_count != null.
    ZnsStatus resetAllZones(std::uint64_t* reset_count = nullptr);

    // Zone Finish: advances the write pointer to SLBA + ZCAP and moves the
    // zone to FULL, releasing both quotas.
    ZnsStatus finishZone(std::uint64_t slba);

    // Administrative state overrides used by firmware/simulator error
    // injection. Both release MOR/MAR quotas and terminate any ZRWA.
    ZnsStatus setReadOnly(std::uint64_t slba);
    ZnsStatus setOffline(std::uint64_t slba);

    // ---- Zone Random Write Area (ZRWA) -------------------------------------

    // Creates a ZRWA window of window_lbas starting at the current write
    // pointer. An EMPTY/CLOSED zone is implicitly opened first. The window
    // must not extend past SLBA + ZCAP.
    ZnsStatus enableZrwa(std::uint64_t slba, std::uint64_t window_lbas);

    // Random write of num_lbas at absolute lba inside the active ZRWA
    // window. Never advances the zone write pointer by itself.
    ZnsStatus writeZrwa(std::uint64_t lba, std::uint64_t num_lbas);

    // ZRWA Flush: commits all dirty window blocks and advances the write
    // pointer just past the highest flushed LBA. Filling ZCAP transitions
    // the zone to FULL and terminates the ZRWA.
    ZnsStatus flushZrwa(std::uint64_t slba);

    // ---- Introspection ------------------------------------------------------

    bool getZoneInfo(std::uint64_t slba, ZoneInfo& out) const;
    std::size_t zoneCount() const;
    std::uint32_t openCount() const;
    std::uint32_t activeCount() const;

    static const char* statusString(ZnsStatus status) noexcept;
    static const char* stateString(ZoneState state) noexcept;

private:
    struct Zone;

    std::size_t findZoneIndexLocked(std::uint64_t lba) const;
    Zone* findZoneByStartLocked(std::uint64_t slba);
    const Zone* findZoneByStartLocked(std::uint64_t slba) const;
    void transitionLocked(Zone& zone, ZoneState target);
    ZnsStatus ensureOpenForWriteLocked(Zone& zone);
    void applySequentialBytesLocked(Zone& zone, std::uint64_t num_lbas);
    void terminateZrwaLocked(Zone& zone) noexcept;

    static bool isOpenState(ZoneState state) noexcept;
    static bool isActiveState(ZoneState state) noexcept;

    ControllerConfig config_;
    std::vector<Zone> zones_;
    std::uint32_t open_count_ = 0;
    std::uint32_t active_count_ = 0;
    mutable std::mutex mutex_;
};

}  // namespace zns
