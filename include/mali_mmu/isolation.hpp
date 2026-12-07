#ifndef MALI_MMU_ISOLATION_HPP
#define MALI_MMU_ISOLATION_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace mali_mmu {

using AddressSpaceIndex = std::size_t;

inline constexpr AddressSpaceIndex kAddressSpaceCount = 8;
inline constexpr std::uint64_t kPageShift = 12;
inline constexpr std::uint64_t kPageSize = std::uint64_t{1} << kPageShift;
inline constexpr std::uint64_t kL2BlockSize = std::uint64_t{1} << 21;
inline constexpr std::uint64_t kL1BlockSize = std::uint64_t{1} << 30;
inline constexpr std::uint64_t kVirtualAddressBits = 48;
inline constexpr std::uint64_t kPhysicalAddressBits = 48;
inline constexpr std::uint64_t kVirtualAddressMask =
    (std::uint64_t{1} << kVirtualAddressBits) - 1;
inline constexpr std::uint64_t kPhysicalAddressMask =
    (std::uint64_t{1} << kPhysicalAddressBits) - 1;

namespace descriptor_bits {

inline constexpr std::uint64_t kValid = std::uint64_t{1} << 0;
inline constexpr std::uint64_t kTableOrLeaf = std::uint64_t{1} << 1;
inline constexpr std::uint64_t kBlock = 0x1;
inline constexpr std::uint64_t kTable = 0x3;

inline constexpr std::uint64_t kReadEnable = std::uint64_t{1} << 2;
inline constexpr std::uint64_t kWriteEnable = std::uint64_t{1} << 3;
inline constexpr std::uint64_t kExecuteNever = std::uint64_t{1} << 4;
inline constexpr std::uint64_t kPermissionMask =
    kReadEnable | kWriteEnable | kExecuteNever;

inline constexpr std::uint64_t kOutputAddressMask =
    kPhysicalAddressMask & ~(kPageSize - 1);
inline constexpr std::uint64_t kLowReservedMask = 0x0000000000000FE0ULL;
inline constexpr std::uint64_t kHighReservedMask = 0xFFFF000000000000ULL;

}  // namespace descriptor_bits

enum class DescriptorKind : std::uint8_t {
  Invalid,
  Reserved,
  Table,
  Block,
  Page,
};

enum class AccessType : std::uint8_t {
  Read,
  Write,
  Execute,
};

enum class ErrorCode : std::uint8_t {
  None,
  InvalidAddressSpace,
  AddressSpaceDisabled,
  InvalidTranslationTable,
  InvalidTranslationConfig,
  InvalidMemoryAttributes,
  PhysicalAccessOutOfRange,
  PageTableReadFault,
  DescriptorInvalid,
  DescriptorReservedBits,
  DescriptorTypeInvalid,
  BlockBaseMisaligned,
  VirtualAddressNonCanonical,
  VirtualRangeOverflow,
  InvalidRange,
  PageTableCycle,
  AccessPermissionDenied,
  MappingUnmapped,
  PermissionMonotonicityViolation,
  AddressSpaceLocked,
  InvalidationBarrierPending,
  CrossTenantWriteExecute,
  CrossTenantPhysicalAlias,
  ProtectedPhysicalAlias,
  InvalidPhysicalRange,
};

const char* error_code_name(ErrorCode code) noexcept;

struct Status {
  ErrorCode code = ErrorCode::None;
  std::uint64_t detail = 0;

  constexpr bool ok() const noexcept { return code == ErrorCode::None; }
  constexpr explicit operator bool() const noexcept { return ok(); }

  static constexpr Status success() noexcept { return {}; }
  static constexpr Status failure(ErrorCode value,
                                  std::uint64_t info = 0) noexcept {
    return Status{value, info};
  }
};

struct Permissions {
  bool read_enable = true;
  bool write_enable = false;
  bool execute_never = true;

  constexpr bool execute_enable() const noexcept { return !execute_never; }

  constexpr std::uint64_t bits() const noexcept {
    std::uint64_t value = descriptor_bits::kExecuteNever;
    if (read_enable) {
      value |= descriptor_bits::kReadEnable;
    }
    if (write_enable) {
      value |= descriptor_bits::kWriteEnable;
    }
    if (!execute_never) {
      value &= ~descriptor_bits::kExecuteNever;
    }
    return value;
  }

  static constexpr Permissions from_bits(std::uint64_t value) noexcept {
    Permissions result;
    result.read_enable = (value & descriptor_bits::kReadEnable) != 0;
    result.write_enable = (value & descriptor_bits::kWriteEnable) != 0;
    result.execute_never = (value & descriptor_bits::kExecuteNever) != 0;
    return result;
  }

  static constexpr Permissions none() noexcept {
    return Permissions{false, false, true};
  }

  static constexpr Permissions read_only() noexcept {
    return Permissions{true, false, true};
  }

  static constexpr Permissions read_write() noexcept {
    return Permissions{true, true, true};
  }

  static constexpr Permissions execute_only() noexcept {
    return Permissions{false, false, false};
  }

  static constexpr Permissions full() noexcept {
    return Permissions{true, true, false};
  }
};

struct DescriptorDecode {
  Status status{};
  DescriptorKind kind = DescriptorKind::Invalid;
  std::uint64_t output_address = 0;
  Permissions permissions{};
  std::uint64_t offending_bits = 0;

  constexpr bool ok() const noexcept { return status.ok(); }
  constexpr explicit operator bool() const noexcept { return status.ok(); }
};

struct TranslationResult {
  Status status{};
  AddressSpaceIndex address_space = 0;
  std::uint64_t virtual_address = 0;
  std::uint64_t physical_address = 0;
  std::uint64_t physical_base = 0;
  std::uint64_t block_size = 0;
  DescriptorKind leaf_kind = DescriptorKind::Invalid;
  Permissions permissions{};
  std::array<std::uint64_t, 4> descriptor_path{};
  std::uint8_t level = 0;

  constexpr bool ok() const noexcept { return status.ok(); }
  constexpr explicit operator bool() const noexcept { return status.ok(); }
};

struct AccessCheckResult {
  Status status{};
  AddressSpaceIndex address_space = 0;
  std::uint64_t virtual_address = 0;
  std::uint64_t length = 0;
  AccessType access = AccessType::Read;
  std::uint64_t pages_checked = 0;
  std::uint64_t fault_address = 0;

  constexpr bool ok() const noexcept { return status.ok(); }
  constexpr explicit operator bool() const noexcept { return status.ok(); }
};

struct MappingRecord {
  AddressSpaceIndex address_space = 0;
  std::uint64_t virtual_address = 0;
  std::uint64_t virtual_length = 0;
  std::uint64_t physical_address = 0;
  std::uint64_t physical_length = 0;
  DescriptorKind kind = DescriptorKind::Invalid;
  Permissions permissions{};
};

struct CrossTenantPolicy {
  bool allow_read_only_sharing = true;
  bool deny_write_execute_alias = true;
  bool deny_protected_aliases = true;
  bool deny_all_cross_tenant_aliases = false;
};

struct AddressSpaceState {
  std::uint64_t transtab = 0;
  std::uint64_t transcfg = 0;
  std::uint64_t memattr = 0;
  bool enabled = true;
  std::uint64_t lockaddr_start = 0;
  std::uint64_t lockaddr_length = 0;
  bool barrier_pending = false;
};

constexpr bool is_canonical_48(std::uint64_t address) noexcept {
  const std::uint64_t sign = address >> (kVirtualAddressBits - 1);
  return sign == 0 || sign == 0x1FFFFULL;
}

constexpr bool is_aligned(std::uint64_t value, std::uint64_t alignment) noexcept {
  return alignment != 0 && (value & (alignment - 1)) == 0;
}

DescriptorDecode decode_descriptor(std::uint64_t raw, std::uint8_t level);

namespace pte {

constexpr std::uint64_t make_table(
    std::uint64_t physical_address,
    Permissions permissions = Permissions::full()) noexcept {
  return (physical_address & descriptor_bits::kOutputAddressMask) |
         descriptor_bits::kValid | descriptor_bits::kTableOrLeaf |
         (permissions.bits() & descriptor_bits::kPermissionMask);
}

constexpr std::uint64_t make_block(
    std::uint64_t physical_address,
    Permissions permissions = Permissions::full()) noexcept {
  return (physical_address & descriptor_bits::kOutputAddressMask) |
         descriptor_bits::kValid | (permissions.bits() &
                                    descriptor_bits::kPermissionMask);
}

constexpr std::uint64_t make_page(
    std::uint64_t physical_address,
    Permissions permissions = Permissions::full()) noexcept {
  return (physical_address & descriptor_bits::kOutputAddressMask) |
         descriptor_bits::kValid | descriptor_bits::kTableOrLeaf |
         (permissions.bits() & descriptor_bits::kPermissionMask);
}

}  // namespace pte

class MmuEngine {
 public:
  explicit MmuEngine(std::uint64_t physical_memory_size =
                         std::uint64_t{1} << kPhysicalAddressBits,
                     CrossTenantPolicy policy = {});
  ~MmuEngine();

  MmuEngine(const MmuEngine&) = delete;
  MmuEngine& operator=(const MmuEngine&) = delete;
  MmuEngine(MmuEngine&&) noexcept;
  MmuEngine& operator=(MmuEngine&&) noexcept;

  std::uint64_t physical_memory_size() const noexcept;
  bool read_physical(std::uint64_t physical_address, void* destination,
                     std::size_t length) const;
  bool write_physical(std::uint64_t physical_address, const void* source,
                      std::size_t length);

  Status configure_address_space(AddressSpaceIndex address_space,
                                 std::uint64_t root_table_address,
                                 std::uint64_t transcfg = 0,
                                 std::uint64_t memattr = 0);
  Status set_transtab(AddressSpaceIndex address_space,
                      std::uint64_t root_table_address);
  Status set_transcfg(AddressSpaceIndex address_space, std::uint64_t transcfg);
  Status set_memattr(AddressSpaceIndex address_space, std::uint64_t memattr);
  Status set_address_space_enabled(AddressSpaceIndex address_space,
                                   bool enabled);
  AddressSpaceState address_space_state(AddressSpaceIndex address_space) const;

  TranslationResult walk(AddressSpaceIndex address_space,
                         std::uint64_t virtual_address) const;
  TranslationResult translate(AddressSpaceIndex address_space,
                              std::uint64_t virtual_address,
                              AccessType access = AccessType::Read);
  AccessCheckResult check_access(AddressSpaceIndex address_space,
                                 std::uint64_t virtual_address,
                                 std::uint64_t length,
                                 AccessType access = AccessType::Read);
  AccessCheckResult check_shader_access(AddressSpaceIndex address_space,
                                        std::uint64_t virtual_address,
                                        std::uint64_t length,
                                        AccessType access);

  Status set_lockaddr(AddressSpaceIndex address_space, std::uint64_t start,
                      std::uint64_t length);
  Status clear_lockaddr(AddressSpaceIndex address_space);
  Status begin_invalidation(AddressSpaceIndex address_space,
                            std::uint64_t start, std::uint64_t length);
  Status complete_invalidation(AddressSpaceIndex address_space,
                               std::uint64_t start, std::uint64_t length);
  bool is_range_locked(AddressSpaceIndex address_space, std::uint64_t start,
                       std::uint64_t length) const;

  Status protect_physical_range(std::uint64_t physical_address,
                                std::uint64_t length, bool protect = true);
  bool is_physical_range_protected(std::uint64_t physical_address,
                                   std::uint64_t length) const;
  Status allow_physical_sharing(std::uint64_t physical_address,
                                std::uint64_t length, bool allow = true);
  bool is_physical_sharing_allowed(std::uint64_t physical_address,
                                   std::uint64_t length) const;

  Status observe_range(AddressSpaceIndex address_space, std::uint64_t start,
                       std::uint64_t length);
  std::vector<MappingRecord> observed_mappings() const;
  void clear_observed_mappings(AddressSpaceIndex address_space);
  Status audit_cross_tenant_aliases() const;

  CrossTenantPolicy cross_tenant_policy() const;
  void set_cross_tenant_policy(CrossTenantPolicy policy);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace mali_mmu

#endif  // MALI_MMU_ISOLATION_HPP
