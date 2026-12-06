#include "kt11c/kt11c.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK_TRUE(expression)                                                  \
  do {                                                                          \
    ++g_checks;                                                                 \
    if (!(expression)) {                                                        \
      ++g_failures;                                                            \
      std::cerr << "CHECK failed: " #expression " at " << __FILE__ << ':'      \
                << __LINE__ << '\n';                                           \
    }                                                                           \
  } while (0)

#define CHECK_EQ(actual, expected) CHECK_TRUE((actual) == (expected))

using kt11c::Access;
using kt11c::Fault;
using kt11c::FlatMemory;
using kt11c::Kt11c;
using kt11c::Mode;
using kt11c::Space;

void mapPage(Kt11c& mmu, Mode mode, Space space, unsigned page,
             std::uint16_t par, std::uint8_t plf, bool expansion_down,
             std::uint8_t acf) {
  CHECK_TRUE(mmu.configurePage(Mode::Kernel, mode, space, page, par, plf,
                               expansion_down, acf));
}

void storeDirect(FlatMemory& memory, std::uint32_t physical,
                 std::uint16_t value) {
  kt11c::storeLe16(&memory.at(physical), value);
}

std::uint16_t loadDirect(const FlatMemory& memory, std::uint32_t physical) {
  return kt11c::loadLe16(&memory.at(physical));
}

class RecordingMemory final : public kt11c::MemoryBus {
 public:
  mutable std::vector<std::uint32_t> read_addresses;
  std::vector<std::uint32_t> write_addresses;

  std::uint8_t readByte(std::uint32_t physical_address) const override {
    read_addresses.push_back(physical_address);
    return 0;
  }

  void writeByte(std::uint32_t physical_address,
                 std::uint8_t /*value*/) override {
    write_addresses.push_back(physical_address);
  }
};

Kt11c enabledMmu() {
  Kt11c mmu;
  CHECK_TRUE(mmu.writeMmr0(Mode::Kernel, kt11c::MMR0_ENABLE));
  return mmu;
}

void testCodecAndPsw() {
  CHECK_EQ(kt11c::PDR_ED, static_cast<std::uint16_t>(0x0008u));
  CHECK_EQ(kt11c::PDR_W, static_cast<std::uint16_t>(0x0040u));
  CHECK_EQ(kt11c::PDR_A, static_cast<std::uint16_t>(0x0080u));
  CHECK_EQ(kt11c::encodePdr(127, false, false, 6),
           static_cast<std::uint16_t>(0x7F06u));
  CHECK_EQ(kt11c::encodePdr(127, true, false, 6),
           static_cast<std::uint16_t>(0x7F46u));

  kt11c::PdrConfig config{10, true, true, 6};
  const std::uint16_t raw = kt11c::encodePdr(config);
  CHECK_EQ(raw, static_cast<std::uint16_t>((10u << 8) | kt11c::PDR_W |
                                          kt11c::PDR_ED | 6u));

  const kt11c::PdrConfig decoded = kt11c::decodePdr(raw);
  CHECK_EQ(decoded.plf, static_cast<std::uint8_t>(10));
  CHECK_TRUE(decoded.written);
  CHECK_TRUE(decoded.expansionDown);
  CHECK_EQ(decoded.acf, static_cast<std::uint8_t>(6));

  CHECK_EQ(kt11c::pswModeCode(Mode::Kernel), static_cast<std::uint8_t>(0));
  CHECK_EQ(kt11c::pswModeCode(Mode::Supervisor),
           static_cast<std::uint8_t>(1));
  CHECK_EQ(kt11c::pswModeCode(Mode::User), static_cast<std::uint8_t>(3));
  CHECK_EQ(kt11c::makePsw(Mode::Kernel, Mode::User),
           static_cast<std::uint16_t>(0x3000u));
  CHECK_TRUE(kt11c::previousModeFromPsw(0x3000u).has_value());
  CHECK_EQ(*kt11c::previousModeFromPsw(0x3000u), Mode::User);
  CHECK_EQ(*kt11c::currentModeFromPsw(0x0000u), Mode::Kernel);
  CHECK_TRUE(!kt11c::previousModeFromPsw(0x2000u).has_value());
}

void testEdBoundaries() {
  {
    Kt11c mmu = enabledMmu();
    mapPage(mmu, Mode::User, Space::Instruction, 0, 0x1000, 10, false, 6);

    const auto base = mmu.translate(0x0000, Access::Read, Mode::User);
    CHECK_TRUE(base.ok);
    CHECK_EQ(base.physical_address, static_cast<std::uint32_t>(0x1000u << 6));

    const auto lower_boundary =
        mmu.translate(0x0280, Access::Read, Mode::User);
    CHECK_TRUE(lower_boundary.ok);
    CHECK_EQ(lower_boundary.block, 10u);
    CHECK_EQ(lower_boundary.physical_address,
             static_cast<std::uint32_t>((0x1000u + 10u) << 6));

    const auto inside = mmu.translate(0x0284, Access::Read, Mode::User);
    CHECK_TRUE(inside.ok);
    CHECK_EQ(inside.physical_address,
             static_cast<std::uint32_t>(((0x1000u + 10u) << 6) | 4u));

    const auto hole = mmu.translate(0x02C0, Access::Read, Mode::User);
    CHECK_TRUE(!hole.ok);
    CHECK_EQ(hole.fault, Fault::PageLength);
    CHECK_EQ(mmu.readMmr0(),
             static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                         kt11c::MMR0_PAGE_LENGTH));
    CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0x02C0u));
  }

  {
    Kt11c mmu = enabledMmu();
    // PLF=120 means the downward stack occupies blocks 120..127.
    mapPage(mmu, Mode::User, Space::Instruction, 0, 0x2000, 120, true, 6);

    const auto below_stack =
        mmu.translate(0x1DC0, Access::Read, Mode::User);
    CHECK_TRUE(!below_stack.ok);
    CHECK_EQ(below_stack.fault, Fault::PageLength);
    CHECK_EQ(mmu.readMmr0(),
             static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                         kt11c::MMR0_PAGE_LENGTH));
    CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0x1DC0u));

    const auto lower_edge =
        mmu.translate(0x1E00, Access::Read, Mode::User);
    CHECK_TRUE(lower_edge.ok);
    CHECK_EQ(lower_edge.block, 120u);
    CHECK_EQ(lower_edge.physical_address,
             static_cast<std::uint32_t>((0x2000u + 120u) << 6));

    const auto upper_edge =
        mmu.translate(0x1FC0, Access::Read, Mode::User);
    CHECK_TRUE(upper_edge.ok);
    CHECK_EQ(upper_edge.block, 127u);
    CHECK_EQ(upper_edge.physical_address,
             static_cast<std::uint32_t>((0x2000u + 127u) << 6));
  }

  {
    Kt11c mmu = enabledMmu();
    mapPage(mmu, Mode::Kernel, Space::Instruction, 0, 0x3000, 124, true, 6);
    CHECK_TRUE(!mmu.translate(0x1EC0, Access::Write, Mode::Kernel).ok);
    CHECK_TRUE(mmu.translate(0x1F00, Access::Write, Mode::Kernel).ok);
  }
}

void testThreeModeSplitID() {
  Kt11c mmu = enabledMmu();
  CHECK_TRUE(mmu.setDataSpaceSplit(Mode::Kernel, Mode::Kernel, true));
  CHECK_TRUE(mmu.setDataSpaceSplit(Mode::Kernel, Mode::Supervisor, true));
  CHECK_TRUE(mmu.setDataSpaceSplit(Mode::Kernel, Mode::User, true));
  CHECK_EQ(mmu.readMmr3(),
           static_cast<std::uint16_t>(kt11c::MMR3_22BIT_MAP |
                                      kt11c::MMR3_D_SPACE_USER |
                                      kt11c::MMR3_D_SPACE_SUPERVISOR |
                                      kt11c::MMR3_D_SPACE_KERNEL));

  FlatMemory memory;
  const Mode modes[3] = {Mode::Kernel, Mode::Supervisor, Mode::User};
  for (unsigned index = 0; index < 3; ++index) {
    const Mode mode = modes[index];
    const std::uint16_t instruction_par =
        static_cast<std::uint16_t>(0x1000u + index * 0x100u);
    const std::uint16_t data_par =
        static_cast<std::uint16_t>(0x2000u + index * 0x100u);
    mapPage(mmu, mode, Space::Instruction, 1, instruction_par, 127, false, 6);
    mapPage(mmu, mode, Space::Data, 1, data_par, 127, false, 6);

    const std::uint32_t instruction_physical =
        static_cast<std::uint32_t>(instruction_par) << 6;
    const std::uint32_t data_physical =
        static_cast<std::uint32_t>(data_par) << 6;
    const std::uint16_t instruction_value =
        static_cast<std::uint16_t>(0xA000u + index);
    const std::uint16_t data_value =
        static_cast<std::uint16_t>(0xB000u + index);
    storeDirect(memory, instruction_physical, instruction_value);
    storeDirect(memory, data_physical, data_value);

    const auto fetch = mmu.fetch16(0x2000, mode, memory);
    CHECK_TRUE(fetch.ok);
    CHECK_EQ(fetch.value, instruction_value);
    CHECK_EQ(fetch.translation.selected_space, Space::Instruction);
    CHECK_EQ(fetch.translation.physical_address, instruction_physical);

    const auto data_read = mmu.read16(0x2000, mode, memory);
    CHECK_TRUE(data_read.ok);
    CHECK_EQ(data_read.value, data_value);
    CHECK_EQ(data_read.translation.selected_space, Space::Data);
    CHECK_EQ(data_read.translation.physical_address, data_physical);
  }

  CHECK_TRUE(mmu.setDataSpaceSplit(Mode::Kernel, Mode::User, false));
  const auto user_fallback = mmu.read16(0x2000, Mode::User, memory);
  CHECK_TRUE(user_fallback.ok);
  CHECK_EQ(user_fallback.translation.selected_space, Space::Instruction);
  CHECK_EQ(user_fallback.translation.physical_address,
           static_cast<std::uint32_t>(0x1200u << 6));
  CHECK_EQ(user_fallback.value, static_cast<std::uint16_t>(0xA002u));

  Kt11c combined = enabledMmu();
  mapPage(combined, Mode::User, Space::Instruction, 0, 0x1000, 127, false, 6);
  mapPage(combined, Mode::User, Space::Data, 0, 0x2000, 127, false, 6);
  FlatMemory combined_memory;
  storeDirect(combined_memory, 0x40000, 0x1111);
  storeDirect(combined_memory, 0x80000, 0x2222);
  const auto fallback = combined.read16(0x0000, Mode::User, combined_memory);
  CHECK_TRUE(fallback.ok);
  CHECK_EQ(fallback.translation.selected_space, Space::Instruction);
  CHECK_EQ(fallback.value, static_cast<std::uint16_t>(0x1111));
}

void testAccessControl() {
  for (const std::uint8_t acf : {0u, 3u, 7u}) {
    Kt11c mmu = enabledMmu();
    mapPage(mmu, Mode::User, Space::Instruction, 0, 0x1000, 127, false, acf);
    RecordingMemory bus;

    const auto read = mmu.read16(0x0000, Mode::User, bus);
    CHECK_TRUE(!read.ok);
    CHECK_EQ(read.translation.fault, Fault::AccessControl);
    CHECK_EQ(mmu.readMmr0(),
             static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                         kt11c::MMR0_ABORT));

    const auto fetch = mmu.fetch16(0x0000, Mode::User, bus);
    CHECK_TRUE(!fetch.ok);
    CHECK_EQ(fetch.translation.fault, Fault::AccessControl);

    const auto write = mmu.write16(0x0000, Mode::User, 0x1234, bus);
    CHECK_TRUE(!write.ok);
    CHECK_EQ(write.translation.fault, Fault::AccessControl);
    CHECK_EQ(bus.read_addresses.size(), 0u);
    CHECK_EQ(bus.write_addresses.size(), 0u);
  }

  for (const std::uint8_t acf : {1u, 2u}) {
    Kt11c mmu = enabledMmu();
    mapPage(mmu, Mode::User, Space::Instruction, 0, 0x1000, 127, false, acf);
    FlatMemory memory;
    storeDirect(memory, 0x40000, 0x1111);

    const auto read = mmu.read16(0x0000, Mode::User, memory);
    CHECK_TRUE(read.ok);
    CHECK_EQ(read.value, static_cast<std::uint16_t>(0x1111));
    const auto fetch = mmu.fetch16(0x0000, Mode::User, memory);
    CHECK_TRUE(fetch.ok);

    const auto write = mmu.write16(0x0000, Mode::User, 0x2222, memory);
    CHECK_TRUE(!write.ok);
    CHECK_EQ(write.translation.fault, Fault::ReadOnly);
    CHECK_EQ(mmu.readMmr0(),
             static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                         kt11c::MMR0_READ_ONLY));
    CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0x0000u));
    CHECK_EQ(loadDirect(memory, 0x40000),
             static_cast<std::uint16_t>(0x1111));
  }

  for (const std::uint8_t acf : {4u, 5u, 6u}) {
    Kt11c mmu = enabledMmu();
    mapPage(mmu, Mode::Kernel, Space::Data, 0, 0x1000, 127, false, acf);
    mmu.setDataSpaceSplit(Mode::Kernel, Mode::Kernel, true);
    FlatMemory memory;
    const auto write = mmu.write16(0x0000, Mode::Kernel, 0x4321, memory);
    CHECK_TRUE(write.ok);
    const auto read = mmu.read16(0x0000, Mode::Kernel, memory);
    CHECK_TRUE(read.ok);
    CHECK_EQ(read.value, static_cast<std::uint16_t>(0x4321));
    CHECK_TRUE((mmu.readPdr(Mode::Kernel, Space::Data, 0) & kt11c::PDR_W) !=
               0);
  }
}

void testMmr0Freeze() {
  Kt11c mmu = enabledMmu();
  mapPage(mmu, Mode::User, Space::Instruction, 0, 0x1000, 0, false, 6);

  const auto first = mmu.translate(0x0040, Access::Read, Mode::User);
  CHECK_TRUE(!first.ok);
  CHECK_EQ(first.fault, Fault::PageLength);
  CHECK_EQ(mmu.readMmr0(),
           static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                       kt11c::MMR0_PAGE_LENGTH));
  CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0x0040u));

  mapPage(mmu, Mode::User, Space::Instruction, 1, 0x1000, 127, false, 0);
  RecordingMemory bus;
  const auto second = mmu.read16(0x2000, Mode::User, bus);
  CHECK_TRUE(!second.ok);
  CHECK_EQ(second.translation.fault, Fault::AccessControl);
  CHECK_TRUE(mmu.faultLocked());
  CHECK_EQ(mmu.readMmr0(),
           static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                       kt11c::MMR0_PAGE_LENGTH));
  CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0x0040u));
  CHECK_EQ(mmu.suppressedFaultCount(), 1u);

  mapPage(mmu, Mode::User, Space::Instruction, 2, 0x1000, 127, false, 2);
  FlatMemory memory;
  const auto third = mmu.write16(0x4000, Mode::User, 0xAAAA, memory);
  CHECK_TRUE(!third.ok);
  CHECK_EQ(third.translation.fault, Fault::ReadOnly);
  CHECK_EQ(mmu.readMmr0(),
           static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                       kt11c::MMR0_PAGE_LENGTH));
  CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0x0040u));
  CHECK_EQ(mmu.suppressedFaultCount(), 2u);

  CHECK_TRUE(!mmu.clearFaults(Mode::User));
  CHECK_EQ(mmu.readMmr0(),
           static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                       kt11c::MMR0_PAGE_LENGTH));

  CHECK_TRUE(mmu.clearFaults(Mode::Kernel));
  CHECK_EQ(mmu.readMmr0(), kt11c::MMR0_ENABLE);
  CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0));
  CHECK_TRUE(!mmu.faultLocked());

  const auto after_clear = mmu.translate(0x0040, Access::Read, Mode::User);
  CHECK_TRUE(!after_clear.ok);
  CHECK_TRUE(after_clear.latch_updated);
  CHECK_EQ(mmu.readMmr0(),
           static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                       kt11c::MMR0_PAGE_LENGTH));
  CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0x0040u));

  CHECK_TRUE(mmu.writeMmr0(Mode::Kernel, 0));
  CHECK_EQ(mmu.readMmr0(), static_cast<std::uint16_t>(0));
  CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0));
  CHECK_TRUE(!mmu.faultLocked());
}

void testRegisterPrivilege() {
  Kt11c mmu;
  CHECK_TRUE(!mmu.writePar(Mode::User, Mode::User, Space::Instruction, 0,
                           0x1234));
  CHECK_EQ(mmu.readPar(Mode::User, Space::Instruction, 0),
           static_cast<std::uint16_t>(0));
  CHECK_TRUE(!mmu.writePdr(Mode::Supervisor, Mode::Kernel, Space::Data, 7,
                            0x7F06));
  CHECK_EQ(mmu.readPdr(Mode::Kernel, Space::Data, 7),
           static_cast<std::uint16_t>(0));
  CHECK_TRUE(!mmu.writeMmr0(Mode::User, kt11c::MMR0_ENABLE));
  CHECK_EQ(mmu.readMmr0(), static_cast<std::uint16_t>(0));
  CHECK_TRUE(!mmu.writeMmr2(Mode::Supervisor, 0x1234));
  CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0));
  CHECK_TRUE(!mmu.writeMmr3(Mode::User, kt11c::MMR3_22BIT_MAP));
  CHECK_EQ(mmu.readMmr3(), kt11c::MMR3_22BIT_MAP);
  CHECK_TRUE(!mmu.clearFaults(Mode::Supervisor));

  CHECK_TRUE(mmu.writePar(Mode::Kernel, Mode::User, Space::Data, 3, 0xABCD));
  CHECK_EQ(mmu.readPar(Mode::User, Space::Data, 3),
           static_cast<std::uint16_t>(0xABCDu));
  CHECK_TRUE(mmu.writePdr(Mode::Kernel, Mode::User, Space::Data, 3, 0x7F06));
  CHECK_EQ(mmu.readPdr(Mode::User, Space::Data, 3),
           static_cast<std::uint16_t>(0x7F06u));
  CHECK_TRUE(mmu.writeMmr0(Mode::Kernel, kt11c::MMR0_ENABLE));
  CHECK_TRUE(mmu.enabled());
  CHECK_TRUE(mmu.writeMmr3(Mode::Kernel,
                            kt11c::MMR3_22BIT_MAP |
                                kt11c::MMR3_D_SPACE_USER));
  CHECK_EQ(mmu.readMmr3(),
           static_cast<std::uint16_t>(kt11c::MMR3_22BIT_MAP |
                                      kt11c::MMR3_D_SPACE_USER));

  CHECK_TRUE(!mmu.writePar(Mode::Kernel, Mode::User, Space::Instruction, 8, 1));
  CHECK_TRUE(!mmu.writePdr(Mode::Kernel, static_cast<Mode>(9),
                           Space::Instruction, 0, 1));
}

void testMfpiMtpiAuthentication() {
  {
    Kt11c mmu = enabledMmu();
    mapPage(mmu, Mode::User, Space::Instruction, 0, 0x4000, 127, false, 6);
    mapPage(mmu, Mode::Kernel, Space::Instruction, 0, 0x5000, 127, false, 6);
    mapPage(mmu, Mode::Supervisor, Space::Instruction, 0, 0x6000, 127,
            false, 6);

    FlatMemory memory;
    storeDirect(memory, 0x100000, 0xBEEF);
    storeDirect(memory, 0x140000, 0x1234);
    storeDirect(memory, 0x180000, 0x5678);

    const std::uint16_t user_psw = kt11c::makePsw(Mode::Kernel, Mode::User);
    CHECK_EQ(user_psw, static_cast<std::uint16_t>(0x3000u));
    const auto mfpi = mmu.mfpi(0x0000, user_psw, memory);
    CHECK_TRUE(mfpi.ok);
    CHECK_EQ(mfpi.value, static_cast<std::uint16_t>(0xBEEF));
    CHECK_EQ(mfpi.translation.mode, Mode::User);
    CHECK_EQ(mfpi.translation.selected_space, Space::Instruction);
    CHECK_EQ(mfpi.translation.physical_address,
             static_cast<std::uint32_t>(0x100000));

    const auto mtpi = mmu.mtpi(0x0002, user_psw, 0xCAFE, memory);
    CHECK_TRUE(mtpi.ok);
    CHECK_EQ(mtpi.translation.mode, Mode::User);
    CHECK_EQ(mtpi.translation.physical_address,
             static_cast<std::uint32_t>(0x100002));
    CHECK_EQ(loadDirect(memory, 0x100002),
             static_cast<std::uint16_t>(0xCAFE));
    CHECK_EQ(memory.at(0x100002), static_cast<std::uint8_t>(0xFE));
    CHECK_EQ(memory.at(0x100003), static_cast<std::uint8_t>(0xCA));
    CHECK_EQ(loadDirect(memory, 0x140000),
             static_cast<std::uint16_t>(0x1234));

    const auto supervisor_psw =
        kt11c::makePsw(Mode::Kernel, Mode::Supervisor);
    const auto mfpi_supervisor = mmu.mfpi(0x0000, supervisor_psw, memory);
    CHECK_TRUE(mfpi_supervisor.ok);
    CHECK_EQ(mfpi_supervisor.value, static_cast<std::uint16_t>(0x5678));
    CHECK_EQ(mfpi_supervisor.translation.mode, Mode::Supervisor);
    CHECK_EQ(mfpi_supervisor.translation.physical_address,
             static_cast<std::uint32_t>(0x180000));

    const auto kernel_psw = kt11c::makePsw(Mode::Kernel, Mode::Kernel);
    const auto mfpi_kernel = mmu.mfpi(0x0000, kernel_psw, memory);
    CHECK_TRUE(mfpi_kernel.ok);
    CHECK_EQ(mfpi_kernel.value, static_cast<std::uint16_t>(0x1234));
    CHECK_EQ(mfpi_kernel.translation.mode, Mode::Kernel);

    const std::uint16_t user_user_psw =
        kt11c::makePsw(Mode::User, Mode::User);
    const auto mfpi_user_user = mmu.mfpi(0x0000, user_user_psw, memory);
    CHECK_TRUE(mfpi_user_user.ok);
    CHECK_EQ(mfpi_user_user.translation.mode, Mode::User);
  }

  {
    Kt11c mmu = enabledMmu();
    mapPage(mmu, Mode::User, Space::Instruction, 0, 0x4000, 127, false, 0);
    RecordingMemory bus;
    const auto denied = mmu.mfpi(
        0x0000, kt11c::makePsw(Mode::Kernel, Mode::User), bus);
    CHECK_TRUE(!denied.ok);
    CHECK_EQ(denied.translation.fault, Fault::AccessControl);
    CHECK_EQ(mmu.readMmr0(),
             static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                         kt11c::MMR0_ABORT));
    CHECK_EQ(bus.read_addresses.size(), 0u);

    CHECK_TRUE(mmu.clearFaults(Mode::Kernel));
    mapPage(mmu, Mode::User, Space::Instruction, 1, 0x4100, 127, false, 2);
    FlatMemory memory;
    storeDirect(memory, 0x104000, 0x1111);
    const auto readonly_store = mmu.mtpi(
        0x2000, kt11c::makePsw(Mode::Kernel, Mode::User), 0x2222, memory);
    CHECK_TRUE(!readonly_store.ok);
    CHECK_EQ(readonly_store.translation.fault, Fault::ReadOnly);
    CHECK_EQ(mmu.readMmr0(),
             static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                         kt11c::MMR0_READ_ONLY));
    CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0x2000u));
    CHECK_EQ(loadDirect(memory, 0x104000),
             static_cast<std::uint16_t>(0x1111));

    CHECK_TRUE(mmu.clearFaults(Mode::Kernel));
    const auto illegal_psw = mmu.mfpi(0x0000, 0x2000u, bus);
    CHECK_TRUE(!illegal_psw.ok);
    CHECK_EQ(illegal_psw.translation.fault, Fault::IllegalPswMode);
    CHECK_EQ(mmu.readMmr0(),
             static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                         kt11c::MMR0_ABORT));
  }
}

void testBoundaryAtomicityAndEndian() {
  Kt11c mmu = enabledMmu();
  RecordingMemory bus;

  const auto wrap_read = mmu.read16(0xFFFF, Mode::User, bus);
  CHECK_TRUE(!wrap_read.ok);
  CHECK_EQ(wrap_read.translation.fault, Fault::AddressBoundary);
  CHECK_EQ(mmu.readMmr0(),
           static_cast<std::uint16_t>(kt11c::MMR0_ENABLE |
                                       kt11c::MMR0_ABORT));
  CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0xFFFFu));
  CHECK_EQ(bus.read_addresses.size(), 0u);

  const auto wrap_write = mmu.write16(0xFFFF, Mode::User, 0x1234, bus);
  CHECK_TRUE(!wrap_write.ok);
  CHECK_EQ(wrap_write.translation.fault, Fault::AddressBoundary);
  CHECK_EQ(bus.write_addresses.size(), 0u);

  CHECK_TRUE(mmu.clearFaults(Mode::Kernel));
  const auto cross_page_read = mmu.read16(0x1FFF, Mode::User, bus);
  CHECK_TRUE(!cross_page_read.ok);
  CHECK_EQ(cross_page_read.translation.fault, Fault::AddressBoundary);
  CHECK_EQ(mmu.readMmr2(), static_cast<std::uint16_t>(0x1FFFu));
  CHECK_EQ(bus.read_addresses.size(), 0u);

  const auto cross_page_write =
      mmu.write16(0x1FFF, Mode::User, 0x1234, bus);
  CHECK_TRUE(!cross_page_write.ok);
  CHECK_EQ(cross_page_write.translation.fault, Fault::AddressBoundary);
  CHECK_EQ(bus.write_addresses.size(), 0u);

  mapPage(mmu, Mode::User, Space::Instruction, 0, 0xFF80, 127, false, 6);
  FlatMemory memory;
  storeDirect(memory, 0x3FFFFE, 0x1234);
  const auto page_end = mmu.read16(0x1FFE, Mode::User, memory);
  CHECK_TRUE(page_end.ok);
  CHECK_EQ(page_end.value, static_cast<std::uint16_t>(0x1234));
  CHECK_EQ(page_end.translation.physical_address,
           static_cast<std::uint32_t>(0x3FFFFE));

  const auto endian_write = mmu.write16(0x1FFE, Mode::User, 0xBEEF, memory);
  CHECK_TRUE(endian_write.ok);
  CHECK_EQ(memory.at(0x3FFFFE), static_cast<std::uint8_t>(0xEF));
  CHECK_EQ(memory.at(0x3FFFFF), static_cast<std::uint8_t>(0xBE));
  CHECK_EQ(loadDirect(memory, 0x3FFFFE),
           static_cast<std::uint16_t>(0xBEEF));

  const auto max_byte = mmu.read8(0x1FFF, Mode::User, memory);
  CHECK_TRUE(max_byte.ok);
  CHECK_EQ(max_byte.translation.physical_address,
           static_cast<std::uint32_t>(0x3FFFFF));
  CHECK_EQ(max_byte.value, static_cast<std::uint16_t>(0xBE));
}

void testDisabledMmuBypass() {
  Kt11c mmu;
  FlatMemory memory;
  storeDirect(memory, 0x1234, 0x55AA);
  const auto read = mmu.read16(0x1234, Mode::Kernel, memory);
  CHECK_TRUE(read.ok);
  CHECK_EQ(read.value, static_cast<std::uint16_t>(0x55AA));
  CHECK_EQ(read.translation.physical_address,
           static_cast<std::uint32_t>(0x1234));
  CHECK_TRUE(mmu.readMmr0() == 0);
}

}  // namespace

int main() {
  testCodecAndPsw();
  testEdBoundaries();
  testThreeModeSplitID();
  testAccessControl();
  testMmr0Freeze();
  testRegisterPrivilege();
  testMfpiMtpiAuthentication();
  testBoundaryAtomicityAndEndian();
  testDisabledMmuBypass();

  std::cout << "KT11-C tests: " << g_checks - g_failures << " checks passed, "
            << g_failures << " failed\n";
  return g_failures == 0 ? 0 : 1;
}
