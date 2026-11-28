#ifndef LANDLOCK_SIM_ACCESS_HPP
#define LANDLOCK_SIM_ACCESS_HPP

#include <cstdint>
#include <initializer_list>
#include <string>

namespace landlock_sim {

using AccessMask = std::uint32_t;

// Linux UAPI values for the 15 filesystem access rights defined by
// Landlock ABI v1 through v4.
enum class FsAccess : AccessMask {
  kExecute = 1u << 0,
  kWriteFile = 1u << 1,
  kReadFile = 1u << 2,
  kReadDir = 1u << 3,
  kRemoveDir = 1u << 4,
  kRemoveFile = 1u << 5,
  kMakeChar = 1u << 6,
  kMakeDir = 1u << 7,
  kMakeReg = 1u << 8,
  kMakeSock = 1u << 9,
  kMakeFifo = 1u << 10,
  kMakeBlock = 1u << 11,
  kMakeSym = 1u << 12,
  kRefer = 1u << 13,
  kTruncate = 1u << 14,
};

constexpr AccessMask mask_of(FsAccess access) noexcept {
  return static_cast<AccessMask>(access);
}

constexpr FsAccess operator|(FsAccess lhs, FsAccess rhs) noexcept {
  return static_cast<FsAccess>(mask_of(lhs) | mask_of(rhs));
}

constexpr FsAccess operator&(FsAccess lhs, FsAccess rhs) noexcept {
  return static_cast<FsAccess>(mask_of(lhs) & mask_of(rhs));
}

constexpr AccessMask operator|(AccessMask lhs, FsAccess rhs) noexcept {
  return lhs | mask_of(rhs);
}

constexpr AccessMask operator|(FsAccess lhs, AccessMask rhs) noexcept {
  return mask_of(lhs) | rhs;
}

constexpr AccessMask operator&(AccessMask lhs, FsAccess rhs) noexcept {
  return lhs & mask_of(rhs);
}

constexpr bool has(AccessMask mask, FsAccess access) noexcept {
  return (mask & mask_of(access)) != 0u;
}

constexpr AccessMask all_fs_access() noexcept {
  return (1u << 15) - 1u;
}

constexpr AccessMask file_access_rights() noexcept {
  return mask_of(FsAccess::kExecute) | mask_of(FsAccess::kWriteFile) |
         mask_of(FsAccess::kReadFile) | mask_of(FsAccess::kTruncate);
}

constexpr AccessMask directory_only_access() noexcept {
  return all_fs_access() & ~file_access_rights();
}

inline constexpr AccessMask kAccessExecute = mask_of(FsAccess::kExecute);
inline constexpr AccessMask kAccessWriteFile = mask_of(FsAccess::kWriteFile);
inline constexpr AccessMask kAccessReadFile = mask_of(FsAccess::kReadFile);
inline constexpr AccessMask kAccessReadDir = mask_of(FsAccess::kReadDir);
inline constexpr AccessMask kAccessRemoveDir = mask_of(FsAccess::kRemoveDir);
inline constexpr AccessMask kAccessRemoveFile = mask_of(FsAccess::kRemoveFile);
inline constexpr AccessMask kAccessMakeChar = mask_of(FsAccess::kMakeChar);
inline constexpr AccessMask kAccessMakeDir = mask_of(FsAccess::kMakeDir);
inline constexpr AccessMask kAccessMakeReg = mask_of(FsAccess::kMakeReg);
inline constexpr AccessMask kAccessMakeSock = mask_of(FsAccess::kMakeSock);
inline constexpr AccessMask kAccessMakeFifo = mask_of(FsAccess::kMakeFifo);
inline constexpr AccessMask kAccessMakeBlock = mask_of(FsAccess::kMakeBlock);
inline constexpr AccessMask kAccessMakeSym = mask_of(FsAccess::kMakeSym);
inline constexpr AccessMask kAccessRefer = mask_of(FsAccess::kRefer);
inline constexpr AccessMask kAccessTruncate = mask_of(FsAccess::kTruncate);

enum class AbiVersion : std::uint8_t {
  kV1 = 1,
  kV2 = 2,
  kV3 = 3,
  kV4 = 4,
};

constexpr AccessMask abi_supported_access(AbiVersion abi) noexcept {
  switch (abi) {
    case AbiVersion::kV1:
      return all_fs_access() & ~kAccessRefer & ~kAccessTruncate;
    case AbiVersion::kV2:
      return all_fs_access() & ~kAccessTruncate;
    case AbiVersion::kV3:
    case AbiVersion::kV4:
      return all_fs_access();
  }
  return 0u;
}

constexpr bool is_supported(AbiVersion abi, FsAccess access) noexcept {
  return (abi_supported_access(abi) & mask_of(access)) != 0u;
}

constexpr bool is_valid_abi(AbiVersion abi) noexcept {
  const auto number = static_cast<std::uint8_t>(abi);
  return number >= 1u && number <= 4u;
}

std::string to_string(FsAccess access) noexcept;
std::string to_string(AccessMask mask) noexcept;
std::string to_string(AbiVersion abi) noexcept;

AccessMask access_mask(std::initializer_list<FsAccess> accesses) noexcept;

}  // namespace landlock_sim

#endif  // LANDLOCK_SIM_ACCESS_HPP
