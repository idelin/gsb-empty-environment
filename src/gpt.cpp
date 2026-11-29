#include "cca_verify/gpt.h"

namespace cca_verify {

void Gpt::Set(uint64_t granule_pa, Pas pas) {
  entries_[granule_pa & ~kGranuleMask] = pas;
}

Pas Gpt::Lookup(uint64_t pa) const {
  const uint64_t granule = pa & ~kGranuleMask;
  auto it = entries_.find(granule);
  if (it == entries_.end()) {
    return Pas::kNs;
  }
  return it->second;
}

}  // namespace cca_verify
