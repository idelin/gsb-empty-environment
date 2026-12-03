#include "nas5g/context.hpp"

namespace nas5g {

void NasSecurityContext::establish(const Key128& kNasInt,
                                   const Key128& kNasEnc,
                                   AlgorithmSelection selection,
                                   uint32_t firstCount) {
  established = true;
  ++generation;
  knasInt = kNasInt;
  knasEnc = kNasEnc;
  algorithms = selection;
  uplinkCount.reset(firstCount);
  downlinkCount.reset(firstCount);
}

void NasSecurityContext::establish(const Key128& kNasInt,
                                   AlgorithmSelection selection,
                                   uint32_t firstCount) {
  Key128 kNasEnc{};
  establish(kNasInt, kNasEnc, selection, firstCount);
}

void NasSecurityContext::clear() {
  established = false;
  knasInt.fill(0);
  knasEnc.fill(0);
  algorithms = AlgorithmSelection{};
  uplinkCount.reset(0);
  downlinkCount.reset(0);
}

}  // namespace nas5g
