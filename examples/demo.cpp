// BPSec engine end-to-end demonstration and attack matrix.
// Builds a nested BIB+HMAC-SHA256 then BCB+AES-128-GCM bundle, verifies it
// with the mandated BCB-first/BIB-second order, and confirms every required
// attack is blocked with a precise error code.

#include "bpsec/asb.h"
#include "bpsec/bundle.h"
#include "bpsec/bytes.h"
#include "bpsec/eid.h"
#include "bpsec/engine.h"
#include "bpsec/policy.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace bpsec;

namespace {

int g_failures = 0;

const EID kSource = EID::ipn(2, 1);

Bytes bytesText(const char* text) {
  return Bytes(reinterpret_cast<const std::uint8_t*>(text),
               reinterpret_cast<const std::uint8_t*>(text) + std::strlen(text));
}

PrimaryBlock primary() {
  PrimaryBlock pb;
  pb.destination = EID::ipn(1, 2);
  pb.source = kSource;
  pb.reportTo = EID::none();
  pb.creationSequence = 40;
  pb.lifetimeMs = 1'000'000;
  return pb;
}

std::shared_ptr<StaticKeyProvider> keys() {
  auto provider = std::make_shared<StaticKeyProvider>();
  provider->putKey(kCtxBibHmacSha256, kSource,
                   hexDecode("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"));
  provider->putKey(kCtxBcbAesGcm, kSource, hexDecode("112233445566778899aabbccddeeff00"));
  return provider;
}

SecurityPolicy policy() {
  SecurityPolicy p;
  p.requireBib(kSource, {1});
  p.requireBcb(kSource, {1});
  return p;
}

ProtectOutcome buildNested() {
  BpsecEngine engine(keys(), policy());
  ProtectOptions options;
  options.bcbIv = hexDecode("0102030405060708090a0b0c");
  return engine.protectNested(primary(),
                              ByteView(bytesText("DTN relay demo: nested BIB + BCB payload")),
                              kSource,
                              ByteView(hexDecode("000102030405060708090a0b0c0d0e0f"
                                                 "101112131415161718191a1b1c1d1e1f")),
                              ByteView(hexDecode("112233445566778899aabbccddeeff00")), options);
}

BpsecErrorCode codeOf(const VerifyReport& report) {
  return report.issues.empty() ? BpsecErrorCode::Ok : report.issues.front().code;
}

void expectBlocked(const std::string& name, const Bytes& wire, BpsecErrorCode expected) {
  BpsecEngine engine(keys(), policy());
  VerifyReport report = engine.verify(ByteView(wire));
  BpsecErrorCode actual = codeOf(report);
  bool passed = !report.ok && actual == expected;
  std::cout << (passed ? "  [BLOCKED] " : "  [MISSED]  ") << name << " -> "
            << errorCodeName(actual);
  if (!passed) {
    std::cout << " (expected " << errorCodeName(expected) << ")";
    ++g_failures;
  }
  std::cout << "\n";
}

Bytes stripType(const Bytes& wire, std::uint64_t type) {
  Bundle bundle = parseBundle(ByteView(wire));
  bundle.blocks.erase(
      std::remove_if(bundle.blocks.begin(), bundle.blocks.end(),
                     [type](const Block& block) { return block.type == type; }),
      bundle.blocks.end());
  return encodeBundle(bundle);
}

Block* findSecurityBlock(Bundle& bundle, std::uint64_t type) {
  for (Block& block : bundle.blocks)
    if (block.type == type) return &block;
  return nullptr;
}

}  // namespace

int main() {
  std::cout << "=== BPSec C++17 engine demo (RFC 9172/9173, no external libs) ===\n";

  ProtectOutcome good = buildNested();
  if (!good.ok) {
    std::cout << "FATAL: nested protection failed: " << good.issue.message << "\n";
    return 1;
  }
  std::cout << "Built nested bundle: " << good.bundle.size() << " bytes, BIB tag "
            << good.bibTag.size() << "B, BCB tag " << good.bcbTag.size() << "B\n";

  BpsecEngine verifier(keys(), policy());
  VerifyReport okReport = verifier.verify(ByteView(good.bundle));
  for (const std::string& line : okReport.trace) std::cout << "  " << line << "\n";
  if (!okReport.ok) {
    std::cout << "FATAL: valid nested bundle rejected: "
              << (okReport.issues.empty() ? "unknown" : okReport.issues.front().message)
              << "\n";
    return 1;
  }
  std::cout << "Happy path: nested BCB decrypt/auth then BIB verify succeeded.\n\n";

  std::cout << "Attack matrix:\n";

  {
    Bundle tampered = parseBundle(ByteView(good.bundle));
    tampered.findBlock(1)->data[0] ^= 0x01;
    expectBlocked("ciphertext tampering", encodeBundle(tampered),
                  BpsecErrorCode::BcbAuthenticationFailed);
  }
  expectBlocked("BIB stripped by relay", stripType(good.bundle, kBlockTypeBib),
                BpsecErrorCode::MissingRequiredSecurityBlock);
  expectBlocked("BCB stripped by relay", stripType(good.bundle, kBlockTypeBcb),
                BpsecErrorCode::MissingRequiredSecurityBlock);

  {
    SecurityPolicy dupPolicy;
    dupPolicy.requireBib(kSource, {1});
    BpsecEngine engine(keys(), dupPolicy);
    Bundle bundle;
    bundle.primary = primary();
    Block payload;
    payload.type = kBlockTypePayload;
    payload.number = 1;
    payload.data = bytesText("duplicate BIB target test payload");
    bundle.blocks.push_back(payload);
    engine.addBib(bundle, 2, 0, {1}, kScopeAll, kSource,
                  ByteView(hexDecode("000102030405060708090a0b0c0d0e0f"
                                     "101112131415161718191a1b1c1d1e1f")));
    engine.addBib(bundle, 4, 0, {1}, kScopeAll, kSource,
                  ByteView(hexDecode("000102030405060708090a0b0c0d0e0f"
                                     "101112131415161718191a1b1c1d1e1f")));
    VerifyReport report = engine.verify(ByteView(encodeBundle(bundle)));
    bool passed = !report.ok && codeOf(report) == BpsecErrorCode::DuplicateSecurityTarget;
    std::cout << (passed ? "  [BLOCKED] " : "  [MISSED]  ")
              << "duplicate same-type target -> " << errorCodeName(codeOf(report)) << "\n";
    if (!passed) ++g_failures;
  }

  {
    Bundle mutated = parseBundle(ByteView(good.bundle));
    Block* bib = findSecurityBlock(mutated, kBlockTypeBib);
    Asb asb = parseAsb(ByteView(bib->data));
    asb.targets = {3};
    bib->data = asb.encode();
    expectBlocked("target block number substitution", encodeBundle(mutated),
                  BpsecErrorCode::TargetSubstitution);
  }

  Bytes nonCanonical = hexDecode("881807");
  nonCanonical.resize(24, 0x00);  // reach the non-minimal integer header
  expectBlocked("non-canonical CBOR integer", nonCanonical,
                BpsecErrorCode::NonCanonicalInteger);

  {
    Bundle forged = parseBundle(ByteView(good.bundle));
    Block* bib = findSecurityBlock(forged, kBlockTypeBib);
    Asb asb = parseAsb(ByteView(bib->data));
    asb.source = EID::ipn(9, 9);
    bib->data = asb.encode();
    expectBlocked("cross-EID source forgery", encodeBundle(forged),
                  BpsecErrorCode::SecuritySourceMismatch);
  }

  std::cout << "\n";
  if (g_failures == 0) {
    std::cout << "DEMO RESULT: all happy-path and attack checks passed.\n";
    return 0;
  }
  std::cout << "DEMO RESULT: " << g_failures << " check(s) failed.\n";
  return 1;
}
