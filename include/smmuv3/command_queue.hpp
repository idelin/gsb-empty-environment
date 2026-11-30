#ifndef SMMUV3_COMMAND_QUEUE_HPP
#define SMMUV3_COMMAND_QUEUE_HPP

#include "smmuv3/memory.hpp"
#include "smmuv3/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace smmuv3 {

enum class CmdOpcode : std::uint8_t {
    CFGI_STE = 0x02,
    CFGI_CD = 0x04,
    CFGI_CD_ALL = 0x05,
    TLBI_NH_ALL = 0x10,
    TLBI_NH_ASID = 0x11,
    TLBI_S12_VMALL = 0x28,
    SYNC = 0x46,
};

struct Command {
    CmdOpcode opcode{CmdOpcode::SYNC};
    std::uint32_t sid{0};
    std::uint32_t ssid{0};
    bool ssid_valid{false};
    std::uint16_t vmid{0};
    std::uint16_t asid{0};
    std::uint64_t ipa{0};

    [[nodiscard]] static Command cfgi_ste(std::uint32_t sid) noexcept {
        Command command{};
        command.opcode = CmdOpcode::CFGI_STE;
        command.sid = sid;
        return command;
    }

    [[nodiscard]] static Command cfgi_cd(std::uint32_t sid, std::uint32_t ssid,
                                         bool ssid_valid = true) noexcept {
        Command command{};
        command.opcode = CmdOpcode::CFGI_CD;
        command.sid = sid;
        command.ssid = ssid;
        command.ssid_valid = ssid_valid;
        return command;
    }

    [[nodiscard]] static Command tlbi_nh_asid(std::uint16_t vmid,
                                              std::uint16_t asid) noexcept {
        Command command{};
        command.opcode = CmdOpcode::TLBI_NH_ASID;
        command.vmid = vmid;
        command.asid = asid;
        return command;
    }

    [[nodiscard]] static Command tlbi_nh_all(std::uint16_t vmid) noexcept {
        Command command{};
        command.opcode = CmdOpcode::TLBI_NH_ALL;
        command.vmid = vmid;
        return command;
    }

    [[nodiscard]] static Command tlbi_s12_vmall(std::uint16_t vmid) noexcept {
        Command command{};
        command.opcode = CmdOpcode::TLBI_S12_VMALL;
        command.vmid = vmid;
        return command;
    }

    [[nodiscard]] static Command sync() noexcept {
        Command command{};
        command.opcode = CmdOpcode::SYNC;
        return command;
    }
};

inline void encode_command(const Command& command,
                           std::uint8_t raw[kCommandBytes]) noexcept {
    for (std::size_t i = 0; i < kCommandBytes; ++i) {
        raw[i] = 0U;
    }
    std::uint64_t word0 = static_cast<std::uint64_t>(command.opcode);
    word0 |= static_cast<std::uint64_t>(command.vmid) << 8U;
    word0 |= static_cast<std::uint64_t>(command.asid) << 24U;
    word0 |= (static_cast<std::uint64_t>(command.ssid) & 0xFFFFU) << 40U;
    if (command.ssid_valid) {
        word0 |= static_cast<std::uint64_t>(1) << 56U;
    }
    const std::uint64_t word1 =
        static_cast<std::uint64_t>(command.sid) |
        ((command.ipa & 0xFFFFFFFFULL) << 32U);
    detail::store_le64(raw, word0);
    detail::store_le64(raw + 8U, word1);
}

[[nodiscard]] inline bool decode_command(const std::uint8_t raw[kCommandBytes],
                                         Command& command, Event& event) noexcept {
    const std::uint64_t word0 = detail::load_le64(raw);
    const std::uint64_t word1 = detail::load_le64(raw + 8U);

    command = Command{};
    command.opcode = static_cast<CmdOpcode>(word0 & 0xFFU);
    command.vmid = static_cast<std::uint16_t>((word0 >> 8U) & 0xFFFFU);
    command.asid = static_cast<std::uint16_t>((word0 >> 24U) & 0xFFFFU);
    command.ssid = static_cast<std::uint32_t>((word0 >> 40U) & 0xFFFFU);
    command.ssid_valid = ((word0 >> 56U) & 1U) != 0U;
    command.sid = static_cast<std::uint32_t>(word1 & 0xFFFFFFFFU);
    command.ipa = (word1 >> 32U) & 0xFFFFFFFFULL;

    if ((word0 >> 57U) != 0U) {
        event = Event{EventType::C_BAD_CMDQ, EventReason::ReservedBits,
                      FaultClass::ST};
        return false;
    }

    switch (command.opcode) {
    case CmdOpcode::CFGI_STE:
        if (command.ssid != 0U || command.ssid_valid || command.vmid != 0U ||
            command.asid != 0U || command.ipa != 0U) {
            event = Event{EventType::C_BAD_CMDQ, EventReason::ReservedBits,
                          FaultClass::ST};
            return false;
        }
        break;
    case CmdOpcode::CFGI_CD:
    case CmdOpcode::CFGI_CD_ALL:
        if (command.vmid != 0U || command.asid != 0U || command.ipa != 0U) {
            event = Event{EventType::C_BAD_CMDQ, EventReason::ReservedBits,
                          FaultClass::ST};
            return false;
        }
        break;
    case CmdOpcode::TLBI_NH_ALL:
    case CmdOpcode::TLBI_NH_ASID:
    case CmdOpcode::TLBI_S12_VMALL:
        if (command.sid != 0U || command.ssid != 0U || command.ssid_valid ||
            command.ipa != 0U) {
            event = Event{EventType::C_BAD_CMDQ, EventReason::ReservedBits,
                          FaultClass::ST};
            return false;
        }
        break;
    case CmdOpcode::SYNC:
        if (command.sid != 0U || command.ssid != 0U || command.ssid_valid ||
            command.vmid != 0U || command.asid != 0U || command.ipa != 0U) {
            event = Event{EventType::C_BAD_CMDQ, EventReason::ReservedBits,
                          FaultClass::ST};
            return false;
        }
        break;
    default:
        event = Event{EventType::C_BAD_CMDQ, EventReason::IllegalCommand,
                      FaultClass::ST};
        return false;
    }
    return true;
}

struct QueuePointer {
    std::uint32_t index{0};
    bool wrap{false};
};

class CommandQueue {
public:
    CommandQueue() = default;

    CommandQueue(Memory& memory, std::uint64_t base, std::uint32_t entries)
        : memory_(&memory), base_(base), entries_(entries),
          configured_(entries != 0U && is_power_of_two(entries) &&
                      (base & 15U) == 0U) {}

    [[nodiscard]] bool configured() const noexcept { return configured_; }
    [[nodiscard]] std::uint32_t entries() const noexcept { return entries_; }

    [[nodiscard]] bool push(const Command& command) {
        if (!configured_ || paused_ || full()) {
            return false;
        }
        std::array<std::uint8_t, kCommandBytes> raw{};
        encode_command(command, raw.data());
        const std::uint64_t address =
            base_ + static_cast<std::uint64_t>(prod_.index) * kCommandBytes;
        if (!memory_->write(address, raw.data(), raw.size())) {
            return false;
        }
        advance(prod_);
        return true;
    }

    [[nodiscard]] bool read_head(Command& command, Event& event) const {
        if (!configured_ || empty()) {
            return false;
        }
        std::array<std::uint8_t, kCommandBytes> raw{};
        const std::uint64_t address =
            base_ + static_cast<std::uint64_t>(cons_.index) * kCommandBytes;
        if (!memory_->read(address, raw.data(), raw.size())) {
            event = Event{EventType::C_BAD_CMDQ, EventReason::BadPointer,
                          FaultClass::ST};
            return false;
        }
        return decode_command(raw.data(), command, event);
    }

    void consume() noexcept {
        if (!empty()) {
            advance(cons_);
        }
    }

    [[nodiscard]] bool empty() const noexcept {
        return prod_.index == cons_.index && prod_.wrap == cons_.wrap;
    }

    [[nodiscard]] bool full() const noexcept {
        return prod_.index == cons_.index && prod_.wrap != cons_.wrap;
    }

    [[nodiscard]] std::uint32_t prod_value() const noexcept {
        return prod_.index | (prod_.wrap ? entries_ : 0U);
    }

    [[nodiscard]] std::uint32_t cons_value() const noexcept {
        return cons_.index | (cons_.wrap ? entries_ : 0U);
    }

    void set_prod_value(std::uint32_t value) noexcept {
        if (!configured_) {
            return;
        }
        prod_.index = value & (entries_ - 1U);
        prod_.wrap = (value & entries_) != 0U;
    }

    void set_cons_value(std::uint32_t value) noexcept {
        if (!configured_) {
            return;
        }
        cons_.index = value & (entries_ - 1U);
        cons_.wrap = (value & entries_) != 0U;
    }

    [[nodiscard]] QueuePointer prod() const noexcept { return prod_; }
    [[nodiscard]] QueuePointer cons() const noexcept { return cons_; }
    void set_prod(QueuePointer pointer) noexcept { prod_ = pointer; }
    void set_cons(QueuePointer pointer) noexcept { cons_ = pointer; }

    [[nodiscard]] bool cons_err() const noexcept { return cons_err_; }
    [[nodiscard]] bool paused() const noexcept { return paused_; }

    void raise_error() noexcept {
        cons_err_ = true;
        paused_ = true;
    }

    void clear_error() noexcept {
        cons_err_ = false;
        paused_ = false;
    }

private:
    [[nodiscard]] static bool is_power_of_two(std::uint32_t value) noexcept {
        return value != 0U && (value & (value - 1U)) == 0U;
    }

    void advance(QueuePointer& pointer) noexcept {
        pointer.index = (pointer.index + 1U) & (entries_ - 1U);
        if (pointer.index == 0U) {
            pointer.wrap = !pointer.wrap;
        }
    }

    Memory* memory_{nullptr};
    std::uint64_t base_{0};
    std::uint32_t entries_{0};
    bool configured_{false};
    QueuePointer prod_{};
    QueuePointer cons_{};
    bool cons_err_{false};
    bool paused_{false};
};

} // namespace smmuv3

#endif // SMMUV3_COMMAND_QUEUE_HPP
