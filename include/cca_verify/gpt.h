// Granule Protection Table (GPT) / Physical Address Space (PAS) snapshot.
#ifndef CCA_VERIFY_GPT_H
#define CCA_VERIFY_GPT_H

#include <map>
#include <vector>

#include "cca_verify/types.h"

namespace cca_verify {

// Abstract GPT: stores the PAS of every delegated/known 4 KiB granule.
// Granules absent from the table are treated as PAS_NS (the default reset
// state), which mirrors hardware where only non-NS entries are explicitly
// tracked after boot.
class Gpt {
 public:
  Gpt() = default;

  void Set(uint64_t granule_pa, Pas pas);

  // Returns the PAS of the 4 KiB granule containing `pa`.
  Pas Lookup(uint64_t pa) const;

  // Returns true when the granule containing `pa` is delegated PAS_REALM.
  bool IsRealm(uint64_t pa) const { return Lookup(pa) == Pas::kRealm; }

  const std::map<uint64_t, Pas>& entries() const { return entries_; }

 private:
  std::map<uint64_t, Pas> entries_;
};

}  // namespace cca_verify

#endif  // CCA_VERIFY_GPT_H
