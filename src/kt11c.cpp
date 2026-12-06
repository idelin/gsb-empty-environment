#include "kt11c/kt11c.hpp"

#include <cstdint>
#include <stdexcept>

namespace kt11c {

namespace {

constexpr std::uint16_t kMmr3WritableMask = 0x0037u;  // bits 0,1,2,4,5

unsigned modeIndex(Mode mode) noexcept {
  return static_cast<unsigned>(mode);
}

unsigned spaceIndex(Space space) noexcept {
  return static_cast<unsigned>(space);
}

}  // namespace

PdrConfig decodePdr(std::uint16_t pdr) noexcept {
  return PdrConfig{
      static_cast<std::uint8_t>((pdr & PDR_PLF_MASK) >> PDR_PLF_SHIFT),
      (pdr & PDR_W) != 0,
      (pdr & PDR_ED) != 0,
      static_cast<std::uint8_t>(pdr & PDR_ACF_MASK),
  };
}

std::uint16_t encodePdr(const PdrConfig& config) noexcept {
  std::uint16_t pdr = static_cast<std::uint16_t>(
      (static_cast<unsigned>(config.plf) & 0x7Fu) << PDR_PLF_SHIFT);
  if (config.written) {
    pdr |= PDR_W;
  }
  if (config.expansionDown) {
    pdr |= PDR_ED;
  }
  pdr |= static_cast<std::uint16_t>(config.acf & PDR_ACF_MASK);
  return pdr;
}

std::uint16_t encodePdr(std::uint8_t plf, bool written, bool expansionDown,
                        std::uint8_t acf) noexcept {
  return encodePdr(PdrConfig{plf, written, expansionDown, acf});
}

std::uint8_t pswModeCode(Mode mode) noexcept {
  switch (mode) {
    case Mode::Kernel:
      return 0u;
    case Mode::Supervisor:
      return 1u;
    case Mode::User:
      return 3u;
  }
  return 0u;
}

std::optional<Mode> modeFromPswModeCode(std::uint8_t code) noexcept {
  switch (code) {
    case 0u:
      return Mode::Kernel;
    case 1u:
      return Mode::Supervisor;
    case 3u:
      return Mode::User;
    default:
      return std::nullopt;  // PSW mode code 2 is illegal on KT11-C.
  }
}

std::uint16_t makePsw(Mode current_mode, Mode previous_mode,
                      std::uint16_t condition_codes) noexcept {
  return static_cast<std::uint16_t>(
      (static_cast<unsigned>(pswModeCode(current_mode))
       << PSW_CURRENT_MODE_SHIFT) |
      (static_cast<unsigned>(pswModeCode(previous_mode))
       << PSW_PREVIOUS_MODE_SHIFT) |
      (condition_codes & 0x000Fu));
}

std::optional<Mode> currentModeFromPsw(std::uint16_t psw) noexcept {
  return modeFromPswModeCode(
      static_cast<std::uint8_t>((psw >> PSW_CURRENT_MODE_SHIFT) &
                                PSW_MODE_FIELD_MASK));
}

std::optional<Mode> previousModeFromPsw(std::uint16_t psw) noexcept {
  return modeFromPswModeCode(
      static_cast<std::uint8_t>((psw >> PSW_PREVIOUS_MODE_SHIFT) &
                                PSW_MODE_FIELD_MASK));
}

std::uint16_t loadLe16(const std::uint8_t* bytes) noexcept {
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(bytes[0]) |
      (static_cast<std::uint16_t>(bytes[1]) << 8));
}

void storeLe16(std::uint8_t* bytes, std::uint16_t value) noexcept {
  bytes[0] = static_cast<std::uint8_t>(value & 0x00FFu);
  bytes[1] = static_cast<std::uint8_t>((value >> 8) & 0x00FFu);
}

FlatMemory::FlatMemory(std::uint32_t size) : storage_(size) {}

std::uint8_t FlatMemory::readByte(std::uint32_t physical_address) const {
  return storage_.at(physical_address);
}

void FlatMemory::writeByte(std::uint32_t physical_address,
                           std::uint8_t value) {
  storage_.at(physical_address) = value;
}

std::uint8_t& FlatMemory::at(std::uint32_t physical_address) {
  return storage_.at(physical_address);
}

const std::uint8_t& FlatMemory::at(std::uint32_t physical_address) const {
  return storage_.at(physical_address);
}

std::uint32_t FlatMemory::size() const noexcept {
  return static_cast<std::uint32_t>(storage_.size());
}

Kt11c::Kt11c() {
  reset();
}

void Kt11c::reset() {
  par_.fill(SpaceBank{});
  pdr_.fill(SpaceBank{});
  mmr0_ = 0;
  mmr2_ = 0;
  mmr3_ = MMR3_22BIT_MAP;
  latched_fault_ = Fault::None;
  suppressed_faults_ = 0;
}

bool Kt11c::validMode(Mode mode) noexcept {
  return mode == Mode::Kernel || mode == Mode::Supervisor ||
         mode == Mode::User;
}

bool Kt11c::validSpace(Space space) noexcept {
  return space == Space::Instruction || space == Space::Data;
}

bool Kt11c::validPage(unsigned page) noexcept {
  return page < kPageCount;
}

unsigned Kt11c::mmr3DEnableBit(Mode mode) noexcept {
  switch (mode) {
    case Mode::User:
      return 0;
    case Mode::Supervisor:
      return 1;
    case Mode::Kernel:
      return 2;
  }
  return 0;
}

bool Kt11c::writePar(Mode caller, Mode mode, Space space, unsigned page,
                     std::uint16_t value) {
  if (caller != Mode::Kernel || !validMode(mode) || !validSpace(space) ||
      !validPage(page)) {
    return false;
  }
  par_[modeIndex(mode)][spaceIndex(space)][page] = value;
  return true;
}

bool Kt11c::writePdr(Mode caller, Mode mode, Space space, unsigned page,
                     std::uint16_t value) {
  if (caller != Mode::Kernel || !validMode(mode) || !validSpace(space) ||
      !validPage(page)) {
    return false;
  }
  pdr_[modeIndex(mode)][spaceIndex(space)][page] = value;
  return true;
}

std::uint16_t Kt11c::readPar(Mode mode, Space space, unsigned page) const {
  if (!validMode(mode) || !validSpace(space) || !validPage(page)) {
    return 0;
  }
  return par_[modeIndex(mode)][spaceIndex(space)][page];
}

std::uint16_t Kt11c::readPdr(Mode mode, Space space, unsigned page) const {
  if (!validMode(mode) || !validSpace(space) || !validPage(page)) {
    return 0;
  }
  return pdr_[modeIndex(mode)][spaceIndex(space)][page];
}

bool Kt11c::writeMmr0(Mode caller, std::uint16_t value) {
  if (caller != Mode::Kernel) {
    return false;
  }

  if ((value & MMR0_FAULT_MASK) == 0) {
    // Software clearing path: writing 0 or only the enable bit clears the
    // latched abort status and the fault virtual address.
    mmr0_ = static_cast<std::uint16_t>(value & MMR0_ENABLE);
    mmr2_ = 0;
    latched_fault_ = Fault::None;
    return true;
  }

  // Fault status bits are owned by the translation/fault logic.  A write
  // containing status bits only updates the enable control while preserving
  // the current hardware latch.
  mmr0_ = static_cast<std::uint16_t>((mmr0_ & MMR0_FAULT_MASK) |
                                     (value & MMR0_ENABLE));
  return true;
}

std::uint16_t Kt11c::readMmr0() const noexcept {
  return mmr0_;
}

bool Kt11c::writeMmr2(Mode caller, std::uint16_t value) {
  if (caller != Mode::Kernel) {
    return false;
  }
  mmr2_ = value;
  return true;
}

std::uint16_t Kt11c::readMmr2() const noexcept {
  return mmr2_;
}

bool Kt11c::writeMmr3(Mode caller, std::uint16_t value) {
  if (caller != Mode::Kernel) {
    return false;
  }
  mmr3_ = static_cast<std::uint16_t>(value & kMmr3WritableMask);
  return true;
}

std::uint16_t Kt11c::readMmr3() const noexcept {
  return mmr3_;
}

bool Kt11c::setEnabled(Mode caller, bool enabled) {
  const std::uint16_t value =
      static_cast<std::uint16_t>((mmr0_ & ~MMR0_ENABLE) |
                                 (enabled ? MMR0_ENABLE : 0));
  return writeMmr0(caller, value);
}

bool Kt11c::clearFaults(Mode caller) {
  if (caller != Mode::Kernel) {
    return false;
  }
  mmr0_ = static_cast<std::uint16_t>(mmr0_ & MMR0_ENABLE);
  mmr2_ = 0;
  latched_fault_ = Fault::None;
  return true;
}

bool Kt11c::setDataSpaceSplit(Mode caller, Mode mode, bool enabled) {
  if (!validMode(mode)) {
    return false;
  }
  const std::uint16_t bit =
      static_cast<std::uint16_t>(1u << mmr3DEnableBit(mode));
  const std::uint16_t value = static_cast<std::uint16_t>(
      (mmr3_ & static_cast<std::uint16_t>(~bit)) |
      (enabled ? bit : 0));
  return writeMmr3(caller, value);
}

bool Kt11c::set22BitMapping(Mode caller, bool enabled) {
  const std::uint16_t value = static_cast<std::uint16_t>(
      (mmr3_ & static_cast<std::uint16_t>(~MMR3_22BIT_MAP)) |
      (enabled ? MMR3_22BIT_MAP : 0));
  return writeMmr3(caller, value);
}

bool Kt11c::configurePage(Mode caller, Mode mode, Space space, unsigned page,
                         std::uint16_t par, const PdrConfig& pdr) {
  if (!writePar(caller, mode, space, page, par)) {
    return false;
  }
  return writePdr(caller, mode, space, page, encodePdr(pdr));
}

bool Kt11c::configurePage(Mode caller, Mode mode, Space space, unsigned page,
                           std::uint16_t par, std::uint8_t plf,
                           bool expansion_down, std::uint8_t acf) {
  return configurePage(caller, mode, space, page, par,
                       PdrConfig{plf, false, expansion_down, acf});
}

bool Kt11c::enabled() const noexcept {
  return (mmr0_ & MMR0_ENABLE) != 0;
}

bool Kt11c::faultLocked() const noexcept {
  return (mmr0_ & MMR0_FAULT_MASK) != 0;
}

Fault Kt11c::latchedFault() const noexcept {
  return latched_fault_;
}

std::uint32_t Kt11c::suppressedFaultCount() const noexcept {
  return suppressed_faults_;
}

bool Kt11c::dataSpaceSplitEnabled(Mode mode) const noexcept {
  if (!validMode(mode)) {
    return false;
  }
  return (mmr3_ & static_cast<std::uint16_t>(1u << mmr3DEnableBit(mode))) != 0;
}

bool Kt11c::mapping22BitEnabled() const noexcept {
  return (mmr3_ & MMR3_22BIT_MAP) != 0;
}

Space Kt11c::resolveSpace(Access access, Mode mode,
                          Space requested) const noexcept {
  (void)mode;
  if (access == Access::InstructionFetch ||
      requested == Space::Instruction) {
    return Space::Instruction;
  }
  return dataSpaceSplitEnabled(mode) ? Space::Data : Space::Instruction;
}

std::uint32_t Kt11c::physicalMask() const noexcept {
  return mapping22BitEnabled() ? kPhysicalMemory22Mask
                               : kPhysicalMemory18Mask;
}

bool Kt11c::recordFault(Fault fault, std::uint16_t mask,
                        std::uint16_t virtual_address,
                        Translation& translation) {
  translation.fault = fault;
  translation.fault_mmr0_mask = mask;
  translation.virtual_address = virtual_address;
  translation.suppressed_faults = suppressed_faults_;

  if (faultLocked()) {
    ++suppressed_faults_;
    translation.latch_updated = false;
    translation.suppressed_faults = suppressed_faults_;
    return false;
  }

  mmr0_ = static_cast<std::uint16_t>((mmr0_ & MMR0_ENABLE) | mask);
  mmr2_ = virtual_address;
  latched_fault_ = fault;
  translation.latch_updated = true;
  return true;
}

Translation Kt11c::translate(std::uint16_t virtual_address, Access access,
                             Mode mode, Space requested_space) {
  return translateRange(virtual_address, 1, access, mode, requested_space);
}

Translation Kt11c::translateRange(std::uint16_t virtual_address,
                                  unsigned width, Access access, Mode mode,
                                  Space requested_space) {
  Translation translation;
  translation.virtual_address = virtual_address;
  translation.mode = mode;

  if (!validMode(mode) || width == 0 || width > 2) {
    recordFault(Fault::InvalidWidth, MMR0_ABORT, virtual_address, translation);
    return translation;
  }

  if (width == 2) {
    const std::uint32_t last_address =
        static_cast<std::uint32_t>(virtual_address) + 1u;
    if (virtual_address == kVirtualAddressMask ||
        last_address > kVirtualAddressMask) {
      recordFault(Fault::AddressBoundary, MMR0_ABORT, virtual_address,
                  translation);
      return translation;
    }
    if ((virtual_address >> kVirtualPageShift) !=
        (last_address >> kVirtualPageShift)) {
      recordFault(Fault::AddressBoundary, MMR0_ABORT, virtual_address,
                  translation);
      return translation;
    }
  }

  const Space selected = resolveSpace(access, mode, requested_space);
  translation.selected_space = selected;
  return evaluate(virtual_address, access, mode, selected);
}

Translation Kt11c::evaluate(std::uint16_t virtual_address, Access access,
                            Mode mode, Space selected) {
  Translation translation;
  translation.virtual_address = virtual_address;
  translation.mode = mode;
  translation.selected_space = selected;
  translation.suppressed_faults = suppressed_faults_;

  if (!enabled()) {
    // With MMU disabled the processor presents the 16-bit virtual address
    // directly; MMR3's 22-bit enable is ignored as documented.
    translation.ok = true;
    translation.physical_address = virtual_address;
    translation.page = (virtual_address >> kVirtualPageShift) & 0x7u;
    translation.block = (virtual_address >> kBlockShift) & 0x7Fu;
    translation.offset = virtual_address & 0x3Fu;
    return translation;
  }

  const unsigned page = (virtual_address >> kVirtualPageShift) & 0x7u;
  const unsigned block = (virtual_address >> kBlockShift) & 0x7Fu;
  const unsigned offset = virtual_address & 0x3Fu;
  translation.page = page;
  translation.block = block;
  translation.offset = offset;

  const std::uint16_t par =
      par_[modeIndex(mode)][spaceIndex(selected)][page];
  const std::uint16_t pdr =
      pdr_[modeIndex(mode)][spaceIndex(selected)][page];
  translation.par = par;
  translation.pdr = pdr;

  const PdrConfig pdr_config = decodePdr(pdr);
  const bool length_violation = pdr_config.expansionDown
                                     ? (block < pdr_config.plf)
                                     : (block > pdr_config.plf);
  if (length_violation) {
    recordFault(Fault::PageLength, MMR0_PAGE_LENGTH, virtual_address,
                translation);
    return translation;
  }

  if (access == Access::Write) {
    if (pdr_config.acf == 1u || pdr_config.acf == 2u) {
      recordFault(Fault::ReadOnly, MMR0_READ_ONLY, virtual_address,
                  translation);
      return translation;
    }
    if (pdr_config.acf != 4u && pdr_config.acf != 5u &&
        pdr_config.acf != 6u) {
      recordFault(Fault::AccessControl, MMR0_ABORT, virtual_address,
                  translation);
      return translation;
    }
  } else {
    const bool readable = pdr_config.acf == 1u || pdr_config.acf == 2u ||
                           pdr_config.acf == 4u || pdr_config.acf == 5u ||
                           pdr_config.acf == 6u;
    if (!readable) {
      recordFault(Fault::AccessControl, MMR0_ABORT, virtual_address,
                  translation);
      return translation;
    }
  }

  const std::uint32_t physical_block =
      static_cast<std::uint32_t>(par) + static_cast<std::uint32_t>(block);
  translation.physical_address =
      ((physical_block << kBlockShift) | offset) & physicalMask();
  translation.ok = true;
  return translation;
}

LoadResult Kt11c::fetch16(std::uint16_t virtual_address, Mode mode,
                          MemoryBus& bus) {
  return readWordLike(virtual_address, Access::InstructionFetch, mode,
                      Space::Instruction, 2, bus);
}

LoadResult Kt11c::read8(std::uint16_t virtual_address, Mode mode,
                        MemoryBus& bus) {
  return readWordLike(virtual_address, Access::Read, mode, Space::Data, 1,
                      bus);
}

LoadResult Kt11c::read16(std::uint16_t virtual_address, Mode mode,
                         MemoryBus& bus) {
  return readWordLike(virtual_address, Access::Read, mode, Space::Data, 2,
                      bus);
}

StoreResult Kt11c::write8(std::uint16_t virtual_address, Mode mode,
                          std::uint8_t value, MemoryBus& bus) {
  return writeWordLike(virtual_address, Access::Write, mode, Space::Data, 1,
                       value, bus);
}

StoreResult Kt11c::write16(std::uint16_t virtual_address, Mode mode,
                          std::uint16_t value, MemoryBus& bus) {
  return writeWordLike(virtual_address, Access::Write, mode, Space::Data, 2,
                       value, bus);
}

LoadResult Kt11c::readWordLike(std::uint16_t virtual_address, Access access,
                               Mode mode, Space space, unsigned width,
                               MemoryBus& bus) {
  LoadResult result;
  result.translation =
      translateRange(virtual_address, width, access, mode, space);
  if (!result.translation.ok) {
    return result;
  }

  if (width == 1) {
    result.value = bus.readByte(result.translation.physical_address);
    result.ok = true;
    return result;
  }

  const std::uint8_t bytes[2] = {
      bus.readByte(result.translation.physical_address),
      bus.readByte(result.translation.physical_address + 1u),
  };
  result.value = loadLe16(bytes);
  result.ok = true;
  return result;
}

StoreResult Kt11c::writeWordLike(std::uint16_t virtual_address, Access access,
                                 Mode mode, Space space, unsigned width,
                                 std::uint16_t value, MemoryBus& bus) {
  StoreResult result;
  result.translation =
      translateRange(virtual_address, width, access, mode, space);
  if (!result.translation.ok) {
    return result;
  }

  if (width == 1) {
    bus.writeByte(result.translation.physical_address,
                  static_cast<std::uint8_t>(value));
  } else {
    std::uint8_t bytes[2];
    storeLe16(bytes, value);
    bus.writeByte(result.translation.physical_address, bytes[0]);
    bus.writeByte(result.translation.physical_address + 1u, bytes[1]);
  }

  pdr_[modeIndex(result.translation.mode)]
      [spaceIndex(result.translation.selected_space)]
      [result.translation.page] |= PDR_W;
  result.ok = true;
  return result;
}

LoadResult Kt11c::mfpi(std::uint16_t virtual_address, std::uint16_t psw,
                       MemoryBus& bus) {
  return readPrevious(virtual_address, psw, Space::Instruction, bus);
}

StoreResult Kt11c::mtpi(std::uint16_t virtual_address, std::uint16_t psw,
                        std::uint16_t value, MemoryBus& bus) {
  return writePrevious(virtual_address, psw, Space::Instruction, value, bus);
}

LoadResult Kt11c::mfpd(std::uint16_t virtual_address, std::uint16_t psw,
                       MemoryBus& bus) {
  return readPrevious(virtual_address, psw, Space::Data, bus);
}

StoreResult Kt11c::mtpd(std::uint16_t virtual_address, std::uint16_t psw,
                        std::uint16_t value, MemoryBus& bus) {
  return writePrevious(virtual_address, psw, Space::Data, value, bus);
}

LoadResult Kt11c::readPrevious(std::uint16_t virtual_address,
                                std::uint16_t psw, Space space,
                                MemoryBus& bus) {
  LoadResult result;
  const std::optional<Mode> previous = previousModeFromPsw(psw);
  if (!previous.has_value()) {
    Translation translation;
    translation.virtual_address = virtual_address;
    translation.selected_space = space;
    recordFault(Fault::IllegalPswMode, MMR0_ABORT, virtual_address,
                translation);
    result.translation = translation;
    return result;
  }
  return readWordLike(virtual_address, Access::Read, *previous, space, 2, bus);
}

StoreResult Kt11c::writePrevious(std::uint16_t virtual_address,
                                 std::uint16_t psw, Space space,
                                 std::uint16_t value, MemoryBus& bus) {
  StoreResult result;
  const std::optional<Mode> previous = previousModeFromPsw(psw);
  if (!previous.has_value()) {
    Translation translation;
    translation.virtual_address = virtual_address;
    translation.selected_space = space;
    recordFault(Fault::IllegalPswMode, MMR0_ABORT, virtual_address,
                translation);
    result.translation = translation;
    return result;
  }
  return writeWordLike(virtual_address, Access::Write, *previous, space, 2,
                       value, bus);
}

}  // namespace kt11c
