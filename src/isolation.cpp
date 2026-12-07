#include "mali_mmu/isolation.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace mali_mmu {
namespace {

using Wide = unsigned __int128;

constexpr Wide kU64Limit = Wide{1} << 64;
constexpr Wide kPhysicalLimit = Wide{1} << kPhysicalAddressBits;

struct Range {
  std::uint64_t start = 0;
  std::uint64_t length = 0;
};

constexpr Wide range_end(const Range& range) {
  return Wide{range.start} + range.length;
}

constexpr bool ranges_overlap(const Range& left, const Range& right) {
  if (left.length == 0 || right.length == 0) {
    return false;
  }
  return Wide{left.start} < range_end(right) &&
         Wide{right.start} < range_end(left);
}

constexpr bool ranges_overlap(std::uint64_t left_start,
                              std::uint64_t left_length,
                              std::uint64_t right_start,
                              std::uint64_t right_length) {
  return ranges_overlap(Range{left_start, left_length},
                        Range{right_start, right_length});
}

constexpr std::uint64_t intersect_start(const Range& left, const Range& right) {
  return left.start > right.start ? left.start : right.start;
}

constexpr std::uint64_t intersect_length(const Range& left,
                                         const Range& right) {
  const Wide begin = Wide{intersect_start(left, right)};
  const Wide end = std::min(range_end(left), range_end(right));
  return end > begin ? static_cast<std::uint64_t>(end - begin) : 0;
}

bool valid_canonical_range(std::uint64_t start, std::uint64_t length,
                           std::uint64_t* last = nullptr) {
  if (length == 0) {
    return false;
  }
  const Wide end = Wide{start} + length;
  if (end > kU64Limit) {
    return false;
  }
  const std::uint64_t final_address = static_cast<std::uint64_t>(end - 1);
  const bool valid =
      is_canonical_48(start) && is_canonical_48(final_address);
  if (valid && last != nullptr) {
    *last = final_address;
  }
  return valid;
}

bool valid_physical_range(std::uint64_t start, std::uint64_t length) {
  if (length == 0 || start > kPhysicalAddressMask ||
      !is_aligned(start, kPageSize) || !is_aligned(length, kPageSize)) {
    return false;
  }
  return Wide{start} + length <= kPhysicalLimit;
}

bool intersects_any(const std::vector<Range>& ranges, std::uint64_t start,
                    std::uint64_t length) {
  const Range query{start, length};
  for (const Range& range : ranges) {
    if (ranges_overlap(query, range)) {
      return true;
    }
  }
  return false;
}

bool covered_by_any(const std::vector<Range>& ranges, std::uint64_t start,
                    std::uint64_t length) {
  if (length == 0) {
    return false;
  }
  Wide cursor = start;
  const Wide end = Wide{start} + length;
  while (cursor < end) {
    bool advanced = false;
    for (const Range& range : ranges) {
      if (Wide{range.start} <= cursor && range_end(range) > cursor) {
        cursor = std::min(end, range_end(range));
        advanced = true;
        break;
      }
    }
    if (!advanced) {
      return false;
    }
  }
  return true;
}

void subtract_range(std::vector<Range>& ranges, std::uint64_t start,
                    std::uint64_t length) {
  const Range removed{start, length};
  std::vector<Range> remaining;
  remaining.reserve(ranges.size() + 1);
  for (const Range& range : ranges) {
    if (!ranges_overlap(range, removed)) {
      remaining.push_back(range);
      continue;
    }
    if (range.start < removed.start) {
      const Wide left_end = Wide{removed.start};
      remaining.push_back(
          Range{range.start,
                static_cast<std::uint64_t>(left_end - range.start)});
    }
    const Wide right_begin = range_end(removed);
    if (right_begin < range_end(range)) {
      remaining.push_back(
          Range{static_cast<std::uint64_t>(right_begin),
                static_cast<std::uint64_t>(range_end(range) - right_begin)});
    }
  }
  ranges = std::move(remaining);
}

void assign_range(std::vector<Range>& ranges, std::uint64_t start,
                  std::uint64_t length, bool enabled) {
  if (enabled) {
    ranges.push_back(Range{start, length});
    return;
  }
  subtract_range(ranges, start, length);
}

Permissions restrict_permissions(const Permissions& parent,
                                 const Permissions& child) {
  Permissions result;
  result.read_enable = parent.read_enable && child.read_enable;
  result.write_enable = parent.write_enable && child.write_enable;
  result.execute_never = parent.execute_never || child.execute_never;
  return result;
}

bool permissions_are_monotonic(const Permissions& parent,
                               const Permissions& child) {
  if (child.read_enable && !parent.read_enable) {
    return false;
  }
  if (child.write_enable && !parent.write_enable) {
    return false;
  }
  if (child.execute_enable() && parent.execute_never) {
    return false;
  }
  return true;
}

bool permission_allows(const Permissions& permissions, AccessType access) {
  switch (access) {
    case AccessType::Read:
      return permissions.read_enable;
    case AccessType::Write:
      return permissions.write_enable;
    case AccessType::Execute:
      return permissions.execute_enable();
  }
  return false;
}

std::uint64_t page_count_for(std::uint64_t length) {
  if (length == 0) {
    return 0;
  }
  return (length + kPageSize - 1) / kPageSize;
}

}  // namespace

struct MmuEngine::Impl {
  struct Slot {
    AddressSpaceState state{};
  };

  explicit Impl(std::uint64_t memory_size, CrossTenantPolicy initial_policy)
      : memory_limit(std::min<std::uint64_t>(memory_size, kPhysicalLimit)),
        policy(initial_policy) {
    for (Slot& slot : slots) {
      slot.state.enabled = true;
    }
  }

  mutable std::mutex mutex;
  std::uint64_t memory_limit = 0;
  std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> pages;
  std::array<Slot, kAddressSpaceCount> slots{};
  CrossTenantPolicy policy{};
  std::vector<Range> protected_physical{};
  std::vector<Range> allowed_sharing{};
  std::vector<MappingRecord> observations{};

  bool read_locked(std::uint64_t address, void* destination,
                   std::size_t length) const {
    if (destination == nullptr && length != 0) {
      return false;
    }
    const Wide end = Wide{address} + length;
    if (address > kPhysicalAddressMask || end > memory_limit) {
      return false;
    }
    std::uint8_t* output = static_cast<std::uint8_t*>(destination);
    while (length != 0) {
      const std::uint64_t page_index = address >> kPageShift;
      const std::size_t offset =
          static_cast<std::size_t>(address & (kPageSize - 1));
      const std::size_t chunk = static_cast<std::size_t>(
          std::min<std::uint64_t>(length, kPageSize - offset));
      auto found = pages.find(page_index);
      if (found == pages.end()) {
        std::memset(output, 0, chunk);
      } else {
        std::memcpy(output, found->second.data() + offset, chunk);
      }
      address += chunk;
      output += chunk;
      length -= chunk;
    }
    return true;
  }

  bool write_locked(std::uint64_t address, const void* source,
                    std::size_t length) {
    if (source == nullptr && length != 0) {
      return false;
    }
    const Wide end = Wide{address} + length;
    if (address > kPhysicalAddressMask || end > memory_limit) {
      return false;
    }
    const std::uint8_t* input =
        static_cast<const std::uint8_t*>(source);
    while (length != 0) {
      const std::uint64_t page_index = address >> kPageShift;
      const std::size_t offset =
          static_cast<std::size_t>(address & (kPageSize - 1));
      const std::size_t chunk = static_cast<std::size_t>(
          std::min<std::uint64_t>(length, kPageSize - offset));
      auto& page = pages[page_index];
      if (page.empty()) {
        page.assign(static_cast<std::size_t>(kPageSize), 0);
      }
      std::memcpy(page.data() + offset, input, chunk);
      address += chunk;
      input += chunk;
      length -= chunk;
    }
    return true;
  }

  bool read_descriptor_locked(std::uint64_t address, std::uint64_t* value) const {
    if (value == nullptr) {
      return false;
    }
    return read_locked(address, value, sizeof(*value));
  }

  Status read_descriptor(std::uint64_t address,
                         std::uint64_t* value) const {
    if (!read_descriptor_locked(address, value)) {
      return Status::failure(ErrorCode::PageTableReadFault, address);
    }
    return Status::success();
  }

  Status validate_address_space(AddressSpaceIndex index) const {
    if (index >= kAddressSpaceCount) {
      return Status::failure(ErrorCode::InvalidAddressSpace, index);
    }
    return Status::success();
  }

  Status validate_root(std::uint64_t root) const {
    if (root > kPhysicalAddressMask || !is_aligned(root, kPageSize)) {
      return Status::failure(ErrorCode::InvalidTranslationTable, root);
    }
    return Status::success();
  }

  Status lock_status_locked(AddressSpaceIndex index, std::uint64_t start,
                            std::uint64_t length) const {
    const Slot& slot = slots[index];
    if (slot.state.lockaddr_length == 0 ||
        !ranges_overlap(slot.state.lockaddr_start,
                        slot.state.lockaddr_length, start, length)) {
      return Status::success();
    }
    if (slot.state.barrier_pending) {
      return Status::failure(ErrorCode::InvalidationBarrierPending,
                             slot.state.lockaddr_start);
    }
    return Status::failure(ErrorCode::AddressSpaceLocked, start);
  }

  TranslationResult walk_locked(AddressSpaceIndex index,
                                std::uint64_t virtual_address) const {
    TranslationResult result;
    result.address_space = index;
    result.virtual_address = virtual_address;

    Status status = validate_address_space(index);
    if (!status) {
      result.status = status;
      return result;
    }
    if (!is_canonical_48(virtual_address)) {
      result.status =
          Status::failure(ErrorCode::VirtualAddressNonCanonical,
                          virtual_address);
      return result;
    }

    const AddressSpaceState& state = slots[index].state;
    if (!state.enabled) {
      result.status =
          Status::failure(ErrorCode::AddressSpaceDisabled, index);
      return result;
    }

    status = validate_root(state.transtab);
    if (!status) {
      result.status = status;
      return result;
    }

    std::uint64_t table = state.transtab;
    std::array<std::uint64_t, 4> visited_tables{};
    std::size_t visited_count = 0;
    Permissions inherited = Permissions::full();

    for (std::uint8_t level = 0; level < 4; ++level) {
      for (std::size_t visited = 0; visited < visited_count; ++visited) {
        if (visited_tables[visited] == table) {
          result.status =
              Status::failure(ErrorCode::PageTableCycle, table);
          return result;
        }
      }
      visited_tables[visited_count++] = table;

      const std::uint64_t shift =
          level == 0 ? 39U : level == 1 ? 30U : level == 2 ? 21U : 12U;
      const std::uint64_t index_value =
          (virtual_address >> shift) & 0x1FFULL;
      const std::uint64_t entry_address = table + index_value * 8U;
      std::uint64_t raw = 0;
      status = read_descriptor(entry_address, &raw);
      if (!status) {
        result.status = status;
        return result;
      }
      result.descriptor_path[level] = raw;

      DescriptorDecode decoded = decode_descriptor(raw, level);
      if (!decoded.status) {
        result.status = decoded.status;
        return result;
      }

      if (!permissions_are_monotonic(inherited, decoded.permissions)) {
        result.status =
            Status::failure(ErrorCode::PermissionMonotonicityViolation,
                            level);
        return result;
      }
      const Permissions effective =
          restrict_permissions(inherited, decoded.permissions);

      if (decoded.kind == DescriptorKind::Table) {
        table = decoded.output_address;
        inherited = effective;
        continue;
      }

      std::uint64_t block_size = 0;
      switch (decoded.kind) {
        case DescriptorKind::Block:
          block_size = level == 1 ? kL1BlockSize
                          : level == 2 ? kL2BlockSize
                                       : 0;
          break;
        case DescriptorKind::Page:
          block_size = kPageSize;
          break;
        default:
          result.status =
              Status::failure(ErrorCode::DescriptorTypeInvalid,
                              static_cast<std::uint64_t>(level));
          return result;
      }

      if (block_size == 0 ||
          !is_aligned(decoded.output_address, block_size)) {
        result.status =
            Status::failure(ErrorCode::BlockBaseMisaligned,
                            decoded.output_address);
        return result;
      }

      const std::uint64_t offset = virtual_address & (block_size - 1);
      const Wide physical = Wide{decoded.output_address} + offset;
      if (physical > kPhysicalAddressMask) {
        result.status =
            Status::failure(ErrorCode::DescriptorReservedBits,
                            static_cast<std::uint64_t>(physical));
        return result;
      }

      result.physical_base = decoded.output_address;
      result.physical_address = static_cast<std::uint64_t>(physical);
      result.block_size = block_size;
      result.leaf_kind = decoded.kind;
      result.permissions = effective;
      result.level = level;
      result.status = Status::success();
      return result;
    }

    result.status =
        Status::failure(ErrorCode::DescriptorTypeInvalid, 4);
    return result;
  }

  Status check_alias_locked(const MappingRecord& candidate) const {
    const Range candidate_range{candidate.physical_address,
                                candidate.physical_length};
    const bool candidate_write = candidate.permissions.write_enable;
    const bool candidate_execute =
        candidate.permissions.execute_enable();

    for (const MappingRecord& previous : observations) {
      if (previous.address_space == candidate.address_space) {
        continue;
      }
      const Range previous_range{previous.physical_address,
                                 previous.physical_length};
      if (!ranges_overlap(candidate_range, previous_range)) {
        continue;
      }

      const std::uint64_t overlap_start =
          intersect_start(candidate_range, previous_range);
      const std::uint64_t overlap_length =
          intersect_length(candidate_range, previous_range);
      const bool previous_write = previous.permissions.write_enable;
      const bool previous_execute =
          previous.permissions.execute_enable();

      if (policy.deny_write_execute_alias &&
          ((candidate_write && previous_execute) ||
           (candidate_execute && previous_write))) {
        return Status::failure(ErrorCode::CrossTenantWriteExecute,
                               overlap_start);
      }
      if (policy.deny_all_cross_tenant_aliases) {
        return Status::failure(ErrorCode::CrossTenantPhysicalAlias,
                               overlap_start);
      }
      if (covered_by_any(allowed_sharing, overlap_start, overlap_length)) {
        continue;
      }
      if (policy.deny_protected_aliases &&
          intersects_any(protected_physical, overlap_start,
                         overlap_length)) {
        return Status::failure(ErrorCode::ProtectedPhysicalAlias,
                               overlap_start);
      }
      if (candidate_write || previous_write) {
        return Status::failure(ErrorCode::CrossTenantPhysicalAlias,
                               overlap_start);
      }
      if (!policy.allow_read_only_sharing) {
        return Status::failure(ErrorCode::CrossTenantPhysicalAlias,
                               overlap_start);
      }
    }
    return Status::success();
  }

  void remove_observations_locked(AddressSpaceIndex index,
                                  std::uint64_t start, std::uint64_t length) {
    observations.erase(
        std::remove_if(
            observations.begin(), observations.end(),
            [index, start, length](const MappingRecord& record) {
              if (record.address_space != index) {
                return false;
              }
              return ranges_overlap(record.virtual_address,
                                    record.virtual_length, start, length);
            }),
        observations.end());
  }

  Status observe_mapping_locked(const TranslationResult& translation) {
    if (!translation.status) {
      return translation.status;
    }

    MappingRecord candidate;
    candidate.address_space = translation.address_space;
    candidate.physical_address = translation.physical_base;
    candidate.physical_length = translation.block_size;
    candidate.kind = translation.leaf_kind;
    candidate.permissions = translation.permissions;
    candidate.virtual_length = translation.block_size;
    candidate.virtual_address =
        translation.virtual_address & ~(translation.block_size - 1);

    Status alias = check_alias_locked(candidate);
    if (!alias) {
      return alias;
    }

    remove_observations_locked(candidate.address_space,
                               candidate.virtual_address,
                               candidate.virtual_length);
    observations.push_back(candidate);
    return Status::success();
  }

  TranslationResult translate_locked(AddressSpaceIndex index,
                                     std::uint64_t virtual_address,
                                     AccessType access) {
    TranslationResult result = walk_locked(index, virtual_address);
    if (!result) {
      return result;
    }

    Status lock =
        lock_status_locked(index, virtual_address, 1);
    if (!lock) {
      result.status = lock;
      return result;
    }

    if (!permission_allows(result.permissions, access)) {
      result.status =
          Status::failure(ErrorCode::AccessPermissionDenied,
                          virtual_address);
      return result;
    }

    Status observation = observe_mapping_locked(result);
    if (!observation) {
      result.status = observation;
      return result;
    }
    return result;
  }

  AccessCheckResult check_access_locked(AddressSpaceIndex index,
                                        std::uint64_t virtual_address,
                                        std::uint64_t length,
                                        AccessType access) {
    AccessCheckResult result;
    result.address_space = index;
    result.virtual_address = virtual_address;
    result.length = length;
    result.access = access;
    result.fault_address = virtual_address;

    Status status = validate_address_space(index);
    if (!status) {
      result.status = status;
      return result;
    }
    if (!is_canonical_48(virtual_address)) {
      result.status =
          Status::failure(ErrorCode::VirtualAddressNonCanonical,
                          virtual_address);
      return result;
    }
    if (length == 0) {
      result.status = Status::success();
      return result;
    }
    if (!valid_canonical_range(virtual_address, length)) {
      const Wide end = Wide{virtual_address} + length;
      if (end > kU64Limit) {
        result.status =
            Status::failure(ErrorCode::VirtualRangeOverflow,
                            virtual_address);
      } else {
        result.status =
            Status::failure(ErrorCode::VirtualAddressNonCanonical,
                            static_cast<std::uint64_t>(end - 1));
      }
      return result;
    }

    const AddressSpaceState& state = slots[index].state;
    if (state.lockaddr_length != 0 &&
        ranges_overlap(state.lockaddr_start, state.lockaddr_length,
                       virtual_address, length)) {
      result.status = state.barrier_pending
                          ? Status::failure(
                                ErrorCode::InvalidationBarrierPending,
                                state.lockaddr_start)
                          : Status::failure(ErrorCode::AddressSpaceLocked,
                                            state.lockaddr_start);
      return result;
    }

    Wide cursor = virtual_address;
    const Wide end = Wide{virtual_address} + length;
    while (cursor < end) {
      const std::uint64_t current =
          static_cast<std::uint64_t>(cursor);
      TranslationResult translation =
          translate_locked(index, current, access);
      if (!translation) {
        result.status = translation.status;
        result.fault_address = current;
        return result;
      }

      const std::uint64_t offset_in_block =
          current & (translation.block_size - 1);
      const Wide virtual_block_end =
          Wide{current} + (translation.block_size - offset_in_block);
      const Wide chunk_end =
          std::min(end, virtual_block_end);
      const std::uint64_t chunk_length =
          static_cast<std::uint64_t>(chunk_end - cursor);
      result.pages_checked +=
          page_count_for((current & (kPageSize - 1)) + chunk_length);
      cursor = chunk_end;
    }

    result.status = Status::success();
    return result;
  }

  Status set_lockaddr_locked(AddressSpaceIndex index,
                             std::uint64_t start, std::uint64_t length) {
    Status status = validate_address_space(index);
    if (!status) {
      return status;
    }
    if (length == 0) {
      return Status::failure(ErrorCode::InvalidRange, start);
    }
    if (!valid_canonical_range(start, length)) {
      if (Wide{start} + length > kU64Limit) {
        return Status::failure(ErrorCode::VirtualRangeOverflow, start);
      }
      return Status::failure(ErrorCode::VirtualAddressNonCanonical, start);
    }
    AddressSpaceState& state = slots[index].state;
    if (state.barrier_pending) {
      return Status::failure(ErrorCode::InvalidationBarrierPending,
                             state.lockaddr_start);
    }
    state.lockaddr_start = start;
    state.lockaddr_length = length;
    return Status::success();
  }
};

const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::None:
      return "none";
    case ErrorCode::InvalidAddressSpace:
      return "invalid_address_space";
    case ErrorCode::AddressSpaceDisabled:
      return "address_space_disabled";
    case ErrorCode::InvalidTranslationTable:
      return "invalid_translation_table";
    case ErrorCode::InvalidTranslationConfig:
      return "invalid_translation_config";
    case ErrorCode::InvalidMemoryAttributes:
      return "invalid_memory_attributes";
    case ErrorCode::PhysicalAccessOutOfRange:
      return "physical_access_out_of_range";
    case ErrorCode::PageTableReadFault:
      return "page_table_read_fault";
    case ErrorCode::DescriptorInvalid:
      return "descriptor_invalid";
    case ErrorCode::DescriptorReservedBits:
      return "descriptor_reserved_bits";
    case ErrorCode::DescriptorTypeInvalid:
      return "descriptor_type_invalid";
    case ErrorCode::BlockBaseMisaligned:
      return "block_base_misaligned";
    case ErrorCode::VirtualAddressNonCanonical:
      return "virtual_address_noncanonical";
    case ErrorCode::VirtualRangeOverflow:
      return "virtual_range_overflow";
    case ErrorCode::InvalidRange:
      return "invalid_range";
    case ErrorCode::PageTableCycle:
      return "page_table_cycle";
    case ErrorCode::AccessPermissionDenied:
      return "access_permission_denied";
    case ErrorCode::MappingUnmapped:
      return "mapping_unmapped";
    case ErrorCode::PermissionMonotonicityViolation:
      return "permission_monotonicity_violation";
    case ErrorCode::AddressSpaceLocked:
      return "address_space_locked";
    case ErrorCode::InvalidationBarrierPending:
      return "invalidation_barrier_pending";
    case ErrorCode::CrossTenantWriteExecute:
      return "cross_tenant_write_execute";
    case ErrorCode::CrossTenantPhysicalAlias:
      return "cross_tenant_physical_alias";
    case ErrorCode::ProtectedPhysicalAlias:
      return "protected_physical_alias";
    case ErrorCode::InvalidPhysicalRange:
      return "invalid_physical_range";
  }
  return "unknown_error";
}

DescriptorDecode decode_descriptor(std::uint64_t raw, std::uint8_t level) {
  DescriptorDecode decoded;
  decoded.offending_bits =
      raw & (descriptor_bits::kLowReservedMask |
             descriptor_bits::kHighReservedMask);

  if ((raw & descriptor_bits::kValid) == 0) {
    decoded.status =
        Status::failure(ErrorCode::DescriptorInvalid, raw);
    return decoded;
  }
  if (decoded.offending_bits != 0) {
    decoded.status =
        Status::failure(ErrorCode::DescriptorReservedBits,
                        decoded.offending_bits);
    return decoded;
  }
  if (level > 3) {
    decoded.status =
        Status::failure(ErrorCode::DescriptorTypeInvalid, level);
    return decoded;
  }

  decoded.output_address =
      raw & descriptor_bits::kOutputAddressMask;
  decoded.permissions = Permissions::from_bits(raw);
  const std::uint64_t type = raw & descriptor_bits::kTable;

  if (level == 0) {
    if (type == descriptor_bits::kTable) {
      decoded.kind = DescriptorKind::Table;
    } else {
      decoded.status =
          Status::failure(ErrorCode::DescriptorTypeInvalid, level);
      return decoded;
    }
  } else if (level == 1 || level == 2) {
    if (type == descriptor_bits::kTable) {
      decoded.kind = DescriptorKind::Table;
    } else if (type == descriptor_bits::kBlock) {
      decoded.kind = DescriptorKind::Block;
    } else {
      decoded.status =
          Status::failure(ErrorCode::DescriptorTypeInvalid, level);
      return decoded;
    }
  } else {
    if (type == descriptor_bits::kTable) {
      decoded.kind = DescriptorKind::Page;
    } else {
      decoded.status =
          Status::failure(ErrorCode::DescriptorTypeInvalid, level);
      return decoded;
    }
  }

  decoded.status = Status::success();
  return decoded;
}

MmuEngine::MmuEngine(std::uint64_t physical_memory_size,
                     CrossTenantPolicy policy)
    : impl_(std::make_unique<Impl>(physical_memory_size, policy)) {}

MmuEngine::~MmuEngine() = default;
MmuEngine::MmuEngine(MmuEngine&&) noexcept = default;
MmuEngine& MmuEngine::operator=(MmuEngine&&) noexcept = default;

std::uint64_t MmuEngine::physical_memory_size() const noexcept {
  if (!impl_) {
    return 0;
  }
  return impl_->memory_limit;
}

bool MmuEngine::read_physical(std::uint64_t physical_address,
                              void* destination, std::size_t length) const {
  if (!impl_) {
    return false;
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  return impl_->read_locked(physical_address, destination, length);
}

bool MmuEngine::write_physical(std::uint64_t physical_address,
                               const void* source, std::size_t length) {
  if (!impl_) {
    return false;
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  return impl_->write_locked(physical_address, source, length);
}

Status MmuEngine::configure_address_space(AddressSpaceIndex address_space,
                                          std::uint64_t root_table_address,
                                          std::uint64_t transcfg,
                                          std::uint64_t memattr) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidAddressSpace, address_space);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  Status status = impl_->validate_address_space(address_space);
  if (!status) {
    return status;
  }
  status = impl_->validate_root(root_table_address);
  if (!status) {
    return status;
  }
  AddressSpaceState& state = impl_->slots[address_space].state;
  state.transtab = root_table_address;
  state.transcfg = transcfg;
  state.memattr = memattr;
  state.enabled = true;
  return Status::success();
}

Status MmuEngine::set_transtab(AddressSpaceIndex address_space,
                               std::uint64_t root_table_address) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidAddressSpace, address_space);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  Status status = impl_->validate_address_space(address_space);
  if (!status) {
    return status;
  }
  status = impl_->validate_root(root_table_address);
  if (!status) {
    return status;
  }
  impl_->slots[address_space].state.transtab = root_table_address;
  return Status::success();
}

Status MmuEngine::set_transcfg(AddressSpaceIndex address_space,
                               std::uint64_t transcfg) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidAddressSpace, address_space);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  Status status = impl_->validate_address_space(address_space);
  if (!status) {
    return status;
  }
  impl_->slots[address_space].state.transcfg = transcfg;
  return Status::success();
}

Status MmuEngine::set_memattr(AddressSpaceIndex address_space,
                              std::uint64_t memattr) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidAddressSpace, address_space);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  Status status = impl_->validate_address_space(address_space);
  if (!status) {
    return status;
  }
  impl_->slots[address_space].state.memattr = memattr;
  return Status::success();
}

Status MmuEngine::set_address_space_enabled(AddressSpaceIndex address_space,
                                            bool enabled) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidAddressSpace, address_space);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  Status status = impl_->validate_address_space(address_space);
  if (!status) {
    return status;
  }
  impl_->slots[address_space].state.enabled = enabled;
  return Status::success();
}

AddressSpaceState MmuEngine::address_space_state(
    AddressSpaceIndex address_space) const {
  if (!impl_) {
    return AddressSpaceState{0, 0, 0, false, 0, 0, false};
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  if (address_space >= kAddressSpaceCount) {
    return AddressSpaceState{0, 0, 0, false, 0, 0, false};
  }
  return impl_->slots[address_space].state;
}

TranslationResult MmuEngine::walk(AddressSpaceIndex address_space,
                                  std::uint64_t virtual_address) const {
  if (!impl_) {
    TranslationResult result;
    result.status =
        Status::failure(ErrorCode::InvalidAddressSpace, address_space);
    return result;
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  return impl_->walk_locked(address_space, virtual_address);
}

TranslationResult MmuEngine::translate(AddressSpaceIndex address_space,
                                       std::uint64_t virtual_address,
                                       AccessType access) {
  if (!impl_) {
    TranslationResult result;
    result.status =
        Status::failure(ErrorCode::InvalidAddressSpace, address_space);
    return result;
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  return impl_->translate_locked(address_space, virtual_address, access);
}

AccessCheckResult MmuEngine::check_access(AddressSpaceIndex address_space,
                                          std::uint64_t virtual_address,
                                          std::uint64_t length,
                                          AccessType access) {
  if (!impl_) {
    AccessCheckResult result;
    result.address_space = address_space;
    result.virtual_address = virtual_address;
    result.length = length;
    result.access = access;
    result.status =
        Status::failure(ErrorCode::InvalidAddressSpace, address_space);
    return result;
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  return impl_->check_access_locked(address_space, virtual_address, length,
                                    access);
}

AccessCheckResult MmuEngine::check_shader_access(
    AddressSpaceIndex address_space, std::uint64_t virtual_address,
    std::uint64_t length, AccessType access) {
  return check_access(address_space, virtual_address, length, access);
}

Status MmuEngine::set_lockaddr(AddressSpaceIndex address_space,
                               std::uint64_t start, std::uint64_t length) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidAddressSpace, address_space);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  return impl_->set_lockaddr_locked(address_space, start, length);
}

Status MmuEngine::clear_lockaddr(AddressSpaceIndex address_space) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidAddressSpace, address_space);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  Status status = impl_->validate_address_space(address_space);
  if (!status) {
    return status;
  }
  AddressSpaceState& state = impl_->slots[address_space].state;
  if (state.barrier_pending) {
    return Status::failure(ErrorCode::InvalidationBarrierPending,
                           state.lockaddr_start);
  }
  state.lockaddr_start = 0;
  state.lockaddr_length = 0;
  return Status::success();
}

Status MmuEngine::begin_invalidation(AddressSpaceIndex address_space,
                                     std::uint64_t start,
                                     std::uint64_t length) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidAddressSpace, address_space);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  Status status = impl_->validate_address_space(address_space);
  if (!status) {
    return status;
  }
  if (length == 0) {
    return Status::failure(ErrorCode::InvalidRange, start);
  }
  if (!valid_canonical_range(start, length)) {
    if (Wide{start} + length > kU64Limit) {
      return Status::failure(ErrorCode::VirtualRangeOverflow, start);
    }
    return Status::failure(ErrorCode::VirtualAddressNonCanonical, start);
  }
  AddressSpaceState& state = impl_->slots[address_space].state;
  if (state.barrier_pending) {
    return Status::failure(ErrorCode::InvalidationBarrierPending,
                           state.lockaddr_start);
  }
  state.lockaddr_start = start;
  state.lockaddr_length = length;
  state.barrier_pending = true;
  impl_->remove_observations_locked(address_space, start, length);
  return Status::success();
}

Status MmuEngine::complete_invalidation(AddressSpaceIndex address_space,
                                        std::uint64_t start,
                                        std::uint64_t length) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidAddressSpace, address_space);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  Status status = impl_->validate_address_space(address_space);
  if (!status) {
    return status;
  }
  AddressSpaceState& state = impl_->slots[address_space].state;
  if (!state.barrier_pending) {
    return Status::failure(ErrorCode::InvalidRange, start);
  }
  if (state.lockaddr_start != start ||
      state.lockaddr_length != length) {
    return Status::failure(ErrorCode::InvalidRange,
                           state.lockaddr_start);
  }
  state.barrier_pending = false;
  state.lockaddr_start = 0;
  state.lockaddr_length = 0;
  return Status::success();
}

bool MmuEngine::is_range_locked(AddressSpaceIndex address_space,
                                std::uint64_t start,
                                std::uint64_t length) const {
  if (!impl_ || address_space >= kAddressSpaceCount || length == 0) {
    return false;
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  const AddressSpaceState& state = impl_->slots[address_space].state;
  return state.lockaddr_length != 0 &&
         ranges_overlap(state.lockaddr_start, state.lockaddr_length,
                        start, length);
}

Status MmuEngine::protect_physical_range(std::uint64_t physical_address,
                                         std::uint64_t length,
                                         bool protect) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidPhysicalRange,
                           physical_address);
  }
  if (!valid_physical_range(physical_address, length)) {
    return Status::failure(ErrorCode::InvalidPhysicalRange,
                           physical_address);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  assign_range(impl_->protected_physical, physical_address, length,
               protect);
  return Status::success();
}

bool MmuEngine::is_physical_range_protected(
    std::uint64_t physical_address, std::uint64_t length) const {
  if (!impl_ || !valid_physical_range(physical_address, length)) {
    return false;
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  return intersects_any(impl_->protected_physical, physical_address,
                        length);
}

Status MmuEngine::allow_physical_sharing(std::uint64_t physical_address,
                                         std::uint64_t length,
                                         bool allow) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidPhysicalRange,
                           physical_address);
  }
  if (!valid_physical_range(physical_address, length)) {
    return Status::failure(ErrorCode::InvalidPhysicalRange,
                           physical_address);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  assign_range(impl_->allowed_sharing, physical_address, length, allow);
  return Status::success();
}

bool MmuEngine::is_physical_sharing_allowed(
    std::uint64_t physical_address, std::uint64_t length) const {
  if (!impl_ || !valid_physical_range(physical_address, length)) {
    return false;
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  return covered_by_any(impl_->allowed_sharing, physical_address, length);
}

Status MmuEngine::observe_range(AddressSpaceIndex address_space,
                                std::uint64_t start,
                                std::uint64_t length) {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidAddressSpace, address_space);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  Status status = impl_->validate_address_space(address_space);
  if (!status) {
    return status;
  }
  if (length == 0) {
    return Status::success();
  }
  if (!valid_canonical_range(start, length)) {
    if (Wide{start} + length > kU64Limit) {
      return Status::failure(ErrorCode::VirtualRangeOverflow, start);
    }
    return Status::failure(ErrorCode::VirtualAddressNonCanonical, start);
  }

  Wide cursor = start;
  const Wide end = Wide{start} + length;
  while (cursor < end) {
    const std::uint64_t current =
        static_cast<std::uint64_t>(cursor);
    TranslationResult translation =
        impl_->walk_locked(address_space, current);
    if (!translation) {
      return translation.status;
    }
    Status observed = impl_->observe_mapping_locked(translation);
    if (!observed) {
      return observed;
    }
    const Wide block_end =
        Wide{translation.virtual_address &
             ~(translation.block_size - 1)} +
        translation.block_size;
    cursor = std::min(end, block_end);
  }
  return Status::success();
}

std::vector<MappingRecord> MmuEngine::observed_mappings() const {
  if (!impl_) {
    return {};
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  return impl_->observations;
}

void MmuEngine::clear_observed_mappings(AddressSpaceIndex address_space) {
  if (!impl_ || address_space >= kAddressSpaceCount) {
    return;
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  impl_->observations.erase(
      std::remove_if(impl_->observations.begin(),
                     impl_->observations.end(),
                     [address_space](const MappingRecord& record) {
                       return record.address_space == address_space;
                     }),
      impl_->observations.end());
}

Status MmuEngine::audit_cross_tenant_aliases() const {
  if (!impl_) {
    return Status::failure(ErrorCode::InvalidAddressSpace, 0);
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  for (const MappingRecord& record : impl_->observations) {
    Status status = impl_->check_alias_locked(record);
    if (!status) {
      return status;
    }
  }
  return Status::success();
}

CrossTenantPolicy MmuEngine::cross_tenant_policy() const {
  if (!impl_) {
    return {};
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  return impl_->policy;
}

void MmuEngine::set_cross_tenant_policy(CrossTenantPolicy policy) {
  if (!impl_) {
    return;
  }
  std::lock_guard<std::mutex> guard(impl_->mutex);
  impl_->policy = policy;
}

}  // namespace mali_mmu
