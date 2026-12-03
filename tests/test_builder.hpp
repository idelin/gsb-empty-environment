#ifndef CV2X_TEST_BUILDER_HPP
#define CV2X_TEST_BUILDER_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "cv2x/1609dot2.hpp"
#include "cv2x/oer.hpp"
#include "cv2x/sha256.hpp"

namespace test {

using cv2x::Bytes;
using cv2x::Curve;
using cv2x::EccPoint;
using cv2x::PointForm;
using cv2x::PublicVerificationKey;

inline std::size_t coordSize(Curve curve) {
    return curve == Curve::NistP384 ? 48 : 32;
}

inline Bytes expand(const Bytes& input, std::size_t size) {
    Bytes out;
    Bytes block = cv2x::sha256(input);
    while (out.size() < size) {
        out.insert(out.end(), block.begin(), block.end());
        block = cv2x::sha256(block);
    }
    out.resize(size);
    return out;
}

struct KeyMaterial {
    Curve curve = Curve::NistP256;
    Bytes x;
    Bytes y;
};

inline KeyMaterial makeKey(Curve curve, std::uint8_t seed) {
    KeyMaterial key;
    key.curve = curve;
    const std::size_t n = coordSize(curve);
    key.x = expand(cv2x::sha256(Bytes{seed, 1}), n);
    key.y = expand(cv2x::sha256(Bytes{seed, 2}), n);
    return key;
}

inline EccPoint pointOf(const KeyMaterial& key) {
    EccPoint p;
    p.curve = key.curve;
    p.form = PointForm::Uncompressed;
    p.x = key.x;
    p.y = key.y;
    return p;
}

inline Bytes digestFor(const Bytes& tbs, const Bytes& signerCert) {
    const Bytes a = cv2x::sha256(tbs);
    const Bytes b = cv2x::sha256(signerCert);
    Bytes joined;
    joined.insert(joined.end(), a.begin(), a.end());
    joined.insert(joined.end(), b.begin(), b.end());
    return cv2x::sha256(joined);
}

struct FakeSignature {
    Bytes r;
    Bytes s;
};

inline FakeSignature fakeSign(const Bytes& keyX, const Bytes& digest,
                              std::size_t size) {
    FakeSignature sig;
    sig.r = expand(digest, size);
    Bytes material;
    material.insert(material.end(), keyX.begin(), keyX.end());
    material.insert(material.end(), digest.begin(), digest.end());
    sig.s = expand(cv2x::sha256(material), size);
    return sig;
}

inline void writePoint(cv2x::OerWriter& w, const EccPoint& point,
                       PointForm form) {
    w.u8(static_cast<std::uint8_t>(form));
    switch (form) {
    case PointForm::XOnly:
    case PointForm::CompressedY0:
    case PointForm::CompressedY1:
        w.bytes(point.x);
        break;
    case PointForm::Fill:
        break;
    case PointForm::Uncompressed:
        w.bytes(point.x);
        w.bytes(point.y);
        break;
    }
}

inline void writePublicVerificationKey(cv2x::OerWriter& w,
                                       const PublicVerificationKey& key) {
    if (key.curve == Curve::NistP256) {
        w.u8(0x80); // extensible CHOICE, root alternative 0
    } else {
        w.u8(0x01); // extensible CHOICE, first extension alternative (P384)
    }
    EccPoint point = key.point;
    point.curve = key.curve;
    writePoint(w, point, point.form);
}

inline void writeSignature(cv2x::OerWriter& w, Curve curve,
                           const FakeSignature& signature) {
    if (curve == Curve::NistP256) {
        w.u8(0x80);
    } else {
        w.u8(0x01);
    }
    EccPoint r;
    r.curve = curve;
    r.form = PointForm::XOnly;
    r.x = signature.r;
    writePoint(w, r, PointForm::XOnly);
    w.bytes(signature.s);
}

inline void writeThreeD(cv2x::OerWriter& w, const cv2x::ThreeDLocation& loc) {
    w.s32(loc.position.latitude);
    w.s32(loc.position.longitude);
    const std::int32_t raw = loc.elevation + 4096;
    if (raw < 0 || raw > 65535) {
        throw std::runtime_error("elevation out of range");
    }
    w.u16(static_cast<std::uint16_t>(raw));
}

inline void writeRegion(cv2x::OerWriter& w, const cv2x::GeographicRegion& r) {
    if (r.kind == cv2x::GeographicRegion::Kind::Circular) {
        w.u8(0x80);
        w.s32(r.circular->center.latitude);
        w.s32(r.circular->center.longitude);
        w.u16(r.circular->radius);
        return;
    }
    if (r.kind == cv2x::GeographicRegion::Kind::Rectangular) {
        w.u8(0x81);
        cv2x::OerWriter sub;
        for (const auto& rect : r.rectangles) {
            sub.s32(rect.northWest.latitude);
            sub.s32(rect.northWest.longitude);
            sub.s32(rect.southEast.latitude);
            sub.s32(rect.southEast.longitude);
        }
        w.length(sub.size());
        w.bytes(sub.data());
        return;
    }
    if (r.kind == cv2x::GeographicRegion::Kind::Identified) {
        w.u8(0x83);
        cv2x::OerWriter sub;
        for (const auto& id : r.identified) {
            if (id.kind == cv2x::IdentifiedRegion::Kind::CountryOnly) {
                sub.u8(0x80);
                sub.u16(id.country);
            } else if (id.kind ==
                       cv2x::IdentifiedRegion::Kind::CountryAndRegions) {
                sub.u8(0x81);
                sub.u16(id.country);
                sub.length(id.regions.size());
                for (std::uint8_t region : id.regions) {
                    sub.u8(region);
                }
            } else {
                sub.u8(0x82);
                sub.u16(id.country);
                cv2x::OerWriter entries;
                for (const auto& e : id.regionAndSubregions) {
                    entries.u8(e.region);
                    entries.length(e.subregions.size() * 2);
                    for (std::uint16_t s : e.subregions) {
                        entries.u16(s);
                    }
                }
                sub.length(entries.size());
                sub.bytes(entries.data());
            }
        }
        w.length(sub.size());
        w.bytes(sub.data());
        return;
    }
    throw std::runtime_error("unsupported test region");
}

inline void writeSsp(cv2x::OerWriter& w,
                     const cv2x::ServiceSpecificPermissions& ssp) {
    if (ssp.kind == cv2x::ServiceSpecificPermissions::Kind::Opaque) {
        w.u8(0x80);
        w.octetsVar(ssp.opaqueValue);
    } else {
        w.u8(0x00);
        w.octetsVar(ssp.bitmap);
    }
}

inline void writePsidSsp(cv2x::OerWriter& w, const cv2x::PsidSsp& entry) {
    w.preamble(false, false, {entry.ssp.has_value()});
    w.varUint(entry.psid);
    if (entry.ssp.has_value()) {
        writeSsp(w, *entry.ssp);
    }
}

inline void writeSspRange(cv2x::OerWriter& w,
                          const std::optional<cv2x::SspRange>& range) {
    if (!range.has_value()) {
        throw std::runtime_error("SspRange absent cannot be encoded directly");
    }
    if (range->kind == cv2x::SspRange::Kind::All) {
        w.u8(0x81);
        return;
    }
    if (range->kind == cv2x::SspRange::Kind::Opaque) {
        w.u8(0x80);
        cv2x::OerWriter sub;
        for (const auto& value : range->opaqueValues) {
            sub.octetsVar(value);
        }
        w.length(sub.size());
        w.bytes(sub.data());
        return;
    }
    w.u8(0x00);
    w.octetsVar(range->bitmapRange.sspValue);
    w.octetsVar(range->bitmapRange.sspBitmask);
}

inline void writePsidSspRange(cv2x::OerWriter& w,
                              const cv2x::PsidSspRange& range) {
    w.preamble(false, false, {range.sspRange.has_value()});
    w.varUint(range.psid);
    if (range.sspRange.has_value()) {
        writeSspRange(w, range.sspRange);
    }
}

inline void writeSubjectPermissions(cv2x::OerWriter& w,
                                    const cv2x::SubjectPermissions& subject) {
    if (subject.all) {
        w.u8(0x01);
        return;
    }
    w.u8(0x00);
    cv2x::OerWriter sub;
    for (const auto& range : subject.explicitRanges) {
        writePsidSspRange(sub, range);
    }
    w.length(sub.size());
    w.bytes(sub.data());
}

inline void writeGroup(cv2x::OerWriter& w,
                       const cv2x::PsidGroupPermissions& group) {
    w.preamble(false, false, {true, true, true});
    writeSubjectPermissions(w, group.subjectPermissions);
    w.varUint(group.minChainLength);
    w.varUint(group.chainLengthRange);
    w.u8(group.eeType);
}

inline void writeAppPermissions(cv2x::OerWriter& w,
                                const std::vector<cv2x::PsidSsp>& entries,
                                bool forceNonMinimalLength = false) {
    cv2x::OerWriter sub;
    for (const auto& entry : entries) {
        writePsidSsp(sub, entry);
    }
    if (forceNonMinimalLength && sub.size() < 128) {
        w.u8(0x81);
        w.u8(static_cast<std::uint8_t>(sub.size()));
    } else {
        w.length(sub.size());
    }
    w.bytes(sub.data());
}

inline void writeIssuePermissions(cv2x::OerWriter& w,
                                  const std::vector<cv2x::PsidGroupPermissions>& groups) {
    cv2x::OerWriter sub;
    for (const auto& group : groups) {
        writeGroup(sub, group);
    }
    w.length(sub.size());
    w.bytes(sub.data());
}

struct CertParams {
    bool implicit = false;
    bool selfIssuer = false;
    cv2x::HashedId8 issuer{};
    cv2x::HashedId3 craca{};
    std::uint16_t crlSeries = 1;
    cv2x::ValidityPeriod validity{};
    std::optional<cv2x::GeographicRegion> region;
    std::optional<std::vector<cv2x::PsidSsp>> appPermissions;
    std::optional<std::vector<cv2x::PsidGroupPermissions>> certIssuePermissions;
    KeyMaterial key;
    Bytes reconstructionX;
    FakeSignature signature;
    bool forceNonMinimalAppPermissionsLength = false;
};

inline Bytes buildTbs(const CertParams& params) {
    cv2x::OerWriter w;
    w.u8(0x83); // CertificateId none (extensible CHOICE root alternative 3)
    w.bytes(Bytes(params.craca.bytes.begin(), params.craca.bytes.end()));
    w.u16(params.crlSeries);
    w.u32(params.validity.start);
    w.u8(static_cast<std::uint8_t>(params.validity.duration.unit));
    w.u16(params.validity.duration.value);

    const bool hasRegion = params.region.has_value();
    const bool hasApp = params.appPermissions.has_value();
    const bool hasIssue = params.certIssuePermissions.has_value();
    w.preamble(true, false, {hasRegion, false, hasApp, hasIssue, false, false, false});

    if (hasRegion) {
        writeRegion(w, *params.region);
    }
    if (hasApp) {
        writeAppPermissions(w, *params.appPermissions,
                            params.forceNonMinimalAppPermissionsLength);
    }
    if (hasIssue) {
        writeIssuePermissions(w, *params.certIssuePermissions);
    }

    if (params.implicit) {
        w.u8(0x81); // VerificationKeyIndicator reconstructionValue
        EccPoint recon;
        recon.curve = Curve::NistP256;
        recon.form = PointForm::XOnly;
        recon.x = params.reconstructionX;
        writePoint(w, recon, PointForm::XOnly);
    } else {
        w.u8(0x80); // VerificationKeyIndicator verificationKey
        PublicVerificationKey key;
        key.curve = params.key.curve;
        key.point = pointOf(params.key);
        writePublicVerificationKey(w, key);
    }
    return w.take();
}

inline Bytes buildCertificateFromTbs(const CertParams& params,
                                     const Bytes& tbs) {
    cv2x::OerWriter w;
    if (params.implicit) {
        w.preamble(false, false, {false});
    } else {
        w.preamble(false, false, {true});
    }
    w.u8(3);
    w.u8(params.implicit ? 1 : 0);
    if (params.selfIssuer) {
        w.u8(0x81);
    } else {
        w.u8(0x80);
        w.bytes(Bytes(params.issuer.bytes.begin(), params.issuer.bytes.end()));
    }
    w.bytes(tbs);
    if (!params.implicit) {
        writeSignature(w, params.key.curve, params.signature);
    }
    return w.take();
}

inline cv2x::HashedId8 id8Of(const Bytes& certificate) {
    const Bytes digest = cv2x::sha256(certificate);
    cv2x::HashedId8 id;
    for (std::size_t i = 0; i < 8; ++i) {
        id.bytes[i] = digest[digest.size() - 8 + i];
    }
    return id;
}

inline FakeSignature signTbs(const KeyMaterial& issuerKey,
                             const Bytes& tbs,
                             const Bytes& issuerCertificate) {
    const Bytes digest = digestFor(tbs, issuerCertificate);
    return fakeSign(issuerKey.x, digest, coordSize(issuerKey.curve));
}

inline cv2x::HeaderInfo makeHeader(std::uint32_t psid,
                                   std::uint64_t generationMicros,
                                   const cv2x::GeoCoordinate& location) {
    cv2x::HeaderInfo header;
    header.psid = psid;
    header.generationTime = generationMicros;
    cv2x::ThreeDLocation loc;
    loc.position = location;
    loc.elevation = 0;
    header.generationLocation = loc;
    return header;
}

inline Bytes buildHeaderInfo(const cv2x::HeaderInfo& header) {
    cv2x::OerWriter w;
    w.varUint(header.psid);
    const bool gen = header.generationTime.has_value();
    const bool expiry = header.expiryTime.has_value();
    const bool loc = header.generationLocation.has_value();
    w.preamble(true, false, {gen, expiry, loc, false, false, false});
    if (gen) {
        w.u64(*header.generationTime);
    }
    if (expiry) {
        w.u64(*header.expiryTime);
    }
    if (loc) {
        writeThreeD(w, *header.generationLocation);
    }
    return w.take();
}

inline Bytes buildNestedUnsecuredData(const Bytes& payload) {
    cv2x::OerWriter w;
    w.u8(3);
    w.u8(0x80);
    w.octetsVar(payload);
    return w.take();
}

inline Bytes buildSignedDataTbs(const cv2x::HeaderInfo& header,
                                const Bytes& payload) {
    cv2x::OerWriter w;
    w.preamble(true, false, {true, false});
    w.bytes(buildNestedUnsecuredData(payload));
    w.bytes(buildHeaderInfo(header));
    return w.take();
}

struct SignedParams {
    cv2x::HeaderInfo header;
    Bytes payload;
    Bytes signerCertificate;
    KeyMaterial signerKey;
    bool embedSignerCertificate = false;
    cv2x::Curve curve = cv2x::Curve::NistP256;
};

inline Bytes buildSignedData(const SignedParams& params) {
    const Bytes tbs = buildSignedDataTbs(params.header, params.payload);
    const std::size_t size = coordSize(params.curve);
    const FakeSignature signature =
        fakeSign(params.signerKey.x,
                 digestFor(tbs, params.signerCertificate), size);

    cv2x::OerWriter w;
    w.u8(0); // sha256
    w.bytes(tbs);
    if (params.embedSignerCertificate) {
        w.u8(0x81);
        w.length(params.signerCertificate.size());
        w.bytes(params.signerCertificate);
    } else {
        w.u8(0x80);
        const cv2x::HashedId8 id = id8Of(params.signerCertificate);
        w.bytes(Bytes(id.bytes.begin(), id.bytes.end()));
    }
    writeSignature(w, params.curve, signature);
    return w.take();
}

inline Bytes wrapSignedData(const Bytes& signedData) {
    cv2x::OerWriter w;
    w.u8(3);
    w.u8(0x81);
    w.bytes(signedData);
    return w.take();
}

inline PublicVerificationKey reconstructTestKey(
    const cv2x::ImplicitReconstructionInput& input) {
    Bytes material;
    material.insert(material.end(), input.issuerKey.point.x.begin(),
                    input.issuerKey.point.x.end());
    material.insert(material.end(), input.reconstructionValue.x.begin(),
                    input.reconstructionValue.x.end());
    material.insert(material.end(), input.certificateHash.begin(),
                    input.certificateHash.end());
    KeyMaterial key;
    key.curve = input.curve;
    key.x = expand(cv2x::sha256(material), coordSize(input.curve));
    key.y = expand(cv2x::sha256(key.x), coordSize(input.curve));
    PublicVerificationKey out;
    out.curve = key.curve;
    out.point = pointOf(key);
    return out;
}

inline cv2x::CryptoProvider makeTestCrypto() {
    cv2x::CryptoProvider crypto;
    crypto.sha256 = [](const Bytes& data) { return cv2x::sha256(data); };
    crypto.verifyEcdsa = [](const PublicVerificationKey& key,
                            const Bytes& digest,
                            const cv2x::EcdsaSignature& signature) {
        if (key.curve != signature.curve) {
            return false;
        }
        const std::size_t size = coordSize(key.curve);
        if (signature.r.x.size() != size || signature.s.size() != size ||
            key.point.x.size() != size) {
            return false;
        }
        const FakeSignature expected = fakeSign(key.point.x, digest, size);
        return expected.r == signature.r.x && expected.s == signature.s;
    };
    crypto.reconstructImplicit = [](const cv2x::ImplicitReconstructionInput& in)
        -> std::optional<PublicVerificationKey> {
        return reconstructTestKey(in);
    };
    return crypto;
}

inline cv2x::ValidityPeriod validity(std::uint32_t start,
                                     std::uint16_t seconds) {
    cv2x::ValidityPeriod v;
    v.start = start;
    v.duration.unit = cv2x::Duration::Unit::Seconds;
    v.duration.value = seconds;
    return v;
}

inline cv2x::PsidSsp psidPerm(std::uint32_t psid,
                              std::optional<Bytes> bitmap = std::nullopt) {
    cv2x::PsidSsp entry;
    entry.psid = psid;
    if (bitmap.has_value()) {
        cv2x::ServiceSpecificPermissions ssp;
        ssp.kind = cv2x::ServiceSpecificPermissions::Kind::Bitmap;
        ssp.bitmap = *bitmap;
        entry.ssp = ssp;
    }
    return entry;
}

inline cv2x::PsidSsp psidOpaque(std::uint32_t psid, Bytes value) {
    cv2x::PsidSsp entry;
    entry.psid = psid;
    cv2x::ServiceSpecificPermissions ssp;
    ssp.kind = cv2x::ServiceSpecificPermissions::Kind::Opaque;
    ssp.opaqueValue = std::move(value);
    entry.ssp = ssp;
    return entry;
}

inline cv2x::PsidGroupPermissions groupAll(std::uint32_t min,
                                           std::uint32_t range) {
    cv2x::PsidGroupPermissions group;
    group.subjectPermissions.all = true;
    group.minChainLength = min;
    group.chainLengthRange = range;
    return group;
}

inline cv2x::PsidGroupPermissions groupForPsid(
    std::uint32_t psid, std::optional<cv2x::SspRange> sspRange,
    std::uint32_t min, std::uint32_t range) {
    cv2x::PsidGroupPermissions group;
    group.subjectPermissions.all = false;
    cv2x::PsidSspRange entry;
    entry.psid = psid;
    entry.sspRange = std::move(sspRange);
    group.subjectPermissions.explicitRanges.push_back(entry);
    group.minChainLength = min;
    group.chainLengthRange = range;
    return group;
}

inline cv2x::SspRange bitmapRange(Bytes value, Bytes mask) {
    cv2x::SspRange range;
    range.kind = cv2x::SspRange::Kind::BitmapRange;
    range.bitmapRange.sspValue = std::move(value);
    range.bitmapRange.sspBitmask = std::move(mask);
    return range;
}

} // namespace test

#endif // CV2X_TEST_BUILDER_HPP
