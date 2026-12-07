#include "x86seg/x86seg.hpp"

#include <algorithm>
#include <limits>

namespace x86seg {
namespace {

std::uint64_t readLe(const std::uint8_t* bytes, std::size_t count) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < count; ++i) {
        value |= static_cast<std::uint64_t>(bytes[i]) << (i * 8u);
    }
    return value;
}

std::uint16_t read16(const std::vector<std::uint8_t>& bytes,
                     std::size_t offset, bool& present) noexcept {
    if (offset + 2u > bytes.size()) {
        present = false;
        return 0;
    }
    present = true;
    return static_cast<std::uint16_t>(readLe(bytes.data() + offset, 2));
}

bool fieldFits(std::uint32_t limit, std::size_t offset,
               std::size_t width) noexcept {
    if (offset > std::numeric_limits<std::uint32_t>::max()) return false;
    return static_cast<std::uint64_t>(offset) + width - 1u <= limit;
}

std::uint64_t selectorByteOffset(Selector selector,
                                 std::uint16_t entry_size) noexcept {
    return static_cast<std::uint64_t>(selector.index()) *
           static_cast<std::uint64_t>(entry_size);
}

std::uint64_t stackMaximum(const Descriptor& stack) noexcept {
    return stack.db ? 0xFFFFFFFFULL : 0xFFFFULL;
}

bool stackOffsetValid(const Descriptor& stack, std::uint64_t offset,
                      unsigned width = 0) noexcept {
    if (width != 0u &&
        offset > std::numeric_limits<std::uint64_t>::max() -
                     (static_cast<std::uint64_t>(width) - 1u)) {
        return false;
    }
    const std::uint64_t end =
        width == 0 ? offset : offset + static_cast<std::uint64_t>(width) - 1u;
    if (stack.isExpandDownData()) {
        return offset > stack.limit && end <= stackMaximum(stack);
    }
    return end <= stack.limit;
}

}  // namespace

Selector decodeSelector(std::uint16_t raw) noexcept { return Selector(raw); }

Descriptor decodeDescriptor(const std::uint8_t* bytes, std::size_t size,
                            CpuMode mode) noexcept {
    Descriptor descriptor;
    if (bytes == nullptr || size < 8u) {
        descriptor.raw_size = 0;
        return descriptor;
    }

    descriptor.raw_size = size >= 16u ? 16u : 8u;
    descriptor.raw_low = readLe(bytes, 8);

    descriptor.raw_limit = static_cast<std::uint32_t>(
        (descriptor.raw_low & 0xFFFFu) |
        (((descriptor.raw_low >> 48u) & 0xFu) << 16u));
    descriptor.granularity = ((descriptor.raw_low >> 55u) & 1u) != 0;
    descriptor.db = ((descriptor.raw_low >> 54u) & 1u) != 0;
    descriptor.long_mode = ((descriptor.raw_low >> 53u) & 1u) != 0;
    descriptor.available = ((descriptor.raw_low >> 52u) & 1u) != 0;
    descriptor.limit = descriptor.granularity
                           ? static_cast<std::uint32_t>(
                                 (static_cast<std::uint64_t>(
                                      descriptor.raw_limit)
                                  << 12u) |
                                 0xFFFu)
                           : descriptor.raw_limit;
    descriptor.type = static_cast<std::uint8_t>(
        (descriptor.raw_low >> 40u) & 0xFu);
    descriptor.system = ((descriptor.raw_low >> 44u) & 1u) != 0;
    descriptor.dpl = static_cast<std::uint8_t>(
        (descriptor.raw_low >> 45u) & 0x3u);
    descriptor.present = ((descriptor.raw_low >> 47u) & 1u) != 0;

    std::uint64_t base_low =
        ((descriptor.raw_low >> 16u) & 0xFFFFu) |
        (((descriptor.raw_low >> 32u) & 0xFFu) << 16u) |
        (((descriptor.raw_low >> 56u) & 0xFFu) << 24u);

    if (descriptor.raw_size == 16u) {
        descriptor.raw_high = readLe(bytes + 8, 8);
    }

    if (!descriptor.system && descriptor.isGate()) {
        descriptor.gate_selector = static_cast<std::uint16_t>(
            (descriptor.raw_low >> 16u) & 0xFFFFu);
        descriptor.gate_offset =
            (descriptor.raw_low & 0xFFFFu) |
            (((descriptor.raw_low >> 48u) & 0xFFFFu) << 16u);
        descriptor.parameter_count = static_cast<std::uint8_t>(
            (descriptor.raw_low >> 32u) & 0x1Fu);
        descriptor.ist = static_cast<std::uint8_t>(
            (descriptor.raw_low >> 32u) & 0x7u);
        if (descriptor.raw_size == 16u) {
            descriptor.gate_offset |=
                (descriptor.raw_high & 0xFFFFFFFFULL) << 32u;
        }
        if (descriptor.type == 0x4u || descriptor.type == 0x6u ||
            descriptor.type == 0x7u) {
            descriptor.gate_offset &= 0xFFFFu;
        }
    } else {
        descriptor.base = base_low;
        if (descriptor.raw_size == 16u) {
            descriptor.base |=
                (descriptor.raw_high & 0xFFFFFFFFULL) << 32u;
        }
    }

    if (mode == CpuMode::Protected32) {
        descriptor.gate_offset &= 0xFFFFFFFFULL;
        descriptor.base &= 0xFFFFFFFFULL;
    }
    return descriptor;
}

DescriptorTable DescriptorTable::fromBytes(std::vector<std::uint8_t> data,
                                           std::uint16_t bytes_per_entry) {
    const std::uint32_t byte_limit =
        data.empty() ? 0u : static_cast<std::uint32_t>(data.size() - 1u);
    return DescriptorTable(std::move(data), byte_limit, bytes_per_entry);
}

bool Tss::ioMapBase(std::uint16_t& base) const noexcept {
    std::size_t offset = 0;
    switch (format) {
        case TssFormat::Bits16:
            return false;
        case TssFormat::Bits32:
            offset = 0x64u;
            break;
        case TssFormat::Bits64:
            offset = 0x66u;
            break;
    }
    bool present = false;
    base = read16(bytes, offset, present);
    return present;
}

std::string_view faultName(Fault fault) noexcept {
    switch (fault) {
        case Fault::None:
            return "none";
        case Fault::NullSelector:
            return "null selector";
        case Fault::SelectorIndexOutOfRange:
            return "selector index out of range";
        case Fault::TableLimitExceeded:
            return "descriptor table limit exceeded";
        case Fault::SegmentLimitExceeded:
            return "segment limit exceeded";
        case Fault::DescriptorNotPresent:
            return "descriptor not present";
        case Fault::DescriptorIsSystem:
            return "system descriptor cannot be used as a segment";
        case Fault::NotCodeSegment:
            return "not a code segment";
        case Fault::NotDataSegment:
            return "not a data segment";
        case Fault::NotWritableData:
            return "data segment is not writable";
        case Fault::NotReadableCode:
            return "code segment is not readable";
        case Fault::PrivilegeViolation:
            return "privilege violation";
        case Fault::GateNotAllowedForJump:
            return "call gate cannot be used by a jump";
        case Fault::NotCallGate:
            return "descriptor is not a call gate";
        case Fault::GatePrivilegeViolation:
            return "call gate privilege check failed";
        case Fault::TargetNotCodeSegment:
            return "call gate target is not code";
        case Fault::TargetPrivilegeViolation:
            return "call gate target privilege check failed";
        case Fault::TssMissing:
            return "task state segment missing";
        case Fault::TssSelectorInvalid:
            return "task register selector is invalid";
        case Fault::TssDescriptorInvalid:
            return "task register descriptor is invalid";
        case Fault::TssTooSmall:
            return "task state segment limit too small";
        case Fault::TssStackSelectorMissing:
            return "TSS privilege stack selector is null";
        case Fault::TssStackInvalid:
            return "TSS privilege stack segment is invalid";
        case Fault::StackSegmentInvalid:
            return "current stack segment is invalid";
        case Fault::StackNotWritable:
            return "stack segment is not writable";
        case Fault::ParameterCountOutOfRange:
            return "call gate parameter count out of range";
        case Fault::ParameterCopyOutOfBounds:
            return "call gate parameter copy crosses a stack boundary";
        case Fault::NonCanonicalAddress:
            return "non-canonical 64-bit entry address";
        case Fault::IoPrivilegeDenied:
            return "I/O privilege level forbids access";
        case Fault::IoBitmapMissing:
            return "I/O permission bitmap byte is missing";
        case Fault::IoPermissionDenied:
            return "I/O permission bitmap denies access";
        case Fault::UnsupportedDescriptor:
            return "unsupported descriptor type";
        case Fault::InvalidWidth:
            return "invalid access width";
        case Fault::InvalidSelector:
            return "invalid selector";
    }
    return "unknown fault";
}

SegmentEngine::SegmentEngine(CpuMode mode) noexcept : mode_(mode) {}

void SegmentEngine::setGdt(DescriptorTable table) noexcept {
    gdt_ = std::move(table);
}

void SegmentEngine::setLdt(DescriptorTable table) noexcept {
    ldt_ = std::move(table);
}

void SegmentEngine::setIdt(DescriptorTable table) noexcept {
    idt_ = std::move(table);
}

void SegmentEngine::setTss(Tss tss) noexcept { tss_ = std::move(tss); }

void SegmentEngine::setTaskRegister(std::uint16_t selector) noexcept {
    task_register_ = selector;
}

Descriptor SegmentEngine::decode(std::uint64_t low, std::uint64_t high,
                                 bool has_high) const noexcept {
    std::uint8_t raw[16] = {};
    for (unsigned i = 0; i < 8; ++i) {
        raw[i] = static_cast<std::uint8_t>((low >> (i * 8u)) & 0xFFu);
    }
    for (unsigned i = 0; i < 8; ++i) {
        raw[8u + i] = static_cast<std::uint8_t>(
            (high >> (i * 8u)) & 0xFFu);
    }
    return decodeDescriptor(raw, has_high ? 16u : 8u, mode_);
}

Descriptor SegmentEngine::decode(const std::uint8_t* bytes,
                                  std::size_t size) const noexcept {
    return decodeDescriptor(bytes, size, mode_);
}

DescriptorResult SegmentEngine::fetchAt(
    const DescriptorTable& table, Selector selector,
    std::uint64_t byte_offset, std::size_t descriptor_size,
    Fault out_of_range_fault) const noexcept {
    DescriptorResult result;
    if (selector.isNull()) {
        result.fault = Fault::NullSelector;
        return result;
    }
    if (table.limit == 0u && table.bytes.empty()) {
        result.fault = out_of_range_fault;
        return result;
    }
    if (byte_offset > std::numeric_limits<std::uint32_t>::max()) {
        result.fault = Fault::SelectorIndexOutOfRange;
        return result;
    }
    const std::uint64_t end =
        byte_offset + static_cast<std::uint64_t>(descriptor_size) - 1u;
    if (end > table.limit || byte_offset >= table.bytes.size()) {
        result.fault = out_of_range_fault;
        return result;
    }
    const std::size_t available =
        std::min<std::size_t>(descriptor_size,
                              table.bytes.size() -
                                  static_cast<std::size_t>(byte_offset));
    if (available < descriptor_size) {
        result.fault = out_of_range_fault;
        return result;
    }
    result.descriptor =
        decodeDescriptor(table.bytes.data() + byte_offset, available, mode_);
    result.ok = true;
    return result;
}

DescriptorResult SegmentEngine::fetch(Selector selector,
                                      TableKind table) const noexcept {
    if (table == TableKind::Idt) {
        DescriptorResult result;
        result.fault = Fault::InvalidSelector;
        return result;
    }
    const DescriptorTable& selected =
        table == TableKind::Gdt ? gdt_ : ldt_;
    if (selected.entry_size < 8u) {
        DescriptorResult result;
        result.fault = Fault::InvalidSelector;
        return result;
    }
    std::uint64_t offset =
        selectorByteOffset(selector, selected.entry_size);
    std::size_t descriptor_size = selected.entry_size;

    if (selected.entry_size == 8u && mode_ == CpuMode::Long64 &&
        offset + 7u <= selected.limit && offset + 7u < selected.bytes.size()) {
        Descriptor probe = decodeDescriptor(selected.bytes.data() + offset, 8u,
                                            mode_);
        if (!probe.system &&
            (probe.type == 0x2u || probe.type == 0x9u ||
             probe.type == 0xBu || probe.type == 0xCu) &&
            offset + 15u <= selected.limit &&
            offset + 15u < selected.bytes.size()) {
            descriptor_size = 16u;
        }
    }

    return fetchAt(selected, selector, offset, descriptor_size,
                   Fault::TableLimitExceeded);
}

DescriptorResult SegmentEngine::fetchIdt(std::uint8_t vector) const noexcept {
    DescriptorResult result;
    if (idt_.entry_size < 8u) {
        result.fault = Fault::InvalidSelector;
        return result;
    }
    std::uint64_t offset =
        static_cast<std::uint64_t>(vector) * idt_.entry_size;
    std::uint32_t end = idt_.limit;
    if (offset + idt_.entry_size - 1u > end || offset >= idt_.bytes.size()) {
        result.fault = Fault::TableLimitExceeded;
        return result;
    }
    const std::size_t available =
        std::min<std::size_t>(idt_.entry_size,
                              idt_.bytes.size() -
                                  static_cast<std::size_t>(offset));
    if (available < idt_.entry_size) {
        result.fault = Fault::TableLimitExceeded;
        return result;
    }
    result.descriptor =
        decodeDescriptor(idt_.bytes.data() + offset, available, mode_);
    if (result.descriptor.raw_size == 0u) {
        result.fault = Fault::TableLimitExceeded;
        return result;
    }
    result.ok = true;
    return result;
}

bool SegmentEngine::offsetInSegment(const Descriptor& descriptor,
                                     std::uint64_t offset,
                                     unsigned byte_count) const noexcept {
    if (descriptor.isNull() || !descriptor.system) return false;
    if (!descriptor.isData() && !descriptor.isCode()) return false;
    if (mode_ == CpuMode::Long64 && descriptor.isCode() &&
        descriptor.long_mode) {
        return true;
    }
    if (byte_count != 0u &&
        offset > std::numeric_limits<std::uint64_t>::max() -
                     (static_cast<std::uint64_t>(byte_count) - 1u)) {
        return false;
    }
    const std::uint64_t end =
        byte_count == 0
            ? offset
            : offset + static_cast<std::uint64_t>(byte_count) - 1u;
    if (descriptor.isExpandDownData()) {
        const std::uint64_t maximum = stackMaximum(descriptor);
        return offset > descriptor.limit && end <= maximum;
    }
    return end <= descriptor.limit;
}

std::uint64_t SegmentEngine::linearize(const Descriptor& descriptor,
                                        std::uint64_t offset) const noexcept {
    const std::uint64_t linear = descriptor.base + offset;
    return mode_ == CpuMode::Protected32 ? (linear & 0xFFFFFFFFULL) : linear;
}

SegmentLoad SegmentEngine::loadSegment(
    const MachineState& state, SegmentRegister reg, Selector selector,
    std::uint64_t offset, unsigned byte_count, AccessType access) const
    noexcept {
    SegmentLoad result;
    result.selector = selector;

    if (selector.isNull()) {
        result.null_selector = true;
        if (reg == SegmentRegister::SS || reg == SegmentRegister::CS) {
            result.fault = Fault::NullSelector;
            return result;
        }
        result.ok = true;
        return result;
    }

    auto fetched = fetch(selector, selector.tableIndicator()
                                       ? TableKind::Ldt
                                       : TableKind::Gdt);
    if (!fetched.ok) {
        result.fault = fetched.fault;
        return result;
    }
    const Descriptor& descriptor = fetched.descriptor;
    if (!descriptor.present) {
        result.fault = Fault::DescriptorNotPresent;
        return result;
    }
    if (descriptor.isGate()) {
        result.fault = Fault::DescriptorIsSystem;
        return result;
    }

    const std::uint8_t cpl = state.cpl;
    const std::uint8_t rpl = selector.rpl();

    if (reg == SegmentRegister::SS) {
        if (!descriptor.isData()) {
            result.fault = Fault::NotDataSegment;
            return result;
        }
        if (!descriptor.isWritableData()) {
            result.fault = Fault::StackNotWritable;
            return result;
        }
        if (descriptor.dpl != cpl || rpl != cpl) {
            result.fault = Fault::PrivilegeViolation;
            return result;
        }
        if (byte_count != 0u &&
            !stackOffsetValid(descriptor, offset, byte_count)) {
            result.fault = Fault::StackSegmentInvalid;
            return result;
        }
    } else if (reg == SegmentRegister::CS) {
        if (!descriptor.isCode()) {
            result.fault = Fault::NotCodeSegment;
            return result;
        }
        if (descriptor.isConformingCode()) {
            if (descriptor.dpl > cpl) {
                result.fault = Fault::PrivilegeViolation;
                return result;
            }
        } else if (descriptor.dpl != cpl || rpl > cpl) {
            result.fault = Fault::PrivilegeViolation;
            return result;
        }
        if (byte_count != 0u &&
            !offsetInSegment(descriptor, offset, byte_count)) {
            result.fault = Fault::SegmentLimitExceeded;
            return result;
        }
    } else {
        if (descriptor.isCode()) {
            if (!descriptor.isConformingCode()) {
                result.fault = Fault::NotDataSegment;
                return result;
            }
            if (descriptor.dpl > cpl) {
                result.fault = Fault::PrivilegeViolation;
                return result;
            }
            if (access == AccessType::Write) {
                result.fault = Fault::NotWritableData;
                return result;
            }
        } else if (descriptor.isData()) {
            if (std::max(cpl, rpl) > descriptor.dpl) {
                result.fault = Fault::PrivilegeViolation;
                return result;
            }
            if (access == AccessType::Write &&
                !descriptor.isWritableData()) {
                result.fault = Fault::NotWritableData;
                return result;
            }
        } else {
            result.fault = Fault::DescriptorIsSystem;
            return result;
        }
        if (byte_count != 0u &&
            !offsetInSegment(descriptor, offset, byte_count)) {
            result.fault = Fault::SegmentLimitExceeded;
            return result;
        }
    }

    result.ok = true;
    result.descriptor = descriptor;
    result.linear_base = linearize(descriptor, 0);
    return result;
}

SegmentLoad SegmentEngine::loadDataSegment(
    const MachineState& state, Selector selector, std::uint64_t offset,
    unsigned byte_count, AccessType access) const noexcept {
    return loadSegment(state, SegmentRegister::DS, selector, offset,
                       byte_count, access);
}

SegmentLoad SegmentEngine::loadStackSegment(const MachineState& state,
                                             Selector selector,
                                             std::uint64_t offset,
                                             unsigned byte_count) const
    noexcept {
    return loadSegment(state, SegmentRegister::SS, selector, offset,
                       byte_count, AccessType::Read);
}

SegmentLoad SegmentEngine::loadCodeSegment(const MachineState& state,
                                            Selector selector,
                                            std::uint64_t offset,
                                            unsigned byte_count) const
    noexcept {
    return loadSegment(state, SegmentRegister::CS, selector, offset,
                       byte_count, AccessType::Execute);
}

Transfer SegmentEngine::transferToCode(const MachineState& state,
                                        Selector selector,
                                        std::uint64_t offset,
                                        bool is_call) const noexcept {
    Transfer result;
    auto fetched = fetch(selector, selector.tableIndicator()
                                       ? TableKind::Ldt
                                       : TableKind::Gdt);
    if (!fetched.ok) {
        result.fault = fetched.fault;
        return result;
    }
    const Descriptor& target = fetched.descriptor;

    if (target.isGate()) {
        if (!is_call) {
            result.fault = Fault::GateNotAllowedForJump;
            return result;
        }
        return callGate(state, selector);
    }
    if (!target.present) {
        result.fault = Fault::DescriptorNotPresent;
        return result;
    }
    if (!target.isCode()) {
        result.fault = Fault::NotCodeSegment;
        return result;
    }
    if (target.isConformingCode()) {
        if (target.dpl > state.cpl) {
            result.fault = Fault::PrivilegeViolation;
            return result;
        }
    } else if (target.dpl != state.cpl || selector.rpl() > state.cpl) {
        result.fault = Fault::PrivilegeViolation;
        return result;
    }

    std::uint64_t target_offset = offset;
    if (mode_ == CpuMode::Protected32 ||
        (mode_ == CpuMode::Long64 && !target.long_mode)) {
        target_offset &= 0xFFFFFFFFULL;
    }
    if (mode_ == CpuMode::Long64 && target.long_mode &&
        !SegmentEngine::isCanonical(target_offset)) {
        result.fault = Fault::NonCanonicalAddress;
        return result;
    }
    if (!(mode_ == CpuMode::Long64 && target.long_mode) &&
        !offsetInSegment(target, target_offset, 1)) {
        result.fault = Fault::SegmentLimitExceeded;
        return result;
    }

    result.ok = true;
    result.via_gate = false;
    result.stack_switch = false;
    result.target_selector = selector;
    result.new_cpl = state.cpl;
    result.target_offset = target_offset;
    result.target_linear = linearize(target, target_offset);
    return result;
}

Transfer SegmentEngine::farJump(const MachineState& state, Selector selector,
                                 std::uint64_t offset) const noexcept {
    return transferToCode(state, selector, offset, false);
}

Transfer SegmentEngine::farCall(const MachineState& state, Selector selector,
                                 std::uint64_t offset) const noexcept {
    return transferToCode(state, selector, offset, true);
}

Transfer SegmentEngine::callGate(const MachineState& state,
                                  Selector gate_selector) const noexcept {
    Transfer result;
    auto gate_fetch = fetch(gate_selector, gate_selector.tableIndicator()
                                               ? TableKind::Ldt
                                               : TableKind::Gdt);
    if (!gate_fetch.ok) {
        result.fault = gate_fetch.fault;
        return result;
    }
    const Descriptor& gate = gate_fetch.descriptor;
    if (!gate.present) {
        result.fault = Fault::DescriptorNotPresent;
        return result;
    }
    if (!gate.isCallGate()) {
        result.fault = Fault::NotCallGate;
        return result;
    }
    if (std::max(state.cpl, gate_selector.rpl()) > gate.dpl) {
        result.fault = Fault::GatePrivilegeViolation;
        return result;
    }

    const Selector target_selector(gate.gate_selector);
    if (target_selector.isNull()) {
        result.fault = Fault::NullSelector;
        return result;
    }
    auto target_fetch = fetch(target_selector,
                              target_selector.tableIndicator()
                                  ? TableKind::Ldt
                                  : TableKind::Gdt);
    if (!target_fetch.ok) {
        result.fault = target_fetch.fault;
        return result;
    }
    const Descriptor& target = target_fetch.descriptor;
    if (!target.present) {
        result.fault = Fault::DescriptorNotPresent;
        return result;
    }
    if (!target.isCode()) {
        result.fault = Fault::TargetNotCodeSegment;
        return result;
    }
    if (target.dpl > state.cpl) {
        result.fault = Fault::TargetPrivilegeViolation;
        return result;
    }

    const bool conforming = target.isConformingCode();
    const std::uint16_t new_cpl =
        conforming ? state.cpl : static_cast<std::uint16_t>(target.dpl);
    const bool need_stack_switch = !conforming && new_cpl < state.cpl;

    std::uint64_t target_offset = gate.gate_offset;
    if (mode_ == CpuMode::Protected32 ||
        (mode_ == CpuMode::Long64 && !target.long_mode)) {
        target_offset &= 0xFFFFFFFFULL;
    }
    if (mode_ == CpuMode::Long64 && target.long_mode &&
        !SegmentEngine::isCanonical(target_offset)) {
        result.fault = Fault::NonCanonicalAddress;
        return result;
    }
    if (!(mode_ == CpuMode::Long64 && target.long_mode) &&
        !offsetInSegment(target, target_offset, 1)) {
        result.fault = Fault::SegmentLimitExceeded;
        return result;
    }

    result.ok = true;
    result.via_gate = true;
    result.stack_switch = need_stack_switch;
    result.target_selector = target_selector;
    result.new_cpl = new_cpl;
    result.target_offset = target_offset;
    result.target_linear = linearize(target, target_offset);

    if (need_stack_switch) {
        Transfer stack =
            performStackSwitch(state, gate, target,
                               static_cast<std::uint16_t>(new_cpl));
        if (!stack.ok) {
            result.ok = false;
            result.fault = stack.fault;
            return result;
        }
        result.stack_switch = true;
        result.new_ss = stack.new_ss;
        result.new_sp = stack.new_sp;
        result.parameter_bytes = stack.parameter_bytes;
    }
    return result;
}

Transfer SegmentEngine::performStackSwitch(const MachineState& state,
                                            const Descriptor& gate,
                                            const Descriptor& target_code,
                                            std::uint16_t new_cpl) const
    noexcept {
    Transfer result;
    if (tss_.bytes.empty()) {
        result.fault = Fault::TssMissing;
        return result;
    }

    const std::uint16_t tr =
        state.tr != 0u ? state.tr : task_register_;
    const Selector tr_selector(tr);
    if (tr_selector.isNull()) {
        result.fault = Fault::TssMissing;
        return result;
    }
    if (tr_selector.tableIndicator()) {
        result.fault = Fault::TssSelectorInvalid;
        return result;
    }
    auto tr_fetch = fetchGdt(tr_selector);
    if (!tr_fetch.ok) {
        result.fault = Fault::TssDescriptorInvalid;
        return result;
    }
    const Descriptor& tss_descriptor = tr_fetch.descriptor;
    if (!tss_descriptor.present || !tss_descriptor.isTss()) {
        result.fault = Fault::TssDescriptorInvalid;
        return result;
    }
    const std::uint32_t effective_limit =
        std::min(tss_.limit, tss_descriptor.limit);

    const TssFormat format = tss_.format;
    std::size_t ss_offset = 0;
    std::size_t sp_offset = 0;
    std::size_t ss_width = 2;
    std::size_t sp_width = 4;
    switch (new_cpl) {
        case 0:
            ss_offset = format == TssFormat::Bits16 ? 0x04u : 0x08u;
            sp_offset = format == TssFormat::Bits16 ? 0x02u : 0x04u;
            break;
        case 1:
            ss_offset = format == TssFormat::Bits16 ? 0x08u : 0x10u;
            sp_offset = format == TssFormat::Bits16 ? 0x06u : 0x0Cu;
            break;
        case 2:
            ss_offset = format == TssFormat::Bits16 ? 0x0Cu : 0x18u;
            sp_offset = format == TssFormat::Bits16 ? 0x0Au : 0x14u;
            break;
        default:
            result.fault = Fault::TssStackInvalid;
            return result;
    }
    if (format == TssFormat::Bits64) {
        ss_width = 0;
        sp_width = 8;
        ss_offset = 0;
        sp_offset = new_cpl == 0 ? 0x04u
                                 : (new_cpl == 1 ? 0x0Cu : 0x14u);
    }

    const std::size_t required =
        std::max(ss_width == 0u ? std::size_t{0}
                                : ss_offset + ss_width,
                 sp_offset + sp_width);
    if (required > tss_.bytes.size() ||
        !fieldFits(effective_limit, sp_offset, sp_width) ||
        (ss_width != 0u &&
         !fieldFits(effective_limit, ss_offset, ss_width))) {
        result.fault = Fault::TssTooSmall;
        return result;
    }

    Selector new_ss;
    std::uint64_t new_sp = 0;
    if (format == TssFormat::Bits16) {
        new_ss = Selector(static_cast<std::uint16_t>(
            readLe(tss_.bytes.data() + ss_offset, 2)));
        new_sp = readLe(tss_.bytes.data() + sp_offset, 2);
    } else if (format == TssFormat::Bits32) {
        new_ss = Selector(static_cast<std::uint16_t>(
            readLe(tss_.bytes.data() + ss_offset, 2)));
        new_sp = readLe(tss_.bytes.data() + sp_offset, 4);
    } else {
        new_sp = readLe(tss_.bytes.data() + sp_offset, 8);
    }

    if (format != TssFormat::Bits64) {
        if (new_ss.isNull()) {
            result.fault = Fault::TssStackSelectorMissing;
            return result;
        }
        MachineState stack_state;
        stack_state.cpl = static_cast<std::uint8_t>(new_cpl);
        auto stack_load =
            loadSegment(stack_state, SegmentRegister::SS, new_ss, new_sp, 1,
                        AccessType::Read);
        if (!stack_load.ok) {
            result.fault = Fault::TssStackInvalid;
            return result;
        }
    }

    const std::uint64_t frame_unit =
        format == TssFormat::Bits64
            ? 8u
            : (target_code.db ? 4u : 2u);
    const std::uint64_t frame_bytes = frame_unit * 4u;
    const std::uint64_t parameter_unit =
        gate.is16BitGate() ? 2u : (format == TssFormat::Bits64 ? 8u : 4u);
    const std::uint64_t parameter_bytes =
        static_cast<std::uint64_t>(gate.parameter_count) * parameter_unit;
    const std::uint64_t needed = frame_bytes + parameter_bytes;
    if (format == TssFormat::Bits64) {
        if (needed > new_sp + 1u) {
            result.fault = Fault::ParameterCopyOutOfBounds;
            return result;
        }
    } else {
        MachineState stack_state;
        stack_state.cpl = static_cast<std::uint8_t>(new_cpl);
        auto dest_stack =
            loadSegment(stack_state, SegmentRegister::SS, new_ss, new_sp, 1,
                        AccessType::Read);
        if (!dest_stack.ok) {
            result.fault = Fault::TssStackInvalid;
            return result;
        }
        const Descriptor& stack = dest_stack.descriptor;
        if (stack.isExpandDownData()) {
            if (new_sp <= stack.limit || new_sp > stackMaximum(stack) ||
                needed > new_sp - stack.limit) {
                result.fault = Fault::ParameterCopyOutOfBounds;
                return result;
            }
        } else if (new_sp > stack.limit || needed > new_sp + 1u) {
            result.fault = Fault::ParameterCopyOutOfBounds;
            return result;
        }
        if (parameter_bytes > 0u) {
            MachineState caller = state;
            auto caller_stack =
                loadSegment(caller, SegmentRegister::SS, Selector(state.ss),
                            state.esp, static_cast<unsigned>(parameter_bytes),
                            AccessType::Read);
            if (!caller_stack.ok) {
                result.fault = Fault::ParameterCopyOutOfBounds;
                return result;
            }
        }
    }

    result.ok = true;
    result.stack_switch = true;
    result.new_ss = new_ss.raw();
    result.new_sp = new_sp;
    result.parameter_bytes =
        static_cast<std::uint32_t>(parameter_bytes);
    return result;
}

bool SegmentEngine::isCanonical(std::uint64_t address) noexcept {
    const std::uint64_t high = address >> 48u;
    if ((address & (1ULL << 47u)) != 0u) {
        return high == 0xFFFFu;
    }
    return high == 0u;
}

IoDecision SegmentEngine::checkIoBitmap(const Tss& tss, std::uint16_t port,
                                         unsigned width) noexcept {
    IoDecision decision;
    decision.fault = Fault::IoPermissionDenied;
    if (width != 1u && width != 2u && width != 4u) {
        decision.fault = Fault::InvalidWidth;
        return decision;
    }

    std::size_t base_field = 0;
    if (tss.format == TssFormat::Bits16) {
        decision.fault = Fault::IoBitmapMissing;
        return decision;
    }
    base_field = tss.format == TssFormat::Bits32 ? 0x64u : 0x66u;
    if (!fieldFits(tss.limit, base_field, 2u)) {
        decision.fault = Fault::IoBitmapMissing;
        return decision;
    }

    std::uint16_t bitmap_base = 0;
    if (!tss.ioMapBase(bitmap_base) || bitmap_base >= tss.limit) {
        decision.fault = Fault::IoBitmapMissing;
        return decision;
    }

    decision.checked_bitmap = true;
    for (unsigned i = 0; i < width; ++i) {
        const std::uint16_t current =
            static_cast<std::uint16_t>(port + i);
        const std::uint32_t byte_index =
            static_cast<std::uint32_t>(current) >> 3u;
        const std::uint64_t byte_offset =
            static_cast<std::uint64_t>(bitmap_base) + byte_index;
        if (byte_offset > tss.limit ||
            byte_offset >= tss.bytes.size()) {
            decision.fault = Fault::IoBitmapMissing;
            return decision;
        }
        const std::uint8_t mask = static_cast<std::uint8_t>(
            1u << (current & 7u));
        if ((tss.bytes[static_cast<std::size_t>(byte_offset)] & mask) != 0u) {
            decision.fault = Fault::IoPermissionDenied;
            return decision;
        }
        ++decision.ports_checked;
    }

    decision.allowed = true;
    decision.fault = Fault::None;
    return decision;
}

IoDecision SegmentEngine::checkIoAccess(const MachineState& state,
                                         std::uint16_t port,
                                         unsigned width) const noexcept {
    IoDecision decision;
    if (width != 1u && width != 2u && width != 4u) {
        decision.fault = Fault::InvalidWidth;
        return decision;
    }
    if (state.cpl <= state.iopl) {
        decision.allowed = true;
        decision.fault = Fault::None;
        decision.ports_checked = width;
        decision.checked_bitmap = false;
        return decision;
    }
    if (tss_.bytes.empty()) {
        decision.fault = Fault::IoBitmapMissing;
        return decision;
    }
    return checkIoBitmap(tss_, port, width);
}

}  // namespace x86seg
