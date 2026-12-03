#ifndef CV2X_INTERNAL_PARSE_HPP
#define CV2X_INTERNAL_PARSE_HPP

#include <cstddef>
#include <vector>

#include "cv2x/1609dot2.hpp"
#include "cv2x/oer.hpp"

namespace cv2x::internal {

[[noreturn]] inline void unsupported(const char* what, std::size_t offset) {
    throw OerError(ErrorCode::UnsupportedFeature, offset, what);
}

template <typename T, typename ParseFn>
std::vector<T> parseSequenceOf(OerReader& reader, ParseFn parseOne) {
    const std::size_t length = reader.readSizeT();
    OerReader sub = reader.subReader(length);
    std::vector<T> out;
    while (!sub.atEnd()) {
        const std::size_t before = sub.position();
        out.push_back(parseOne(sub));
        if (sub.position() == before) {
            throw OerError(ErrorCode::InvalidValue, sub.position(),
                           "zero-length SEQUENCE OF element");
        }
    }
    return out;
}

// Extension additions are OER open types: each carried value is length
// delimited and must consume exactly the declared octets.  Unknown additions
// are skipped only after that boundary check succeeds.
inline void skipExtensionFields(OerReader& reader) {
    bool more = true;
    while (more) {
        Preamble p = reader.readExtensionPreamble(7);
        for (std::size_t i = 0; i < 7; ++i) {
            if (p.hasExtension(i)) {
                OerReader sub = reader.readOpenType();
                sub.finish();
            }
        }
        more = p.moreExtensions();
    }
}

Duration parseDuration(OerReader& reader);
ValidityPeriod parseValidityPeriod(OerReader& reader);
GeoCoordinate parseGeoCoordinate(OerReader& reader);
ThreeDLocation parseThreeDLocation(OerReader& reader);
GeographicRegion parseGeographicRegion(OerReader& reader);

EccPoint parseEccPoint(OerReader& reader, Curve curve);
PublicVerificationKey parsePublicVerificationKey(OerReader& reader);
Signature parseSignature(OerReader& reader);

IssuerIdentifier parseIssuerIdentifier(OerReader& reader);
CertificateId parseCertificateId(OerReader& reader);
ServiceSpecificPermissions parseServiceSpecificPermissions(OerReader& reader);
SspRange parseSspRange(OerReader& reader);
PsidSsp parsePsidSsp(OerReader& reader);
PsidSspRange parsePsidSspRange(OerReader& reader);
SubjectPermissions parseSubjectPermissions(OerReader& reader);
PsidGroupPermissions parsePsidGroupPermissions(OerReader& reader);
std::vector<PsidGroupPermissions> parsePsidGroupPermissionsList(OerReader& reader);
VerificationKeyIndicator parseVerificationKeyIndicator(OerReader& reader);

void parseToBeSignedCertificateInto(OerReader& reader,
                                    ToBeSignedCertificate& out);

// Parses a CertificateBase from the current stream position.  The caller owns
// the surrounding boundary.  `encoded` is populated with exactly the bytes
// consumed for this certificate.
Certificate parseCertificateInternal(OerReader& reader);

} // namespace cv2x::internal

#endif // CV2X_INTERNAL_PARSE_HPP
