#ifndef MPK_AUDIT_SPARSE_MEMORY_HPP
#define MPK_AUDIT_SPARSE_MEMORY_HPP

#include <array>
#include <map>
#include <vector>

#include "page_table.hpp"

namespace mpk_audit {

// A sparse 4 KiB-page physical address space. Reads of unmapped pages return
// zero, which naturally decodes as a not-present PTE.
class SparsePhysicalMemory final : public IPageTableReader {
public:
  using Page = std::array<u8, kPageSize>;

  // Allocates a fresh zeroed page and returns its aligned physical address.
  u64 allocatePage() {
    const u64 address = next_physical_;
    next_physical_ += kPageSize;
    pages_.emplace(address, Page{});
    return address;
  }

  bool pageExists(u64 physical_address) const {
    return pages_.find(alignDown(physical_address)) != pages_.end();
  }

  u8 readByte(u64 physical_address) const {
    const auto found = pages_.find(alignDown(physical_address));
    if (found == pages_.end()) {
      return 0;
    }
    return found->second[pageOffset(physical_address)];
  }

  void writeByte(u64 physical_address, u8 value) {
    const auto found = pages_.find(alignDown(physical_address));
    if (found != pages_.end()) {
      found->second[pageOffset(physical_address)] = value;
    }
  }

  void writePte(u64 entry_address, u64 value) {
    for (unsigned i = 0; i < 8U; ++i) {
      writeByte(entry_address + i,
                static_cast<u8>((value >> (i * 8U)) & 0xFFULL));
    }
  }

  u64 readPte(u64 entry_address) const override {
    u8 bytes[8];
    for (unsigned i = 0; i < 8U; ++i) {
      bytes[i] = readByte(entry_address + i);
    }
    return loadLe64(bytes);
  }

private:
  static u64 alignDown(u64 address) noexcept {
    return address & ~(static_cast<u64>(kPageSize) - 1ULL);
  }

  static std::size_t pageOffset(u64 address) noexcept {
    return static_cast<std::size_t>(address &
                                    (static_cast<u64>(kPageSize) - 1ULL));
  }

  std::map<u64, Page> pages_;
  u64 next_physical_ = 0x400000; // Keep low addresses free for test fixtures.
};

// Builds 4/5-level page tables inside a SparsePhysicalMemory instance.
class PageTableBuilder {
public:
  PageTableBuilder(SparsePhysicalMemory& memory, bool five_level = false)
      : memory_(memory), five_level_(five_level) {
    cr3_ = memory_.allocatePage();
  }

  u64 cr3() const noexcept { return cr3_; }
  bool fiveLevel() const noexcept { return five_level_; }

  // Maps a 4 KiB virtual page. parent_flags customizes full-path permissions
  // of intermediate entries; leaf_flags carries the terminal entry.
  void map4k(u64 virtual_address, u64 leaf_flags,
             u64 parent_flags = makePteFlags(true, true, true, false, 0, false)) {
    mapLeaf(virtual_address, leaf_flags, parent_flags, 4U);
  }

  // Maps a 2 MiB (4-level) or large page at the requested level (1..3).
  void mapLarge(u64 virtual_address, u64 leaf_flags, unsigned level,
                u64 parent_flags = makePteFlags(true, true, true, false, 0,
                                                false)) {
    mapLeaf(virtual_address, leaf_flags, parent_flags, level);
  }

private:
  unsigned firstLevel() const noexcept { return five_level_ ? 0U : 1U; }

  static u64 entryAddress(u64 table, unsigned index) noexcept {
    return table + (static_cast<u64>(index) * 8ULL);
  }

  void mapLeaf(u64 virtual_address, u64 leaf_flags, u64 parent_flags,
               unsigned leaf_level) {
    const std::array<unsigned, 5> shifts = detail::levelShifts(five_level_);
    u64 table = cr3_;
    // A supervisor leaf cannot have user intermediate entries, otherwise the
    // accumulated U/S would expose the page. Honor explicit path overrides
    // but force the U/S bit to match the leaf.
    u64 effective_parent =
        parent_flags | (pteUser(leaf_flags) ? (1ULL << kPteUserSupervisor)
                                            : 0ULL);
    effective_parent &= ~(1ULL << kPtePageSize);

    for (unsigned level = firstLevel(); level < leaf_level; ++level) {
      const unsigned index = detail::vaIndex(virtual_address, shifts[level]);
      const u64 address = entryAddress(table, index);
      u64 entry = memory_.readPte(address);
      if (!ptePresent(entry)) {
        const u64 next_table = memory_.allocatePage();
        entry = next_table | effective_parent;
        memory_.writePte(address, entry);
      }
      table = pteFrameAddress(entry);
    }

    const unsigned leaf_index =
        detail::vaIndex(virtual_address, shifts[leaf_level]);
    const u64 leaf_address = entryAddress(table, leaf_index);
    const u64 frame = memory_.allocatePage();
    const bool is_large = leaf_level < 4U;
    const u64 stored =
        (frame & ~((1ULL << (is_large ? shifts[leaf_level] : kPageShift)) -
                   1ULL)) |
        leaf_flags | (is_large ? (1ULL << kPtePageSize) : 0ULL);
    memory_.writePte(leaf_address, stored);
  }

  SparsePhysicalMemory& memory_;
  bool five_level_;
  u64 cr3_;
};

} // namespace mpk_audit

#endif // MPK_AUDIT_SPARSE_MEMORY_HPP
