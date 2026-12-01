#ifndef GIC_ITS_GICV3_ITS_HPP
#define GIC_ITS_GICV3_ITS_HPP

// Embeddable, zero-dependency C++17 model of an ARM GICv3 ITS plus the
// per-Redistributor LPI configuration/pending state.
//
// The 32-byte command layout follows the ARM GIC architecture specification
// (IHI 0069) and the Linux/QEMU ITS encoders. All multi-byte fields are
// little-endian. The model owns the command ring backing memory, the Device
// Table, the Interrupt Translation Table (ITT), the Collection Table and one
// LPI configuration/pending table pair per Redistributor.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

namespace gic_its {

inline constexpr std::uint32_t kLpiMinIntid = 8192U;
inline constexpr std::uint32_t kItsCommandBytes = 32U;
inline constexpr std::size_t kDefaultQueueBytes = 4096U;
inline constexpr std::uint32_t kDefaultIdBits = 16U;
inline constexpr std::uint32_t kDefaultLpiCount = 4096U;
inline constexpr std::uint32_t kInvalidRedistributor = 0xFFFFFFFFU;

inline constexpr std::uint64_t kIttAddressFieldMask =
    (std::uint64_t{1} << 52) - std::uint64_t{1};

using CommandBytes = std::array<std::uint8_t, kItsCommandBytes>;

// Little-endian load/store helpers for the wire format.
inline std::uint16_t le_load16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(p[0]) |
        (static_cast<std::uint16_t>(p[1]) << 8));
}

inline std::uint32_t le_load32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(
        static_cast<std::uint32_t>(p[0]) |
        (static_cast<std::uint32_t>(p[1]) << 8) |
        (static_cast<std::uint32_t>(p[2]) << 16) |
        (static_cast<std::uint32_t>(p[3]) << 24));
}

inline std::uint64_t le_load64(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint64_t>(p[0]) << 0) |
           (static_cast<std::uint64_t>(p[1]) << 8) |
           (static_cast<std::uint64_t>(p[2]) << 16) |
           (static_cast<std::uint64_t>(p[3]) << 24) |
           (static_cast<std::uint64_t>(p[4]) << 32) |
           (static_cast<std::uint64_t>(p[5]) << 40) |
           (static_cast<std::uint64_t>(p[6]) << 48) |
           (static_cast<std::uint64_t>(p[7]) << 56);
}

inline void le_store16(std::uint8_t* p, std::uint16_t value) noexcept {
    p[0] = static_cast<std::uint8_t>(value & 0xFFU);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

inline void le_store32(std::uint8_t* p, std::uint32_t value) noexcept {
    p[0] = static_cast<std::uint8_t>(value & 0xFFU);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    p[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

inline void le_store64(std::uint8_t* p, std::uint64_t value) noexcept {
    p[0] = static_cast<std::uint8_t>(value & 0xFFU);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    p[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
    p[4] = static_cast<std::uint8_t>((value >> 32) & 0xFFU);
    p[5] = static_cast<std::uint8_t>((value >> 40) & 0xFFU);
    p[6] = static_cast<std::uint8_t>((value >> 48) & 0xFFU);
    p[7] = static_cast<std::uint8_t>((value >> 56) & 0xFFU);
}

// ITS command opcodes (GIC architecture specification).
enum class CmdOpcode : std::uint8_t {
    MovI = 0x01U,
    MovAll = 0x02U,
    Discard = 0x03U,
    Clear = 0x04U,
    Sync = 0x05U,
    MapD = 0x08U,
    MapC = 0x09U,
    MapTi = 0x0AU,
    MapApi = 0x0BU,
    MapV = 0x0CU,
    InvDb = 0x0DU,
    InvAll = 0x0EU,
    Inv = 0x0FU,
};

// LPI configuration byte layout (one byte per LPI in the PROPBASER table):
//   bit 0     : LPI enable
//   bits [7:2]: GIC priority (smaller value means higher priority)
inline constexpr std::uint8_t kLpiConfigEnableBit = 0x01U;
inline constexpr std::uint8_t kLpiConfigPriorityMask = 0xFCU;

inline std::uint8_t make_lpi_config(bool enabled, std::uint8_t priority) noexcept {
    return static_cast<std::uint8_t>(
        (static_cast<unsigned>(priority) & kLpiConfigPriorityMask) |
        (enabled ? static_cast<unsigned>(kLpiConfigEnableBit) : 0U));
}

inline bool lpi_config_enabled(std::uint8_t config_byte) noexcept {
    return (config_byte & kLpiConfigEnableBit) != 0U;
}

inline std::uint8_t lpi_config_priority(std::uint8_t config_byte) noexcept {
    return static_cast<std::uint8_t>(config_byte & kLpiConfigPriorityMask);
}

// Counters for every consumed command, rejection and doorbell outcome.
// Rejected/illegal events are silently dropped; `errors` is the total number
// of such drops while the per-field counters identify the reason.
struct ItsCounters {
    std::uint64_t commands_consumed = 0;
    std::uint64_t unknown_opcode = 0;
    std::uint64_t queue_full = 0;

    std::uint64_t mapd_mapped = 0;
    std::uint64_t mapd_unmapped = 0;
    std::uint64_t mapd_invalid = 0;

    std::uint64_t mapc_mapped = 0;
    std::uint64_t mapc_unmapped = 0;
    std::uint64_t mapc_bad_target = 0;
    std::uint64_t mapc_invalid = 0;

    std::uint64_t mapti_mapped = 0;
    std::uint64_t mapti_bad_device = 0;
    std::uint64_t mapti_bad_event = 0;
    std::uint64_t mapti_bad_intid = 0;
    std::uint64_t mapti_bad_idbits = 0;
    std::uint64_t mapti_bad_collection = 0;
    std::uint64_t mapti_bad_rd_range = 0;

    std::uint64_t movi_ok = 0;
    std::uint64_t movi_missing = 0;
    std::uint64_t movi_bad_collection = 0;

    std::uint64_t movall_ok = 0;
    std::uint64_t movall_entries_moved = 0;
    std::uint64_t movall_bad_collection = 0;

    std::uint64_t discard_ok = 0;
    std::uint64_t discard_missing = 0;
    std::uint64_t clear_ok = 0;
    std::uint64_t clear_missing = 0;

    std::uint64_t inv_ok = 0;
    std::uint64_t inv_missing = 0;
    std::uint64_t invall_ok = 0;
    std::uint64_t invall_bad_collection = 0;
    std::uint64_t sync_count = 0;
    std::uint64_t known_ignored = 0;

    std::uint64_t msi_delivered = 0;
    std::uint64_t msi_bad_device = 0;
    std::uint64_t msi_event_out_of_range = 0;
    std::uint64_t msi_no_translation = 0;
    std::uint64_t msi_bad_collection = 0;
    std::uint64_t msi_bad_redistributor = 0;

    std::uint64_t errors = 0;
};

struct DeviceTableEntry {
    bool valid = false;
    std::uint32_t device_id = 0;
    std::uint64_t itt_base = 0;
    // MAPD `Size` field: EventID uses (size_field + 1) bits.
    std::uint8_t size_field = 0;

    std::uint32_t event_id_limit() const noexcept {
        return static_cast<std::uint32_t>(
            std::uint32_t{1} << (static_cast<unsigned>(size_field) + 1U));
    }
};

struct IttEntry {
    bool valid = false;
    std::uint32_t device_id = 0;
    std::uint32_t event_id = 0;
    std::uint32_t intid = 0;
    std::uint16_t icid = 0;
};

struct CollectionEntry {
    bool valid = false;
    std::uint16_t icid = 0;
    // MAPC Target field: physical base address of the target Redistributor.
    std::uint64_t target_base = 0;
    std::uint32_t rd_index = 0;
};

enum class MsiStatus : std::uint8_t {
    Delivered,
    InvalidDevice,
    EventOutOfRange,
    NoTranslation,
    InvalidCollection,
    InvalidRedistributor,
};

struct MsiResult {
    MsiStatus status = MsiStatus::InvalidDevice;
    std::uint32_t intid = 0;
    std::uint16_t icid = 0;
    std::uint32_t rd_index = 0;

    bool delivered() const noexcept {
        return status == MsiStatus::Delivered;
    }
};

// One GICv3 Redistributor: PROPBASER configuration table + cached view and
// PENDBASER pending bitmap. Table index for LPI `intid` is `intid - 8192`.
class Redistributor {
public:
    Redistributor(std::uint32_t index, std::uint64_t gicr_base,
                  std::uint32_t lpi_count)
        : index_(index),
          gicr_base_(gicr_base),
          lpi_count_(lpi_count),
          config_mem_(static_cast<std::size_t>(lpi_count), std::uint8_t{0}),
          config_cache_(static_cast<std::size_t>(lpi_count), std::uint8_t{0}),
          cache_valid_(static_cast<std::size_t>(lpi_count), std::uint8_t{0}),
          pending_bits_((static_cast<std::size_t>(lpi_count) + 7U) / 8U,
                        std::uint8_t{0}) {}

    std::uint32_t index() const noexcept { return index_; }
    std::uint64_t gicr_base() const noexcept { return gicr_base_; }
    std::uint32_t lpi_count() const noexcept { return lpi_count_; }

    std::uint64_t propbaser() const noexcept { return propbaser_; }
    void set_propbaser(std::uint64_t value) noexcept { propbaser_ = value; }
    std::uint64_t pendbaser() const noexcept { return pendbaser_; }
    void set_pendbaser(std::uint64_t value) noexcept { pendbaser_ = value; }

    // GICR_CTLR.EnableLPIs
    bool enable_lpis() const noexcept { return enable_lpis_; }
    void set_enable_lpis(bool enabled) noexcept { enable_lpis_ = enabled; }

    // Current PE running priority (GIC priority scale, smaller = higher).
    std::uint8_t running_priority() const noexcept { return running_priority_; }
    void set_running_priority(std::uint8_t priority) noexcept {
        running_priority_ = priority;
    }

    // Direct write to the PROPBASER-backed configuration memory. The cached
    // copy is intentionally not updated: an INV/INVALL is required to observe
    // the change, matching hardware cache behaviour.
    void write_config(std::uint32_t intid, std::uint8_t value) noexcept {
        std::size_t index = config_index(intid);
        if (index != kInvalidIndex) {
            config_mem_[index] = value;
        }
    }

    std::uint8_t read_config_memory(std::uint32_t intid) const noexcept {
        std::size_t index = config_index(intid);
        return index == kInvalidIndex ? std::uint8_t{0} : config_mem_[index];
    }

    // Returns the cached configuration byte, loading it from memory on miss.
    std::uint8_t cached_config(std::uint32_t intid) noexcept {
        std::size_t index = config_index(intid);
        if (index == kInvalidIndex) {
            return std::uint8_t{0};
        }
        if (cache_valid_[index] == 0U) {
            config_cache_[index] = config_mem_[index];
            cache_valid_[index] = 1U;
        }
        return config_cache_[index];
    }

    // ITS INV invalidates one LPI configuration cache entry.
    void invalidate_config(std::uint32_t intid) noexcept {
        std::size_t index = config_index(intid);
        if (index != kInvalidIndex) {
            cache_valid_[index] = 0U;
        }
    }

    // ITS INVALL invalidates the whole LPI configuration cache.
    void invalidate_all_config() noexcept {
        for (std::uint8_t& valid : cache_valid_) {
            valid = 0U;
        }
    }

    // PENDBASER pending bitmap operations.
    bool set_pending(std::uint32_t intid) noexcept {
        std::size_t index = config_index(intid);
        if (index == kInvalidIndex) {
            return false;
        }
        pending_bits_[index >> 3] = static_cast<std::uint8_t>(
            pending_bits_[index >> 3] |
            static_cast<std::uint8_t>(std::uint32_t{1} << (index & 7U)));
        return true;
    }

    bool clear_pending(std::uint32_t intid) noexcept {
        std::size_t index = config_index(intid);
        if (index == kInvalidIndex) {
            return false;
        }
        pending_bits_[index >> 3] = static_cast<std::uint8_t>(
            pending_bits_[index >> 3] &
            static_cast<std::uint8_t>(
                ~(std::uint32_t{1} << (index & 7U)) & 0xFFU));
        return true;
    }

    bool is_pending(std::uint32_t intid) const noexcept {
        std::size_t index = config_index(intid);
        if (index == kInvalidIndex) {
            return false;
        }
        return (pending_bits_[index >> 3] &
                static_cast<std::uint8_t>(std::uint32_t{1} << (index & 7U))) != 0U;
    }

    std::uint32_t pending_count() const noexcept {
        std::uint32_t count = 0;
        for (std::uint32_t intid = kLpiMinIntid;
             intid < kLpiMinIntid + lpi_count_; ++intid) {
            if (is_pending(intid)) {
                ++count;
            }
        }
        return count;
    }

    // Arbitration/ACK: returns the highest-priority pending LPI that is
    // enabled in the cached configuration, has priority strictly higher than
    // the current running priority, and only when GICR_CTLR.EnableLPIs is set.
    // The winning pending bit is cleared. Ties resolve to the lowest INTID.
    std::optional<std::uint32_t> ack_highest_lpi() noexcept {
        if (!enable_lpis_) {
            return std::nullopt;
        }

        bool found = false;
        std::uint32_t best_intid = 0;
        std::uint8_t best_priority = 0;

        for (std::uint32_t offset = 0; offset < lpi_count_; ++offset) {
            std::uint32_t intid = kLpiMinIntid + offset;
            if (!is_pending(intid)) {
                continue;
            }
            std::uint8_t config_byte = cached_config(intid);
            if (!lpi_config_enabled(config_byte)) {
                continue;
            }
            std::uint8_t priority = lpi_config_priority(config_byte);
            if (priority >= running_priority_) {
                continue;
            }
            if (!found || priority < best_priority) {
                found = true;
                best_intid = intid;
                best_priority = priority;
            }
        }

        if (!found) {
            return std::nullopt;
        }
        clear_pending(best_intid);
        ++ack_count_;
        return best_intid;
    }

    std::uint64_t ack_count() const noexcept { return ack_count_; }

private:
    static constexpr std::size_t kInvalidIndex =
        static_cast<std::size_t>(-1);

    std::size_t config_index(std::uint32_t intid) const noexcept {
        if (intid < kLpiMinIntid) {
            return kInvalidIndex;
        }
        std::uint32_t offset = intid - kLpiMinIntid;
        if (offset >= lpi_count_) {
            return kInvalidIndex;
        }
        return static_cast<std::size_t>(offset);
    }

    std::uint32_t index_;
    std::uint64_t gicr_base_;
    std::uint32_t lpi_count_;
    std::uint64_t propbaser_ = 0;
    std::uint64_t pendbaser_ = 0;
    bool enable_lpis_ = false;
    std::uint8_t running_priority_ = 0xFFU;
    std::vector<std::uint8_t> config_mem_;
    std::vector<std::uint8_t> config_cache_;
    std::vector<std::uint8_t> cache_valid_;
    std::vector<std::uint8_t> pending_bits_;
    std::uint64_t ack_count_ = 0;
};

// Command builders for the canonical 32-byte little-endian wire encoding.
inline CommandBytes make_sync_command() {
    CommandBytes cmd{};
    cmd[0] = static_cast<std::uint8_t>(CmdOpcode::Sync);
    return cmd;
}

inline CommandBytes make_mapd_command(std::uint32_t device_id,
                                      std::uint64_t itt_base,
                                      std::uint8_t size_field) {
    CommandBytes cmd{};
    cmd[0] = static_cast<std::uint8_t>(CmdOpcode::MapD);
    le_store32(cmd.data() + 8, device_id);
    std::uint64_t itt_field = (itt_base >> 12) & kIttAddressFieldMask;
    std::uint64_t word2 =
        itt_field |
        (static_cast<std::uint64_t>(size_field & 0x0FU) << 60);
    le_store64(cmd.data() + 16, word2);
    return cmd;
}

inline CommandBytes make_mapd_unmap_command(std::uint32_t device_id) {
    return make_mapd_command(device_id, 0, 0);
}

inline CommandBytes make_mapc_command(std::uint16_t icid,
                                      std::uint64_t redistributor_base) {
    CommandBytes cmd{};
    cmd[0] = static_cast<std::uint8_t>(CmdOpcode::MapC);
    le_store16(cmd.data() + 8, icid);
    le_store64(cmd.data() + 16, redistributor_base);
    return cmd;
}

inline CommandBytes make_mapc_unmap_command(std::uint16_t icid) {
    return make_mapc_command(icid, 0);
}

inline CommandBytes make_mapti_command(std::uint32_t device_id,
                                       std::uint32_t event_id,
                                       std::uint32_t intid,
                                       std::uint16_t icid) {
    CommandBytes cmd{};
    cmd[0] = static_cast<std::uint8_t>(CmdOpcode::MapTi);
    le_store32(cmd.data() + 8, device_id);
    le_store32(cmd.data() + 16, event_id);
    le_store32(cmd.data() + 20, intid);
    le_store16(cmd.data() + 24, icid);
    return cmd;
}

// MAPI: pINTID is implicitly equal to EventID.
inline CommandBytes make_mapi_command(std::uint32_t device_id,
                                       std::uint32_t event_id,
                                       std::uint16_t icid) {
    CommandBytes cmd{};
    cmd[0] = static_cast<std::uint8_t>(CmdOpcode::MapApi);
    le_store32(cmd.data() + 8, device_id);
    le_store32(cmd.data() + 16, event_id);
    le_store16(cmd.data() + 24, icid);
    return cmd;
}

inline CommandBytes make_movi_command(std::uint32_t device_id,
                                       std::uint32_t event_id,
                                       std::uint16_t new_icid) {
    CommandBytes cmd{};
    cmd[0] = static_cast<std::uint8_t>(CmdOpcode::MovI);
    le_store32(cmd.data() + 8, device_id);
    le_store32(cmd.data() + 16, event_id);
    le_store16(cmd.data() + 20, new_icid);
    return cmd;
}

inline CommandBytes make_movall_command(std::uint16_t source_icid,
                                       std::uint16_t destination_icid) {
    CommandBytes cmd{};
    cmd[0] = static_cast<std::uint8_t>(CmdOpcode::MovAll);
    le_store16(cmd.data() + 8, source_icid);
    le_store16(cmd.data() + 16, destination_icid);
    return cmd;
}

inline CommandBytes make_discard_command(std::uint32_t device_id,
                                          std::uint32_t event_id) {
    CommandBytes cmd{};
    cmd[0] = static_cast<std::uint8_t>(CmdOpcode::Discard);
    le_store32(cmd.data() + 8, device_id);
    le_store32(cmd.data() + 16, event_id);
    return cmd;
}

inline CommandBytes make_clear_command(std::uint32_t device_id,
                                        std::uint32_t event_id) {
    CommandBytes cmd{};
    cmd[0] = static_cast<std::uint8_t>(CmdOpcode::Clear);
    le_store32(cmd.data() + 8, device_id);
    le_store32(cmd.data() + 16, event_id);
    return cmd;
}

inline CommandBytes make_inv_command(std::uint32_t device_id,
                                     std::uint32_t event_id) {
    CommandBytes cmd{};
    cmd[0] = static_cast<std::uint8_t>(CmdOpcode::Inv);
    le_store32(cmd.data() + 8, device_id);
    le_store32(cmd.data() + 16, event_id);
    return cmd;
}

inline CommandBytes make_invall_command(std::uint16_t icid) {
    CommandBytes cmd{};
    cmd[0] = static_cast<std::uint8_t>(CmdOpcode::InvAll);
    le_store16(cmd.data() + 8, icid);
    return cmd;
}

// Test/debug helper: build a command whose opcode byte is arbitrary.
inline CommandBytes make_raw_opcode_command(std::uint8_t opcode) {
    CommandBytes cmd{};
    cmd[0] = opcode;
    return cmd;
}

const char* gic_its_version() noexcept;

class GicIts {
public:
    explicit GicIts(std::size_t queue_bytes = kDefaultQueueBytes,
                     std::uint32_t id_bits = kDefaultIdBits)
        : id_bits_(id_bits == 0U ? kDefaultIdBits : id_bits),
          queue_(normalize_queue_bytes(queue_bytes), std::uint8_t{0}) {}

    GicIts(const GicIts&) = delete;
    GicIts& operator=(const GicIts&) = delete;

    std::uint32_t add_redistributor(
        std::uint64_t gicr_base,
        std::uint32_t lpi_count = kDefaultLpiCount) {
        std::uint32_t index = static_cast<std::uint32_t>(redistributors_.size());
        redistributors_.emplace_back(
            index, gicr_base,
            lpi_count == 0U ? kDefaultLpiCount : lpi_count);
        return index;
    }

    Redistributor& redistributor(std::uint32_t index) {
        return redistributors_[static_cast<std::size_t>(index)];
    }

    const Redistributor& redistributor(std::uint32_t index) const {
        return redistributors_[static_cast<std::size_t>(index)];
    }

    std::uint32_t redistributor_count() const noexcept {
        return static_cast<std::uint32_t>(redistributors_.size());
    }

    // GITS_CBASER / GITS_CREADR / GITS_CWRITER register shadow state.
    void write_cbaser(std::uint64_t value) noexcept {
        cbaser_ = value;
        creadr_ = 0;
        cwriter_ = 0;
    }
    std::uint64_t read_cbaser() const noexcept { return cbaser_; }

    void write_creadr(std::uint64_t value) noexcept {
        creadr_ = value % queue_.size();
    }
    std::uint64_t read_creadr() const noexcept { return creadr_; }

    void write_cwriter(std::uint64_t value) noexcept {
        cwriter_ = value % queue_.size();
    }
    std::uint64_t read_cwriter() const noexcept { return cwriter_; }

    std::size_t queue_size_bytes() const noexcept { return queue_.size(); }
    std::vector<std::uint8_t>& queue_memory() noexcept { return queue_; }
    const std::vector<std::uint8_t>& queue_memory() const noexcept {
        return queue_;
    }

    std::uint32_t id_bits() const noexcept { return id_bits_; }
    const ItsCounters& counters() const noexcept { return counters_; }
    void reset_counters() noexcept { counters_ = ItsCounters{}; }

    const DeviceTableEntry* find_device(std::uint32_t device_id) const {
        auto it = devices_.find(device_id);
        if (it == devices_.end() || !it->second.valid) {
            return nullptr;
        }
        return &it->second;
    }

    bool find_itte(std::uint32_t device_id, std::uint32_t event_id,
                   IttEntry& out) const {
        auto it = itte_.find(make_table_key(device_id, event_id));
        if (it == itte_.end() || !it->second.valid) {
            return false;
        }
        out = it->second;
        return true;
    }

    const CollectionEntry* find_collection(std::uint16_t icid) const {
        auto it = collections_.find(static_cast<std::uint32_t>(icid));
        if (it == collections_.end() || !it->second.valid) {
            return nullptr;
        }
        return &it->second;
    }

    // Append one 32-byte command to the ring at GITS_CWRITER and advance the
    // writer offset. Returns false (and counts queue_full) when the ring has
    // no free slot; the command is then dropped.
    bool enqueue(const CommandBytes& command) {
        std::uint64_t next_writer =
            (cwriter_ + static_cast<std::uint64_t>(kItsCommandBytes)) %
            static_cast<std::uint64_t>(queue_.size());
        if (next_writer == creadr_) {
            ++counters_.queue_full;
            ++counters_.errors;
            return false;
        }
        std::size_t writer = static_cast<std::size_t>(cwriter_);
        for (std::size_t offset = 0; offset < kItsCommandBytes; ++offset) {
            queue_[(writer + offset) % queue_.size()] = command[offset];
        }
        cwriter_ = next_writer;
        return true;
    }

    // Consume commands in strict FIFO order from GITS_CREADR up to
    // GITS_CWRITER, decoding each 32-byte little-endian entry. Returns the
    // number of commands consumed.
    std::size_t process_queue() {
        std::size_t consumed = 0;
        while (creadr_ != cwriter_) {
            CommandBytes command{};
            std::size_t reader = static_cast<std::size_t>(creadr_);
            for (std::size_t offset = 0; offset < kItsCommandBytes; ++offset) {
                command[offset] =
                    queue_[(reader + offset) % queue_.size()];
            }
            creadr_ =
                (creadr_ + static_cast<std::uint64_t>(kItsCommandBytes)) %
                static_cast<std::uint64_t>(queue_.size());
            dispatch(command);
            ++consumed;
        }
        return consumed;
    }

    // Decode and execute a single command directly (used by tests and by
    // embedders that feed commands without a backing ring).
    void dispatch(const CommandBytes& command) {
        ++counters_.commands_consumed;
        switch (static_cast<CmdOpcode>(command[0])) {
            case CmdOpcode::MapD:
                handle_mapd(command);
                break;
            case CmdOpcode::MapC:
                handle_mapc(command);
                break;
            case CmdOpcode::MapTi:
                handle_mapti(command, false);
                break;
            case CmdOpcode::MapApi:
                handle_mapti(command, true);
                break;
            case CmdOpcode::MovI:
                handle_movi(command);
                break;
            case CmdOpcode::MovAll:
                handle_movall(command);
                break;
            case CmdOpcode::Discard:
                handle_discard(command);
                break;
            case CmdOpcode::Clear:
                handle_clear(command);
                break;
            case CmdOpcode::Inv:
                handle_inv(command);
                break;
            case CmdOpcode::InvAll:
                handle_invall(command);
                break;
            case CmdOpcode::Sync:
                ++counters_.sync_count;
                break;
            case CmdOpcode::MapV:
            case CmdOpcode::InvDb:
                // GICv4 virtual mappings / device-table invalidation have no
                // architectural state in this GICv3 LPI model; accept and
                // account for them instead of treating them as illegal.
                ++counters_.known_ignored;
                break;
            default:
                ++counters_.unknown_opcode;
                ++counters_.errors;
                break;
        }
    }

    // Convenience: enqueue one command and drain the ring immediately.
    bool send(const CommandBytes& command) {
        if (!enqueue(command)) {
            return false;
        }
        process_queue();
        return true;
    }

    // PCIe MSI-X doorbell translation for GITS_TRANSLATER writes. The checks
    // are performed in architectural order; on success the target
    // Redistributor PENDBASER bit for the LPI is set.
    MsiResult translate_msi(std::uint32_t device_id,
                            std::uint32_t event_id) {
        MsiResult result;

        const DeviceTableEntry* device = find_device(device_id);
        if (device == nullptr) {
            ++counters_.msi_bad_device;
            ++counters_.errors;
            result.status = MsiStatus::InvalidDevice;
            return result;
        }

        if (static_cast<std::uint64_t>(event_id) >=
            static_cast<std::uint64_t>(device->event_id_limit())) {
            ++counters_.msi_event_out_of_range;
            ++counters_.errors;
            result.status = MsiStatus::EventOutOfRange;
            return result;
        }

        IttEntry translation;
        if (!find_itte(device_id, event_id, translation)) {
            ++counters_.msi_no_translation;
            ++counters_.errors;
            result.status = MsiStatus::NoTranslation;
            return result;
        }

        CollectionEntry collection;
        const CollectionEntry* collection_ptr =
            find_collection(translation.icid);
        if (collection_ptr == nullptr ||
            collection_ptr->rd_index >= redistributors_.size()) {
            ++counters_.msi_bad_collection;
            ++counters_.errors;
            result.status = MsiStatus::InvalidCollection;
            return result;
        }
        collection = *collection_ptr;

        Redistributor& target = redistributor(collection.rd_index);
        if (!target.set_pending(translation.intid)) {
            ++counters_.msi_bad_redistributor;
            ++counters_.errors;
            result.status = MsiStatus::InvalidRedistributor;
            return result;
        }

        ++counters_.msi_delivered;
        result.status = MsiStatus::Delivered;
        result.intid = translation.intid;
        result.icid = translation.icid;
        result.rd_index = collection.rd_index;
        return result;
    }

private:
    enum class InstallError : std::uint8_t {
        Ok,
        NoDevice,
        BadEvent,
        BadIntidMin,
        BadIdBits,
        NoCollection,
        BadRdRange,
    };

    static std::size_t normalize_queue_bytes(std::size_t requested) noexcept {
        std::size_t size = requested;
        if (size < static_cast<std::size_t>(kItsCommandBytes) * 2U) {
            size = static_cast<std::size_t>(kItsCommandBytes) * 2U;
        }
        size = ((size + static_cast<std::size_t>(kItsCommandBytes) - 1U) /
                static_cast<std::size_t>(kItsCommandBytes)) *
               static_cast<std::size_t>(kItsCommandBytes);
        return size;
    }

    static std::uint64_t make_table_key(std::uint32_t device_id,
                                        std::uint32_t event_id) noexcept {
        return (static_cast<std::uint64_t>(device_id) << 32) |
               static_cast<std::uint64_t>(event_id);
    }

    std::uint32_t find_redistributor_by_base(std::uint64_t base) const {
        for (std::uint32_t index = 0; index < redistributors_.size();
             ++index) {
            if (redistributors_[static_cast<std::size_t>(index)].gicr_base() ==
                base) {
                return index;
            }
        }
        return kInvalidRedistributor;
    }

    Redistributor* resolve_redistributor(std::uint16_t icid) {
        auto it = collections_.find(static_cast<std::uint32_t>(icid));
        if (it == collections_.end() || !it->second.valid) {
            return nullptr;
        }
        if (it->second.rd_index >= redistributors_.size()) {
            return nullptr;
        }
        return &redistributors_[static_cast<std::size_t>(it->second.rd_index)];
    }

    void erase_device_translations(std::uint32_t device_id) {
        for (auto it = itte_.begin(); it != itte_.end();) {
            if (it->second.device_id == device_id) {
                it = itte_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void migrate_pending_bit(std::uint32_t intid, Redistributor& old_rd,
                             Redistributor& new_rd) noexcept {
        if (old_rd.is_pending(intid)) {
            old_rd.clear_pending(intid);
            new_rd.set_pending(intid);
        }
    }

    InstallError install_translation(std::uint32_t device_id,
                                     std::uint32_t event_id,
                                     std::uint32_t intid,
                                     std::uint16_t icid) {
        auto device_it = devices_.find(device_id);
        if (device_it == devices_.end() || !device_it->second.valid) {
            return InstallError::NoDevice;
        }
        const DeviceTableEntry& device = device_it->second;

        if (static_cast<std::uint64_t>(event_id) >=
            static_cast<std::uint64_t>(device.event_id_limit())) {
            return InstallError::BadEvent;
        }
        if (intid < kLpiMinIntid) {
            return InstallError::BadIntidMin;
        }
        if (static_cast<std::uint64_t>(intid) >=
            (std::uint64_t{1} << id_bits_)) {
            return InstallError::BadIdBits;
        }

        auto collection_it =
            collections_.find(static_cast<std::uint32_t>(icid));
        if (collection_it == collections_.end() ||
            !collection_it->second.valid) {
            return InstallError::NoCollection;
        }
        const CollectionEntry& collection = collection_it->second;
        if (collection.rd_index >= redistributors_.size()) {
            return InstallError::BadRdRange;
        }
        const Redistributor& rd =
            redistributors_[static_cast<std::size_t>(collection.rd_index)];
        std::uint32_t offset = intid - kLpiMinIntid;
        if (offset >= rd.lpi_count()) {
            return InstallError::BadRdRange;
        }

        IttEntry entry{};
        entry.valid = true;
        entry.device_id = device_id;
        entry.event_id = event_id;
        entry.intid = intid;
        entry.icid = icid;
        itte_[make_table_key(device_id, event_id)] = entry;
        return InstallError::Ok;
    }

    void account_install_failure(InstallError error) {
        ++counters_.errors;
        switch (error) {
            case InstallError::NoDevice:
                ++counters_.mapti_bad_device;
                break;
            case InstallError::BadEvent:
                ++counters_.mapti_bad_event;
                break;
            case InstallError::BadIntidMin:
                ++counters_.mapti_bad_intid;
                break;
            case InstallError::BadIdBits:
                ++counters_.mapti_bad_idbits;
                break;
            case InstallError::NoCollection:
                ++counters_.mapti_bad_collection;
                break;
            case InstallError::BadRdRange:
                ++counters_.mapti_bad_rd_range;
                break;
            case InstallError::Ok:
                break;
        }
    }

    void handle_mapd(const CommandBytes& cmd) {
        std::uint32_t device_id = le_load32(cmd.data() + 8);
        std::uint64_t word2 = le_load64(cmd.data() + 16);
        std::uint64_t itt_field = word2 & kIttAddressFieldMask;
        std::uint64_t itt_base = itt_field << 12;
        std::uint8_t size_field =
            static_cast<std::uint8_t>((word2 >> 60) & 0x0FU);

        // MAPD with a zero ITT address unmaps (binds off) the device.
        if (itt_field == 0U) {
            auto it = devices_.find(device_id);
            if (it == devices_.end()) {
                ++counters_.mapd_invalid;
                ++counters_.errors;
                return;
            }
            erase_device_translations(device_id);
            devices_.erase(it);
            ++counters_.mapd_unmapped;
            return;
        }

        DeviceTableEntry entry{};
        entry.valid = true;
        entry.device_id = device_id;
        entry.itt_base = itt_base;
        entry.size_field = size_field;
        // A MAPD establishes a fresh ITT binding: discard any structured
        // translations left from a previous binding for this DeviceID so a
        // changed ITT base or EventID width cannot leave stale entries.
        erase_device_translations(device_id);
        devices_[device_id] = entry;
        ++counters_.mapd_mapped;
    }

    void handle_mapc(const CommandBytes& cmd) {
        std::uint16_t icid = le_load16(cmd.data() + 8);
        std::uint64_t target_base = le_load64(cmd.data() + 16);

        // MAPC with target 0 unbinds the collection.
        if (target_base == 0U) {
            auto it = collections_.find(static_cast<std::uint32_t>(icid));
            if (it == collections_.end()) {
                ++counters_.mapc_invalid;
                ++counters_.errors;
                return;
            }
            collections_.erase(it);
            ++counters_.mapc_unmapped;
            return;
        }

        std::uint32_t rd_index = find_redistributor_by_base(target_base);
        if (rd_index == kInvalidRedistributor) {
            ++counters_.mapc_bad_target;
            ++counters_.errors;
            return;
        }

        CollectionEntry entry{};
        entry.valid = true;
        entry.icid = icid;
        entry.target_base = target_base;
        entry.rd_index = rd_index;
        collections_[static_cast<std::uint32_t>(icid)] = entry;
        ++counters_.mapc_mapped;
    }

    void handle_mapti(const CommandBytes& cmd, bool is_mapi) {
        std::uint32_t device_id = le_load32(cmd.data() + 8);
        std::uint32_t event_id = le_load32(cmd.data() + 16);
        std::uint32_t intid =
            is_mapi ? event_id : le_load32(cmd.data() + 20);
        std::uint16_t icid = le_load16(cmd.data() + 24);

        InstallError error =
            install_translation(device_id, event_id, intid, icid);
        if (error == InstallError::Ok) {
            ++counters_.mapti_mapped;
        } else {
            account_install_failure(error);
        }
    }

    void handle_movi(const CommandBytes& cmd) {
        std::uint32_t device_id = le_load32(cmd.data() + 8);
        std::uint32_t event_id = le_load32(cmd.data() + 16);
        std::uint16_t new_icid = le_load16(cmd.data() + 20);

        auto it = itte_.find(make_table_key(device_id, event_id));
        if (it == itte_.end() || !it->second.valid) {
            ++counters_.movi_missing;
            ++counters_.errors;
            return;
        }
        IttEntry& translation = it->second;

        Redistributor* old_rd = resolve_redistributor(translation.icid);
        Redistributor* new_rd = resolve_redistributor(new_icid);
        if (old_rd == nullptr || new_rd == nullptr) {
            ++counters_.movi_bad_collection;
            ++counters_.errors;
            return;
        }
        std::uint32_t offset = translation.intid - kLpiMinIntid;
        if (offset >= new_rd->lpi_count()) {
            ++counters_.movi_bad_collection;
            ++counters_.errors;
            return;
        }

        migrate_pending_bit(translation.intid, *old_rd, *new_rd);
        translation.icid = new_icid;
        ++counters_.movi_ok;
    }

    void handle_movall(const CommandBytes& cmd) {
        std::uint16_t source_icid = le_load16(cmd.data() + 8);
        std::uint16_t destination_icid = le_load16(cmd.data() + 16);

        Redistributor* source_rd = resolve_redistributor(source_icid);
        Redistributor* destination_rd =
            resolve_redistributor(destination_icid);
        if (source_rd == nullptr || destination_rd == nullptr) {
            ++counters_.movall_bad_collection;
            ++counters_.errors;
            return;
        }

        // Pre-validate that every migrated LPI fits the destination table so
        // the command is applied atomically.
        for (const auto& pair : itte_) {
            const IttEntry& translation = pair.second;
            if (!translation.valid || translation.icid != source_icid) {
                continue;
            }
            std::uint32_t offset = translation.intid - kLpiMinIntid;
            if (offset >= destination_rd->lpi_count()) {
                ++counters_.movall_bad_collection;
                ++counters_.errors;
                return;
            }
        }

        std::uint64_t moved = 0;
        for (auto& pair : itte_) {
            IttEntry& translation = pair.second;
            if (!translation.valid || translation.icid != source_icid) {
                continue;
            }
            migrate_pending_bit(translation.intid, *source_rd,
                                *destination_rd);
            translation.icid = destination_icid;
            ++moved;
        }
        counters_.movall_entries_moved += moved;
        ++counters_.movall_ok;
    }

    void handle_discard(const CommandBytes& cmd) {
        std::uint32_t device_id = le_load32(cmd.data() + 8);
        std::uint32_t event_id = le_load32(cmd.data() + 16);

        auto it = itte_.find(make_table_key(device_id, event_id));
        if (it == itte_.end() || !it->second.valid) {
            ++counters_.discard_missing;
            ++counters_.errors;
            return;
        }
        itte_.erase(it);
        ++counters_.discard_ok;
    }

    void handle_clear(const CommandBytes& cmd) {
        std::uint32_t device_id = le_load32(cmd.data() + 8);
        std::uint32_t event_id = le_load32(cmd.data() + 16);

        auto it = itte_.find(make_table_key(device_id, event_id));
        if (it == itte_.end() || !it->second.valid) {
            ++counters_.clear_missing;
            ++counters_.errors;
            return;
        }
        Redistributor* rd = resolve_redistributor(it->second.icid);
        if (rd == nullptr) {
            ++counters_.clear_missing;
            ++counters_.errors;
            return;
        }
        rd->clear_pending(it->second.intid);
        ++counters_.clear_ok;
    }

    void handle_inv(const CommandBytes& cmd) {
        std::uint32_t device_id = le_load32(cmd.data() + 8);
        std::uint32_t event_id = le_load32(cmd.data() + 16);

        auto it = itte_.find(make_table_key(device_id, event_id));
        if (it == itte_.end() || !it->second.valid) {
            ++counters_.inv_missing;
            ++counters_.errors;
            return;
        }
        Redistributor* rd = resolve_redistributor(it->second.icid);
        if (rd == nullptr) {
            ++counters_.inv_missing;
            ++counters_.errors;
            return;
        }
        rd->invalidate_config(it->second.intid);
        ++counters_.inv_ok;
    }

    void handle_invall(const CommandBytes& cmd) {
        std::uint16_t icid = le_load16(cmd.data() + 8);
        Redistributor* rd = resolve_redistributor(icid);
        if (rd == nullptr) {
            ++counters_.invall_bad_collection;
            ++counters_.errors;
            return;
        }
        rd->invalidate_all_config();
        ++counters_.invall_ok;
    }

    std::uint32_t id_bits_;
    std::unordered_map<std::uint32_t, DeviceTableEntry> devices_;
    std::unordered_map<std::uint64_t, IttEntry> itte_;
    std::unordered_map<std::uint32_t, CollectionEntry> collections_;
    std::vector<Redistributor> redistributors_;
    std::vector<std::uint8_t> queue_;
    std::uint64_t cbaser_ = 0;
    std::uint64_t creadr_ = 0;
    std::uint64_t cwriter_ = 0;
    ItsCounters counters_;
};

}  // namespace gic_its

#endif  // GIC_ITS_GICV3_ITS_HPP
