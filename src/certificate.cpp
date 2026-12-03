#include "cv2x/1609dot2.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

#include "internal_parse.hpp"

namespace {

using namespace cv2x;

constexpr std::size_t kP256Octets = 32;
constexpr std::size_t kP384Octets = 48;

std::size_t coordinateOctets(Curve curve) {
    switch (curve) {
    case Curve::NistP256:
    case Curve::BrainpoolP256r1:
        return kP256Octets;
    case Curve::NistP384:
    case Curve::BrainpoolP384r1:
        return kP384Octets;
    }
    return kP256Octets;
}

void checkCoordinate(const GeoCoordinate& c, std::size_t offset) {
    if (!isValidGeoCoordinate(c)) {
        throw OerError(ErrorCode::InvalidValue, offset,
                       "geographic coordinate outside 1609.2 fixed-point range");
    }
}

template <typename T, typename Fn>
Result<T> parseResult(const Bytes& input, Fn fn) {
    try {
        OerReader reader(input);
        T value = fn(reader);
        reader.finish();
        return Result<T>{std::move(value), Diagnostic{}};
    } catch (const OerError& e) {
        return Result<T>{std::nullopt,
                         Diagnostic{e.code(), e.offset(), e.what()}};
    }
}

IdentifiedRegion parseIdentifiedRegion(OerReader& reader) {
    const Choice choice = reader.readChoice(true);
    IdentifiedRegion out;
    if (!choice.extension) {
        switch (choice.index) {
        case 0:
            out.kind = IdentifiedRegion::Kind::CountryOnly;
            out.country = reader.readU16();
            return out;
        case 1: {
            out.kind = IdentifiedRegion::Kind::CountryAndRegions;
            out.country = reader.readU16();
            const std::size_t len = reader.readSizeT();
            OerReader sub = reader.subReader(len);
            while (!sub.atEnd()) {
                out.regions.push_back(sub.readU8());
            }
            return out;
        }
        case 2: {
            out.kind = IdentifiedRegion::Kind::CountryAndSubregions;
            out.country = reader.readU16();
            const std::size_t len = reader.readSizeT();
            OerReader sub = reader.subReader(len);
            while (!sub.atEnd()) {
                RegionAndSubregions entry;
                entry.region = sub.readU8();
                const std::size_t subLen = sub.readSizeT();
                OerReader subSub = sub.subReader(subLen);
                while (!subSub.atEnd()) {
                    entry.subregions.push_back(subSub.readU16());
                }
                out.regionAndSubregions.push_back(std::move(entry));
            }
            return out;
        }
        default:
            throw OerError(ErrorCode::InvalidChoice, reader.position(),
                           "unknown IdentifiedRegion choice");
        }
    }
    throw OerError(ErrorCode::UnsupportedFeature, reader.position(),
                   "unknown IdentifiedRegion extension");
}

PublicVerificationKey parseVerificationKeyChoice(OerReader& reader) {
    const Choice choice = reader.readChoice(true);
    PublicVerificationKey key;
    if (!choice.extension) {
        switch (choice.index) {
        case 0:
            key.curve = Curve::NistP256;
            key.point = internal::parseEccPoint(reader, key.curve);
            return key;
        case 1:
            key.curve = Curve::BrainpoolP256r1;
            key.point = internal::parseEccPoint(reader, key.curve);
            return key;
        default:
            throw OerError(ErrorCode::InvalidChoice, reader.position(),
                           "unknown PublicVerificationKey choice");
        }
    }

    switch (choice.index) {
    case 0:
        key.curve = Curve::BrainpoolP384r1;
        key.point = internal::parseEccPoint(reader, key.curve);
        return key;
    case 1:
        key.curve = Curve::NistP384;
        key.point = internal::parseEccPoint(reader, key.curve);
        return key;
    default:
        throw OerError(ErrorCode::InvalidChoice, reader.position(),
                       "unknown PublicVerificationKey extension");
    }
}

Signature parseSignatureChoice(OerReader& reader) {
    const Choice choice = reader.readChoice(true);
    Signature signature;
    Curve curve = Curve::NistP256;
    if (!choice.extension) {
        switch (choice.index) {
        case 0: curve = Curve::NistP256; break;
        case 1: curve = Curve::BrainpoolP256r1; break;
        default:
            throw OerError(ErrorCode::InvalidChoice, reader.position(),
                           "unknown Signature choice");
        }
    } else {
        switch (choice.index) {
        case 0: curve = Curve::BrainpoolP384r1; break;
        case 1: curve = Curve::NistP384; break;
        default:
            throw OerError(ErrorCode::InvalidChoice, reader.position(),
                           "unknown Signature extension");
        }
    }

    signature.curve = curve;
    signature.ecdsa.curve = curve;
    signature.ecdsa.r = internal::parseEccPoint(reader, curve);
    const std::size_t sLen = coordinateOctets(curve);
    signature.ecdsa.s = reader.readOctets(sLen);
    return signature;
}

} // namespace

namespace cv2x::internal {

Duration parseDuration(OerReader& reader) {
    const Choice choice = reader.readChoice(false);
    if (choice.index > 6) {
        throw OerError(ErrorCode::InvalidChoice, reader.position(),
                       "unknown Duration unit");
    }
    Duration out;
    out.unit = static_cast<Duration::Unit>(choice.index);
    out.value = reader.readU16();
    return out;
}

ValidityPeriod parseValidityPeriod(OerReader& reader) {
    ValidityPeriod out;
    out.start = reader.readU32();
    out.duration = parseDuration(reader);
    return out;
}

GeoCoordinate parseGeoCoordinate(OerReader& reader) {
    const std::size_t offset = reader.position();
    GeoCoordinate out;
    out.latitude = reader.readS32();
    out.longitude = reader.readS32();
    checkCoordinate(out, offset);
    return out;
}

ThreeDLocation parseThreeDLocation(OerReader& reader) {
    ThreeDLocation out;
    const std::size_t offset = reader.position();
    out.position.latitude = reader.readS32();
    out.position.longitude = reader.readS32();
    checkCoordinate(out.position, offset);

    // Elevation is INTEGER(-4096..61439), encoded as an offset 16-bit value.
    const std::uint16_t raw = reader.readU16();
    out.elevation = static_cast<std::int32_t>(raw) - 4096;
    return out;
}

GeographicRegion parseGeographicRegion(OerReader& reader) {
    const Choice choice = reader.readChoice(true);
    if (choice.extension) {
        throw OerError(ErrorCode::UnsupportedFeature, reader.position(),
                       "unknown GeographicRegion extension");
    }

    GeographicRegion region;
    switch (choice.index) {
    case 0: {
        region.kind = GeographicRegion::Kind::Circular;
        CircularRegion circular;
        circular.center = parseGeoCoordinate(reader);
        circular.radius = reader.readU16();
        region.circular = circular;
        return region;
    }
    case 1: {
        region.kind = GeographicRegion::Kind::Rectangular;
        region.rectangles = parseSequenceOf<RectangularRegion>(
            reader, [](OerReader& r) {
                RectangularRegion rect;
                rect.northWest = parseGeoCoordinate(r);
                rect.southEast = parseGeoCoordinate(r);
                if (rect.northWest.latitude < rect.southEast.latitude) {
                    throw OerError(ErrorCode::InvalidValue, r.position(),
                                   "rectangle NW latitude is south of SE");
                }
                return rect;
            });
        return region;
    }
    case 2:
        throw OerError(ErrorCode::UnsupportedFeature, reader.position(),
                       "polygonal regions are not supported");
    case 3: {
        region.kind = GeographicRegion::Kind::Identified;
        region.identified = parseSequenceOf<IdentifiedRegion>(
            reader, [](OerReader& r) { return parseIdentifiedRegion(r); });
        return region;
    }
    default:
        throw OerError(ErrorCode::InvalidChoice, reader.position(),
                       "unknown GeographicRegion choice");
    }
}

EccPoint parseEccPoint(OerReader& reader, Curve curve) {
    EccPoint point;
    point.curve = curve;
    const std::size_t coordinateSize = coordinateOctets(curve);
    const Choice choice = reader.readChoice(false);
    switch (choice.index) {
    case 0:
        point.form = PointForm::XOnly;
        point.x = reader.readOctets(coordinateSize);
        return point;
    case 1:
        point.form = PointForm::Fill;
        return point;
    case 2:
        point.form = PointForm::CompressedY0;
        point.x = reader.readOctets(coordinateSize);
        return point;
    case 3:
        point.form = PointForm::CompressedY1;
        point.x = reader.readOctets(coordinateSize);
        return point;
    case 4:
        point.form = PointForm::Uncompressed;
        point.x = reader.readOctets(coordinateSize);
        point.y = reader.readOctets(coordinateSize);
        return point;
    default:
        throw OerError(ErrorCode::InvalidChoice, reader.position(),
                       "unknown ECC curve point form");
    }
}

PublicVerificationKey parsePublicVerificationKey(OerReader& reader) {
    return parseVerificationKeyChoice(reader);
}

Signature parseSignature(OerReader& reader) {
    return parseSignatureChoice(reader);
}

IssuerIdentifier parseIssuerIdentifier(OerReader& reader) {
    const Choice choice = reader.readChoice(true);
    IssuerIdentifier out;
    if (!choice.extension) {
        switch (choice.index) {
        case 0:
            out.kind = IssuerIdentifier::Kind::Sha256AndDigest;
            for (std::size_t i = 0; i < out.sha256Digest.bytes.size(); ++i) {
                out.sha256Digest.bytes[i] = reader.readU8();
            }
            return out;
        case 1:
            out.kind = IssuerIdentifier::Kind::Self;
            return out;
        case 2:
            out.kind = IssuerIdentifier::Kind::Sha384AndDigest;
            for (std::size_t i = 0; i < out.sha384Digest.bytes.size(); ++i) {
                out.sha384Digest.bytes[i] = reader.readU8();
            }
            return out;
        default:
            throw OerError(ErrorCode::InvalidChoice, reader.position(),
                           "unknown IssuerIdentifier choice");
        }
    }
    throw OerError(ErrorCode::UnsupportedFeature, reader.position(),
                   "unknown IssuerIdentifier extension");
}

CertificateId parseCertificateId(OerReader& reader) {
    const Choice choice = reader.readChoice(true);
    CertificateId out;
    if (!choice.extension) {
        switch (choice.index) {
        case 0: {
            out.kind = CertificateId::Kind::LinkageData;
            Preamble p = reader.readPreamble(false, 1);
            out.iCert = reader.readU16();
            out.linkageValue = reader.readOctets(10);
            if (p.has(0)) {
                out.groupLinkageJValue = reader.readOctets(4);
                out.groupLinkageValue = reader.readOctets(9);
            }
            return out;
        }
        case 1:
            out.kind = CertificateId::Kind::Name;
            out.name = reader.readOctetsVar();
            if (out.name.empty() || out.name.size() > 255) {
                throw OerError(ErrorCode::InvalidValue, reader.position(),
                               "Hostname must be 1..255 octets");
            }
            return out;
        case 2:
            out.kind = CertificateId::Kind::BinaryId;
            out.binaryId = reader.readOctetsVar();
            if (out.binaryId.empty() || out.binaryId.size() > 64) {
                throw OerError(ErrorCode::InvalidValue, reader.position(),
                               "binaryId must be 1..64 octets");
            }
            return out;
        case 3:
            out.kind = CertificateId::Kind::None;
            return out;
        default:
            throw OerError(ErrorCode::InvalidChoice, reader.position(),
                           "unknown CertificateId choice");
        }
    }
    throw OerError(ErrorCode::UnsupportedFeature, reader.position(),
                   "unknown CertificateId extension");
}

ServiceSpecificPermissions parseServiceSpecificPermissions(OerReader& reader) {
    const Choice choice = reader.readChoice(true);
    ServiceSpecificPermissions out;
    if (!choice.extension) {
        if (choice.index != 0) {
            throw OerError(ErrorCode::InvalidChoice, reader.position(),
                           "unknown ServiceSpecificPermissions choice");
        }
        out.kind = ServiceSpecificPermissions::Kind::Opaque;
        out.opaqueValue = reader.readOctetsVar();
        return out;
    }
    if (choice.index != 0) {
        throw OerError(ErrorCode::InvalidChoice, reader.position(),
                       "unknown ServiceSpecificPermissions extension");
    }
    out.kind = ServiceSpecificPermissions::Kind::Bitmap;
    out.bitmap = reader.readOctetsVar();
    if (out.bitmap.size() > 31) {
        throw OerError(ErrorCode::InvalidValue, reader.position(),
                       "BitmapSsp exceeds 31 octets");
    }
    return out;
}

SspRange parseSspRange(OerReader& reader) {
    const Choice choice = reader.readChoice(true);
    SspRange out;
    if (!choice.extension) {
        switch (choice.index) {
        case 0: {
            out.kind = SspRange::Kind::Opaque;
            const std::size_t len = reader.readSizeT();
            OerReader sub = reader.subReader(len);
            while (!sub.atEnd()) {
                out.opaqueValues.push_back(sub.readOctetsVar());
            }
            return out;
        }
        case 1:
            out.kind = SspRange::Kind::All;
            return out;
        default:
            throw OerError(ErrorCode::InvalidChoice, reader.position(),
                           "unknown SspRange choice");
        }
    }
    if (choice.index != 0) {
        throw OerError(ErrorCode::InvalidChoice, reader.position(),
                       "unknown SspRange extension");
    }
    out.kind = SspRange::Kind::BitmapRange;
    out.bitmapRange.sspValue = reader.readOctetsVar();
    out.bitmapRange.sspBitmask = reader.readOctetsVar();
    if (out.bitmapRange.sspValue.empty() ||
        out.bitmapRange.sspValue.size() > 32 ||
        out.bitmapRange.sspBitmask.empty() ||
        out.bitmapRange.sspBitmask.size() > 32) {
        throw OerError(ErrorCode::InvalidValue, reader.position(),
                       "BitmapSspRange members must be 1..32 octets");
    }
    return out;
}

PsidSsp parsePsidSsp(OerReader& reader) {
    PsidSsp out;
    Preamble p = reader.readPreamble(false, 1);
    out.psid = reader.readVarUint32();
    if (p.has(0)) {
        out.ssp = parseServiceSpecificPermissions(reader);
    }
    return out;
}

PsidSspRange parsePsidSspRange(OerReader& reader) {
    PsidSspRange out;
    Preamble p = reader.readPreamble(false, 1);
    out.psid = reader.readVarUint32();
    if (p.has(0)) {
        out.sspRange = parseSspRange(reader);
    }
    return out;
}

SubjectPermissions parseSubjectPermissions(OerReader& reader) {
    const Choice choice = reader.readChoice(false);
    SubjectPermissions out;
    switch (choice.index) {
    case 0:
        out.all = false;
        out.explicitRanges = parseSequenceOf<PsidSspRange>(
            reader, [](OerReader& r) { return parsePsidSspRange(r); });
        return out;
    case 1:
        out.all = true;
        return out;
    default:
        throw OerError(ErrorCode::InvalidChoice, reader.position(),
                       "unknown SubjectPermissions choice");
    }
}

PsidGroupPermissions parsePsidGroupPermissions(OerReader& reader) {
    PsidGroupPermissions out;
    Preamble p = reader.readPreamble(false, 3);
    out.subjectPermissions = parseSubjectPermissions(reader);
    if (p.has(0)) {
        out.minChainLength = reader.readVarUint32();
    }
    if (p.has(1)) {
        out.chainLengthRange = reader.readVarUint32();
    }
    if (p.has(2)) {
        out.eeType = reader.readU8();
    }
    return out;
}

std::vector<PsidGroupPermissions> parsePsidGroupPermissionsList(
    OerReader& reader) {
    return parseSequenceOf<PsidGroupPermissions>(
        reader, [](OerReader& r) { return parsePsidGroupPermissions(r); });
}

VerificationKeyIndicator parseVerificationKeyIndicator(OerReader& reader) {
    const Choice choice = reader.readChoice(true);
    VerificationKeyIndicator out;
    if (!choice.extension) {
        switch (choice.index) {
        case 0:
            out.isVerificationKey = true;
            out.verificationKey = parseVerificationKeyChoice(reader);
            return out;
        case 1:
            out.isVerificationKey = false;
            out.reconstructionValue =
                parseEccPoint(reader, Curve::NistP256);
            return out;
        default:
            throw OerError(ErrorCode::InvalidChoice, reader.position(),
                           "unknown VerificationKeyIndicator choice");
        }
    }
    throw OerError(ErrorCode::UnsupportedFeature, reader.position(),
                   "unknown VerificationKeyIndicator extension");
}

void parseToBeSignedCertificateInto(OerReader& reader,
                                    ToBeSignedCertificate& out) {
    out.id = parseCertificateId(reader);

    for (std::size_t i = 0; i < out.cracaId.bytes.size(); ++i) {
        out.cracaId.bytes[i] = reader.readU8();
    }

    out.crlSeries = reader.readU16();
    out.validityPeriod = parseValidityPeriod(reader);

    Preamble p = reader.readPreamble(true, 7);
    if (p.has(0)) {
        out.region = parseGeographicRegion(reader);
    }
    if (p.has(1)) {
        out.assuranceLevel = reader.readU8();
    }
    if (p.has(2)) {
        out.appPermissions = parseSequenceOf<PsidSsp>(
            reader, [](OerReader& r) { return parsePsidSsp(r); });
    }
    if (p.has(3)) {
        out.certIssuePermissions = parsePsidGroupPermissionsList(reader);
    }
    if (p.has(4)) {
        out.certRequestPermissions = parsePsidGroupPermissionsList(reader);
    }
    if (p.has(5)) {
        out.canRequestRollover = true;
    }
    if (p.has(6)) {
        throw OerError(ErrorCode::UnsupportedFeature, reader.position(),
                       "ToBeSignedCertificate encryptionKey is not supported");
    }

    out.verifyKeyIndicator = parseVerificationKeyIndicator(reader);

    if (p.extensionPresent) {
        skipExtensionFields(reader);
    }
}

Certificate parseCertificateInternal(OerReader& reader) {
    const std::size_t start = reader.position();
    Certificate cert;

    Preamble p = reader.readPreamble(false, 1);
    cert.version = reader.readU8();
    if (cert.version != 3) {
        throw OerError(ErrorCode::BadVersion, reader.position() - 1,
                       "CertificateBase version must be 3");
    }

    const std::uint8_t type = reader.readU8();
    if (type > 1) {
        throw OerError(ErrorCode::BadCertificateType, reader.position() - 1,
                       "unknown CertificateType");
    }
    cert.type = static_cast<Certificate::Type>(type);
    cert.issuer = parseIssuerIdentifier(reader);

    const std::size_t tbsStart = reader.position();
    parseToBeSignedCertificateInto(reader, cert.toBeSigned);
    cert.tbsEncoded = reader.sliceFrom(tbsStart);

    if (p.has(0)) {
        cert.signature = parseSignatureChoice(reader);
    }

    if (cert.type == Certificate::Type::Explicit && !cert.signature.has_value()) {
        throw OerError(ErrorCode::MissingSignature, reader.position(),
                       "explicit certificate has no signature");
    }
    if (cert.type == Certificate::Type::Implicit && cert.signature.has_value()) {
        throw OerError(ErrorCode::UnexpectedSignature, reader.position(),
                       "implicit certificate must not carry a signature");
    }

    if (cert.type == Certificate::Type::Explicit &&
        !cert.toBeSigned.verifyKeyIndicator.isVerificationKey) {
        throw OerError(ErrorCode::InvalidValue, reader.position(),
                       "explicit certificate must carry a verification key");
    }
    if (cert.type == Certificate::Type::Implicit &&
        cert.toBeSigned.verifyKeyIndicator.isVerificationKey) {
        throw OerError(ErrorCode::InvalidValue, reader.position(),
                       "implicit certificate must carry a reconstruction value");
    }

    cert.encoded = reader.sliceFrom(start);
    return cert;
}

} // namespace cv2x::internal

namespace cv2x {

Result<Certificate> parseCertificate(const Bytes& input) {
    return parseResult<Certificate>(input, [](OerReader& reader) {
        Certificate cert = internal::parseCertificateInternal(reader);
        return cert;
    });
}

Result<ToBeSignedCertificate> parseToBeSignedCertificate(const Bytes& input) {
    return parseResult<ToBeSignedCertificate>(input, [](OerReader& reader) {
        ToBeSignedCertificate tbs;
        internal::parseToBeSignedCertificateInto(reader, tbs);
        return tbs;
    });
}

} // namespace cv2x
