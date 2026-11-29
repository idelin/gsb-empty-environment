// Test-only physical memory simulation and RTT construction helpers.
#ifndef CCA_VERIFY_TEST_SUPPORT_H
#define CCA_VERIFY_TEST_SUPPORT_H

#include <cstring>
#include <functional>
#include <map>
#include <vector>

#include "cca_verify/gpt.h"
#include "cca_verify/rtt.h"
#include "cca_verify/snapshot_verifier.h"
#include "cca_verify/types.h"

namespace cca_test {

using cca_verify::Hipas;
using cca_verify::Pas;
using cca_verify::PhysReadFn;
using cca_verify::Ripas;
using cca_verify::RttEntry;

// Simulated physical address space: one 4 KiB page per granule.
class FakePhysMemory {
 public:
  uint8_t* AllocPage(uint64_t pa) {
    auto& page = pages_[pa];
    if (page.empty()) {
      page.assign(cca_verify::kGranuleSize, 0);
    }
    return page.data();
  }

  bool Read(uint64_t pa, uint8_t out[cca_verify::kGranuleSize]) const {
    auto it = pages_.find(pa & ~cca_verify::kGranuleMask);
    if (it == pages_.end()) {
      return false;
    }
    std::memcpy(out, it->second.data(), cca_verify::kGranuleSize);
    return true;
  }

  bool has_page(uint64_t pa) const {
    return pages_.count(pa & ~cca_verify::kGranuleMask) != 0;
  }

  PhysReadFn reader() {
    return [this](uint64_t pa, uint8_t* out) { return Read(pa, out); };
  }

  void WriteEntry(uint64_t table_pa, int index, uint64_t raw) {
    uint8_t* page = AllocPage(table_pa);
    std::memcpy(page + static_cast<size_t>(index) * sizeof(uint64_t), &raw,
                sizeof(raw));
  }

  uint64_t ReadEntry(uint64_t table_pa, int index) const {
    uint64_t raw = 0;
    auto it = pages_.find(table_pa);
    if (it == pages_.end()) {
      return 0;
    }
    std::memcpy(&raw,
                it->second.data() + static_cast<size_t>(index) *
                                        sizeof(uint64_t),
                sizeof(raw));
    return raw;
  }

 private:
  std::map<uint64_t, std::vector<uint8_t>> pages_;
};

// Builds a 3/4-level RTT inside FakePhysMemory, allocating child tables on
// demand. All allocated RTT PAs are exposed through `allocated_rtt`.
class RttBuilder {
 public:
  RttBuilder(FakePhysMemory* mem, cca_verify::Gpt* gpt, uint64_t root_pa,
             uint32_t ipa_bits, int levels, uint64_t alloc_start_pa);

  // Installs a leaf page/block mapping for an IPA range.
  void MapLeaf(uint64_t ipa, uint64_t target_pa, Hipas hipas, Ripas ripas);

  // Installs a block mapping at the given level (0..levels-2).
  void MapBlock(uint64_t ipa, int level, uint64_t target_pa, Hipas hipas,
                Ripas ripas);

  // Installs a raw descriptor (for malformed-entry tests).
  void MapRaw(uint64_t ipa, uint64_t raw);

  uint64_t root_pa() const { return root_pa_; }
  const std::vector<uint64_t>& allocated_rtt() const { return rtt_pas_; }

 private:
  void EnsureTable(uint64_t table_pa);
  uint64_t WalkToParent(uint64_t ipa, int leaf_level);

  FakePhysMemory* mem_;
  cca_verify::Gpt* gpt_;
  uint64_t root_pa_;
  uint32_t ipa_bits_;
  int levels_;
  uint64_t next_free_pa_;
  std::vector<uint64_t> rtt_pas_;
};

}  // namespace cca_test

#endif  // CCA_VERIFY_TEST_SUPPORT_H
