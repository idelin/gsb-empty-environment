#ifndef CV2X_1609DOT2_HPP
#define CV2X_1609DOT2_HPP

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "cv2x/common.hpp"
#include "cv2x/crypto.hpp"
#include "cv2x/geography.hpp"

namespace cv2x {

// ---------------------------------------------------------------------------
// Time and certificate primitives
// ---------------------------------------------------------------------------

struct Duration {
    enum class Unit : std::uint8_t {
        Microseconds = 0,
        Milliseconds = 1,
        Seconds = 2,
        Minutes = 3,
        Hours = 4,
        SixtyHours = 5,
        Years = 6,
    };

    Unit unit = Unit::Seconds;
    std::uint16_t value = 0;

    std::uint64_t microseconds() const noexcept;
};

struct ValidityPeriod {
    std::uint32_t start = 0; // Time32, seconds since 2004-01-01 TAI epoch
    Duration duration;

    std::uint64_t startMicroseconds() const noexcept;
    std::uint64_t endMicroseconds() const noexcept;
};

struct CertificateId {
    enum class Kind {
        LinkageData,
        Name,
        BinaryId,
        None,
    };

    Kind kind = Kind::None;
    std::uint16_t iCert = 0;
    Bytes linkageValue;
    Bytes groupLinkageJValue;
    Bytes groupLinkageValue;
    Bytes name;
    Bytes binaryId;
};

struct ServiceSpecificPermissions {
    enum class Kind {
        Opaque,
        Bitmap,
    };

    Kind kind = Kind::Opaque;
    Bytes opaqueValue;
    Bytes bitmap; // 0..31 bytes, MSB-first bit numbering
};

struct PsidSsp {
    std::uint32_t psid = 0;
    // Absent means the default permissions for this PSID.
    std::optional<ServiceSpecificPermissions> ssp;
};

struct BitmapSspRange {
    Bytes sspValue;   // 1..32 bytes
    Bytes sspBitmask; // 1..32 bytes
};

struct SspRange {
    enum class Kind {
        Opaque,
        All,
        BitmapRange,
    };

    Kind kind = Kind::All;
    std::vector<Bytes> opaqueValues;
    BitmapSspRange bitmapRange;
};

struct PsidSspRange {
    std::uint32_t psid = 0;
    std::optional<SspRange> sspRange;
};

struct SubjectPermissions {
    bool all = false;
    std::vector<PsidSspRange> explicitRanges;
};

struct PsidGroupPermissions {
    SubjectPermissions subjectPermissions;
    std::uint32_t minChainLength = 1;
    std::uint32_t chainLengthRange = 0;
    std::uint8_t eeType = 0x80; // EndEntityType, app = 0x80
};

struct PublicEncryptionKey {
    std::uint8_t symmetricAlgorithmChoice = 0;
    EccPoint publicKey;
};

struct IssuerIdentifier {
    enum class Kind {
        Sha256AndDigest,
        Self,
        Sha384AndDigest,
    };

    Kind kind = Kind::Self;
    HashedId8 sha256Digest;
    HashedId32 sha384Digest;
};

struct VerificationKeyIndicator {
    bool isVerificationKey = true;
    PublicVerificationKey verificationKey;
    EccPoint reconstructionValue;
};

struct ToBeSignedCertificate {
    CertificateId id;
    HashedId3 cracaId;
    std::uint16_t crlSeries = 0;
    ValidityPeriod validityPeriod;
    std::optional<GeographicRegion> region;
    std::optional<std::uint8_t> assuranceLevel;
    std::optional<std::vector<PsidSsp>> appPermissions;
    std::optional<std::vector<PsidGroupPermissions>> certIssuePermissions;
    std::optional<std::vector<PsidGroupPermissions>> certRequestPermissions;
    bool canRequestRollover = false;
    std::optional<PublicEncryptionKey> encryptionKey;
    VerificationKeyIndicator verifyKeyIndicator;
};

struct Signature {
    Curve curve = Curve::NistP256;
    EcdsaSignature ecdsa;
};

struct Certificate {
    enum class Type : std::uint8_t {
        Explicit = 0,
        Implicit = 1,
    };

    std::uint8_t version = 3;
    Type type = Type::Explicit;
    IssuerIdentifier issuer;
    ToBeSignedCertificate toBeSigned;
    std::optional<Signature> signature;

    // Exact OER bytes for the whole CertificateBase, and the TBS sub-slice.
    Bytes encoded;
    Bytes tbsEncoded;
};

// ---------------------------------------------------------------------------
// SignedData structures
// ---------------------------------------------------------------------------

struct Ieee1609Dot2Data;
struct SignedData;

struct HashedData {
    enum class Kind {
        Sha256,
        Sha384,
    };

    Kind kind = Kind::Sha256;
    Bytes hash;
};

struct SignedDataPayload {
    std::optional<std::shared_ptr<const Ieee1609Dot2Data>> data;
    std::optional<HashedData> extDataHash;
};

struct HeaderInfo {
    std::uint32_t psid = 0;
    std::optional<std::uint64_t> generationTime; // Time64, microseconds
    std::optional<std::uint64_t> expiryTime;     // Time64, microseconds
    std::optional<ThreeDLocation> generationLocation;
    std::optional<HashedId3> p2pcdLearningRequest;
    // MissingCrlIdentifier and HeaderInfo encryptionKey are parsed only when
    // their type is unambiguous; unknown extension fields are skipped as open
    // types with strict boundary checks.
    bool hasMissingCrlIdentifier = false;
    bool hasEncryptionKey = false;
};

struct ToBeSignedData {
    SignedDataPayload payload;
    HeaderInfo headerInfo;
};

struct SignerIdentifier {
    enum class Kind {
        Digest,
        Certificate,
        Self,
    };

    Kind kind = Kind::Digest;
    HashedId8 digest;
    std::vector<Certificate> certificates; // when kind == Certificate
};

struct SignedData {
    std::uint8_t hashId = 0; // HashAlgorithm, sha256 == 0
    ToBeSignedData tbsData;
    Bytes tbsEncoded;
    SignerIdentifier signer;
    Signature signature;
};

struct Ieee1609Dot2Data {
    std::uint8_t protocolVersion = 3;
    std::uint8_t contentType = 0;
    Bytes unsecuredData;
    std::shared_ptr<SignedData> signedData;
    Bytes encoded;
};

// ---------------------------------------------------------------------------
// Parsing entry points
// ---------------------------------------------------------------------------

Result<Certificate> parseCertificate(const Bytes& input);
Result<ToBeSignedCertificate> parseToBeSignedCertificate(const Bytes& input);
Result<Ieee1609Dot2Data> parseIeee1609Dot2Data(const Bytes& input);
Result<SignedData> parseSignedData(const Bytes& input);

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

bool sspBitmapContains(const Bytes& allowed, const Bytes& claimed) noexcept;
bool sspAuthorizesMessage(const PsidSsp& entry,
                          const std::optional<ServiceSpecificPermissions>& claim);

} // namespace cv2x

#endif // CV2X_1609DOT2_HPP
