#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace x86seg {

enum class CpuMode {
    Protected32,
    Long64,
};

enum class TableKind {
    Gdt,
    Ldt,
    Idt,
};

enum class SegmentRegister {
    CS,
    SS,
    DS,
    ES,
    FS,
    GS,
};

enum class AccessType {
    Read,
    Write,
    Execute,
};

enum class Fault {
    None,
    NullSelector,
    SelectorIndexOutOfRange,
    TableLimitExceeded,
    SegmentLimitExceeded,
    DescriptorNotPresent,
    DescriptorIsSystem,
    NotCodeSegment,
    NotDataSegment,
    NotWritableData,
    NotReadableCode,
    PrivilegeViolation,
    GateNotAllowedForJump,
    NotCallGate,
    GatePrivilegeViolation,
    TargetNotCodeSegment,
    TargetPrivilegeViolation,
    TssMissing,
    TssSelectorInvalid,
    TssDescriptorInvalid,
    TssTooSmall,
    TssStackSelectorMissing,
    TssStackInvalid,
    StackSegmentInvalid,
    StackNotWritable,
    ParameterCountOutOfRange,
    ParameterCopyOutOfBounds,
    NonCanonicalAddress,
    IoPrivilegeDenied,
    IoBitmapMissing,
    IoPermissionDenied,
    UnsupportedDescriptor,
    InvalidWidth,
    InvalidSelector,
};

std::string_view faultName(Fault fault) noexcept;

struct Selector {
    std::uint16_t value = 0;

    constexpr Selector() noexcept = default;
    constexpr explicit Selector(std::uint16_t raw) noexcept : value(raw) {}

    constexpr std::uint16_t index() const noexcept {
        return static_cast<std::uint16_t>((value >> 3) & 0x1FFFu);
    }
    constexpr bool tableIndicator() const noexcept {
        return ((value >> 2) & 1u) != 0;
    }
    constexpr bool isLdt() const noexcept { return tableIndicator(); }
    constexpr std::uint8_t rpl() const noexcept {
        return static_cast<std::uint8_t>(value & 3u);
    }
    constexpr bool isNull() const noexcept { return index() == 0; }
    constexpr std::uint16_t raw() const noexcept { return value; }

    constexpr bool operator==(Selector other) const noexcept {
        return value == other.value;
    }
    constexpr bool operator!=(Selector other) const noexcept {
        return value != other.value;
    }
};

constexpr Selector makeSelector(std::uint16_t index, bool use_ldt,
                                std::uint8_t rpl) noexcept {
    return Selector(static_cast<std::uint16_t>(
        ((index & 0x1FFFu) << 3) | (use_ldt ? 4u : 0u) | (rpl & 3u)));
}

enum class DescriptorKind {
    Null,
    Data,
    Code,
    System,
    Gate,
};

struct Descriptor {
    std::uint64_t raw_low = 0;
    std::uint64_t raw_high = 0;
    std::uint8_t raw_size = 8;

    std::uint64_t base = 0;
    std::uint32_t raw_limit = 0;
    std::uint32_t limit = 0;

    std::uint8_t type = 0;
    std::uint8_t dpl = 0;
    bool system = false;
    bool present = false;
    bool granularity = false;
    bool db = false;
    bool long_mode = false;
    bool available = false;

    std::uint16_t gate_selector = 0;
    std::uint64_t gate_offset = 0;
    std::uint8_t parameter_count = 0;
    std::uint8_t ist = 0;

    constexpr bool isNull() const noexcept { return raw_size == 0; }
    constexpr bool isData() const noexcept {
        return system && ((type & 0x8u) == 0);
    }
    constexpr bool isCode() const noexcept {
        return system && ((type & 0x8u) != 0);
    }
    constexpr bool isConformingCode() const noexcept {
        return isCode() && ((type & 0x4u) != 0);
    }
    constexpr bool isExpandDownData() const noexcept {
        return isData() && ((type & 0x4u) != 0);
    }
    constexpr bool isWritableData() const noexcept {
        return isData() && ((type & 0x2u) != 0);
    }
    constexpr bool isReadableCode() const noexcept {
        return isCode() && ((type & 0x2u) != 0);
    }
    constexpr bool isAccessed() const noexcept {
        return (type & 0x1u) != 0;
    }
    constexpr bool isCallGate() const noexcept {
        return !system && (type == 0x4u || type == 0xCu);
    }
    constexpr bool isInterruptGate() const noexcept {
        return !system && (type == 0x6u || type == 0xEu);
    }
    constexpr bool isTrapGate() const noexcept {
        return !system && (type == 0x7u || type == 0xFu);
    }
    constexpr bool isTaskGate() const noexcept {
        return !system && type == 0x5u;
    }
    constexpr bool isGate() const noexcept {
        return isCallGate() || isInterruptGate() || isTrapGate() ||
               isTaskGate();
    }
    constexpr bool isTss() const noexcept {
        return !system &&
               (type == 0x1u || type == 0x3u || type == 0x9u || type == 0xBu);
    }
    constexpr bool isLdtDescriptor() const noexcept {
        return !system && type == 0x2u;
    }
    constexpr bool is16BitGate() const noexcept {
        return !system && type == 0x4u;
    }
    constexpr DescriptorKind kind() const noexcept {
        if (isNull()) return DescriptorKind::Null;
        if (system) return isCode() ? DescriptorKind::Code
                                    : DescriptorKind::Data;
        return isGate() ? DescriptorKind::Gate : DescriptorKind::System;
    }
};

Selector decodeSelector(std::uint16_t raw) noexcept;

Descriptor decodeDescriptor(const std::uint8_t* bytes, std::size_t size,
                            CpuMode mode) noexcept;

struct DescriptorTable {
    std::vector<std::uint8_t> bytes;
    std::uint32_t limit = 0;
    std::uint16_t entry_size = 8;

    DescriptorTable() = default;
    explicit DescriptorTable(std::vector<std::uint8_t> data,
                             std::uint32_t byte_limit,
                             std::uint16_t bytes_per_entry = 8)
        : bytes(std::move(data)),
          limit(byte_limit),
          entry_size(bytes_per_entry) {}

    static DescriptorTable fromBytes(std::vector<std::uint8_t> data,
                                     std::uint16_t bytes_per_entry = 8);
};

enum class TssFormat {
    Bits16,
    Bits32,
    Bits64,
};

struct Tss {
    std::vector<std::uint8_t> bytes;
    std::uint32_t limit = 0;
    TssFormat format = TssFormat::Bits32;

    bool ioMapBase(std::uint16_t& base) const noexcept;
};

struct MachineState {
    std::uint8_t cpl = 0;
    std::uint8_t iopl = 0;
    std::uint16_t ss = 0;
    std::uint64_t esp = 0;
    std::uint16_t tr = 0;
    std::uint64_t rip = 0;

    void setIoplFromEflags(std::uint32_t eflags) noexcept {
        iopl = static_cast<std::uint8_t>((eflags >> 12u) & 3u);
    }
};

struct DescriptorResult {
    bool ok = false;
    Fault fault = Fault::None;
    Descriptor descriptor{};
};

struct SegmentLoad {
    bool ok = false;
    Fault fault = Fault::None;
    bool null_selector = false;
    Selector selector{};
    Descriptor descriptor{};
    std::uint64_t linear_base = 0;
};

struct Transfer {
    bool ok = false;
    Fault fault = Fault::None;
    bool via_gate = false;
    bool stack_switch = false;
    Selector target_selector{};
    std::uint16_t new_cpl = 0;
    std::uint64_t target_offset = 0;
    std::uint64_t target_linear = 0;
    std::uint16_t new_ss = 0;
    std::uint64_t new_sp = 0;
    std::uint32_t parameter_bytes = 0;
};

struct IoDecision {
    bool allowed = false;
    Fault fault = Fault::IoPermissionDenied;
    std::uint32_t ports_checked = 0;
    bool checked_bitmap = false;
};

class SegmentEngine {
public:
    explicit SegmentEngine(CpuMode mode = CpuMode::Protected32) noexcept;

    CpuMode mode() const noexcept { return mode_; }
    void setMode(CpuMode mode) noexcept { mode_ = mode; }

    void setGdt(DescriptorTable table) noexcept;
    void setLdt(DescriptorTable table) noexcept;
    void setIdt(DescriptorTable table) noexcept;
    void setTss(Tss tss) noexcept;
    void setTaskRegister(std::uint16_t selector) noexcept;

    const DescriptorTable& gdt() const noexcept { return gdt_; }
    const DescriptorTable& ldt() const noexcept { return ldt_; }
    const DescriptorTable& idt() const noexcept { return idt_; }
    const Tss& tss() const noexcept { return tss_; }
    std::uint16_t taskRegister() const noexcept { return task_register_; }

    Descriptor decode(std::uint64_t low, std::uint64_t high = 0,
                      bool has_high = false) const noexcept;
    Descriptor decode(const std::uint8_t* bytes, std::size_t size) const
        noexcept;

    DescriptorResult fetch(Selector selector, TableKind table) const noexcept;
    DescriptorResult fetchGdt(Selector selector) const noexcept {
        return fetch(selector, TableKind::Gdt);
    }
    DescriptorResult fetchLdt(Selector selector) const noexcept {
        return fetch(selector, TableKind::Ldt);
    }
    DescriptorResult fetchIdt(std::uint8_t vector) const noexcept;

    SegmentLoad loadSegment(const MachineState& state, SegmentRegister reg,
                            Selector selector, std::uint64_t offset = 0,
                            unsigned byte_count = 0,
                            AccessType access = AccessType::Read) const
        noexcept;
    SegmentLoad loadDataSegment(const MachineState& state, Selector selector,
                                std::uint64_t offset = 0,
                                unsigned byte_count = 0,
                                AccessType access = AccessType::Read) const
        noexcept;
    SegmentLoad loadStackSegment(const MachineState& state, Selector selector,
                                 std::uint64_t offset = 0,
                                 unsigned byte_count = 0) const noexcept;
    SegmentLoad loadCodeSegment(const MachineState& state, Selector selector,
                                std::uint64_t offset = 0,
                                unsigned byte_count = 0) const noexcept;

    Transfer farJump(const MachineState& state, Selector selector,
                     std::uint64_t offset = 0) const noexcept;
    Transfer farCall(const MachineState& state, Selector selector,
                     std::uint64_t offset = 0) const noexcept;
    Transfer callGate(const MachineState& state,
                      Selector gate_selector) const noexcept;

    IoDecision checkIoAccess(const MachineState& state, std::uint16_t port,
                             unsigned width) const noexcept;
    static IoDecision checkIoBitmap(const Tss& tss, std::uint16_t port,
                                    unsigned width) noexcept;

    static bool isCanonical(std::uint64_t address) noexcept;

    bool offsetInSegment(const Descriptor& descriptor, std::uint64_t offset,
                         unsigned byte_count = 0) const noexcept;
    std::uint64_t linearize(const Descriptor& descriptor,
                            std::uint64_t offset) const noexcept;

private:
    DescriptorResult fetchAt(const DescriptorTable& table, Selector selector,
                             std::uint64_t byte_offset,
                             std::size_t descriptor_size,
                             Fault out_of_range_fault) const noexcept;
    Transfer transferToCode(const MachineState& state, Selector selector,
                            std::uint64_t offset, bool is_call) const noexcept;
    Transfer performStackSwitch(const MachineState& state,
                                const Descriptor& gate,
                                const Descriptor& target_code,
                                std::uint16_t new_cpl) const noexcept;

    CpuMode mode_;
    DescriptorTable gdt_;
    DescriptorTable ldt_;
    DescriptorTable idt_;
    Tss tss_;
    std::uint16_t task_register_ = 0;
};

}  // namespace x86seg
