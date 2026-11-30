#ifndef SMMUV3_SMMU_HPP
#define SMMUV3_SMMU_HPP

#include "smmuv3/command_queue.hpp"
#include "smmuv3/event_queue.hpp"
#include "smmuv3/memory.hpp"
#include "smmuv3/stream_table.hpp"
#include "smmuv3/tlb.hpp"
#include "smmuv3/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace smmuv3 {

struct SmmuConfig {
    StreamTableConfig stream_table{};
    std::uint64_t eventq_base{0};
    std::uint32_t eventq_entries{0};
    std::uint64_t cmdq_base{0};
    std::uint32_t cmdq_entries{0};
};

struct CmdqResult {
    std::size_t processed{0};
    bool error{false};
    bool paused{false};
    Event event{};
};

namespace detail {

constexpr std::uint64_t kMaxAddress = static_cast<std::uint64_t>(1) << 48U;

struct WalkResult {
    bool ok{false};
    std::uint64_t output{0};
    Permissions permissions{};
    Event event{};
};

[[nodiscard]] inline int granule_offset_bits(Granule granule) noexcept {
    switch (granule) {
    case Granule::G4K:
        return 12;
    case Granule::G16K:
        return 14;
    case Granule::G64K:
        return 16;
    }
    return 12;
}

[[nodiscard]] inline int granule_index_bits(Granule granule) noexcept {
    switch (granule) {
    case Granule::G4K:
        return 9;
    case Granule::G16K:
        return 11;
    case Granule::G64K:
        return 13;
    }
    return 9;
}

[[nodiscard]] inline int granule_first_level(Granule granule) noexcept {
    return granule == Granule::G64K ? 1 : 0;
}

[[nodiscard]] inline int level_shift(Granule granule, int level) noexcept {
    return granule_offset_bits(granule) + granule_index_bits(granule) * (3 - level);
}

[[nodiscard]] inline bool block_allowed(int level) noexcept {
    return level >= 1 && level <= 2;
}

[[nodiscard]] inline std::uint64_t table_address_mask(Granule granule) noexcept {
    return (kMaxAddress - 1U) &
           ~((static_cast<std::uint64_t>(1) << granule_offset_bits(granule)) - 1U);
}

[[nodiscard]] inline std::uint64_t block_address_mask(Granule granule,
                                                      int shift) noexcept {
    (void)granule;
    return (kMaxAddress - 1U) & ~((static_cast<std::uint64_t>(1) << shift) - 1U);
}

[[nodiscard]] inline int start_level(Granule granule, std::uint8_t tsz) noexcept {
    const int va_bits = 64 - static_cast<int>(tsz);
    int level = granule_first_level(granule);
    while (level <= 3 && level_shift(granule, level) >= va_bits) {
        ++level;
    }
    return level;
}

[[nodiscard]] inline std::uint64_t sid_limit(std::uint32_t sid_bits) noexcept {
    if (sid_bits >= 32U) {
        return static_cast<std::uint64_t>(1) << 32U;
    }
    return static_cast<std::uint64_t>(1) << sid_bits;
}

[[nodiscard]] inline Event make_event(EventType type, EventReason reason,
                                      FaultClass cls, bool s2, std::uint64_t addr,
                                      std::uint64_t va, std::uint32_t stream_id,
                                      std::uint16_t vmid, bool ipa_valid) noexcept {
    Event event{};
    event.type = type;
    event.reason = reason;
    event.cls = cls;
    event.s2 = s2;
    event.ipa_valid = ipa_valid;
    event.stream_id = static_cast<std::uint16_t>(stream_id & 0xFFFFU);
    event.addr = addr;
    event.va = va;
    event.vmid = vmid;
    return event;
}

[[nodiscard]] inline Permissions stage1_permissions(std::uint64_t descriptor) noexcept {
    Permissions permissions{};
    const bool ap2 = ((descriptor >> 7U) & 1U) != 0U;
    const bool ap1 = ((descriptor >> 6U) & 1U) != 0U;
    const bool pxn = ((descriptor >> 53U) & 1U) != 0U;
    const bool uxn = ((descriptor >> 54U) & 1U) != 0U;
    permissions.read = true;
    permissions.write = !ap2;
    permissions.privileged = !ap1;
    permissions.unprivileged = true;
    permissions.execute_privileged = !pxn;
    permissions.execute_unprivileged = !uxn;
    return permissions;
}

[[nodiscard]] inline Permissions stage2_permissions(std::uint64_t descriptor) noexcept {
    Permissions permissions{};
    const std::uint8_t ap =
        static_cast<std::uint8_t>((descriptor >> 6U) & 0x3U);
    const bool xn = ((descriptor >> 54U) & 1U) != 0U;
    permissions.read = (ap & 0x1U) != 0U;
    permissions.write = (ap & 0x2U) != 0U;
    permissions.privileged = true;
    permissions.unprivileged = true;
    permissions.execute_privileged = !xn;
    permissions.execute_unprivileged = !xn;
    return permissions;
}

} // namespace detail

class Smmu {
public:
    explicit Smmu(Memory& memory, SmmuConfig config = SmmuConfig{})
        : memory_(memory), config_(config),
          eventq_(memory, config.eventq_base, config.eventq_entries),
          cmdq_(memory, config.cmdq_base, config.cmdq_entries) {}

    [[nodiscard]] const SmmuConfig& config() const noexcept { return config_; }
    [[nodiscard]] Tlb& tlb() noexcept { return tlb_; }
    [[nodiscard]] const Tlb& tlb() const noexcept { return tlb_; }
    [[nodiscard]] EventQueue& event_queue() noexcept { return eventq_; }
    [[nodiscard]] const EventQueue& event_queue() const noexcept { return eventq_; }
    [[nodiscard]] CommandQueue& command_queue() noexcept { return cmdq_; }
    [[nodiscard]] const CommandQueue& command_queue() const noexcept { return cmdq_; }

    [[nodiscard]] bool set_stream_table_config(const StreamTableConfig& config,
                                               Event& event) {
        if (!config.valid(event)) {
            return false;
        }
        config_.stream_table = config;
        tlb_.invalidate_all();
        return true;
    }

    [[nodiscard]] bool decode_ste_for_sid(std::uint32_t stream_id,
                                          StreamTableEntry& ste,
                                          Event& event) const {
        return fetch_ste(stream_id, ste, event);
    }

    [[nodiscard]] TranslationResult translate(
        std::uint32_t stream_id, std::uint64_t va,
        AccessType access = AccessType::Read, bool privileged = true,
        std::uint32_t substream_id = 0);

    [[nodiscard]] bool submit_command(const Command& command) {
        return cmdq_.push(command);
    }

    [[nodiscard]] CmdqResult process_commands();

    void invalidate_ste(std::uint32_t stream_id) { tlb_.invalidate_ste(stream_id); }
    void invalidate_cd(std::uint32_t stream_id) { tlb_.invalidate_cd(stream_id); }
    void invalidate_nh_asid(std::uint16_t vmid, std::uint16_t asid) {
        tlb_.invalidate_nh_asid(vmid, asid);
    }
    void invalidate_s12_vmall(std::uint16_t vmid) { tlb_.invalidate_s12_vmall(vmid); }
    void invalidate_all() { tlb_.invalidate_all(); }

    [[nodiscard]] std::size_t pending_invalidations() const noexcept {
        return pending_.size();
    }

    [[nodiscard]] std::uint64_t sync_count() const noexcept { return sync_count_; }

private:
    [[nodiscard]] TranslationResult translate_impl(
        std::uint32_t stream_id, std::uint64_t va, AccessType access,
        bool privileged, std::uint32_t substream_id);
    [[nodiscard]] bool fetch_ste(std::uint32_t stream_id, StreamTableEntry& ste,
                                 Event& event) const;
    [[nodiscard]] bool fetch_cd(const StreamTableEntry& ste, std::uint32_t substream_id,
                                std::uint32_t stream_id, std::uint64_t va,
                                ContextDescriptor& cd, Event& event) const;
    [[nodiscard]] bool read_u64(std::uint64_t address, std::uint64_t& value) const;
    [[nodiscard]] bool read_stage1_descriptor(const StreamTableEntry& ste,
                                              std::uint64_t descriptor_ipa,
                                              std::uint64_t& descriptor,
                                              std::uint32_t stream_id,
                                              std::uint32_t substream_id,
                                              std::uint64_t va, Event& event) const;
    [[nodiscard]] detail::WalkResult walk_stage1(const ContextDescriptor& cd,
                                                 const StreamTableEntry& ste,
                                                 std::uint64_t va,
                                                 std::uint32_t stream_id,
                                                 std::uint32_t substream_id) const;
    [[nodiscard]] detail::WalkResult walk_stage2(const Stage2Config& config,
                                                 std::uint64_t ipa,
                                                 AccessType access,
                                                 std::uint32_t stream_id,
                                                 std::uint16_t vmid,
                                                 FaultClass fault_class) const;
    [[nodiscard]] bool select_ttbr(const ContextDescriptor& cd, std::uint64_t va,
                                   std::uint64_t& ttbr, std::uint8_t& tsz,
                                   Granule& granule, Event& event) const;

    struct PendingInvalidation {
        enum class Kind : std::uint8_t {
            Ste,
            Cd,
            NhAll,
            NhAsid,
            S12Vmall,
            All,
        };

        Kind kind{Kind::All};
        std::uint32_t stream_id{0};
        std::uint16_t vmid{0};
        std::uint16_t asid{0};
    };

    void apply_pending_invalidations();

    Memory& memory_;
    SmmuConfig config_{};
    Tlb tlb_{};
    EventQueue eventq_{};
    CommandQueue cmdq_{};
    std::vector<PendingInvalidation> pending_{};
    std::uint64_t sync_count_{0};
};

inline bool Smmu::read_u64(std::uint64_t address, std::uint64_t& value) const {
    std::array<std::uint8_t, 8> raw{};
    if (!memory_.read(address, raw.data(), raw.size())) {
        return false;
    }
    value = detail::load_le64(raw.data());
    return true;
}

inline bool Smmu::fetch_ste(std::uint32_t stream_id, StreamTableEntry& ste,
                            Event& event) const {
    const auto& stream_table = config_.stream_table;
    if (!stream_table.valid(event)) {
        return false;
    }
    if (static_cast<std::uint64_t>(stream_id) >=
        detail::sid_limit(stream_table.sid_bits)) {
        event = detail::make_event(EventType::C_BAD_STE, EventReason::BadStreamId,
                                   FaultClass::ST, false, 0U, 0U, stream_id, 0U,
                                   false);
        return false;
    }

    std::uint64_t ste_address = 0;
    if (stream_table.mode == StreamTableMode::Linear) {
        if (stream_id >= stream_table.entries) {
            event = detail::make_event(EventType::C_BAD_STE,
                                       EventReason::BadStreamId, FaultClass::ST,
                                       false, 0U, 0U, stream_id, 0U, false);
            return false;
        }
        ste_address = stream_table.base +
                      static_cast<std::uint64_t>(stream_id) * kSteBytes;
    } else {
        const std::uint32_t l1_index = stream_id >> stream_table.split;
        if (l1_index >= stream_table.entries) {
            event = detail::make_event(EventType::C_BAD_STE,
                                       EventReason::BadStreamId, FaultClass::ST,
                                       false, 0U, 0U, stream_id, 0U, false);
            return false;
        }
        const std::uint64_t l1_address =
            stream_table.base + static_cast<std::uint64_t>(l1_index) * kL1StdBytes;
        std::uint64_t l1_raw = 0;
        if (!read_u64(l1_address, l1_raw)) {
            event = detail::make_event(EventType::C_BAD_STE,
                                       EventReason::BadPointer, FaultClass::ST,
                                       false, l1_address, 0U, stream_id, 0U, false);
            return false;
        }
        L1StreamTableDescriptor l1{};
        if (!decode_l1std(l1_raw, l1, event)) {
            event.stream_id = static_cast<std::uint16_t>(stream_id & 0xFFFFU);
            event.addr = l1_address;
            return false;
        }
        if (l1.span > stream_table.max_l2_span ||
            l1.span > static_cast<std::uint8_t>(stream_table.split + 1U)) {
            event = detail::make_event(EventType::C_BAD_STE, EventReason::BadSpan,
                                       FaultClass::ST, false, l1_address, 0U,
                                       stream_id, 0U, false);
            return false;
        }
        const std::uint64_t l2_mask =
            (static_cast<std::uint64_t>(1) << stream_table.split) - 1U;
        const std::uint64_t l2_index =
            static_cast<std::uint64_t>(stream_id) & l2_mask;
        ste_address = l1.l2_base + l2_index * kSteBytes;
        if (ste_address < l1.l2_base) {
            event = detail::make_event(EventType::C_BAD_STE,
                                       EventReason::BadPointer, FaultClass::ST,
                                       false, l1_address, 0U, stream_id, 0U, false);
            return false;
        }
    }

    std::uint8_t raw[kSteBytes]{};
    if (!memory_.read(ste_address, raw, sizeof(raw))) {
        event = detail::make_event(EventType::C_BAD_STE, EventReason::BadPointer,
                                   FaultClass::ST, false, ste_address, 0U,
                                   stream_id, 0U, false);
        return false;
    }
    if (!decode_ste(raw, ste, event)) {
        event.stream_id = static_cast<std::uint16_t>(stream_id & 0xFFFFU);
        event.addr = ste_address;
        return false;
    }
    return true;
}

inline bool Smmu::fetch_cd(const StreamTableEntry& ste, std::uint32_t substream_id,
                           std::uint32_t stream_id, std::uint64_t va,
                           ContextDescriptor& cd, Event& event) const {
    if (substream_id > static_cast<std::uint32_t>(ste.s1cdmax)) {
        event = detail::make_event(EventType::C_BAD_CD, EventReason::BadStreamId,
                                   FaultClass::CD, false, 0U, va, stream_id,
                                   ste.vmid, false);
        event.ssid = static_cast<std::uint16_t>(substream_id & 0xFFFFU);
        event.ssid_valid = true;
        return false;
    }

    const std::uint64_t cd_ipa =
        ste.cd_table + static_cast<std::uint64_t>(substream_id) * kCdBytes;
    if (cd_ipa < ste.cd_table) {
        event = detail::make_event(EventType::C_BAD_CD, EventReason::BadPointer,
                                   FaultClass::CD, false, 0U, va, stream_id,
                                   ste.vmid, false);
        return false;
    }

    std::uint64_t cd_pa = cd_ipa;
    const bool nested = config_uses_stage2(ste.config);
    if (nested) {
        const auto walk = walk_stage2(ste.s2, cd_ipa, AccessType::Read, stream_id,
                                      ste.vmid, FaultClass::CD);
        if (!walk.ok) {
            event = walk.event;
            event.va = va;
            event.stream_id = static_cast<std::uint16_t>(stream_id & 0xFFFFU);
            event.ssid = static_cast<std::uint16_t>(substream_id & 0xFFFFU);
            event.ssid_valid = true;
            return false;
        }
        cd_pa = walk.output;
    }

    std::uint8_t raw[kCdBytes]{};
    if (!memory_.read(cd_pa, raw, sizeof(raw))) {
        event = detail::make_event(EventType::F_CD_FETCH, EventReason::BadPointer,
                                   FaultClass::CD, nested, cd_ipa, va, stream_id,
                                   ste.vmid, nested);
        event.ssid = static_cast<std::uint16_t>(substream_id & 0xFFFFU);
        event.ssid_valid = true;
        return false;
    }
    if (!decode_cd(raw, cd, event)) {
        event.stream_id = static_cast<std::uint16_t>(stream_id & 0xFFFFU);
        event.vmid = ste.vmid;
        event.addr = cd_ipa;
        event.va = va;
        event.s2 = nested;
        event.ipa_valid = nested;
        return false;
    }
    return true;
}

inline bool Smmu::read_stage1_descriptor(const StreamTableEntry& ste,
                                         std::uint64_t descriptor_ipa,
                                         std::uint64_t& descriptor,
                                         std::uint32_t stream_id,
                                         std::uint32_t substream_id,
                                         std::uint64_t va, Event& event) const {
    std::uint64_t descriptor_pa = descriptor_ipa;
    const bool nested = config_uses_stage2(ste.config);
    if (nested) {
        const auto walk = walk_stage2(ste.s2, descriptor_ipa, AccessType::Read,
                                      stream_id, ste.vmid, FaultClass::TT);
        if (!walk.ok) {
            event = walk.event;
            event.va = va;
            event.stream_id = static_cast<std::uint16_t>(stream_id & 0xFFFFU);
            event.ssid = static_cast<std::uint16_t>(substream_id & 0xFFFFU);
            event.ssid_valid = true;
            return false;
        }
        descriptor_pa = walk.output;
    }
    if (!read_u64(descriptor_pa, descriptor)) {
        event = detail::make_event(EventType::F_TRANSLATION,
                                   EventReason::BadPointer, FaultClass::TT, nested,
                                   descriptor_ipa, va, stream_id, ste.vmid, nested);
        event.ssid = static_cast<std::uint16_t>(substream_id & 0xFFFFU);
        event.ssid_valid = true;
        return false;
    }
    return true;
}

inline bool Smmu::select_ttbr(const ContextDescriptor& cd, std::uint64_t va,
                              std::uint64_t& ttbr, std::uint8_t& tsz,
                              Granule& granule, Event& event) const {
    if (cd.t0sz > 63U || cd.t1sz > 63U) {
        event = detail::make_event(EventType::F_ADDR_SIZE,
                                   EventReason::AddressSize, FaultClass::IN, false,
                                   va, va, 0U, 0U, false);
        return false;
    }
    const bool have_ttbr0 = !cd.epd0 && cd.t0sz != 0U;
    const bool have_ttbr1 = !cd.epd1 && cd.t1sz != 0U;
    if (!have_ttbr0 && !have_ttbr1) {
        event = detail::make_event(EventType::F_ADDR_SIZE,
                                   EventReason::AddressSize, FaultClass::IN, false,
                                   va, va, 0U, 0U, false);
        return false;
    }

    bool match0 = false;
    bool match1 = false;
    if (have_ttbr0) {
        if (cd.t0sz < 16U) {
            event = detail::make_event(EventType::F_ADDR_SIZE,
                                       EventReason::AddressSize, FaultClass::IN,
                                       false, va, va, 0U, 0U, false);
            return false;
        }
        const auto va_bits0 = static_cast<unsigned int>(64U - cd.t0sz);
        const std::uint64_t limit0 = static_cast<std::uint64_t>(1) << va_bits0;
        match0 = va < limit0;
    }
    if (have_ttbr1) {
        if (cd.t1sz < 16U) {
            event = detail::make_event(EventType::F_ADDR_SIZE,
                                       EventReason::AddressSize, FaultClass::IN,
                                       false, va, va, 0U, 0U, false);
            return false;
        }
        const auto va_bits1 = static_cast<unsigned int>(64U - cd.t1sz);
        const std::uint64_t base1 =
            ~((static_cast<std::uint64_t>(1) << va_bits1) - 1U);
        match1 = va >= base1;
    }

    if (match0) {
        ttbr = cd.ttbr0;
        tsz = cd.t0sz;
        granule = cd.tg0;
        return true;
    }
    if (match1) {
        ttbr = cd.ttbr1;
        tsz = cd.t1sz;
        granule = cd.tg1;
        return true;
    }

    event = detail::make_event(EventType::F_ADDR_SIZE, EventReason::AddressSize,
                               FaultClass::IN, false, va, va, 0U, 0U, false);
    return false;
}

inline detail::WalkResult Smmu::walk_stage1(const ContextDescriptor& cd,
                                            const StreamTableEntry& ste,
                                            std::uint64_t va,
                                            std::uint32_t stream_id,
                                            std::uint32_t substream_id) const {
    detail::WalkResult result{};
    Event event{};
    std::uint64_t ttbr = 0;
    std::uint8_t tsz = 0;
    Granule granule = Granule::G4K;
    if (!select_ttbr(cd, va, ttbr, tsz, granule, event)) {
        event.stream_id = static_cast<std::uint16_t>(stream_id & 0xFFFFU);
        event.vmid = ste.vmid;
        result.event = event;
        return result;
    }

    const int start = detail::start_level(granule, tsz);
    if (start > 3) {
        result.event = detail::make_event(
            EventType::F_ADDR_SIZE, EventReason::AddressSize, FaultClass::IN,
            false, va, va, stream_id, ste.vmid, false);
        return result;
    }

    std::uint64_t table = ttbr & detail::table_address_mask(granule);
    const std::uint64_t index_mask =
        (static_cast<std::uint64_t>(1) << detail::granule_index_bits(granule)) - 1U;
    for (int level = start; level <= 3; ++level) {
        const int shift = detail::level_shift(granule, level);
        const std::uint64_t index = (va >> shift) & index_mask;
        const std::uint64_t descriptor_ipa =
            table + index * kDescriptorBytes;
        if (descriptor_ipa >= detail::kMaxAddress) {
            result.event = detail::make_event(
                EventType::F_TRANSLATION, EventReason::BadPointer, FaultClass::TT,
                false, va, va, stream_id, ste.vmid, false);
            return result;
        }

        std::uint64_t descriptor = 0;
        if (!read_stage1_descriptor(ste, descriptor_ipa, descriptor, stream_id,
                                    substream_id, va, event)) {
            result.event = event;
            return result;
        }

        const std::uint64_t type = descriptor & 0x3U;
        if (type == 0U) {
            result.event = detail::make_event(
                EventType::F_TRANSLATION, EventReason::InvalidDescriptor,
                FaultClass::TT, false, va, va, stream_id, ste.vmid, false);
            return result;
        }

        const bool is_table = type == 0x3U && level < 3;
        if (is_table) {
            table = descriptor & detail::table_address_mask(granule);
            continue;
        }
        const bool is_block = type == 0x1U && detail::block_allowed(level);
        const bool is_page = type == 0x3U && level == 3;
        if (!is_block && !is_page) {
            result.event = detail::make_event(
                EventType::F_TRANSLATION, EventReason::InvalidDescriptor,
                FaultClass::TT, false, va, va, stream_id, ste.vmid, false);
            return result;
        }
        if (((descriptor >> 10U) & 1U) == 0U) {
            result.event = detail::make_event(
                EventType::F_TRANSLATION, EventReason::AccessDenied,
                FaultClass::TT, false, va, va, stream_id, ste.vmid, false);
            return result;
        }

        const std::uint64_t mask = detail::block_address_mask(granule, shift);
        const std::uint64_t offset_mask =
            (static_cast<std::uint64_t>(1) << shift) - 1U;
        result.output = (descriptor & mask) | (va & offset_mask);
        result.permissions = detail::stage1_permissions(descriptor);
        result.ok = true;
        return result;
    }

    result.event = detail::make_event(EventType::F_TRANSLATION,
                                      EventReason::InvalidDescriptor,
                                      FaultClass::TT, false, va, va, stream_id,
                                      ste.vmid, false);
    return result;
}

inline detail::WalkResult Smmu::walk_stage2(const Stage2Config& config,
                                            std::uint64_t ipa, AccessType access,
                                            std::uint32_t stream_id,
                                            std::uint16_t vmid,
                                            FaultClass fault_class) const {
    detail::WalkResult result{};
    if (config.t0sz < 16U || config.t0sz > 63U) {
        result.event = detail::make_event(EventType::F_ADDR_SIZE,
                                          EventReason::AddressSize, fault_class,
                                          true, ipa, ipa, stream_id, vmid, true);
        return result;
    }
    const auto va_bits = static_cast<unsigned int>(64U - config.t0sz);
    const std::uint64_t limit = static_cast<std::uint64_t>(1) << va_bits;
    if (ipa >= limit) {
        result.event = detail::make_event(EventType::F_ADDR_SIZE,
                                          EventReason::AddressSize, fault_class,
                                          true, ipa, ipa, stream_id, vmid, true);
        return result;
    }

    const int start = detail::start_level(config.granule, config.t0sz);
    if (start > 3) {
        result.event = detail::make_event(EventType::F_ADDR_SIZE,
                                          EventReason::AddressSize, fault_class,
                                          true, ipa, ipa, stream_id, vmid, true);
        return result;
    }

    std::uint64_t table = config.ttb & detail::table_address_mask(config.granule);
    const std::uint64_t index_mask =
        (static_cast<std::uint64_t>(1)
         << detail::granule_index_bits(config.granule)) -
        1U;
    for (int level = start; level <= 3; ++level) {
        const int shift = detail::level_shift(config.granule, level);
        const std::uint64_t index = (ipa >> shift) & index_mask;
        const std::uint64_t descriptor_pa = table + index * kDescriptorBytes;
        if (descriptor_pa >= detail::kMaxAddress) {
            result.event = detail::make_event(
                EventType::F_TRANSLATION, EventReason::BadPointer, fault_class,
                true, ipa, ipa, stream_id, vmid, true);
            return result;
        }
        std::uint64_t descriptor = 0;
        if (!read_u64(descriptor_pa, descriptor)) {
            result.event = detail::make_event(
                EventType::F_TRANSLATION, EventReason::BadPointer, fault_class,
                true, ipa, ipa, stream_id, vmid, true);
            return result;
        }

        const std::uint64_t type = descriptor & 0x3U;
        if (type == 0U) {
            result.event = detail::make_event(
                EventType::F_TRANSLATION, EventReason::InvalidDescriptor,
                fault_class, true, ipa, ipa, stream_id, vmid, true);
            return result;
        }

        const bool is_table = type == 0x3U && level < 3;
        if (is_table) {
            table = descriptor & detail::table_address_mask(config.granule);
            continue;
        }
        const bool is_block = type == 0x1U && detail::block_allowed(level);
        const bool is_page = type == 0x3U && level == 3;
        if (!is_block && !is_page) {
            result.event = detail::make_event(
                EventType::F_TRANSLATION, EventReason::InvalidDescriptor,
                fault_class, true, ipa, ipa, stream_id, vmid, true);
            return result;
        }
        if (((descriptor >> 10U) & 1U) == 0U) {
            result.event = detail::make_event(EventType::F_TRANSLATION,
                                              EventReason::AccessDenied,
                                              fault_class, true, ipa, ipa,
                                              stream_id, vmid, true);
            return result;
        }

        result.permissions = detail::stage2_permissions(descriptor);
        if (!result.permissions.allows(access, true)) {
            result.event = detail::make_event(EventType::F_PERMISSION,
                                              EventReason::AccessDenied,
                                              fault_class, true, ipa, ipa,
                                              stream_id, vmid, true);
            return result;
        }

        const std::uint64_t mask =
            detail::block_address_mask(config.granule, shift);
        const std::uint64_t offset_mask =
            (static_cast<std::uint64_t>(1) << shift) - 1U;
        result.output = (descriptor & mask) | (ipa & offset_mask);
        result.ok = true;
        return result;
    }

    result.event = detail::make_event(EventType::F_TRANSLATION,
                                      EventReason::InvalidDescriptor,
                                      fault_class, true, ipa, ipa, stream_id, vmid,
                                      true);
    return result;
}

inline TranslationResult Smmu::translate(std::uint32_t stream_id, std::uint64_t va,
                                         AccessType access, bool privileged,
                                         std::uint32_t substream_id) {
    TranslationResult result =
        translate_impl(stream_id, va, access, privileged, substream_id);
    if (!result.ok) {
        (void)eventq_.push(result.event);
    }
    return result;
}

inline TranslationResult Smmu::translate_impl(std::uint32_t stream_id,
                                              std::uint64_t va,
                                              AccessType access, bool privileged,
                                              std::uint32_t substream_id) {
    TranslationResult result{};
    Event event{};
    StreamTableEntry ste{};
    if (!fetch_ste(stream_id, ste, event)) {
        result.event = event;
        return result;
    }

    if (ste.config == SteConfig::Abort) {
        result.event = detail::make_event(EventType::C_BAD_STE,
                                          EventReason::Abort, FaultClass::ST,
                                          false, va, va, stream_id, ste.vmid,
                                          false);
        return result;
    }
    if (ste.config == SteConfig::Bypass) {
        result.ok = true;
        result.pa = va;
        result.ipa = va;
        result.permissions = Permissions::all();
        return result;
    }

    ContextDescriptor cd{};
    const bool uses_stage1 = config_uses_stage1(ste.config);
    if (uses_stage1 && !fetch_cd(ste, substream_id, stream_id, va, cd, event)) {
        result.event = event;
        return result;
    }
    const std::uint16_t asid = uses_stage1 ? cd.asid : 0U;
    const TlbKey key{stream_id, ste.vmid, asid, va};

    TlbEntry cached{};
    if (tlb_.lookup(key, cached)) {
        const bool s1_ok = cached.stage1.allows(access, privileged);
        const bool s2_ok = cached.stage2.allows(access, privileged);
        if (s1_ok && s2_ok) {
            result.ok = true;
            result.tlb_hit = true;
            result.pa = cached.pa;
            result.ipa = cached.ipa;
            result.permissions = cached.effective;
            return result;
        }
        const bool s2_fault = s1_ok && !s2_ok;
        result.event = detail::make_event(
            EventType::F_PERMISSION, EventReason::AccessDenied, FaultClass::IN,
            s2_fault, s2_fault ? cached.ipa : va, va, stream_id, ste.vmid,
            s2_fault);
        result.permissions = cached.effective;
        return result;
    }

    Permissions stage1 = Permissions::all();
    Permissions stage2 = Permissions::all();
    std::uint64_t ipa = va;

    if (uses_stage1) {
        const auto walk = walk_stage1(cd, ste, va, stream_id, substream_id);
        if (!walk.ok) {
            result.event = walk.event;
            return result;
        }
        stage1 = walk.permissions;
        ipa = walk.output;
        if (!stage1.allows(access, privileged)) {
            result.event = detail::make_event(
                EventType::F_PERMISSION, EventReason::AccessDenied,
                FaultClass::IN, false, va, va, stream_id, ste.vmid, false);
            result.permissions = stage1;
            return result;
        }
    }

    if (config_uses_stage2(ste.config)) {
        const auto walk = walk_stage2(ste.s2, ipa, access, stream_id, ste.vmid,
                                      FaultClass::IN);
        if (!walk.ok) {
            result.event = walk.event;
            result.event.va = va;
            result.event.stream_id =
                static_cast<std::uint16_t>(stream_id & 0xFFFFU);
            return result;
        }
        stage2 = walk.permissions;
        result.pa = walk.output;
        result.ipa = ipa;
    } else {
        result.pa = ipa;
        result.ipa = ipa;
    }

    const Permissions effective = intersect(stage1, stage2);
    if (!effective.allows(access, privileged)) {
        const bool s2_fault = stage1.allows(access, privileged) &&
                              !stage2.allows(access, privileged);
        result.event = detail::make_event(
            EventType::F_PERMISSION, EventReason::AccessDenied, FaultClass::IN,
            s2_fault, s2_fault ? ipa : va, va, stream_id, ste.vmid, s2_fault);
        result.permissions = effective;
        return result;
    }

    TlbEntry entry{};
    entry.pa = result.pa;
    entry.ipa = result.ipa;
    entry.stage1 = stage1;
    entry.stage2 = stage2;
    entry.effective = effective;
    entry.stage2_used = config_uses_stage2(ste.config);
    tlb_.insert(key, entry);

    result.ok = true;
    result.permissions = effective;
    return result;
}

inline void Smmu::apply_pending_invalidations() {
    for (const auto& pending : pending_) {
        switch (pending.kind) {
        case PendingInvalidation::Kind::Ste:
            tlb_.invalidate_ste(pending.stream_id);
            break;
        case PendingInvalidation::Kind::Cd:
            tlb_.invalidate_cd(pending.stream_id);
            break;
        case PendingInvalidation::Kind::NhAll:
            tlb_.invalidate_s12_vmall(pending.vmid);
            break;
        case PendingInvalidation::Kind::NhAsid:
            tlb_.invalidate_nh_asid(pending.vmid, pending.asid);
            break;
        case PendingInvalidation::Kind::S12Vmall:
            tlb_.invalidate_s12_vmall(pending.vmid);
            break;
        case PendingInvalidation::Kind::All:
            tlb_.invalidate_all();
            break;
        }
    }
    pending_.clear();
}

inline CmdqResult Smmu::process_commands() {
    CmdqResult result{};
    if (!cmdq_.configured()) {
        result.error = true;
        result.event = Event{EventType::C_BAD_CMDQ, EventReason::BadPointer,
                             FaultClass::ST};
        (void)eventq_.push(result.event);
        return result;
    }
    if (cmdq_.paused()) {
        result.paused = true;
        return result;
    }

    while (!cmdq_.empty()) {
        Command command{};
        Event event{};
        if (!cmdq_.read_head(command, event)) {
            cmdq_.raise_error();
            if (event.type == EventType::None) {
                event = Event{EventType::C_BAD_CMDQ,
                              EventReason::IllegalCommand, FaultClass::ST};
            }
            (void)eventq_.push(event);
            result.error = true;
            result.event = event;
            break;
        }

        const auto sid_ok = static_cast<std::uint64_t>(command.sid) <
                            detail::sid_limit(config_.stream_table.sid_bits);
        const bool needs_sid = command.opcode == CmdOpcode::CFGI_STE ||
                               command.opcode == CmdOpcode::CFGI_CD ||
                               command.opcode == CmdOpcode::CFGI_CD_ALL;
        if (needs_sid && !sid_ok) {
            Event invalid{};
            invalid.type = EventType::C_BAD_CMDQ;
            invalid.reason = EventReason::BadStreamId;
            invalid.cls = FaultClass::ST;
            invalid.stream_id = static_cast<std::uint16_t>(command.sid & 0xFFFFU);
            cmdq_.raise_error();
            (void)eventq_.push(invalid);
            result.error = true;
            result.event = invalid;
            break;
        }

        switch (command.opcode) {
        case CmdOpcode::CFGI_STE:
            pending_.push_back(
                PendingInvalidation{PendingInvalidation::Kind::Ste, command.sid,
                                    0U, 0U});
            break;
        case CmdOpcode::CFGI_CD:
        case CmdOpcode::CFGI_CD_ALL:
            pending_.push_back(
                PendingInvalidation{PendingInvalidation::Kind::Cd, command.sid,
                                    0U, 0U});
            break;
        case CmdOpcode::TLBI_NH_ALL:
            pending_.push_back(PendingInvalidation{
                PendingInvalidation::Kind::NhAll, 0U, command.vmid, 0U});
            break;
        case CmdOpcode::TLBI_NH_ASID:
            pending_.push_back(PendingInvalidation{
                PendingInvalidation::Kind::NhAsid, 0U, command.vmid,
                command.asid});
            break;
        case CmdOpcode::TLBI_S12_VMALL:
            pending_.push_back(PendingInvalidation{
                PendingInvalidation::Kind::S12Vmall, 0U, command.vmid, 0U});
            break;
        case CmdOpcode::SYNC:
            apply_pending_invalidations();
            ++sync_count_;
            break;
        }
        cmdq_.consume();
        ++result.processed;
    }
    result.paused = cmdq_.paused();
    return result;
}

} // namespace smmuv3

#endif // SMMUV3_SMMU_HPP
