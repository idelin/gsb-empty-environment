#include "test_support.h"

namespace cca_test {

RttBuilder::RttBuilder(FakePhysMemory* mem, cca_verify::Gpt* gpt,
                       uint64_t root_pa, uint32_t ipa_bits, int levels,
                       uint64_t alloc_start_pa)
    : mem_(mem),
      gpt_(gpt),
      root_pa_(root_pa),
      ipa_bits_(ipa_bits),
      levels_(levels),
      next_free_pa_(alloc_start_pa) {
  EnsureTable(root_pa_);
}

void RttBuilder::EnsureTable(uint64_t table_pa) {
  if (!mem_->has_page(table_pa)) {
    mem_->AllocPage(table_pa);
    rtt_pas_.push_back(table_pa);
  }
  gpt_->Set(table_pa, cca_verify::Pas::kRealm);
}

uint64_t RttBuilder::WalkToParent(uint64_t ipa, int leaf_level) {
  uint64_t table_pa = root_pa_;
  for (int level = 0; level < leaf_level; ++level) {
    const int stride = 12 + 9 * (levels_ - 1 - level);
    const int index =
        static_cast<int>((ipa >> stride) & 0x1FFULL);
    uint64_t raw = mem_->ReadEntry(table_pa, index);
    RttEntry entry;
    if (!cca_verify::RttDecode(raw, &entry) || !entry.valid || entry.leaf) {
      const uint64_t child_pa = next_free_pa_;
      next_free_pa_ += cca_verify::kGranuleSize;
      EnsureTable(child_pa);
      mem_->WriteEntry(table_pa, index,
                       cca_verify::RttMakeTable(child_pa));
      table_pa = child_pa;
    } else {
      table_pa = entry.out_pa;
    }
  }
  return table_pa;
}

void RttBuilder::MapLeaf(uint64_t ipa, uint64_t target_pa, Hipas hipas,
                         Ripas ripas) {
  const int leaf_level = levels_ - 1;
  const int leaf_stride = 12;
  uint64_t parent_pa = WalkToParent(ipa, leaf_level);
  const int index =
      static_cast<int>((ipa >> leaf_stride) & 0x1FFULL);
  mem_->WriteEntry(parent_pa, index,
                   cca_verify::RttMakeLeaf(target_pa, hipas, ripas));
  (void)ipa_bits_;
}

void RttBuilder::MapBlock(uint64_t ipa, int level, uint64_t target_pa,
                          Hipas hipas, Ripas ripas) {
  uint64_t parent_pa = WalkToParent(ipa, level);
  const int stride = 12 + 9 * (levels_ - 1 - level);
  const int index = static_cast<int>((ipa >> stride) & 0x1FFULL);
  mem_->WriteEntry(parent_pa, index,
                   cca_verify::RttMakeLeaf(target_pa, hipas, ripas));
}

void RttBuilder::MapRaw(uint64_t ipa, uint64_t raw) {
  const int leaf_level = levels_ - 1;
  const int leaf_stride = 12;
  uint64_t parent_pa = WalkToParent(ipa, leaf_level);
  const int index =
      static_cast<int>((ipa >> leaf_stride) & 0x1FFULL);
  mem_->WriteEntry(parent_pa, index, raw);
}

}  // namespace cca_test
