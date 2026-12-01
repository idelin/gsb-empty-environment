#include "ech_verify/ech_verify.h"
#include "test_framework.h"
#include "wire_builder.h"

#include <cstring>
#include <random>

using namespace ech_verify;
using namespace wb;

namespace {

constexpr std::uint16_t kExtSupportedVersions = 0x002b;
constexpr std::uint16_t kExtEch = 0xfe0d;
constexpr std::uint16_t kExtOuterRefs = 0xfd00;

// Mock HPKE decryptor. By default it echoes a pre-loaded plaintext and
// records the request so tests can assert AAD/info handling.
struct MockDecryptor {
  Bytes plaintext;
  bool succeed = true;
  bool called = false;
  HpkeDecryptRequest last_request{};
  Bytes saved_info;
  Bytes saved_aad;

  static bool callback(void* ctx, const HpkeDecryptRequest& req,
                       Bytes* out) {
    auto* self = static_cast<MockDecryptor*>(ctx);
    self->called = true;
    self->saved_info.assign(req.info.data, req.info.data + req.info.size);
    self->saved_aad.assign(req.aad.data, req.aad.data + req.aad.size);
    self->last_request = req;
    self->last_request.info =
        ByteView(self->saved_info.data(), self->saved_info.size());
    self->last_request.aad =
        ByteView(self->saved_aad.data(), self->saved_aad.size());
    if (!self->succeed) return false;
    *out = self->plaintext;
    return true;
  }
};

Bytes makeConfigList() {
  return echConfigList({echConfig(
      7, 0x0020, {{0x0001, 0x0001}, {0x0001, 0x0003}}, "public.example",
      64)});
}

// Build an outer ClientHello record whose ECH extension carries `payload`.
Bytes makeOuterRecord(const Bytes& payload,
                      const std::string& sni_host = "public.example",
                      OuterEchParams ech_params = {}) {
  ech_params.payload = payload;
  std::vector<Bytes> exts;
  exts.push_back(sni(sni_host));
  exts.push_back(supportedVersions({0x0304}));
  exts.push_back(outerEch(ech_params));
  Bytes body = clientHelloBody(0x0303, Bytes{}, exts);
  return recordForClientHello(body);
}

// Build a well-formed inner ClientHello (without padding) and return its
// body. ech_extra inserts extra extensions at a chosen position.
Bytes makeInnerBody(const std::vector<Bytes>& extra_exts = {},
                    const std::vector<std::uint16_t>* outer_refs = nullptr,
                    std::uint16_t legacy_version = 0x0303,
                    const Bytes& session_id = {}) {
  std::vector<Bytes> exts;
  exts.push_back(sni("secret.example"));
  exts.push_back(supportedVersions({0x0304}));
  if (outer_refs != nullptr) {
    exts.push_back(outerExtensionsRefs(*outer_refs));
  }
  for (const Bytes& e : extra_exts) exts.push_back(e);
  exts.push_back(innerEch());
  return clientHelloBody(legacy_version, session_id, exts);
}

VerifyOptions optionsFor(MockDecryptor* m) {
  VerifyOptions o;
  o.decrypt_fn = &MockDecryptor::callback;
  o.decrypt_context = m;
  return o;
}

const Extension* findExt(const std::vector<Extension>& exts,
                         std::uint16_t type) {
  for (const Extension& e : exts) {
    if (e.type == type) return &e;
  }
  return nullptr;
}

}  // namespace

// ---- Config list parsing --------------------------------------------------

TEST("config list: valid parse exposes fields") {
  std::vector<EchConfig> cfgs;
  EchStatus st = parseEchConfigList(makeConfigList(), false, &cfgs);
  CHECK_EQ(st, EchStatus::kOk);
  CHECK_EQ(cfgs.size(), static_cast<std::size_t>(1));
  CHECK_EQ(cfgs[0].config_id, 7);
  CHECK_EQ(cfgs[0].kem_id, 0x0020);
  CHECK_EQ(cfgs[0].maximum_name_length, 64);
  CHECK(cfgs[0].public_name == "public.example");
  CHECK_EQ(cfgs[0].cipher_suites.size(), static_cast<std::size_t>(2));
  CHECK(cfgs[0].raw_key_config.size >= 4);
}

TEST("config list: trailing garbage rejected") {
  Bytes bad = makeConfigList();
  bad.push_back(0x00);
  std::vector<EchConfig> cfgs;
  CHECK_EQ(parseEchConfigList(bad, false, &cfgs),
           EchStatus::kTrailingGarbage);
}

TEST("config list: wrong version rejected") {
  Bytes cfg = echConfig(7, 0x0020, {{0x0001, 0x0003}}, "public.example");
  cfg[0] = 0xfe;  // version lives at offset 0 of each config -> 0xfe0e
  cfg[1] = 0x0e;
  std::vector<EchConfig> cfgs;
  CHECK_EQ(parseEchConfigList(echConfigList({cfg}), false, &cfgs),
           EchStatus::kBadConfigVersion);
}

TEST("config list: unknown HPKE id rejected by whitelist") {
  Bytes cfg = echConfig(7, 0x0020, {{0x0001, 0x0009}}, "public.example");
  std::vector<EchConfig> cfgs;
  CHECK_EQ(parseEchConfigList(echConfigList({cfg}), false, &cfgs),
           EchStatus::kUnsupportedAead);
  CHECK_EQ(parseEchConfigList(echConfigList({cfg}), true, &cfgs),
           EchStatus::kOk);
}

TEST("config list: invalid public name rejected") {
  Bytes cfg = echConfig(7, 0x0020, {{0x0001, 0x0003}}, "-bad..name");
  std::vector<EchConfig> cfgs;
  CHECK_EQ(parseEchConfigList(echConfigList({cfg}), false, &cfgs),
           EchStatus::kBadPublicName);
}

TEST("config list: truncated input rejected") {
  Bytes cfg = makeConfigList();
  cfg.pop_back();
  std::vector<EchConfig> cfgs;
  CHECK(parseEchConfigList(cfg, false, &cfgs) != EchStatus::kOk);
}

// ---- Happy path -----------------------------------------------------------

TEST("verify: compliant ECH reconstruction succeeds") {
  Bytes inner = makeInnerBody();
  MockDecryptor dec;
  dec.plaintext = inner;
  Bytes record = makeOuterRecord(Bytes{0x20, 0x21});
  VerifyResult r = verifyEch(makeConfigList(), record, optionsFor(&dec));
  CHECK(r.ok());
  CHECK(dec.called);

  // Inner session id is inherited from the (empty) outer one.
  CHECK_EQ(r.inner.legacy_session_id.size, static_cast<std::size_t>(0));
  // Inner ECH and supported versions survive.
  CHECK(findExt(r.inner.extensions, kExtEch) != nullptr);
  CHECK(findExt(r.inner.extensions, kExtSupportedVersions) != nullptr);
  // Reconstructed bytes re-serialize to a valid ClientHello.
  ParsedClientHello reparsed;
  CHECK_EQ(parseClientHello(
               ByteView(r.reconstructed_inner.data(),
                        r.reconstructed_inner.size()),
               false, &reparsed),
           EchStatus::kOk);
}

TEST("verify: AAD is outer handshake message and info is tls ech zero") {
  Bytes inner = makeInnerBody();
  MockDecryptor dec;
  dec.plaintext = inner;
  Bytes record = makeOuterRecord(Bytes{0x20});
  VerifyResult r = verifyEch(makeConfigList(), record, optionsFor(&dec));
  CHECK(r.ok());

  // info = "tls ech" + 0
  Bytes expected_info;
  static constexpr char kLabel[] = {'t', 'l', 's', ' ', 'e', 'c', 'h'};
  expected_info.insert(expected_info.end(), kLabel, kLabel + 7);
  expected_info.push_back(0x00);
  CHECK_EQ(dec.last_request.info.size, expected_info.size());
  CHECK(std::memcmp(dec.last_request.info.data, expected_info.data(),
                    expected_info.size()) == 0);

  // AAD begins with handshake type 1 and a 3-byte length.
  CHECK(dec.last_request.aad.size >= 4);
  CHECK_EQ(dec.last_request.aad.data[0], 1);
  std::uint32_t len =
      (static_cast<std::uint32_t>(dec.last_request.aad.data[1]) << 16) |
      (static_cast<std::uint32_t>(dec.last_request.aad.data[2]) << 8) |
      static_cast<std::uint32_t>(dec.last_request.aad.data[3]);
  CHECK_EQ(len, dec.last_request.aad.size - 4);
}

TEST("verify: outer session id is inherited by inner") {
  Bytes inner = makeInnerBody();
  MockDecryptor dec;
  dec.plaintext = inner;
  OuterEchParams p;
  std::vector<Bytes> exts{sni("public.example"),
                          supportedVersions({0x0304}), outerEch(p)};
  Bytes outer_body =
      clientHelloBody(0x0303, Bytes{0x0a, 0x0b, 0x0c}, exts);
  Bytes record = recordForClientHello(outer_body);
  VerifyResult r = verifyEch(makeConfigList(), record, optionsFor(&dec));
  CHECK(r.ok());
  CHECK_EQ(r.inner.legacy_session_id.size, static_cast<std::size_t>(3));
}

TEST("verify: HPKE decrypt failure propagates") {
  MockDecryptor dec;
  dec.succeed = false;
  Bytes record = makeOuterRecord(Bytes{0x20});
  VerifyResult r = verifyEch(makeConfigList(), record, optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kHpkeDecryptFailed);
}

// ---- Padding side channel -------------------------------------------------

TEST("verify: non-zero padding byte rejected") {
  Bytes inner = makeInnerBody();
  inner.push_back(0x01);  // a single non-zero trailing byte
  MockDecryptor dec;
  dec.plaintext = inner;
  Bytes record = makeOuterRecord(Bytes{0x20});
  VerifyResult r = verifyEch(makeConfigList(), record, optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kBadPadding);
}

TEST("verify: all-zero padding accepted") {
  Bytes inner = makeInnerBody();
  inner.insert(inner.end(), 16, 0x00);
  MockDecryptor dec;
  dec.plaintext = inner;
  Bytes record = makeOuterRecord(Bytes{0x20});
  VerifyResult r = verifyEch(makeConfigList(), record, optionsFor(&dec));
  CHECK(r.ok());
}

// ---- SNI downgrade --------------------------------------------------------

TEST("verify: outer SNI mismatch with public_name rejected") {
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();
  Bytes record = makeOuterRecord(Bytes{0x20}, "attacker.example");
  VerifyResult r = verifyEch(makeConfigList(), record, optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kOuterSniMismatch);
}

TEST("verify: outer SNI match is case-insensitive") {
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();
  Bytes record = makeOuterRecord(Bytes{0x20}, "PUBLIC.Example");
  VerifyResult r = verifyEch(makeConfigList(), record, optionsFor(&dec));
  CHECK(r.ok());
}

TEST("verify: missing outer SNI rejected") {
  OuterEchParams p;
  std::vector<Bytes> exts{supportedVersions({0x0304}), outerEch(p)};
  Bytes body = clientHelloBody(0x0303, Bytes{}, exts);
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();
  VerifyResult r =
      verifyEch(makeConfigList(), recordForClientHello(body),
                optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kOuterSniMissing);
}

// ---- ech_outer_extensions reconstruction ----------------------------------

namespace {

// Outer record carrying two shareable extensions (GREASE-like dummy +
// padding) in a fixed order plus SNI/ECH.
Bytes makeOuterWithBorrowable(const Bytes& payload) {
  OuterEchParams p;
  p.payload = payload;
  Bytes dummy = extension(0x0010, Bytes{0xaa, 0xbb});  // supported_groups-ish
  std::vector<Bytes> exts{sni("public.example"),
                          supportedVersions({0x0304}),
                          dummy,
                          padding(8),
                          outerEch(p)};
  return recordForClientHello(clientHelloBody(0x0303, Bytes{}, exts));
}

}  // namespace

TEST("verify: ordered outer extension refs expand correctly") {
  std::vector<std::uint16_t> refs{0x0010, 0x0015};
  Bytes inner = makeInnerBody({}, &refs);
  MockDecryptor dec;
  dec.plaintext = inner;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterWithBorrowable(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK(r.ok());
  CHECK(findExt(r.inner.extensions, 0x0010) != nullptr);
  CHECK(findExt(r.inner.extensions, 0x0015) != nullptr);
  // The carrier extension must be removed.
  CHECK(findExt(r.inner.extensions, kExtOuterRefs) == nullptr);
}

TEST("verify: out-of-order outer refs rejected") {
  std::vector<std::uint16_t> refs{0x0015, 0x0010};  // reversed
  Bytes inner = makeInnerBody({}, &refs);
  MockDecryptor dec;
  dec.plaintext = inner;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterWithBorrowable(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kOuterExtensionOrder);
}

TEST("verify: duplicate outer refs rejected") {
  std::vector<std::uint16_t> refs{0x0010, 0x0010};
  Bytes inner = makeInnerBody({}, &refs);
  MockDecryptor dec;
  dec.plaintext = inner;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterWithBorrowable(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kOuterExtensionDuplicate);
}

TEST("verify: reference to ECH itself is forbidden") {
  std::vector<std::uint16_t> refs{kExtEch};
  Bytes inner = makeInnerBody({}, &refs);
  MockDecryptor dec;
  dec.plaintext = inner;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterWithBorrowable(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kOuterExtensionForbidden);
}

TEST("verify: self-reference to outer_extensions forbidden") {
  std::vector<std::uint16_t> refs{kExtOuterRefs};
  Bytes inner = makeInnerBody({}, &refs);
  MockDecryptor dec;
  dec.plaintext = inner;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterWithBorrowable(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kOuterExtensionForbidden);
}

TEST("verify: reference to absent outer extension rejected") {
  std::vector<std::uint16_t> refs{0x9999};
  Bytes inner = makeInnerBody({}, &refs);
  MockDecryptor dec;
  dec.plaintext = inner;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterWithBorrowable(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kOuterExtensionUnknown);
}

TEST("verify: borrowed extension duplicating inner type rejected") {
  // Inner already has supported_versions(0x002b); borrowing the outer one
  // must produce a duplicate-type error.
  std::vector<std::uint16_t> refs{kExtSupportedVersions};
  Bytes inner = makeInnerBody({}, &refs);
  MockDecryptor dec;
  dec.plaintext = inner;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterWithBorrowable(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kInnerDuplicateExtension);
}

TEST("verify: ech_outer_extensions over 255 entries rejected") {
  std::vector<std::uint16_t> refs(256, 0x0010);
  Bytes inner = makeInnerBody({}, &refs);
  MockDecryptor dec;
  dec.plaintext = inner;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterWithBorrowable(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kBadExtensions);
}

// ---- TLS downgrade --------------------------------------------------------

TEST("verify: inner TLS 1.2 in supported_versions rejected") {
  std::vector<Bytes> extra;
  // Override the default supported_versions by constructing manually: build
  // inner without the helper's SV then add a downgraded one.
  std::vector<Bytes> exts{sni("secret.example"),
                          supportedVersions({0x0304, 0x0303}),
                          innerEch()};
  Bytes body = clientHelloBody(0x0303, Bytes{}, exts);
  MockDecryptor dec;
  dec.plaintext = body;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterRecord(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kTlsDowngrade);
}

TEST("verify: inner missing supported_versions rejected") {
  std::vector<Bytes> exts{sni("secret.example"), innerEch()};
  Bytes body = clientHelloBody(0x0303, Bytes{}, exts);
  MockDecryptor dec;
  dec.plaintext = body;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterRecord(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kTlsDowngrade);
}

// ---- legacy_session_id confusion ------------------------------------------

TEST("verify: non-empty inner legacy_session_id rejected") {
  Bytes body = makeInnerBody({}, nullptr, 0x0303, Bytes{0x01, 0x02});
  MockDecryptor dec;
  dec.plaintext = body;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterRecord(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kInnerSessionIdNotEmpty);
}

TEST("verify: inner wrong legacy_version rejected") {
  Bytes body = makeInnerBody({}, nullptr, 0x0302);
  MockDecryptor dec;
  dec.plaintext = body;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterRecord(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kInnerLegacyVersion);
}

// ---- Inner ECH invariant --------------------------------------------------

TEST("verify: inner missing ECH extension rejected") {
  std::vector<Bytes> exts{sni("secret.example"),
                          supportedVersions({0x0304})};
  Bytes body = clientHelloBody(0x0303, Bytes{}, exts);
  MockDecryptor dec;
  dec.plaintext = body;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterRecord(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kInnerEchMissing);
}

TEST("verify: non-empty inner ECH extension rejected") {
  Bytes bad_inner_ech = extension(kExtEch, Bytes{0x01, 0x02});
  std::vector<Bytes> exts{sni("secret.example"),
                          supportedVersions({0x0304}), bad_inner_ech};
  Bytes body = clientHelloBody(0x0303, Bytes{}, exts);
  MockDecryptor dec;
  dec.plaintext = body;
  VerifyResult r = verifyEch(makeConfigList(),
                             makeOuterRecord(Bytes{0x20}),
                             optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kInnerEchNotEmpty);
}

// ---- Outer ECH framing / record hardening ---------------------------------

TEST("verify: outer ECH marked as inner message rejected") {
  OuterEchParams p;
  p.message_type = 1;  // inner ECH is illegal in the outer ClientHello
  std::vector<Bytes> exts{sni("public.example"),
                          supportedVersions({0x0304}), outerEch(p)};
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();
  VerifyResult r = verifyEch(
      makeConfigList(),
      recordForClientHello(clientHelloBody(0x0303, Bytes{}, exts)),
      optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kEchMessageType);
}

TEST("verify: unknown config_id rejected") {
  OuterEchParams p;
  p.config_id = 99;
  std::vector<Bytes> exts{sni("public.example"),
                          supportedVersions({0x0304}), outerEch(p)};
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();
  VerifyResult r = verifyEch(
      makeConfigList(),
      recordForClientHello(clientHelloBody(0x0303, Bytes{}, exts)),
      optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kNoMatchingConfigId);
}

TEST("verify: unsupported offered cipher suite rejected") {
  OuterEchParams p;
  p.suites = {{0x0001, 0x0002}};  // AES-256-GCM not in this config
  std::vector<Bytes> exts{sni("public.example"),
                          supportedVersions({0x0304}), outerEch(p)};
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();
  VerifyResult r = verifyEch(
      makeConfigList(),
      recordForClientHello(clientHelloBody(0x0303, Bytes{}, exts)),
      optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kEchBadCipherSuite);
}

TEST("verify: KEM id mismatch rejected") {
  OuterEchParams p;
  p.kem_id = 0x0010;  // P-256, config only has X25519 (0x0020)
  std::vector<Bytes> exts{sni("public.example"),
                          supportedVersions({0x0304}), outerEch(p)};
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();
  VerifyResult r = verifyEch(
      makeConfigList(),
      recordForClientHello(clientHelloBody(0x0303, Bytes{}, exts)),
      optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kEchBadCipherSuite);
}

TEST("verify: outer without ECH extension rejected") {
  std::vector<Bytes> exts{sni("public.example"),
                          supportedVersions({0x0304})};
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();
  VerifyResult r = verifyEch(
      makeConfigList(),
      recordForClientHello(clientHelloBody(0x0303, Bytes{}, exts)),
      optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kEchExtensionMissing);
}

TEST("verify: malformed TLS record rejected") {
  Bytes record = makeOuterRecord(Bytes{0x20});
  record[0] = 23;  // application_data instead of handshake
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();
  VerifyResult r =
      verifyEch(makeConfigList(), record, optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kBadRecord);
}

TEST("verify: truncated record rejected") {
  Bytes record = makeOuterRecord(Bytes{0x20});
  record.resize(6);
  MockDecryptor dec;
 dec.plaintext = makeInnerBody();
  VerifyResult r =
      verifyEch(makeConfigList(), record, optionsFor(&dec));
  CHECK(r.status == EchStatus::kTruncated ||
        r.status == EchStatus::kBadRecord ||
        r.status == EchStatus::kBadHandshake);
}

TEST("parse: non-ClientHello handshake rejected") {
  Bytes body = clientHelloBody(0x0303, Bytes{}, {});
  Bytes rec = tlsRecord(handshake(2, body));  // server_hello
  ByteView out;
  CHECK_EQ(parseTlsRecordClientHello(rec, &out, nullptr),
           EchStatus::kNotClientHello);
}

TEST("verify: empty enc field rejected") {
  OuterEchParams p;
  p.enc = {};
  std::vector<Bytes> exts{sni("public.example"),
                          supportedVersions({0x0304}), outerEch(p)};
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();
  VerifyResult r = verifyEch(
      makeConfigList(),
      recordForClientHello(clientHelloBody(0x0303, Bytes{}, exts)),
      optionsFor(&dec));
  CHECK_EQ(r.status, EchStatus::kEchBadEnc);
}

TEST("verify: multiple ECH extensions rejected") {
  OuterEchParams p;
  std::vector<Bytes> exts{sni("public.example"),
                          supportedVersions({0x0304}), outerEch(p),
                          outerEch(p)};
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();
  VerifyResult r = verifyEch(
      makeConfigList(),
      recordForClientHello(clientHelloBody(0x0303, Bytes{}, exts)),
      optionsFor(&dec));
  CHECK(r.status == EchStatus::kEchExtensionMultiple ||
        r.status == EchStatus::kDuplicateExtension);
}

// ---- Fuzz: random and mutated input must never crash ----------------------

TEST("fuzz: garbage inputs are rejected without crashing") {
  std::mt19937 rng(12345);
  std::uniform_int_distribution<int> byte_dist(0, 255);
  std::uniform_int_distribution<int> len_dist(0, 200);
  MockDecryptor dec;
  dec.plaintext = makeInnerBody();

  for (int iter = 0; iter < 2000; ++iter) {
    Bytes garbage(static_cast<std::size_t>(len_dist(rng)));
    for (std::uint8_t& b : garbage)
      b = static_cast<std::uint8_t>(byte_dist(rng));
    (void)verifyEch(ByteView(garbage.data(), garbage.size()),
                    ByteView(garbage.data(), garbage.size()),
                    optionsFor(&dec));

    // Mutate a well-formed outer record in place.
    Bytes record = makeOuterRecord(Bytes{0x20});
    if (!record.empty()) {
      int n = 1 + (rng() % 3);
      for (int k = 0; k < n; ++k) {
        std::size_t idx = rng() % record.size();
        record[idx] = static_cast<std::uint8_t>(byte_dist(rng));
      }
    }
    (void)verifyEch(makeConfigList(), record, optionsFor(&dec));
  }
}

int main() { return tf::run_all(); }
