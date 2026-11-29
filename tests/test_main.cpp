#include <iostream>

#include "test_framework.h"

namespace cca_test {

// Snapshot tests (tests/snapshot_tests.cpp).
void HappyPathTwoRealms();
void DuplicateVmidRejected();
void CrossRealmGranuleReuseRejected();
void MetadataNotRealmPasRejected();
void ProtectedIpaMappingNsPageRejected();
void UnprotectedIpaMappingRealmPageRejected();
void UnprotectedRipasRamRejected();
void ProtectedAliasSamePaRejected();
void MetadataMappedAsGuestDataRejected();
void RttChildNotRealmRejected();
void ReservedBitEntryRejected();
void IpaOutOfRangeRejected();
void BadIpaBitsRejected();
void ThreeLevelRtt32BitIpaAccepted();
void MisalignedBlockTargetRejected();

// RMI replay tests (tests/replay_tests.cpp).
void ReplayFullValidLifecycle();
void ReplayActiveDataCreateOverwriteRejected();
void ReplayActiveInitRipasRejected();
void ReplayDoubleAssignSlotRejected();
void ReplayCrossRealmPaTheftRejected();
void ReplayDataCreateOnNonRealmPaRejected();
void ReplayUnprotectedRealmPaRejected();
void ReplayOutOfRangeIpaRejected();
void ReplayDataDestroyReleasesOwnership();
void ReplayActivateWithUnassignedRamRejected();

}  // namespace cca_test

int main() {
  using namespace cca_test;

  RUN_TEST(HappyPathTwoRealms);
  RUN_TEST(DuplicateVmidRejected);
  RUN_TEST(CrossRealmGranuleReuseRejected);
  RUN_TEST(MetadataNotRealmPasRejected);
  RUN_TEST(ProtectedIpaMappingNsPageRejected);
  RUN_TEST(UnprotectedIpaMappingRealmPageRejected);
  RUN_TEST(UnprotectedRipasRamRejected);
  RUN_TEST(ProtectedAliasSamePaRejected);
  RUN_TEST(MetadataMappedAsGuestDataRejected);
  RUN_TEST(RttChildNotRealmRejected);
  RUN_TEST(ReservedBitEntryRejected);
  RUN_TEST(IpaOutOfRangeRejected);
  RUN_TEST(BadIpaBitsRejected);
  RUN_TEST(ThreeLevelRtt32BitIpaAccepted);
  RUN_TEST(MisalignedBlockTargetRejected);

  RUN_TEST(ReplayFullValidLifecycle);
  RUN_TEST(ReplayActiveDataCreateOverwriteRejected);
  RUN_TEST(ReplayActiveInitRipasRejected);
  RUN_TEST(ReplayDoubleAssignSlotRejected);
  RUN_TEST(ReplayCrossRealmPaTheftRejected);
  RUN_TEST(ReplayDataCreateOnNonRealmPaRejected);
  RUN_TEST(ReplayUnprotectedRealmPaRejected);
  RUN_TEST(ReplayOutOfRangeIpaRejected);
  RUN_TEST(ReplayDataDestroyReleasesOwnership);
  RUN_TEST(ReplayActivateWithUnassignedRamRejected);

  std::cout << "\n" << stats().checks << " assertions, "
            << stats().failures << " failures\n";
  return stats().failures == 0 ? 0 : 1;
}
