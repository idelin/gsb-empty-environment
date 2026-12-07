#include <vector>

#include "tetra_aie/gateway.hpp"

#include "kmm_util.hpp"
#include "test_util.hpp"

namespace {

using tetra::Direction;
using tetra::KeyState;
using tetra::KeyType;
using tetra::SecurityClass;
using tetra::SlotAddress;
using tetra::Verdict;

SlotAddress slot(std::uint16_t hn, std::uint8_t mn, std::uint8_t fn,
                 std::uint8_t sn) {
  return SlotAddress{hn, mn, fn, sn, Direction::Uplink};
}

const std::vector<std::uint8_t> kPayload{0x54, 0x45, 0x54, 0x52, 0x41};

} // namespace

int main() {
  tetra::ChannelPolicy policy;
  policy.minimum_class = SecurityClass::Class2;
  policy.allow_cleartext = false;
  tetra::SecurityGateway gw(Direction::Uplink, policy);

  // Provision SCK #1, active from the very first boundary.
  CHECK(gw.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::SCK, 1, 0, 0, 0, 0x10)));
  CHECK(gw.keyStore().stateOf(KeyType::SCK, 1) == KeyState::Provisioned);

  // Frame at the first boundary activates SCK #1 atomically and decrypts.
  auto frame = tetra::SecurityGateway::buildFrame(
      gw.keyStore(), slot(0, 0, 0, 1), SecurityClass::Class2, KeyType::SCK, 1,
      kPayload);
  // buildFrame needs an active key: drive the boundary explicitly first.
  CHECK(frame.empty());
  gw.keyStore().onFrameBoundary(slot(0, 0, 0, 1));
  CHECK(gw.keyStore().stateOf(KeyType::SCK, 1) == KeyState::Active);
  frame = tetra::SecurityGateway::buildFrame(gw.keyStore(), slot(0, 0, 0, 1),
                                             SecurityClass::Class2,
                                             KeyType::SCK, 1, kPayload);
  CHECK(!frame.empty());
  auto result = gw.processFrame(slot(0, 0, 0, 1), frame);
  CHECK(result.verdict == Verdict::Accepted);
  CHECK(result.plaintext == kPayload);

  // Schedule SCK #2 for boundary (0,0,1,*): not yet usable.
  CHECK(gw.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::SCK, 2, 0, 0, 1, 0x40)));
  CHECK(gw.keyStore().stateOf(KeyType::SCK, 2) == KeyState::Provisioned);
  gw.keyStore().onFrameBoundary(slot(0, 0, 0, 2));
  auto early = tetra::SecurityGateway::buildFrame(
      gw.keyStore(), slot(0, 0, 0, 2), SecurityClass::Class2, KeyType::SCK, 2,
      kPayload);
  CHECK(early.empty()); // store refuses: key 2 not yet active
  frame = tetra::SecurityGateway::buildFrame(gw.keyStore(), slot(0, 0, 0, 2),
                                             SecurityClass::Class2,
                                             KeyType::SCK, 1, kPayload);
  result = gw.processFrame(slot(0, 0, 0, 2), frame);
  CHECK(result.verdict == Verdict::Accepted); // key 1 still current

  // At the activation boundary the switch is atomic: key 2 becomes the
  // only active SCK and key 1 is retired (decrypt-only grace).
  gw.keyStore().onFrameBoundary(slot(0, 0, 1, 1));
  CHECK(gw.keyStore().stateOf(KeyType::SCK, 2) == KeyState::Active);
  CHECK(gw.keyStore().stateOf(KeyType::SCK, 1) == KeyState::Retired);
  frame = tetra::SecurityGateway::buildFrame(gw.keyStore(), slot(0, 0, 1, 1),
                                             SecurityClass::Class2,
                                             KeyType::SCK, 2, kPayload);
  result = gw.processFrame(slot(0, 0, 1, 1), frame);
  CHECK(result.verdict == Verdict::Accepted);
  CHECK(result.plaintext == kPayload);

  // Retired key 1 still verifies in-flight frames during the grace period.
  frame = tetra::SecurityGateway::buildFrame(gw.keyStore(), slot(0, 0, 1, 2),
                                             SecurityClass::Class2,
                                             KeyType::SCK, 1, kPayload);
  result = gw.processFrame(slot(0, 0, 1, 2), frame);
  CHECK(result.verdict == Verdict::Accepted);

  // Revoke key 1: replaying it must now be blocked.
  CHECK(gw.applyKmmPdu(testutil::makeRevokePdu(KeyType::SCK, 1)));
  CHECK(gw.keyStore().stateOf(KeyType::SCK, 1) == KeyState::Revoked);
  result = gw.processFrame(slot(0, 0, 1, 3), frame);
  CHECK(result.verdict == Verdict::RejectRevokedKey);

  // Class 3 hierarchy: DCK/GCK are modified by the active CCK.
  tetra::SecurityGateway gw3(Direction::Uplink, policy);
  CHECK(gw3.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::CCK, 1, 0, 0, 0, 0x70)));
  CHECK(gw3.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::GCK, 5, 0, 0, 0, 0x90)));
  gw3.keyStore().onFrameBoundary(slot(0, 0, 0, 1));
  frame = tetra::SecurityGateway::buildFrame(gw3.keyStore(), slot(0, 0, 0, 1),
                                             SecurityClass::Class3,
                                             KeyType::GCK, 5, kPayload);
  result = gw3.processFrame(slot(0, 0, 0, 1), frame);
  CHECK(result.verdict == Verdict::Accepted);
  CHECK(result.plaintext == kPayload);

  // Rotate the CCK: frames sealed under the old CCK no longer verify.
  tetra::KeyStore stale_store;
  CHECK(stale_store.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::CCK, 1, 0, 0, 0, 0x70)));
  CHECK(stale_store.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::GCK, 5, 0, 0, 0, 0x90)));
  stale_store.onFrameBoundary(slot(0, 0, 0, 1));
  auto stale_frame = tetra::SecurityGateway::buildFrame(
      stale_store, slot(0, 0, 0, 2), SecurityClass::Class3, KeyType::GCK, 5,
      kPayload);
  CHECK(gw3.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::CCK, 2, 0, 0, 1, 0x55)));
  gw3.keyStore().onFrameBoundary(slot(0, 0, 1, 1));
  CHECK(gw3.keyStore().stateOf(KeyType::CCK, 1) == KeyState::Retired);
  CHECK(gw3.keyStore().stateOf(KeyType::CCK, 2) == KeyState::Active);
  result = gw3.processFrame(slot(0, 0, 0, 2), stale_frame);
  CHECK(result.verdict == Verdict::RejectBadMac);
  frame = tetra::SecurityGateway::buildFrame(gw3.keyStore(), slot(0, 0, 0, 2),
                                             SecurityClass::Class3,
                                             KeyType::GCK, 5, kPayload);
  result = gw3.processFrame(slot(0, 0, 0, 2), frame);
  CHECK(result.verdict == Verdict::Accepted);

  // Malformed KMM PDUs are rejected without corrupting the store.
  CHECK(!gw3.applyKmmPdu({}));
  CHECK(!gw3.applyKmmPdu({tetra::kKmmProvision, 9, 1, 0, 0, 0, 0, 32}));
  CHECK(gw3.keyStore().stateOf(KeyType::CCK, 2) == KeyState::Active);

  return testutil::summary("rotation");
}
