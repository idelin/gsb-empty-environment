#include <cstdint>
#include <exception>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "cv2x/1609dot2.hpp"
#include "cv2x/geography.hpp"
#include "cv2x/oer.hpp"
#include "cv2x/sha256.hpp"
#include "cv2x/verifier.hpp"

#include "test_builder.hpp"

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  "      \
                      << #cond << "\n";                                      \
        }                                                                    \
    } while (false)

template <typename T>
void expectError(const cv2x::Result<T>& result, cv2x::ErrorCode code,
                 const char* what) {
    CHECK(!result.ok());
    if (!result.ok() && result.error.code != code) {
        ++g_failures;
        std::cerr << "FAIL " << what << ": expected "
                  << cv2x::errorCodeName(code) << ", got "
                  << cv2x::errorCodeName(result.error.code) << " ("
                  << result.error.message << ")\n";
    }
}

void dumpFailures(const cv2x::VerificationResult& result, const char* what) {
    std::cerr << "Verification failure for " << what << ":\n";
    for (const auto& f : result.failures) {
        std::cerr << "  " << cv2x::errorCodeName(f.code) << ": " << f.message
                  << "\n";
    }
}

// ---------------------------------------------------------------------------
// Fixture: root -> CA -> leaf
// ---------------------------------------------------------------------------

struct Fixture {
    test::KeyMaterial rootKey;
    test::KeyMaterial caKey;
    test::KeyMaterial leafKey;
    test::CertParams rootParams;
    test::CertParams caParams;
    test::CertParams leafParams;
    cv2x::Bytes rootCert;
    cv2x::Bytes caCert;
    cv2x::Bytes leafCert;
};

cv2x::GeographicRegion circle(std::int32_t lat, std::int32_t lon,
                              std::uint16_t radius) {
    cv2x::GeographicRegion region;
    region.kind = cv2x::GeographicRegion::Kind::Circular;
    region.circular = cv2x::CircularRegion{{lat, lon}, radius};
    return region;
}

Fixture makeFixture(cv2x::Curve curve = cv2x::Curve::NistP256) {
    Fixture f;
    f.rootKey = test::makeKey(curve, 11);
    f.caKey = test::makeKey(curve, 12);
    f.leafKey = test::makeKey(curve, 13);
    const std::size_t sigSize = test::coordSize(curve);

    f.rootParams.selfIssuer = true;
    f.rootParams.key = f.rootKey;
    f.rootParams.crlSeries = 1;
    f.rootParams.validity = test::validity(1000, 60000);
    f.rootParams.region = circle(0, 0, 1000);
    f.rootParams.certIssuePermissions =
        std::vector<cv2x::PsidGroupPermissions>{test::groupAll(2, 0)};
    f.rootParams.signature =
        test::fakeSign(f.rootKey.x, test::expand(cv2x::Bytes{0xAA}, sigSize),
                       sigSize);
    const cv2x::Bytes rootTbs = test::buildTbs(f.rootParams);
    f.rootCert = test::buildCertificateFromTbs(f.rootParams, rootTbs);

    f.caParams.issuer = test::id8Of(f.rootCert);
    f.caParams.key = f.caKey;
    f.caParams.crlSeries = 1;
    f.caParams.validity = test::validity(2000, 50000);
    f.caParams.region = circle(0, 0, 800);
    f.caParams.certIssuePermissions =
        std::vector<cv2x::PsidGroupPermissions>{test::groupAll(1, 0)};
    const cv2x::Bytes caTbs = test::buildTbs(f.caParams);
    f.caParams.signature = test::signTbs(f.rootKey, caTbs, f.rootCert);
    f.caCert = test::buildCertificateFromTbs(f.caParams, caTbs);

    f.leafParams.issuer = test::id8Of(f.caCert);
    f.leafParams.key = f.leafKey;
    f.leafParams.crlSeries = 1;
    f.leafParams.validity = test::validity(3000, 40000);
    f.leafParams.region = circle(0, 0, 500);
    f.leafParams.appPermissions =
        std::vector<cv2x::PsidSsp>{test::psidPerm(0x20, cv2x::Bytes{0xC0})};
    const cv2x::Bytes leafTbs = test::buildTbs(f.leafParams);
    f.leafParams.signature = test::signTbs(f.caKey, leafTbs, f.caCert);
    f.leafCert = test::buildCertificateFromTbs(f.leafParams, leafTbs);
    return f;
}

cv2x::Bytes rebuildLeaf(Fixture& f, const test::CertParams& params) {
    const cv2x::Bytes tbs = test::buildTbs(params);
    test::CertParams signedParams = params;
    signedParams.signature = test::signTbs(f.caKey, tbs, f.caCert);
    return test::buildCertificateFromTbs(signedParams, tbs);
}

cv2x::VerificationOptions optionsAt(std::uint32_t seconds) {
    cv2x::VerificationOptions options;
    options.nowMicroseconds = cv2x::VerificationOptions::nowSeconds(seconds);
    options.messageSsp = cv2x::ServiceSpecificPermissions{
        cv2x::ServiceSpecificPermissions::Kind::Bitmap, {}, cv2x::Bytes{0x40}};
    return options;
}

cv2x::VerificationResult runVerify(const Fixture& f,
                                   const cv2x::Bytes& leafCert,
                                   const cv2x::HeaderInfo& header,
                                   cv2x::VerificationOptions options,
                                   bool embedSigner = false) {
    cv2x::CertificateStore store(cv2x::sha256);
    auto root = cv2x::parseCertificate(f.rootCert);
    auto ca = cv2x::parseCertificate(f.caCert);
    auto leaf = cv2x::parseCertificate(leafCert);
    CHECK(root.ok());
    CHECK(ca.ok());
    CHECK(leaf.ok());
    if (!root.ok() || !ca.ok() || !leaf.ok()) {
        return {};
    }
    CHECK(store.add(*root.value));
    CHECK(store.add(*ca.value));
    CHECK(store.add(*leaf.value));
    CHECK(store.addTrustedRoot(*root.value));
    options.store = &store;

    test::SignedParams sp;
    sp.header = header;
    sp.payload = cv2x::Bytes{0x42, 0x53, 0x4D};
    sp.signerCertificate = leafCert;
    sp.signerKey = f.leafKey;
    sp.curve = f.leafKey.curve;
    sp.embedSignerCertificate = embedSigner;

    cv2x::Verifier verifier(test::makeTestCrypto());
    auto parsed = cv2x::parseIeee1609Dot2Data(
        test::wrapSignedData(test::buildSignedData(sp)));
    CHECK(parsed.ok());
    if (!parsed.ok()) {
        return {};
    }
    auto result = verifier.verify(*parsed.value, options);
    return result;
}

cv2x::HeaderInfo goodHeader(std::uint32_t nowSeconds) {
    return test::makeHeader(0x20,
                            cv2x::VerificationOptions::nowSeconds(nowSeconds),
                            {1000, 2000});
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

void testSha256() {
    const cv2x::Bytes digest = cv2x::sha256(cv2x::Bytes{'a', 'b', 'c'});
    const cv2x::Bytes expected = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    CHECK(digest == expected);
}

void testStrictOerPrimitives() {
    {
        const cv2x::Bytes input{0x80};
        cv2x::OerReader r(input);
        try {
            (void)r.readLength();
            CHECK(false);
        } catch (const cv2x::OerError& e) {
            CHECK(e.code() == cv2x::ErrorCode::NonMinimalLength);
        }
    }
    {
        const cv2x::Bytes input{0x81, 0x05};
        cv2x::OerReader r(input);
        try {
            (void)r.readLength();
            CHECK(false);
        } catch (const cv2x::OerError& e) {
            CHECK(e.code() == cv2x::ErrorCode::NonMinimalLength);
        }
    }
    {
        const cv2x::Bytes input{0x82, 0x00, 0x80};
        cv2x::OerReader r(input);
        try {
            (void)r.readLength();
            CHECK(false);
        } catch (const cv2x::OerError& e) {
            CHECK(e.code() == cv2x::ErrorCode::NonMinimalLength);
        }
    }
    {
        const cv2x::Bytes input{0x82, 0x01};
        cv2x::OerReader r(input);
        try {
            (void)r.readLength();
            CHECK(false);
        } catch (const cv2x::OerError& e) {
            CHECK(e.code() == cv2x::ErrorCode::Truncated);
        }
    }
    {
        const cv2x::Bytes input{0x01, 0x00};
        cv2x::OerReader r(input);
        try {
            (void)r.readVarUint64();
            CHECK(false);
        } catch (const cv2x::OerError& e) {
            CHECK(e.code() == cv2x::ErrorCode::NonMinimalInteger);
        }
    }
    {
        const cv2x::Bytes input{0x09};
        cv2x::OerReader r(input);
        try {
            (void)r.readVarUint64();
            CHECK(false);
        } catch (const cv2x::OerError& e) {
            CHECK(e.code() == cv2x::ErrorCode::IntegerOutOfRange);
        }
    }
    {
        const cv2x::Bytes input{0x01};
        cv2x::OerReader r(input);
        try {
            (void)r.readBoolean();
            CHECK(false);
        } catch (const cv2x::OerError& e) {
            CHECK(e.code() == cv2x::ErrorCode::InvalidBoolean);
        }
    }
    {
        const cv2x::Bytes input{0x00};
        cv2x::OerReader r(input);
        CHECK(r.readVarUint64() == 0);
        CHECK(r.atEnd());
    }
}

void testOpenTypeBoundaries() {
    {
        const cv2x::Bytes input{0x03, 0xAA, 0xBB};
        cv2x::OerReader r(input);
        try {
            (void)r.readOpenType();
            CHECK(false);
        } catch (const cv2x::OerError& e) {
            CHECK(e.code() == cv2x::ErrorCode::Truncated);
        }
    }
    {
        const cv2x::Bytes input{0x02, 0xAA, 0xBB, 0xCC};
        cv2x::OerReader r(input);
        cv2x::OerReader sub = r.readOpenType();
        CHECK(sub.size() == 2);
        CHECK(sub.readU8() == 0xAA);
        CHECK(sub.readU8() == 0xBB);
        sub.finish();
        try {
            r.finish();
            CHECK(false);
        } catch (const cv2x::OerError& e) {
            CHECK(e.code() == cv2x::ErrorCode::TrailingData);
        }
    }
    {
        const cv2x::Bytes input{0x03, 0x01, 0x02, 0x03};
        cv2x::OerReader r(input);
        cv2x::OerReader sub = r.readOpenType();
        CHECK(sub.readU8() == 0x01);
        try {
            sub.finish();
            CHECK(false);
        } catch (const cv2x::OerError& e) {
            CHECK(e.code() == cv2x::ErrorCode::TrailingData);
        }
        r.finish();
    }
}

void testParsedCertificateFields() {
    Fixture f = makeFixture();
    auto cert = cv2x::parseCertificate(f.leafCert);
    CHECK(cert.ok());
    if (!cert.ok()) {
        return;
    }
    CHECK(cert.value->version == 3);
    CHECK(cert.value->type == cv2x::Certificate::Type::Explicit);
    CHECK(cert.value->signature.has_value());
    CHECK(cert.value->toBeSigned.crlSeries == 1);
    CHECK(cert.value->toBeSigned.appPermissions.has_value());
    CHECK(cert.value->toBeSigned.appPermissions->size() == 1);
    CHECK(cert.value->toBeSigned.appPermissions->front().psid == 0x20);
    CHECK(cert.value->toBeSigned.region.has_value());
    CHECK(cert.value->toBeSigned.region->kind ==
          cv2x::GeographicRegion::Kind::Circular);
    CHECK(cert.value->toBeSigned.validityPeriod.start == 3000);
    CHECK(cert.value->toBeSigned.validityPeriod.duration.unit ==
          cv2x::Duration::Unit::Seconds);
    CHECK(cert.value->toBeSigned.validityPeriod.endMicroseconds() ==
          static_cast<std::uint64_t>(43000) * 1000000ULL);
}

void testValidThreeLevelChain() {
    Fixture f = makeFixture();
    cv2x::VerificationOptions options = optionsAt(5000);
    const auto result = runVerify(f, f.leafCert, goodHeader(5000), options);
    CHECK(result.ok);
    CHECK(result.chain.size() == 3);
    CHECK(result.chain[0] == test::id8Of(f.leafCert));
    CHECK(result.chain[1] == test::id8Of(f.caCert));
    CHECK(result.chain[2] == test::id8Of(f.rootCert));
}

void testEmbeddedSignerCertificate() {
    Fixture f = makeFixture();
    cv2x::VerificationOptions options = optionsAt(5000);
    const auto result =
        runVerify(f, f.leafCert, goodHeader(5000), options, true);
    CHECK(result.ok);
    CHECK(result.chain.size() == 3);
}

void testNonMinimalLengthInCertificate() {
    Fixture f = makeFixture();
    f.leafParams.forceNonMinimalAppPermissionsLength = true;
    const cv2x::Bytes leaf = rebuildLeaf(f, f.leafParams);
    auto parsed = cv2x::parseCertificate(leaf);
    expectError(parsed, cv2x::ErrorCode::NonMinimalLength,
                "non-minimal certificate length");
}

void testChildValidityOutsideParent() {
    Fixture f = makeFixture();
    test::CertParams bad = f.leafParams;
    bad.validity = test::validity(3000, 51000); // CA ends at 52000
    const cv2x::Bytes leaf = rebuildLeaf(f, bad);
    const auto result =
        runVerify(f, leaf, goodHeader(5000), optionsAt(5000));
    CHECK(!result.ok);
    CHECK(result.has(cv2x::ErrorCode::ValidityNotContained));
}

void testChildRegionOutsideParent() {
    Fixture f = makeFixture();
    test::CertParams bad = f.leafParams;
    bad.region = circle(0, 0, 900); // CA radius 800
    const cv2x::Bytes leaf = rebuildLeaf(f, bad);
    const auto result =
        runVerify(f, leaf, goodHeader(5000), optionsAt(5000));
    CHECK(!result.ok);
    CHECK(result.has(cv2x::ErrorCode::RegionNotContained));
}

void testPsidIssuanceNotPermitted() {
    Fixture f = makeFixture();
    f.caParams.certIssuePermissions =
        std::vector<cv2x::PsidGroupPermissions>{
            test::groupForPsid(0x10, std::nullopt, 1, 0)};
    const cv2x::Bytes caTbs = test::buildTbs(f.caParams);
    f.caParams.signature = test::signTbs(f.rootKey, caTbs, f.rootCert);
    f.caCert = test::buildCertificateFromTbs(f.caParams, caTbs);
    f.leafParams.issuer = test::id8Of(f.caCert);
    const cv2x::Bytes leaf = rebuildLeaf(f, f.leafParams);
    const auto result =
        runVerify(f, leaf, goodHeader(5000), optionsAt(5000));
    CHECK(!result.ok);
    CHECK(result.has(cv2x::ErrorCode::IssuanceNotPermitted));
}

void testSspIssuanceNotPermitted() {
    Fixture f = makeFixture();
    f.caParams.certIssuePermissions =
        std::vector<cv2x::PsidGroupPermissions>{
            test::groupForPsid(0x20,
                               test::bitmapRange(cv2x::Bytes{0x80},
                                                 cv2x::Bytes{0x80}),
                               1, 0)};
    const cv2x::Bytes caTbs = test::buildTbs(f.caParams);
    f.caParams.signature = test::signTbs(f.rootKey, caTbs, f.rootCert);
    f.caCert = test::buildCertificateFromTbs(f.caParams, caTbs);
    f.leafParams.issuer = test::id8Of(f.caCert);
    f.leafParams.appPermissions =
        std::vector<cv2x::PsidSsp>{test::psidPerm(0x20, cv2x::Bytes{0x40})};
    const cv2x::Bytes leaf = rebuildLeaf(f, f.leafParams);
    const auto result =
        runVerify(f, leaf, goodHeader(5000), optionsAt(5000));
    CHECK(!result.ok);
    CHECK(result.has(cv2x::ErrorCode::IssuanceNotPermitted));
}

void testMessageSspNotGranted() {
    Fixture f = makeFixture();
    cv2x::VerificationOptions options = optionsAt(5000);
    options.messageSsp = cv2x::ServiceSpecificPermissions{
        cv2x::ServiceSpecificPermissions::Kind::Bitmap, {}, cv2x::Bytes{0x01}};
    const auto result =
        runVerify(f, f.leafCert, goodHeader(5000), options);
    CHECK(!result.ok);
    CHECK(result.has(cv2x::ErrorCode::SspNotGranted));
}

void testMessagePsidNotGranted() {
    Fixture f = makeFixture();
    cv2x::HeaderInfo header = goodHeader(5000);
    header.psid = 0x30; // leaf only authorizes 0x20
    const auto result =
        runVerify(f, f.leafCert, header, optionsAt(5000));
    CHECK(!result.ok);
    CHECK(result.has(cv2x::ErrorCode::PermissionNotGranted));
}

void testOpaqueSspAuthorization() {
    Fixture f = makeFixture();
    test::CertParams params = f.leafParams;
    params.appPermissions = std::vector<cv2x::PsidSsp>{
        test::psidOpaque(0x20, cv2x::Bytes{0xDE, 0xAD})};
    const cv2x::Bytes leaf = rebuildLeaf(f, params);

    cv2x::VerificationOptions good = optionsAt(5000);
    good.messageSsp = cv2x::ServiceSpecificPermissions{
        cv2x::ServiceSpecificPermissions::Kind::Opaque,
        cv2x::Bytes{0xDE, 0xAD}, {}};
    const auto accepted = runVerify(f, leaf, goodHeader(5000), good);
    CHECK(accepted.ok);

    cv2x::VerificationOptions bad = good;
    bad.messageSsp = cv2x::ServiceSpecificPermissions{
        cv2x::ServiceSpecificPermissions::Kind::Opaque,
        cv2x::Bytes{0xDE, 0xAF}, {}};
    const auto rejected = runVerify(f, leaf, goodHeader(5000), bad);
    CHECK(!rejected.ok);
    CHECK(rejected.has(cv2x::ErrorCode::SspNotGranted));
}

void testRevocation() {
    Fixture f = makeFixture();
    cv2x::VerificationOptions options = optionsAt(5000);
    cv2x::RevocationList crl;
    crl.revoke(test::id8Of(f.leafCert));
    options.revocation = &crl;
    const auto result =
        runVerify(f, f.leafCert, goodHeader(5000), options);
    CHECK(!result.ok);
    CHECK(result.has(cv2x::ErrorCode::CertificateRevoked));
}

void testGenerationTimeAndLocation() {
    Fixture f = makeFixture();
    {
        cv2x::HeaderInfo bad = goodHeader(5000);
        bad.generationTime = cv2x::VerificationOptions::nowSeconds(2999);
        const auto result =
            runVerify(f, f.leafCert, bad, optionsAt(5000));
        CHECK(!result.ok);
        CHECK(result.has(cv2x::ErrorCode::MessageTimeOutOfRange));
    }
    {
        cv2x::HeaderInfo bad = goodHeader(5000);
        bad.generationLocation = cv2x::ThreeDLocation{{10000000, 0}, 0};
        const auto result =
            runVerify(f, f.leafCert, bad, optionsAt(5000));
        CHECK(!result.ok);
        CHECK(result.has(cv2x::ErrorCode::MessageLocationOutOfRange));
    }
    {
        cv2x::HeaderInfo bad = goodHeader(5000);
        bad.generationTime.reset();
        const auto result =
            runVerify(f, f.leafCert, bad, optionsAt(5000));
        CHECK(!result.ok);
        CHECK(result.has(cv2x::ErrorCode::MessageTimeMissing));
    }
    {
        cv2x::HeaderInfo bad = goodHeader(5000);
        bad.generationLocation.reset();
        const auto result =
            runVerify(f, f.leafCert, bad, optionsAt(5000));
        CHECK(!result.ok);
        CHECK(result.has(cv2x::ErrorCode::MessageLocationMissing));
    }
}

void testChainLengthNotPermitted() {
    Fixture f = makeFixture();
    f.rootParams.certIssuePermissions =
        std::vector<cv2x::PsidGroupPermissions>{test::groupAll(1, 0)};
    const cv2x::Bytes rootTbs = test::buildTbs(f.rootParams);
    f.rootCert = test::buildCertificateFromTbs(f.rootParams, rootTbs);
    f.caParams.issuer = test::id8Of(f.rootCert);
    const cv2x::Bytes caTbs = test::buildTbs(f.caParams);
    f.caParams.signature = test::signTbs(f.rootKey, caTbs, f.rootCert);
    f.caCert = test::buildCertificateFromTbs(f.caParams, caTbs);
    f.leafParams.issuer = test::id8Of(f.caCert);
    f.leafCert = rebuildLeaf(f, f.leafParams);

    const auto result =
        runVerify(f, f.leafCert, goodHeader(5000), optionsAt(5000));
    CHECK(!result.ok);
    CHECK(result.has(cv2x::ErrorCode::ChainLengthNotPermitted));
}

void testP384Chain() {
    Fixture f = makeFixture(cv2x::Curve::NistP384);
    const auto result =
        runVerify(f, f.leafCert, goodHeader(5000), optionsAt(5000));
    CHECK(result.ok);
    CHECK(result.chain.size() == 3);
}

void testImplicitCertificateReconstruction() {
    Fixture f = makeFixture();
    f.leafParams.implicit = true;
    f.leafParams.reconstructionX =
        test::expand(cv2x::sha256(cv2x::Bytes{0x77}), 32);
    const cv2x::Bytes leafTbs = test::buildTbs(f.leafParams);
    const cv2x::Bytes leaf =
        test::buildCertificateFromTbs(f.leafParams, leafTbs);

    cv2x::ImplicitReconstructionInput input;
    input.certificateEncoding = leaf;
    input.certificateHash = cv2x::sha256(leaf);
    input.curve = cv2x::Curve::NistP256;
    input.reconstructionValue.curve = cv2x::Curve::NistP256;
    input.reconstructionValue.form = cv2x::PointForm::XOnly;
    input.reconstructionValue.x = f.leafParams.reconstructionX;
    input.issuerKey.curve = f.caKey.curve;
    input.issuerKey.point = test::pointOf(f.caKey);
    input.issuerId = test::id8Of(f.caCert);
    const cv2x::PublicVerificationKey reconstructed =
        test::reconstructTestKey(input);
    test::KeyMaterial leafKey;
    leafKey.curve = reconstructed.curve;
    leafKey.x = reconstructed.point.x;
    leafKey.y = reconstructed.point.y;

    cv2x::CertificateStore store(cv2x::sha256);
    auto root = cv2x::parseCertificate(f.rootCert);
    auto ca = cv2x::parseCertificate(f.caCert);
    auto leafCert = cv2x::parseCertificate(leaf);
    CHECK(root.ok());
    CHECK(ca.ok());
    CHECK(leafCert.ok());
    if (!leafCert.ok()) {
        std::cerr << "implicit parse: " << leafCert.error.message << "\n";
    }
    CHECK(store.add(*root.value));
    CHECK(store.add(*ca.value));
    CHECK(store.add(*leafCert.value));
    CHECK(store.addTrustedRoot(*root.value));

    test::SignedParams sp;
    sp.header = goodHeader(5000);
    sp.payload = cv2x::Bytes{0x42, 0x53, 0x4D};
    sp.signerCertificate = leaf;
    sp.signerKey = leafKey;
    sp.curve = cv2x::Curve::NistP256;

    cv2x::VerificationOptions options = optionsAt(5000);
    options.store = &store;
    cv2x::Verifier verifier(test::makeTestCrypto());
    auto parsed = cv2x::parseIeee1609Dot2Data(
        test::wrapSignedData(test::buildSignedData(sp)));
    CHECK(parsed.ok());
    const auto result = verifier.verify(*parsed.value, options);
    if (!result.ok) {
        dumpFailures(result, "implicit");
    }
    CHECK(result.ok);
}

void testGeographyEdges() {
    CHECK(cv2x::isValidGeoCoordinate({900000000, 1800000000}));
    CHECK(cv2x::isValidGeoCoordinate({-900000000, -1800000000}));
    CHECK(!cv2x::isValidGeoCoordinate({900000001, 0}));
    CHECK(!cv2x::isValidGeoCoordinate({0, 1800000001}));

    const cv2x::GeographicRegion parent = circle(0, 0, 1000);
    CHECK(parent.containsPoint({0, 0}));
    CHECK(parent.containsPoint({1000, 0}));
    CHECK(!parent.containsPoint({10000000, 0}));
    CHECK(parent.containsRegion(circle(0, 0, 500)).contained);
    CHECK(!parent.containsRegion(circle(0, 0, 1500)).contained);

    cv2x::GeographicRegion rects;
    rects.kind = cv2x::GeographicRegion::Kind::Rectangular;
    rects.rectangles.push_back(
        cv2x::RectangularRegion{{100000000, -100000000},
                                {-100000000, 100000000}});
    CHECK(rects.containsPoint({0, 0}));
    CHECK(!rects.containsPoint({200000000, 0}));
    CHECK(rects.containsRegion(rects).contained);

    cv2x::GeographicRegion outside;
    outside.kind = cv2x::GeographicRegion::Kind::Rectangular;
    outside.rectangles.push_back(
        cv2x::RectangularRegion{{110000000, -110000000},
                                {-90000000, 90000000}});
    CHECK(!rects.containsRegion(outside).contained);
}

void testHashedId8Definition() {
    Fixture f = makeFixture();
    auto cert = cv2x::parseCertificate(f.leafCert);
    CHECK(cert.ok());
    if (!cert.ok()) {
        return;
    }
    auto id = cv2x::computeHashedId8(*cert.value, cv2x::sha256);
    CHECK(id.ok());
    CHECK(*id.value == test::id8Of(f.leafCert));
    CHECK(f.leafParams.issuer == test::id8Of(f.caCert));
}

} // namespace

int main() {
    try {
        testSha256();
        testStrictOerPrimitives();
        testOpenTypeBoundaries();
        testParsedCertificateFields();
        testValidThreeLevelChain();
        testEmbeddedSignerCertificate();
        testNonMinimalLengthInCertificate();
        testChildValidityOutsideParent();
        testChildRegionOutsideParent();
        testPsidIssuanceNotPermitted();
        testSspIssuanceNotPermitted();
        testMessageSspNotGranted();
        testMessagePsidNotGranted();
        testOpaqueSspAuthorization();
        testRevocation();
        testGenerationTimeAndLocation();
        testChainLengthNotPermitted();
        testP384Chain();
        testImplicitCertificateReconstruction();
        testGeographyEdges();
        testHashedId8Definition();
    } catch (const std::exception& e) {
        std::cerr << "unexpected exception: " << e.what() << "\n";
        return 2;
    }

    std::cout << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
