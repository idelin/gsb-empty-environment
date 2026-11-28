#include "landlock_sim/access.hpp"

#include <array>
#include <sstream>

namespace landlock_sim {
namespace {

struct AccessName {
  FsAccess access;
  const char* name;
};

constexpr std::array<AccessName, 15> kAccessNames{{
    {FsAccess::kExecute, "EXECUTE"},
    {FsAccess::kWriteFile, "WRITE_FILE"},
    {FsAccess::kReadFile, "READ_FILE"},
    {FsAccess::kReadDir, "READ_DIR"},
    {FsAccess::kRemoveDir, "REMOVE_DIR"},
    {FsAccess::kRemoveFile, "REMOVE_FILE"},
    {FsAccess::kMakeChar, "MAKE_CHAR"},
    {FsAccess::kMakeDir, "MAKE_DIR"},
    {FsAccess::kMakeReg, "MAKE_REG"},
    {FsAccess::kMakeSock, "MAKE_SOCK"},
    {FsAccess::kMakeFifo, "MAKE_FIFO"},
    {FsAccess::kMakeBlock, "MAKE_BLOCK"},
    {FsAccess::kMakeSym, "MAKE_SYM"},
    {FsAccess::kRefer, "REFER"},
    {FsAccess::kTruncate, "TRUNCATE"},
}};

}  // namespace

std::string to_string(FsAccess access) noexcept {
  for (const auto& entry : kAccessNames) {
    if (entry.access == access) {
      return entry.name;
    }
  }
  return "UNKNOWN";
}

std::string to_string(AccessMask mask) noexcept {
  if (mask == 0u) {
    return "NONE";
  }
  std::ostringstream output;
  bool first = true;
  for (const auto& entry : kAccessNames) {
    if ((mask & mask_of(entry.access)) == 0u) {
      continue;
    }
    if (!first) {
      output << '|';
    }
    output << entry.name;
    first = false;
  }
  if ((mask & ~all_fs_access()) != 0u) {
    if (!first) {
      output << '|';
    }
    output << "UNKNOWN";
  }
  return output.str();
}

std::string to_string(AbiVersion abi) noexcept {
  switch (abi) {
    case AbiVersion::kV1:
      return "ABI v1";
    case AbiVersion::kV2:
      return "ABI v2";
    case AbiVersion::kV3:
      return "ABI v3";
    case AbiVersion::kV4:
      return "ABI v4";
  }
  return "ABI invalid";
}

AccessMask access_mask(std::initializer_list<FsAccess> accesses) noexcept {
  AccessMask result = 0u;
  for (FsAccess access : accesses) {
    result |= mask_of(access);
  }
  return result;
}

}  // namespace landlock_sim
