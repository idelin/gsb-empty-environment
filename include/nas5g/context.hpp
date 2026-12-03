#pragma once

#include "nas5g/count_tracker.hpp"
#include "nas5g/types.hpp"

namespace nas5g {

// Keys and negotiated algorithms of one 5G NAS security context
// (TS 24.501 clause 4.4.2). K_NAS_int protects integrity; K_NAS_enc is used
// for ciphering. The same keys serve both directions; the 3GPP DIRECTION bit
// and the independent per-direction COUNTs provide direction separation.
struct NasSecurityContext {
  bool established = false;
  uint32_t generation = 0;
  Key128 knasInt{};
  Key128 knasEnc{};
  AlgorithmSelection algorithms;

  // AMF receives UE uplink PDUs on `uplinkCount` and sends downlink PDUs on
  // `downlinkCount`.
  NasCountTracker uplinkCount;
  NasCountTracker downlinkCount;

  // Installs (or replaces) the active context and resets both COUNT trackers
  // to the baseline expected on the first protected message of each
  // direction. Calling this increments the context generation.
  void establish(const Key128& kNasInt, const Key128& kNasEnc,
                  AlgorithmSelection selection, uint32_t firstCount = 0);

  // Installs a context using one shared key slot for integrity/ciphering
  // (convenient for tests and for NIA2/NEA2 deployments where the two keys
  // are provisioned separately by the key derivation layer).
  void establish(const Key128& kNasInt, AlgorithmSelection selection,
                 uint32_t firstCount = 0);

  void clear();
};

}  // namespace nas5g
