#include <vector>

#include "tetra_aie/gateway.hpp"

#include "kmm_util.hpp"
#include "test_util.hpp"

namespace {

using tetra::Direction;
using tetra::KeyType;
using tetra::SecurityClass;
using tetra::SlotAddress;
using tetra::Verdict;

SlotAddress ul(std::uint16_t hn, std::uint8_t mn, std::uint8_t fn,
               std::uint8_t sn) {
  return SlotAddress{hn, mn, fn, sn, Direction::Uplink};
}

SlotAddress dl(std::uint16_t hn, std::uint8_t mn, std::uint8_t fn,
               std::uint8_t sn) {
  return SlotAddress{hn, mn, fn, sn, Direction::Downlink};
}

const std::vector<std::uint8_t> kPayload{0x01, 0x02, 0x03, 0x04};

std::vector<std::uint8_t> cleartextFrame() {
  return tetra::SecurityGateway::buildFrame(
      tetra::KeyStore{}, ul(0, 0, 0, 1), SecurityClass::Clear, KeyType::None,
      0, kPayload);
}

} // namespace

int main() {
  // Class 3 mandatory channel on the uplink of the base-station gateway.
  tetra::ChannelPolicy policy;
  policy.minimum_class = SecurityClass::Class3;
  policy.allow_cleartext = false;
  tetra::SecurityGateway gw(Direction::Uplink, policy);

  CHECK(gw.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::CCK, 1, 0, 0, 0, 0x21)));
  CHECK(gw.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::GCK, 3, 0, 0, 0, 0x33)));
  CHECK(gw.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::SCK, 1, 0, 0, 0, 0x44)));
  gw.keyStore().onFrameBoundary(ul(0, 0, 0, 1));

  // 1. Cleartext on a Class 3 mandatory channel is blocked.
  auto result = gw.processFrame(ul(0, 0, 0, 1), cleartextFrame());
  CHECK(result.verdict == Verdict::RejectCleartext);

  // 2. Class 2 (SCK) downgrade on a Class 3 mandatory channel is blocked.
  auto frame = tetra::SecurityGateway::buildFrame(
      gw.keyStore(), ul(0, 0, 0, 2), SecurityClass::Class2, KeyType::SCK, 1,
      kPayload);
  result = gw.processFrame(ul(0, 0, 0, 2), frame);
  CHECK(result.verdict == Verdict::RejectDowngrade);

  // 3. A proper Class 3 (GCK) frame passes.
  frame = tetra::SecurityGateway::buildFrame(gw.keyStore(), ul(0, 0, 0, 3),
                                             SecurityClass::Class3,
                                             KeyType::GCK, 3, kPayload);
  result = gw.processFrame(ul(0, 0, 0, 3), frame);
  CHECK(result.verdict == Verdict::Accepted);
  CHECK(result.plaintext == kPayload);

  // 4. Reflection: a frame addressed to a downlink slot is rejected on the
  //    uplink receiver.
  frame = tetra::SecurityGateway::buildFrame(gw.keyStore(), dl(0, 0, 0, 4),
                                             SecurityClass::Class3,
                                             KeyType::GCK, 3, kPayload);
  result = gw.processFrame(dl(0, 0, 0, 4), frame);
  CHECK(result.verdict == Verdict::RejectReflection);

  // 5. Reflection with a forged direction bit: the attacker retransmits the
  //    downlink frame claiming an uplink slot. The MAC binds the slot IV
  //    (including the direction bit), so verification fails.
  result = gw.processFrame(ul(0, 0, 0, 4), frame);
  CHECK(result.verdict == Verdict::RejectBadMac);

  // 6. Hyperframe rollback: after accepting HN=1, an HN=0 frame is blocked.
  frame = tetra::SecurityGateway::buildFrame(gw.keyStore(), ul(1, 0, 0, 1),
                                             SecurityClass::Class3,
                                             KeyType::GCK, 3, kPayload);
  result = gw.processFrame(ul(1, 0, 0, 1), frame);
  CHECK(result.verdict == Verdict::Accepted);
  frame = tetra::SecurityGateway::buildFrame(gw.keyStore(), ul(0, 1, 0, 1),
                                             SecurityClass::Class3,
                                             KeyType::GCK, 3, kPayload);
  result = gw.processFrame(ul(0, 1, 0, 1), frame);
  CHECK(result.verdict == Verdict::RejectRollback);

  // 7. Replay: resubmitting the last accepted slot is blocked.
  frame = tetra::SecurityGateway::buildFrame(gw.keyStore(), ul(1, 0, 0, 1),
                                             SecurityClass::Class3,
                                             KeyType::GCK, 3, kPayload);
  result = gw.processFrame(ul(1, 0, 0, 1), frame);
  CHECK(result.verdict == Verdict::RejectReplay);

  // 8. Revoked key number replay: once GCK #3 is revoked, frames carrying
  //    GCKN=3 are blocked even with a fresh slot.
  CHECK(gw.applyKmmPdu(testutil::makeRevokePdu(KeyType::GCK, 3)));
  frame = tetra::SecurityGateway::buildFrame(gw.keyStore(), ul(1, 0, 0, 2),
                                             SecurityClass::Class3,
                                             KeyType::GCK, 3, kPayload);
  CHECK(frame.empty()); // store no longer seals with a revoked key
  // Attacker crafts the frame while the key was still valid, sends it late.
  tetra::KeyStore attacker_store;
  CHECK(attacker_store.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::CCK, 1, 0, 0, 0, 0x21)));
  CHECK(attacker_store.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::GCK, 3, 0, 0, 0, 0x33)));
  attacker_store.onFrameBoundary(ul(0, 0, 0, 1));
  frame = tetra::SecurityGateway::buildFrame(attacker_store, ul(1, 0, 0, 2),
                                             SecurityClass::Class3,
                                             KeyType::GCK, 3, kPayload);
  result = gw.processFrame(ul(1, 0, 0, 2), frame);
  CHECK(result.verdict == Verdict::RejectRevokedKey);

  // 9. Tampered ciphertext fails integrity verification.
  CHECK(gw.applyKmmPdu(
      testutil::makeProvisionPdu(KeyType::GCK, 4, 0, 0, 0, 0x66)));
  gw.keyStore().onFrameBoundary(ul(1, 0, 0, 3));
  frame = tetra::SecurityGateway::buildFrame(gw.keyStore(), ul(1, 0, 0, 3),
                                             SecurityClass::Class3,
                                             KeyType::GCK, 4, kPayload);
  CHECK(!frame.empty());
  frame.back() ^= 0x01;
  result = gw.processFrame(ul(1, 0, 0, 3), frame);
  CHECK(result.verdict == Verdict::RejectBadMac);

  // 10. Malformed frames are rejected.
  result = gw.processFrame(ul(1, 0, 0, 4), {0xff, 0x00});
  CHECK(result.verdict == Verdict::RejectMalformed);

  // 11. Cleartext is accepted on a channel whose policy permits it.
  tetra::ChannelPolicy open_policy;
  open_policy.minimum_class = SecurityClass::Clear;
  open_policy.allow_cleartext = true;
  tetra::SecurityGateway open_gw(Direction::Uplink, open_policy);
  result = open_gw.processFrame(ul(0, 0, 0, 1), cleartextFrame());
  CHECK(result.verdict == Verdict::Accepted);
  CHECK(result.plaintext == kPayload);

  return testutil::summary("adjudication");
}
