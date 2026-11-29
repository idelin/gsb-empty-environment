#ifndef MPK_AUDIT_VIRTUAL_MEMORY_HPP
#define MPK_AUDIT_VIRTUAL_MEMORY_HPP

#include <map>

#include "scanner.hpp"
#include "sparse_memory.hpp"

namespace mpk_audit {

// Resolves virtual addresses through page tables and reads the backing
// physical bytes from a SparsePhysicalMemory model.
class SparseVirtualByteSource final : public IByteSource {
public:
  SparseVirtualByteSource(const SparsePhysicalMemory& memory,
                          const IPageTableReader& reader, WalkConfig config)
      : memory_(memory), reader_(reader), config_(config) {}

  bool readByte(u64 virtual_address, u8& value) const override {
    const u64 page_base =
        virtual_address & ~(static_cast<u64>(kPageSize) - 1ULL);
    auto cached = cache_.find(page_base);
    if (cached == cache_.end()) {
      const Translation translation =
          translate(reader_, config_, virtual_address);
      if (translation.status != TranslateStatus::kOk) {
        cache_[page_base] = kUnmapped;
        return false;
      }
      const u64 frame = translation.physical_address &
                        ~(static_cast<u64>(kPageSize) - 1ULL);
      cached = cache_.emplace(page_base, frame).first;
    }

    const u64 physical = cached->second;
    if (physical == kUnmapped || !memory_.pageExists(physical)) {
      return false;
    }

    const std::size_t offset = static_cast<std::size_t>(
        virtual_address & (static_cast<u64>(kPageSize) - 1ULL));
    value = memory_.readByte(physical + offset);
    return true;
  }

private:
  const SparsePhysicalMemory& memory_;
  const IPageTableReader& reader_;
  WalkConfig config_;
  mutable std::map<u64, u64> cache_;
  static constexpr u64 kUnmapped = ~static_cast<u64>(0);
};

} // namespace mpk_audit

#endif // MPK_AUDIT_VIRTUAL_MEMORY_HPP
