#include <cstdint>
#include <cstdio>

#include "kt11c/kt11c.hpp"

using namespace kt11c;

int main() {
  Kt11c mmu;
  mmu.writeMmr0(Mode::Kernel, MMR0_ENABLE);
  mmu.writeMmr3(Mode::Kernel, MMR3_22BIT_MAP | MMR3_D_SPACE_USER);

  mmu.configurePage(Mode::Kernel, Mode::User, Space::Instruction, 0,
                    0x1000, 127, false, 6);

  FlatMemory memory;
  storeLe16(&memory.at(0x40000), 0x1234);

  const LoadResult fetch = mmu.fetch16(0x0000, Mode::User, memory);
  if (!fetch.ok) {
    std::fprintf(stderr, "fetch fault: MMR0=%04X MMR2=%04X\n",
                 mmu.readMmr0(), mmu.readMmr2());
    return 1;
  }
  std::printf("fetch=0x%04X physical=0x%06X\n", fetch.value,
              fetch.translation.physical_address);

  const std::uint16_t psw = makePsw(Mode::Kernel, Mode::User);
  const LoadResult from_previous = mmu.mfpi(0x0000, psw, memory);
  if (!from_previous.ok) {
    std::fprintf(stderr, "MFPI fault: MMR0=%04X MMR2=%04X\n",
                 mmu.readMmr0(), mmu.readMmr2());
    return 1;
  }

  const StoreResult to_previous =
      mmu.mtpi(0x0002, psw, static_cast<std::uint16_t>(from_previous.value + 1),
               memory);
  if (!to_previous.ok) {
    std::fprintf(stderr, "MTPI fault: MMR0=%04X MMR2=%04X\n",
                 mmu.readMmr0(), mmu.readMmr2());
    return 1;
  }

  std::printf("MFPI=0x%04X; MTPI word at physical 0x%06X\n",
              from_previous.value,
              to_previous.translation.physical_address);
  return 0;
}
