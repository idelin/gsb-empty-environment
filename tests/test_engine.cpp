#include "bpsec/asb.h"
#include "bpsec/bundle.h"
#include "bpsec/bytes.h"
#include "bpsec/eid.h"
#include "bpsec/engine.h"
#include "bpsec/policy.h"
#include "test_framework.hpp"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace bpsec;

namespace bpsec {

std::ostream& operator<<(std::ostream& out, BpsecErrorCode code) {
  return out << errorCodeName(code);
}

}  // namespace bpsec

namespace {

const EID kSource = EID::ipn(2, 1);
const EID kDestination = EID::ipn(1, 2);

Bytes hmacKey() {
  return hexDecode("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
}
Bytes aesKey() { return hexDecode("112233445566778899aabbccddeeff00"); }
Bytes gcmIv() { return hexDecode("0102030405060708090a0b0c"); }
Bytes payloadBytes() {
  const char* text = "Deep-space DTN payload: nested BIB+BCB BPSec engine 2026-12-05";
  return Bytes(reinterpret_cast<const std::uint8_t*>(text),
               reinterpret_cast<const std::uint8_t*>(text) + std::strlen(text));
}

PrimaryBlock makePrimary() {
  PrimaryBlock primary;
  primary.version = 7;
  primary.processingFlags = 0;
  primary.crcType = 0;
  primary.destination = kDestination;
  primary.source = kSource;
  primary.reportTo = EID::none();
  primary.creationTime = 0;
  primary.creationSequence = 40;
  primary.lifetimeMs = 1'000'000;
  return primary;
}

std::shared_ptr<StaticKeyProvider> makeKeys() {
  auto keys = std::make_shared<StaticKeyProvider>();
  keys->putKey(kCtxBibHmacSha256, kSource, hmacKey());
  keys->putKey(kCtxBcbAesGcm, kSource, aesKey());
  return keys;
}

SecurityPolicy nestedPolicy() {
  SecurityPolicy policy;
  policy.requireBib(kSource, {1});
  policy.requireBcb(kSource, {1});
  return policy;
}

ProtectOutcome protectNestedBundle(const SecurityPolicy& policy = nestedPolicy()) {
  BpsecEngine engine(makeKeys(), policy);
  ProtectOptions options;
  options.bcbIv = gcmIv();
  return engine.protectNested(makePrimary(), ByteView(payloadBytes()), kSource,
                              ByteView(hmacKey()), ByteView(aesKey()), options);
}

BpsecErrorCode firstCode(const VerifyReport& report) {
  return report.issues.empty() ? BpsecErrorCode::Ok : report.issues.front().code;
}

std::size_t traceIndex(const VerifyReport& report, const std::string& needle) {
  for (std::size_t i = 0; i < report.trace.size(); ++i)
    if (report.trace[i].find(needle) != std::string::npos) return i;
  return std::string::npos;
}

void printTrace(const VerifyReport& report) {
  for (const std::string& line : report.trace) std::cout << "      trace: " << line << "\n";
  for (const BpsecIssue& issue : report.issues)
    std::cout << "      issue: " << errorCodeName(issue.code) << " " << issue.message << "\n";
}

}  // namespace

TEST_CASE(nested_bcb_bib_full_encrypt_decrypt_verify) {
  ProtectOutcome protectedBundle = protectNestedBundle();
  CHECK(protectedBundle.ok);
  if (!protectedBundle.ok) {
    CHECK_EQ(protectedBundle.issue.code, BpsecErrorCode::Ok);
    return;
  }
  CHECK_EQ(protectedBundle.bibTag.size(), 32u);
  CHECK_EQ(protectedBundle.bcbTag.size(), 16u);
  CHECK(!constantTimeEqual(protectedBundle.bibTag, Bytes(32, 0)));

  Bundle onWire = parseBundle(ByteView(protectedBundle.bundle));
  CHECK_EQ(onWire.blocks.size(), 3u);
  const Block* payload = onWire.findBlock(1);
  CHECK(payload != nullptr);
  CHECK(payload->data != payloadBytes());  // payload block carries GCM ciphertext
  const Block* bib = onWire.findBlock(2);
  const Block* bcb = onWire.findBlock(3);
  CHECK(bib != nullptr && bib->type == kBlockTypeBib);
  CHECK(bcb != nullptr && bcb->type == kBlockTypeBcb);
  Asb bibAsb = parseAsb(ByteView(bib->data));
  CHECK_EQ(bibAsb.contextId, kCtxBibHmacSha256);
  CHECK_EQ(bibAsb.tagResult(), protectedBundle.bibTag);

  BpsecEngine engine(makeKeys(), nestedPolicy());
  VerifyReport report = engine.verify(ByteView(protectedBundle.bundle));
  printTrace(report);
  CHECK(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::Ok);
  CHECK_EQ(report.bcbBlocksDecrypted, std::vector<std::uint64_t>{3});
  CHECK_EQ(report.bibBlocksVerified, std::vector<std::uint64_t>{2});

  std::size_t bcbStep = traceIndex(report, "decrypted and authenticated target block #1");
  std::size_t bibStep = traceIndex(report, "BIB block #2 HMAC-SHA256 verified");
  CHECK(bcbStep != std::string::npos);
  CHECK(bibStep != std::string::npos);
  CHECK(bcbStep < bibStep);  // mandated BCB-before-BIB ordering
}

TEST_CASE(wrong_keys_are_rejected) {
  ProtectOutcome protectedBundle = protectNestedBundle();
  CHECK(protectedBundle.ok);

  auto wrongHmacKeys = std::make_shared<StaticKeyProvider>();
  wrongHmacKeys->putKey(kCtxBibHmacSha256, kSource, Bytes(32, 0x77));
  wrongHmacKeys->putKey(kCtxBcbAesGcm, kSource, aesKey());
  BpsecEngine wrongHmac(wrongHmacKeys, nestedPolicy());
  VerifyReport r1 = wrongHmac.verify(ByteView(protectedBundle.bundle));
  CHECK_FALSE(r1.ok);
  CHECK_EQ(firstCode(r1), BpsecErrorCode::BibVerifyFailed);
  CHECK_EQ(r1.bcbBlocksDecrypted, std::vector<std::uint64_t>{3});

  auto wrongAesKeys = std::make_shared<StaticKeyProvider>();
  wrongAesKeys->putKey(kCtxBibHmacSha256, kSource, hmacKey());
  wrongAesKeys->putKey(kCtxBcbAesGcm, kSource, Bytes(16, 0x88));
  BpsecEngine wrongAes(wrongAesKeys, nestedPolicy());
  VerifyReport r2 = wrongAes.verify(ByteView(protectedBundle.bundle));
  CHECK_FALSE(r2.ok);
  CHECK_EQ(firstCode(r2), BpsecErrorCode::BcbAuthenticationFailed);
  CHECK(r2.bibBlocksVerified.empty());
}

TEST_CASE(bcb_tamper_blocks_bib_phase) {
  ProtectOutcome protectedBundle = protectNestedBundle();
  Bundle mutated = parseBundle(ByteView(protectedBundle.bundle));
  Block* payload = mutated.findBlock(1);
  CHECK(payload != nullptr);
  payload->data[0] ^= 0x01;  // flip one ciphertext byte
  Bytes wire = encodeBundle(mutated);

  BpsecEngine engine(makeKeys(), nestedPolicy());
  VerifyReport report = engine.verify(ByteView(wire));
  CHECK_FALSE(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::BcbAuthenticationFailed);
  CHECK(report.bcbBlocksDecrypted.empty());
  CHECK(report.bibBlocksVerified.empty());
  CHECK(traceIndex(report, "BIB block #2 HMAC-SHA256 verified") == std::string::npos);
}

TEST_CASE(stripped_bib_block_is_blocked) {
  ProtectOutcome protectedBundle = protectNestedBundle();
  Bundle stripped = parseBundle(ByteView(protectedBundle.bundle));
  stripped.blocks.erase(
      std::remove_if(stripped.blocks.begin(), stripped.blocks.end(),
                     [](const Block& block) { return block.type == kBlockTypeBib; }),
      stripped.blocks.end());
  Bytes wire = encodeBundle(stripped);

  BpsecEngine engine(makeKeys(), nestedPolicy());
  VerifyReport report = engine.verify(ByteView(wire));
  CHECK_FALSE(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::MissingRequiredSecurityBlock);
}

TEST_CASE(stripped_bcb_block_is_blocked) {
  ProtectOutcome protectedBundle = protectNestedBundle();
  Bundle stripped = parseBundle(ByteView(protectedBundle.bundle));
  stripped.blocks.erase(
      std::remove_if(stripped.blocks.begin(), stripped.blocks.end(),
                     [](const Block& block) { return block.type == kBlockTypeBcb; }),
      stripped.blocks.end());
  Bytes wire = encodeBundle(stripped);

  BpsecEngine engine(makeKeys(), nestedPolicy());
  VerifyReport report = engine.verify(ByteView(wire));
  CHECK_FALSE(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::MissingRequiredSecurityBlock);
}

TEST_CASE(duplicate_same_type_target_across_blocks_is_blocked) {
  SecurityPolicy policy;
  policy.requireBib(kSource, {1});
  BpsecEngine engine(makeKeys(), policy);

  Bundle bundle;
  bundle.primary = makePrimary();
  Block payload;
  payload.type = kBlockTypePayload;
  payload.number = 1;
  payload.data = payloadBytes();
  bundle.blocks.push_back(payload);

  engine.addBib(bundle, 2, 0, {1}, kScopeAll, kSource, ByteView(hmacKey()));
  engine.addBib(bundle, 4, 0, {1}, kScopeAll, kSource, ByteView(hmacKey()));
  Bytes wire = encodeBundle(bundle);

  VerifyReport report = engine.verify(ByteView(wire));
  CHECK_FALSE(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::DuplicateSecurityTarget);
}

TEST_CASE(duplicate_target_inside_one_asb_is_blocked) {
  SecurityPolicy policy;
  policy.requireBib(kSource, {1});
  BpsecEngine engine(makeKeys(), policy);

  Bundle bundle;
  bundle.primary = makePrimary();
  Block payload;
  payload.type = kBlockTypePayload;
  payload.number = 1;
  payload.data = payloadBytes();
  bundle.blocks.push_back(payload);

  engine.addBib(bundle, 2, 0, {1, 1}, kScopeAll, kSource, ByteView(hmacKey()));
  Bytes wire = encodeBundle(bundle);

  VerifyReport report = engine.verify(ByteView(wire));
  CHECK_FALSE(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::DuplicateSecurityTarget);
}

TEST_CASE(target_number_substitution_in_asb_is_blocked) {
  ProtectOutcome protectedBundle = protectNestedBundle();

  // Swap the BIB target reference from payload #1 to the BCB block #3.
  Bundle mutated = parseBundle(ByteView(protectedBundle.bundle));
  Block* bib = nullptr;
  for (Block& block : mutated.blocks)
    if (block.type == kBlockTypeBib) bib = &block;
  CHECK(bib != nullptr);
  Asb asb = parseAsb(ByteView(bib->data));
  asb.targets = {3};
  bib->data = asb.encode();
  Bytes wire = encodeBundle(mutated);

  BpsecEngine engine(makeKeys(), nestedPolicy());
  VerifyReport report = engine.verify(ByteView(wire));
  printTrace(report);
  CHECK_FALSE(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::TargetSubstitution);

  // Pointing at a nonexistent block number is caught as a missing target.
  Bundle mutated2 = parseBundle(ByteView(protectedBundle.bundle));
  Block* bib2 = nullptr;
  for (Block& block : mutated2.blocks)
    if (block.type == kBlockTypeBib) bib2 = &block;
  Asb asb2 = parseAsb(ByteView(bib2->data));
  asb2.targets = {99};
  bib2->data = asb2.encode();
  VerifyReport report2 = engine.verify(ByteView(encodeBundle(mutated2)));
  CHECK_FALSE(report2.ok);
  CHECK_EQ(firstCode(report2), BpsecErrorCode::TargetBlockNotFound);
}

TEST_CASE(target_block_header_number_swap_is_blocked) {
  ProtectOutcome protectedBundle = protectNestedBundle();
  Bundle mutated = parseBundle(ByteView(protectedBundle.bundle));
  Block* payload = mutated.findBlock(1);
  CHECK(payload != nullptr);
  payload->number = 7;  // rewrite the payload block number in its header
  Bytes wire = encodeBundle(mutated);

  BpsecEngine engine(makeKeys(), nestedPolicy());
  VerifyReport report = engine.verify(ByteView(wire));
  CHECK_FALSE(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::TargetBlockNotFound);
}

TEST_CASE(non_canonical_cbor_bundle_is_blocked_by_engine) {
  BpsecEngine engine(makeKeys(), nestedPolicy());
  Bytes bad = hexDecode("881807");
  bad.resize(24, 0x00);
  VerifyReport report = engine.verify(ByteView(bad));
  CHECK_FALSE(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::NonCanonicalInteger);
}

TEST_CASE(cross_eid_source_forgery_is_blocked) {
  ProtectOutcome protectedBundle = protectNestedBundle();
  Bundle forged = parseBundle(ByteView(protectedBundle.bundle));
  Block* bib = nullptr;
  for (Block& block : forged.blocks)
    if (block.type == kBlockTypeBib) bib = &block;
  CHECK(bib != nullptr);
  Asb asb = parseAsb(ByteView(bib->data));
  asb.source = EID::ipn(9, 9);  // relay claims a different security source
  bib->data = asb.encode();
  Bytes wire = encodeBundle(forged);

  BpsecEngine engine(makeKeys(), nestedPolicy());
  VerifyReport report = engine.verify(ByteView(wire));
  printTrace(report);
  CHECK_FALSE(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::SecuritySourceMismatch);
}

TEST_CASE(nested_bcb_wrapping_bib_block_round_trip) {
  // Deeper nesting: BIB signs the payload; BCB encrypts the BIB's own ASB so
  // the BIB cannot even be parsed until BCB decryption succeeds.
  SecurityPolicy policy;
  policy.requireBib(kSource, {1});
  policy.requireBcb(kSource, {2});
  auto keys = makeKeys();
  BpsecEngine engine(keys, policy);

  Bundle bundle;
  bundle.primary = makePrimary();
  Block payload;
  payload.type = kBlockTypePayload;
  payload.number = 1;
  payload.data = payloadBytes();
  bundle.blocks.push_back(payload);

  engine.addBib(bundle, 2, 0, {1}, kScopeAll, kSource, ByteView(hmacKey()));
  engine.addBcb(bundle, 3, 0, {2}, kScopeAll, kSource, ByteView(aesKey()),
                ByteView(gcmIv()));
  Bytes wire = encodeBundle(bundle);

  Bundle onWire = parseBundle(ByteView(wire));
  const Block* wrappedBib = onWire.findBlock(2);
  CHECK(wrappedBib != nullptr);
  CHECK_THROWS(parseAsb(ByteView(wrappedBib->data)), CborError);  // ciphertext

  VerifyReport report = engine.verify(ByteView(wire));
  printTrace(report);
  CHECK(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::Ok);
  CHECK_EQ(report.bcbBlocksDecrypted, std::vector<std::uint64_t>{3});
  CHECK_EQ(report.bibBlocksVerified, std::vector<std::uint64_t>{2});

  // Tampering with the wrapped BIB ciphertext must fail at BCB, never BIB.
  Bundle tampered = parseBundle(ByteView(wire));
  Block* target = tampered.findBlock(2);
  target->data[5] ^= 0x01;
  VerifyReport tamperReport = engine.verify(ByteView(encodeBundle(tampered)));
  CHECK_FALSE(tamperReport.ok);
  CHECK_EQ(firstCode(tamperReport), BpsecErrorCode::BcbAuthenticationFailed);
  CHECK(tamperReport.bibBlocksVerified.empty());
}

TEST_CASE(unsupported_security_context_is_rejected) {
  SecurityPolicy policy;
  policy.enforceKnownContexts = true;
  BpsecEngine engine(makeKeys(), policy);

  Bundle bundle;
  bundle.primary = makePrimary();
  Block payload;
  payload.type = kBlockTypePayload;
  payload.number = 1;
  payload.data = payloadBytes();
  bundle.blocks.push_back(payload);

  Asb bogus;
  bogus.targets = {1};
  bogus.contextId = 99;
  bogus.flags = kAsbFlagContextParametersPresent;
  bogus.source = kSource;
  bogus.parameters.push_back({1, CborValue::makeUInt(0)});
  Block bogusBib;
  bogusBib.type = kBlockTypeBib;
  bogusBib.number = 2;
  bogusBib.data = bogus.encode();
  bundle.blocks.push_back(bogusBib);

  VerifyReport report = engine.verify(ByteView(encodeBundle(bundle)));
  CHECK_FALSE(report.ok);
  CHECK_EQ(firstCode(report), BpsecErrorCode::UnsupportedContext);
}
