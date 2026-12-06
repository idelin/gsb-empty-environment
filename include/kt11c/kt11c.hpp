#ifndef KT11C_KT11C_HPP
#define KT11C_KT11C_HPP

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace kt11c {

constexpr std::size_t kModeCount = 3;
constexpr std::size_t kSpaceCount = 2;
constexpr std::size_t kPageCount = 8;

constexpr std::uint16_t kVirtualAddressMask = 0xFFFFu;
constexpr std::uint32_t kPhysicalMemory22Mask = 0x3FFFFFu;
constexpr std::uint32_t kPhysicalMemory18Mask = 0x3FFFFu;

constexpr unsigned kVirtualPageShift = 13;
constexpr unsigned kBlockShift = 6;
constexpr unsigned kBlockCountPerPage = 128;
constexpr unsigned kBlockBytes = 64;
constexpr unsigned kPageBytes = 8192;

// MMR0 bit assignments used by the KT11-C model.
constexpr std::uint16_t MMR0_ENABLE = 0x0001u;
constexpr std::uint16_t MMR0_ABORT = 0x8000u;       // bit 15: non-resident/access/boundary
constexpr std::uint16_t MMR0_PAGE_LENGTH = 0x4000u;  // bit 14
constexpr std::uint16_t MMR0_READ_ONLY = 0x2000u;   // bit 13
constexpr std::uint16_t MMR0_FAULT_MASK = 0xE000u;

// MMR3 bit assignments for the PDP-11/70 KT11-C.  The D-space enables are
// intentionally ordered User, Supervisor, Kernel in the hardware register.
constexpr std::uint16_t MMR3_D_SPACE_USER = 0x0001u;
constexpr std::uint16_t MMR3_D_SPACE_SUPERVISOR = 0x0002u;
constexpr std::uint16_t MMR3_D_SPACE_KERNEL = 0x0004u;
constexpr std::uint16_t MMR3_RESERVED_BIT3 = 0x0008u;
constexpr std::uint16_t MMR3_22BIT_MAP = 0x0010u;
constexpr std::uint16_t MMR3_UNIBUS_MAP = 0x0020u;
constexpr std::uint16_t MMR3_IMPLEMENTED_MASK = 0x003Fu;

// KT11-C/KT11-family PDR layout: ACF is bits 2:0, ED is bit 3, bits 5:4 are
// reserved, W is the written-into flag at bit 6, A is the accessed flag at
// bit 7, and PLF is the seven-bit field at bits 14:8.
constexpr std::uint16_t PDR_ACF_MASK = 0x0007u;
constexpr std::uint16_t PDR_ED = 0x0008u;
constexpr std::uint16_t PDR_W = 0x0040u;
constexpr std::uint16_t PDR_A = 0x0080u;
constexpr unsigned PDR_PLF_SHIFT = 8;
constexpr std::uint16_t PDR_PLF_MASK = 0x7F00u;

// PSW mode fields.  The PDP-11 hardware encoding is not the same as the
// dense enumeration used by this library's register banks.
constexpr unsigned PSW_CURRENT_MODE_SHIFT = 14;
constexpr unsigned PSW_PREVIOUS_MODE_SHIFT = 12;
constexpr std::uint16_t PSW_MODE_FIELD_MASK = 0x0003u;

enum class Mode : std::uint8_t {
  Kernel = 0,
  Supervisor = 1,
  User = 2,
};

enum class Space : std::uint8_t {
  Instruction = 0,
  Data = 1,
};

enum class Access : std::uint8_t {
  InstructionFetch,
  Read,
  Write,
};

enum class Fault : std::uint8_t {
  None = 0,
  AddressBoundary,
  PageLength,
  AccessControl,
  ReadOnly,
  IllegalPswMode,
  InvalidWidth,
};

struct PdrConfig {
  std::uint8_t plf = 0;
  bool written = false;
  bool expansionDown = false;
  std::uint8_t acf = 0;
};

PdrConfig decodePdr(std::uint16_t pdr) noexcept;
std::uint16_t encodePdr(const PdrConfig& config) noexcept;
std::uint16_t encodePdr(std::uint8_t plf, bool written, bool expansionDown,
                        std::uint8_t acf) noexcept;

std::uint8_t pswModeCode(Mode mode) noexcept;
std::optional<Mode> modeFromPswModeCode(std::uint8_t code) noexcept;
std::uint16_t makePsw(Mode current_mode, Mode previous_mode,
                      std::uint16_t condition_codes = 0) noexcept;
std::optional<Mode> currentModeFromPsw(std::uint16_t psw) noexcept;
std::optional<Mode> previousModeFromPsw(std::uint16_t psw) noexcept;

std::uint16_t loadLe16(const std::uint8_t* bytes) noexcept;
void storeLe16(std::uint8_t* bytes, std::uint16_t value) noexcept;

// Minimal physical-bus contract.  The MMU never touches host storage directly;
// an emulator supplies its RAM, ROM, or device bus implementation.
class MemoryBus {
 public:
  virtual ~MemoryBus() = default;
  virtual std::uint8_t readByte(std::uint32_t physical_address) const = 0;
  virtual void writeByte(std::uint32_t physical_address,
                         std::uint8_t value) = 0;
};

// Convenient sparse-or-flat test/demo memory backed by a 22-bit address space.
class FlatMemory final : public MemoryBus {
 public:
  explicit FlatMemory(std::uint32_t size = kPhysicalMemory22Mask + 1u);
  std::uint8_t readByte(std::uint32_t physical_address) const override;
  void writeByte(std::uint32_t physical_address, std::uint8_t value) override;
  std::uint8_t& at(std::uint32_t physical_address);
  const std::uint8_t& at(std::uint32_t physical_address) const;
  std::uint32_t size() const noexcept;

 private:
  std::vector<std::uint8_t> storage_;
};

struct Translation {
  bool ok = false;
  Fault fault = Fault::None;
  std::uint16_t fault_mmr0_mask = 0;
  bool latch_updated = false;
  std::uint32_t suppressed_faults = 0;

  std::uint16_t virtual_address = 0;
  std::uint32_t physical_address = 0;
  Mode mode = Mode::Kernel;
  Space selected_space = Space::Instruction;
  unsigned page = 0;
  unsigned block = 0;
  unsigned offset = 0;
  std::uint16_t par = 0;
  std::uint16_t pdr = 0;
};

struct LoadResult {
  bool ok = false;
  std::uint16_t value = 0;
  Translation translation;
};

struct StoreResult {
  bool ok = false;
  Translation translation;
};

class Kt11c {
 public:
  Kt11c();
  void reset();

  // All MMU register writes are privileged in this model: only Kernel mode
  // may program PAR/PDR/MMR state.
  bool writePar(Mode caller, Mode mode, Space space, unsigned page,
                std::uint16_t value);
  bool writePdr(Mode caller, Mode mode, Space space, unsigned page,
                std::uint16_t value);
  std::uint16_t readPar(Mode mode, Space space, unsigned page) const;
  std::uint16_t readPdr(Mode mode, Space space, unsigned page) const;

  bool writeMmr0(Mode caller, std::uint16_t value);
  std::uint16_t readMmr0() const noexcept;
  bool writeMmr2(Mode caller, std::uint16_t value);
  std::uint16_t readMmr2() const noexcept;
  bool writeMmr3(Mode caller, std::uint16_t value);
  std::uint16_t readMmr3() const noexcept;

  bool setEnabled(Mode caller, bool enabled);
  bool clearFaults(Mode caller);
  bool setDataSpaceSplit(Mode caller, Mode mode, bool enabled);
  bool set22BitMapping(Mode caller, bool enabled);

  bool configurePage(Mode caller, Mode mode, Space space, unsigned page,
                     std::uint16_t par, const PdrConfig& pdr);
  bool configurePage(Mode caller, Mode mode, Space space, unsigned page,
                     std::uint16_t par, std::uint8_t plf, bool expansion_down,
                     std::uint8_t acf);

  bool enabled() const noexcept;
  bool faultLocked() const noexcept;
  Fault latchedFault() const noexcept;
  std::uint32_t suppressedFaultCount() const noexcept;
  bool dataSpaceSplitEnabled(Mode mode) const noexcept;
  bool mapping22BitEnabled() const noexcept;

  // Translation and bus-facing operations.  A width of two additionally
  // enforces PDP-11 word atomicity: no 16-bit wrap or 8 KiB page crossing.
  Translation translate(std::uint16_t virtual_address, Access access, Mode mode,
                        Space requested_space = Space::Data);
  Translation translateRange(std::uint16_t virtual_address, unsigned width,
                            Access access, Mode mode,
                            Space requested_space = Space::Data);

  LoadResult fetch16(std::uint16_t virtual_address, Mode mode, MemoryBus& bus);
  LoadResult read8(std::uint16_t virtual_address, Mode mode, MemoryBus& bus);
  LoadResult read16(std::uint16_t virtual_address, Mode mode, MemoryBus& bus);
  StoreResult write8(std::uint16_t virtual_address, Mode mode,
                     std::uint8_t value, MemoryBus& bus);
  StoreResult write16(std::uint16_t virtual_address, Mode mode,
                     std::uint16_t value, MemoryBus& bus);

  // MMU side of MFPI/MTPI.  The effective register bank is selected solely
  // from PSW.PreviousMode; MFPI/MTPI use the previous Instruction space.
  LoadResult mfpi(std::uint16_t virtual_address, std::uint16_t psw,
                  MemoryBus& bus);
  StoreResult mtpi(std::uint16_t virtual_address, std::uint16_t psw,
                   std::uint16_t value, MemoryBus& bus);

  // Explicit previous-data-space variants, corresponding to MFPD/MTPD on
  // split I/D systems and useful when an emulator exposes those opcodes.
  LoadResult mfpd(std::uint16_t virtual_address, std::uint16_t psw,
                  MemoryBus& bus);
  StoreResult mtpd(std::uint16_t virtual_address, std::uint16_t psw,
                   std::uint16_t value, MemoryBus& bus);

 private:
  using PageBank = std::array<std::uint16_t, kPageCount>;
  using SpaceBank = std::array<PageBank, kSpaceCount>;
  using ModeBank = std::array<SpaceBank, kModeCount>;

  ModeBank par_{};
  ModeBank pdr_{};
  std::uint16_t mmr0_ = 0;
  std::uint16_t mmr2_ = 0;
  std::uint16_t mmr3_ = MMR3_22BIT_MAP;
  Fault latched_fault_ = Fault::None;
  std::uint32_t suppressed_faults_ = 0;

  static bool validMode(Mode mode) noexcept;
  static bool validSpace(Space space) noexcept;
  static bool validPage(unsigned page) noexcept;
  static unsigned mmr3DEnableBit(Mode mode) noexcept;
  Space resolveSpace(Access access, Mode mode, Space requested) const noexcept;
  std::uint32_t physicalMask() const noexcept;
  bool recordFault(Fault fault, std::uint16_t mask,
                   std::uint16_t virtual_address, Translation& translation);
  Translation makeTranslation(std::uint16_t va, Access access, Mode mode,
                              Space selected) const;
  Translation evaluate(std::uint16_t va, Access access, Mode mode,
                       Space selected);
  LoadResult readWordLike(std::uint16_t va, Access access, Mode mode,
                          Space space, unsigned width, MemoryBus& bus);
  StoreResult writeWordLike(std::uint16_t va, Access access, Mode mode,
                            Space space, unsigned width,
                            std::uint16_t value, MemoryBus& bus);
  LoadResult readPrevious(std::uint16_t va, std::uint16_t psw, Space space,
                          MemoryBus& bus);
  StoreResult writePrevious(std::uint16_t va, std::uint16_t psw, Space space,
                            std::uint16_t value, MemoryBus& bus);
};

}  // namespace kt11c

#endif
