#ifndef CMP_CMP_HPP
#define CMP_CMP_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace cmp {

using ByteBuffer = std::vector<std::uint8_t>;

enum class ErrorCode {
    Ok = 0,

    InvalidDer,
    InvalidMessageEncoding,
    UnsupportedProtocolVersion,
    InvalidHeader,
    InvalidGeneralName,
    InvalidBody,
    InvalidAlgorithmIdentifier,
    UnsupportedProtectionAlgorithm,
    InvalidProtectionParameters,
    MissingProtection,
    MissingProtectionAlgorithm,
    MissingProtectionVerifier,
    WeakDigestAlgorithm,
    UnknownDigestAlgorithm,
    InvalidIterationCount,
    IterationCountBelowPolicy,
    ProtectionVerificationFailed,

    SenderIdentityMismatch,
    RecipientIdentityMismatch,
    MissingMessageTime,
    InvalidMessageTime,
    MessageTimeOutsideWindow,
    MissingTransactionId,
    TransactionIdMismatch,
    MissingSenderNonce,
    RecipNonceMismatch,
    OutboundRecipNonceMismatch,
    ImplicitConfirmForbidden,
    InvalidImplicitConfirm,

    InvalidSessionState,
    UnexpectedMessageType,
    MissingCertificateConfirmation,
    CertificateNotIssued,
    CertReqIdMismatch,
    CertHashMismatch,
    UnsupportedCertificateHashAlgorithm,
    InvalidCertificateConfirmation,
};

struct Error {
    ErrorCode code = ErrorCode::Ok;
    std::string detail;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
};

const char* errorCodeName(ErrorCode code) noexcept;

enum class ProtocolVersion {
    Cmp2000 = 2,
    Cmp2021 = 3,
};

enum class MessageType {
    InitialRequest,
    InitialResponse,
    CertificateRequest,
    CertificateResponse,
    KeyUpdateRequest,
    KeyUpdateResponse,
    CertificateConfirm,
    PkiConfirm,
    Other,
};

const char* messageTypeName(MessageType type) noexcept;

enum class GeneralNameType {
    OtherName = 0,
    Rfc822Name = 1,
    DnsName = 2,
    X400Address = 3,
    DirectoryName = 4,
    EdiPartyName = 5,
    UniformResourceIdentifier = 6,
    IpAddress = 7,
    RegisteredId = 8,
};

struct GeneralName {
    GeneralNameType type = GeneralNameType::OtherName;
    std::string value;
    ByteBuffer valueDer;
    ByteBuffer encoded;

    static GeneralName rfc822(std::string value);
    static GeneralName dns(std::string value);
    static GeneralName uri(std::string value);
    static GeneralName ip(ByteBuffer value);
    static GeneralName directory(ByteBuffer nameDer);
    static GeneralName registeredId(std::string oid);

    bool operator==(const GeneralName& other) const noexcept;
    bool operator!=(const GeneralName& other) const noexcept { return !(*this == other); }

    std::string describe() const;
};

enum class HashAlgorithm {
    Unknown,
    Md5,
    Sha1,
    Sha224,
    Sha256,
    Sha384,
    Sha512,
    Sha3_224,
    Sha3_256,
    Sha3_384,
    Sha3_512,
};

std::optional<HashAlgorithm> hashAlgorithmFromOid(const std::string& oid);
const char* hashAlgorithmOid(HashAlgorithm algorithm) noexcept;
const char* hashAlgorithmName(HashAlgorithm algorithm) noexcept;
std::size_t hashOutputSize(HashAlgorithm algorithm) noexcept;

// SHA-1 and SHA-2 are implemented locally so certificate confirmation does not
// depend on OpenSSL or another crypto library. SHA-3/XOF hashes are classified
// for policy checks but are not calculated by this small implementation.
ByteBuffer calculateDigest(HashAlgorithm algorithm, const ByteBuffer& input);

struct AlgorithmIdentifier {
    std::string oid;
    ByteBuffer parameters;
};

enum class ProtectionMechanism {
    PasswordBasedMac,
    Pbmac1,
    Signature,
};

struct PbmpParameters {
    ByteBuffer salt;
    AlgorithmIdentifier owf;
    std::uint64_t iterationCount = 0;
    AlgorithmIdentifier mac;
};

struct Pbmac1Parameters {
    AlgorithmIdentifier keyDerivationFunction;
    AlgorithmIdentifier messageAuthenticationScheme;
    ByteBuffer salt;
    std::uint64_t iterationCount = 0;
    std::optional<std::uint64_t> keyLength;
    AlgorithmIdentifier prf;
};

struct InfoTypeAndValue {
    std::string infoType;
    std::optional<ByteBuffer> infoValue;
};

struct PkiHeader {
    ProtocolVersion version = ProtocolVersion::Cmp2000;
    GeneralName sender;
    GeneralName recipient;
    std::optional<std::int64_t> messageTimeUtcEpoch;
    std::optional<AlgorithmIdentifier> protectionAlgorithm;
    std::optional<ByteBuffer> senderKeyId;
    std::optional<ByteBuffer> recipientKeyId;
    std::optional<ByteBuffer> transactionId;
    std::optional<ByteBuffer> senderNonce;
    std::optional<ByteBuffer> recipientNonce;
    bool implicitConfirm = false;
    std::vector<InfoTypeAndValue> generalInfo;
};

struct CertStatus {
    ByteBuffer certHash;
    std::int64_t certReqId = 0;
    std::optional<AlgorithmIdentifier> hashAlgorithm;
};

struct IssuedCertificate {
    std::int64_t certReqId = 0;
    ByteBuffer certificateDer;
};

struct PkiBody {
    MessageType type = MessageType::Other;
    std::vector<std::int64_t> requestIds;
    std::vector<CertStatus> certStatuses;
    std::vector<IssuedCertificate> issuedCertificates;
    ByteBuffer valueDer;
};

struct PkiMessage {
    PkiHeader header;
    PkiBody body;
    bool hasProtection = false;
    ByteBuffer protection;
    // Exact DER bytes covered by PKIProtection: PKIHeader followed by PKIBody.
    ByteBuffer protectedContent;
    ByteBuffer extraCertificates;
    ByteBuffer raw;
};

struct ParseResult {
    bool ok = false;
    Error error;
    PkiMessage message;

    explicit operator bool() const noexcept { return ok; }
};

// Performs strict DER parsing and structural CMP decoding. It does not enforce
// time, identity, cryptographic or stateful policy.
ParseResult parsePkiMessage(const ByteBuffer& der);

struct SecurityPolicy {
    bool allowCmp2000 = true;
    bool allowCmp2021 = true;

    std::chrono::seconds messageTimeSkew{300};
    bool requireMessageTime = true;

    bool requireProtection = true;
    bool requireSenderNonce = true;
    bool requireTransactionId = true;

    bool allowPasswordBasedMac = true;
    bool allowPbmac1 = true;
    bool allowSignatureProtection = true;
    bool allowUnknownProtectionAlgorithms = false;

    std::uint64_t minimumIterationCount = 100000;
    std::size_t minimumSaltBytes = 0;

    // MD5 and SHA-1 are always classified as weak. SHA-224 is intentionally
    // below the default SHA-256 policy floor.
    HashAlgorithm minimumDigest = HashAlgorithm::Sha256;
    bool allowUnknownDigestAlgorithms = false;

    // Fallback when certHash cannot be tied to the X.509 signature algorithm
    // and certConf carries no RFC 9480 hashAlg field. Explicit hashAlg and
    // inferred hashes are subject to the same floor.
    HashAlgorithm certificateHashAlgorithm = HashAlgorithm::Sha256;
    bool allowCertificateHashAlgorithmOverride = true;

    // If false, any client request containing id-it-implicitConfirm is
    // rejected, so the caller cannot unilaterally skip certConf.
    bool allowImplicitConfirm = false;
};

struct ProtectionVerificationContext {
    const PkiMessage& message;
    ProtectionMechanism mechanism;
    const AlgorithmIdentifier& algorithm;
    const PbmpParameters* passwordBasedMac;
    const Pbmac1Parameters* pbmac1;
};

using ProtectionVerifier = std::function<bool(const ProtectionVerificationContext&)>;
using Clock = std::function<std::chrono::system_clock::time_point()>;

struct SessionConfig {
    GeneralName localIdentity;
    GeneralName expectedPeer;
    SecurityPolicy policy;
    ProtectionVerifier verifyProtection;
    Clock clock;
};

enum class SessionPhase {
    Fresh,
    AwaitingResponse,
    AwaitingCertificateConfirmation,
    AwaitingPkiConfirmation,
    Complete,
};

struct SessionState {
    SessionPhase phase = SessionPhase::Fresh;
    std::optional<ByteBuffer> transactionId;
    std::optional<ByteBuffer> lastInboundSenderNonce;
    std::optional<ByteBuffer> lastOutboundSenderNonce;
    MessageType expectedResponse = MessageType::Other;
    bool clientRequestedImplicitConfirmation = false;
    std::vector<IssuedCertificate> issuedCertificates;
};

struct AuthResult {
    bool ok = false;
    Error error;
    PkiMessage message;

    explicit operator bool() const noexcept { return ok; }
};

// Server/RA/CA-side CMP transaction gate. acceptInbound() validates an inbound
// request or confirmation. observeOutbound() registers the response that the
// host actually emitted, including its senderNonce and issued certificates.
class CmpSession {
public:
    explicit CmpSession(SessionConfig config);
    ~CmpSession();

    CmpSession(CmpSession&&) noexcept;
    CmpSession& operator=(CmpSession&&) noexcept;
    CmpSession(const CmpSession&) = delete;
    CmpSession& operator=(const CmpSession&) = delete;

    AuthResult acceptInbound(const ByteBuffer& der);
    AuthResult observeOutbound(const ByteBuffer& der);

    const SessionState& state() const noexcept;

private:
    struct Impl;
    Impl* impl_;
};

} // namespace cmp

#endif
