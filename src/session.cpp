#include "cmp/cmp.hpp"

#include "crypto.hpp"
#include "parser_internal.hpp"

#include <algorithm>
#include <exception>
#include <limits>
#include <set>

namespace cmp {
namespace {

AuthResult failure(ErrorCode code, std::string detail) {
    AuthResult result;
    result.error.code = code;
    result.error.detail = std::move(detail);
    return result;
}

AuthResult failure(ErrorCode code, std::string detail, PkiMessage message) {
    AuthResult result = failure(code, std::move(detail));
    result.message = std::move(message);
    return result;
}

AuthResult success(PkiMessage message) {
    AuthResult result;
    result.ok = true;
    result.message = std::move(message);
    return result;
}

bool isRequestType(MessageType type) {
    return type == MessageType::InitialRequest ||
           type == MessageType::CertificateRequest ||
           type == MessageType::KeyUpdateRequest;
}

MessageType responseFor(MessageType request) {
    switch (request) {
    case MessageType::InitialRequest: return MessageType::InitialResponse;
    case MessageType::CertificateRequest: return MessageType::CertificateResponse;
    case MessageType::KeyUpdateRequest: return MessageType::KeyUpdateResponse;
    default: return MessageType::Other;
    }
}

bool digestAllowed(HashAlgorithm algorithm, const SecurityPolicy& policy,
                   Error& error, const char* field) {
    if (algorithm == HashAlgorithm::Unknown) {
        if (policy.allowUnknownDigestAlgorithms || policy.allowUnknownProtectionAlgorithms) {
            return true;
        }
        error = {ErrorCode::UnknownDigestAlgorithm,
                 std::string(field) + " uses an unrecognized digest algorithm"};
        return false;
    }
    int rank = detail::digestStrengthRank(algorithm);
    int minimum = detail::digestStrengthRank(policy.minimumDigest);
    if (minimum >= 0 && rank < minimum) {
        error = {ErrorCode::WeakDigestAlgorithm,
                 std::string(field) + " uses " + hashAlgorithmName(algorithm) +
                 " below policy floor " + hashAlgorithmName(policy.minimumDigest)};
        return false;
    }
    return true;
}

bool validatePbmp(const PbmpParameters& params, const SecurityPolicy& policy,
                  Error& error) {
    if (params.salt.size() < policy.minimumSaltBytes) {
        error = {ErrorCode::InvalidProtectionParameters,
                 "PBMParameter salt is shorter than policy minimum"};
        return false;
    }
    if (params.iterationCount == 0) {
        error = {ErrorCode::InvalidIterationCount, "PBMParameter iterationCount is zero"};
        return false;
    }
    if (params.iterationCount < policy.minimumIterationCount) {
        error = {ErrorCode::IterationCountBelowPolicy,
                 "PBMParameter iterationCount " + std::to_string(params.iterationCount) +
                 " is below policy minimum " + std::to_string(policy.minimumIterationCount)};
        return false;
    }

    auto owf = detail::digestAlgorithmFromOid(params.owf.oid);
    if (!owf) {
        owf = HashAlgorithm::Unknown;
    }
    if (!digestAllowed(*owf, policy, error, "PBMParameter owf")) {
        return false;
    }

    HashAlgorithm macHash = HashAlgorithm::Unknown;
    if (!detail::isHmacOid(params.mac.oid, macHash)) {
        if (!policy.allowUnknownProtectionAlgorithms) {
            error = {ErrorCode::UnsupportedProtectionAlgorithm,
                     "PBMParameter mac is not a recognized HMAC algorithm"};
            return false;
        }
    } else if (!digestAllowed(macHash, policy, error, "PBMParameter mac")) {
        return false;
    }
    return true;
}

bool validatePbmac1(const Pbmac1Parameters& params, const SecurityPolicy& policy,
                    Error& error) {
    if (params.salt.size() < policy.minimumSaltBytes) {
        error = {ErrorCode::InvalidProtectionParameters,
                 "PBMAC1 salt is shorter than policy minimum"};
        return false;
    }
    if (params.iterationCount == 0) {
        error = {ErrorCode::InvalidIterationCount, "PBMAC1 iterationCount is zero"};
        return false;
    }
    if (params.iterationCount < policy.minimumIterationCount) {
        error = {ErrorCode::IterationCountBelowPolicy,
                 "PBMAC1 iterationCount " + std::to_string(params.iterationCount) +
                 " is below policy minimum " + std::to_string(policy.minimumIterationCount)};
        return false;
    }

    HashAlgorithm prfHash = HashAlgorithm::Unknown;
    if (!detail::isHmacOid(params.prf.oid, prfHash)) {
        if (!policy.allowUnknownProtectionAlgorithms) {
            error = {ErrorCode::UnsupportedProtectionAlgorithm,
                     "PBMAC1 PBKDF2 prf is not a recognized HMAC algorithm"};
            return false;
        }
    } else if (!digestAllowed(prfHash, policy, error, "PBMAC1 PBKDF2 prf")) {
        return false;
    }

    HashAlgorithm macHash = HashAlgorithm::Unknown;
    if (!detail::isHmacOid(params.messageAuthenticationScheme.oid, macHash)) {
        if (!policy.allowUnknownProtectionAlgorithms) {
            error = {ErrorCode::UnsupportedProtectionAlgorithm,
                     "PBMAC1 messageAuthScheme is not a recognized HMAC algorithm"};
            return false;
        }
    } else if (!digestAllowed(macHash, policy, error, "PBMAC1 messageAuthScheme")) {
        return false;
    }
    return true;
}

bool validateProtection(const PkiMessage& message, const SecurityPolicy& policy,
                        const ProtectionVerifier* verifier, bool verify,
                        Error& error) {
    if (!message.hasProtection) {
        if (policy.requireProtection) {
            error = {ErrorCode::MissingProtection,
                     "PKIMessage has no PKIProtection field"};
            return false;
        }
        if (message.header.protectionAlgorithm) {
            error = {ErrorCode::MissingProtection,
                     "protectionAlg is present but PKIProtection was stripped"};
            return false;
        }
        return true;
    }
    if (message.protection.empty()) {
        error = {ErrorCode::MissingProtection,
                 "PKIProtection contains an empty BIT STRING"};
        return false;
    }
    if (!message.header.protectionAlgorithm) {
        error = {ErrorCode::MissingProtectionAlgorithm,
                 "PKIMessage has protection bits but no protectionAlg"};
        return false;
    }

    const AlgorithmIdentifier& algorithm = *message.header.protectionAlgorithm;
    ProtectionMechanism mechanism = ProtectionMechanism::Signature;
    std::optional<PbmpParameters> pbmp;
    std::optional<Pbmac1Parameters> pbmac1;
    if (!detail::decodeProtectionParameters(algorithm, mechanism, pbmp, pbmac1, error)) {
        return false;
    }

    switch (mechanism) {
    case ProtectionMechanism::PasswordBasedMac:
        if (!policy.allowPasswordBasedMac) {
            error = {ErrorCode::UnsupportedProtectionAlgorithm,
                     "PasswordBasedMac is disabled by policy"};
            return false;
        }
        if (!validatePbmp(*pbmp, policy, error)) {
            return false;
        }
        break;
    case ProtectionMechanism::Pbmac1:
        if (!policy.allowPbmac1) {
            error = {ErrorCode::UnsupportedProtectionAlgorithm,
                     "PBMAC1 is disabled by policy"};
            return false;
        }
        if (!validatePbmac1(*pbmac1, policy, error)) {
            return false;
        }
        break;
    case ProtectionMechanism::Signature:
        if (!policy.allowSignatureProtection) {
            error = {ErrorCode::UnsupportedProtectionAlgorithm,
                     "signature protection is disabled by policy"};
            return false;
        }
        if (detail::isWeakSignatureOid(algorithm.oid)) {
            error = {ErrorCode::WeakDigestAlgorithm,
                     "signature protection algorithm " + algorithm.oid +
                     " uses a weak digest"};
            return false;
        }
        if (!detail::isKnownStrongSignatureOid(algorithm.oid) &&
            !policy.allowUnknownProtectionAlgorithms) {
            error = {ErrorCode::UnsupportedProtectionAlgorithm,
                     "unrecognized signature protection algorithm " + algorithm.oid};
            return false;
        }
        break;
    }

    if (verify) {
        if (!verifier || !*verifier) {
            error = {ErrorCode::MissingProtectionVerifier,
                     "no injected protection verifier is configured"};
            return false;
        }
        ProtectionVerificationContext context{
            message,
            mechanism,
            algorithm,
            pbmp ? &*pbmp : nullptr,
            pbmac1 ? &*pbmac1 : nullptr,
        };
        try {
            if (!(*verifier)(context)) {
                error = {ErrorCode::ProtectionVerificationFailed,
                         "injected MAC/signature verifier rejected the message"};
                return false;
            }
        } catch (const std::exception& ex) {
            error = {ErrorCode::ProtectionVerificationFailed,
                     "protection verifier threw: " + std::string(ex.what())};
            return false;
        } catch (...) {
            error = {ErrorCode::ProtectionVerificationFailed,
                     "protection verifier threw an unknown exception"};
            return false;
        }
    }
    return true;
}

bool validateIdentityAndTime(const PkiMessage& message, const SessionConfig& config,
                             bool inbound, bool enforceTime, Error& error) {
    if (message.header.version == ProtocolVersion::Cmp2000 &&
        !config.policy.allowCmp2000) {
        error = {ErrorCode::UnsupportedProtocolVersion, "CMP 2000 is disabled by policy"};
        return false;
    }
    if (message.header.version == ProtocolVersion::Cmp2021 &&
        !config.policy.allowCmp2021) {
        error = {ErrorCode::UnsupportedProtocolVersion, "CMP 2021 is disabled by policy"};
        return false;
    }

    const GeneralName& expectedSender = inbound ? config.expectedPeer : config.localIdentity;
    const GeneralName& expectedRecipient = inbound ? config.localIdentity : config.expectedPeer;
    if (message.header.sender != expectedSender) {
        error = {ErrorCode::SenderIdentityMismatch,
                 "sender " + message.header.sender.describe() +
                 " does not match expected " + expectedSender.describe()};
        return false;
    }
    if (message.header.recipient != expectedRecipient) {
        error = {ErrorCode::RecipientIdentityMismatch,
                 "recipient " + message.header.recipient.describe() +
                 " does not match local " + expectedRecipient.describe()};
        return false;
    }

    if (enforceTime && config.policy.requireMessageTime) {
        if (!message.header.messageTimeUtcEpoch) {
            error = {ErrorCode::MissingMessageTime, "messageTime is required by policy"};
            return false;
        }
        auto clock = config.clock ? config.clock : Clock([] {
            return std::chrono::system_clock::now();
        });
        std::chrono::system_clock::time_point now;
        try {
            now = clock();
        } catch (...) {
            error = {ErrorCode::InvalidMessageTime, "clock callback failed"};
            return false;
        }
        std::int64_t nowSeconds =
            std::chrono::duration_cast<std::chrono::seconds>(
                now.time_since_epoch()).count();
        std::int64_t messageSeconds = *message.header.messageTimeUtcEpoch;
        std::int64_t skew = config.policy.messageTimeSkew.count();
        if (skew < 0) {
            error = {ErrorCode::InvalidMessageTime, "negative message-time skew policy"};
            return false;
        }
        std::int64_t difference;
        if (messageSeconds >= nowSeconds) {
            difference = messageSeconds - nowSeconds;
        } else {
            difference = nowSeconds - messageSeconds;
        }
        if (difference > skew) {
            error = {ErrorCode::MessageTimeOutsideWindow,
                     "messageTime differs from current time by " +
                     std::to_string(difference) + " seconds"};
            return false;
        }
    }
    return true;
}

bool nonceRequired(const PkiMessage& message, const SecurityPolicy& policy,
                   Error& error) {
    if (policy.requireSenderNonce &&
        (!message.header.senderNonce || message.header.senderNonce->empty())) {
        error = {ErrorCode::MissingSenderNonce, "senderNonce is required by policy"};
        return false;
    }
    return true;
}

bool hashForCertStatus(const CertStatus& status, const ByteBuffer& certificateDer,
                       const SecurityPolicy& policy, HashAlgorithm& algorithm,
                       Error& error) {
    std::optional<HashAlgorithm> selected;
    if (status.hashAlgorithm) {
        if (!policy.allowCertificateHashAlgorithmOverride) {
            error = {ErrorCode::UnsupportedCertificateHashAlgorithm,
                     "certConf hashAlg override is disabled by policy"};
            return false;
        }
        selected = detail::digestAlgorithmFromOid(status.hashAlgorithm->oid);
        if (!selected) {
            error = {ErrorCode::UnsupportedCertificateHashAlgorithm,
                     "certConf hashAlg OID is not recognized: " + status.hashAlgorithm->oid};
            return false;
        }
    } else {
        // RFC 4210 uses the certificate signature's hash by default. RFC 9480
        // permits CertStatus hashAlg to override it explicitly for algorithms
        // such as EdDSA that do not encode a standalone digest OID.
        selected = detail::certificateSignatureHash(certificateDer);
        if (!selected) {
            selected = policy.certificateHashAlgorithm;
        }
    }

    bool calculable = *selected == HashAlgorithm::Sha1 ||
                      *selected == HashAlgorithm::Sha224 ||
                      *selected == HashAlgorithm::Sha256 ||
                      *selected == HashAlgorithm::Sha384 ||
                      *selected == HashAlgorithm::Sha512;
    if (*selected == HashAlgorithm::Unknown || !calculable) {
        error = {ErrorCode::UnsupportedCertificateHashAlgorithm,
                 "certificate hash algorithm is not supported"};
        return false;
    }
    int rank = detail::digestStrengthRank(*selected);
    int minimum = detail::digestStrengthRank(policy.minimumDigest);
    if (minimum >= 0 && rank < minimum) {
        error = {ErrorCode::WeakDigestAlgorithm,
                 "certificate hash " + std::string(hashAlgorithmName(*selected)) +
                 " is below policy floor"};
        return false;
    }
    algorithm = *selected;
    return true;
}

bool verifyCertConfirmation(const PkiMessage& message,
                            const std::vector<IssuedCertificate>& issued,
                            const SecurityPolicy& policy, Error& error) {
    if (issued.empty()) {
        error = {ErrorCode::CertificateNotIssued,
                 "certConf arrived but this transaction has no issued certificate"};
        return false;
    }
    if (message.body.certStatuses.empty()) {
        error = {ErrorCode::InvalidCertificateConfirmation,
                 "certConf contains no CertStatus entries"};
        return false;
    }

    std::set<std::int64_t> issuedIds;
    for (const IssuedCertificate& certificate : issued) {
        if (!issuedIds.insert(certificate.certReqId).second) {
            error = {ErrorCode::InvalidCertificateConfirmation,
                     "issued certificate list contains duplicate certReqId " +
                     std::to_string(certificate.certReqId)};
            return false;
        }
    }

    std::set<std::int64_t> seen;
    std::set<std::int64_t> confirmed;
    for (const CertStatus& status : message.body.certStatuses) {
        if (!seen.insert(status.certReqId).second) {
            error = {ErrorCode::InvalidCertificateConfirmation,
                     "duplicate certReqId " + std::to_string(status.certReqId) +
                     " in certConf"};
            return false;
        }

        auto certificate = std::find_if(
            issued.begin(), issued.end(),
            [&](const IssuedCertificate& item) {
                return item.certReqId == status.certReqId;
            });
        if (certificate == issued.end()) {
            error = {ErrorCode::CertReqIdMismatch,
                     "certConf certReqId " + std::to_string(status.certReqId) +
                     " does not match an issued certificate"};
            return false;
        }

        HashAlgorithm algorithm = HashAlgorithm::Unknown;
        if (!hashForCertStatus(status, certificate->certificateDer,
                               policy, algorithm, error)) {
            return false;
        }
        ByteBuffer calculated = calculateDigest(algorithm, certificate->certificateDer);
        if (calculated.empty() || calculated.size() != status.certHash.size() ||
            !std::equal(calculated.begin(), calculated.end(), status.certHash.begin())) {
            error = {ErrorCode::CertHashMismatch,
                     "certConf certHash for certReqId " +
                     std::to_string(status.certReqId) + " does not match the issued certificate"};
            return false;
        }
        confirmed.insert(status.certReqId);
    }

    for (const IssuedCertificate& certificate : issued) {
        if (confirmed.count(certificate.certReqId) == 0) {
            error = {ErrorCode::MissingCertificateConfirmation,
                     "issued certReqId " + std::to_string(certificate.certReqId) +
                     " was not confirmed"};
            return false;
        }
    }
    return true;
}

} // namespace

struct CmpSession::Impl {
    explicit Impl(SessionConfig value)
        : config(std::move(value)), state{} {}

    SessionConfig config;
    SessionState state;
};

CmpSession::CmpSession(SessionConfig config)
    : impl_(new Impl(std::move(config))) {}

CmpSession::~CmpSession() {
    delete impl_;
}

CmpSession::CmpSession(CmpSession&& other) noexcept
    : impl_(other.impl_) {
    other.impl_ = nullptr;
}

CmpSession& CmpSession::operator=(CmpSession&& other) noexcept {
    if (this != &other) {
        delete impl_;
        impl_ = other.impl_;
        other.impl_ = nullptr;
    }
    return *this;
}

const SessionState& CmpSession::state() const noexcept {
    static const SessionState empty;
    return impl_ ? impl_->state : empty;
}

AuthResult CmpSession::acceptInbound(const ByteBuffer& der) {
    if (!impl_) {
        return failure(ErrorCode::InvalidSessionState, "session was moved from");
    }
    ParseResult parsed = parsePkiMessage(der);
    if (!parsed) {
        AuthResult result = failure(parsed.error.code,
                                    parsed.error.detail.empty() ? "parse failed" : parsed.error.detail);
        result.message = std::move(parsed.message);
        return result;
    }
    PkiMessage message = std::move(parsed.message);
    Impl& impl = *impl_;
    Error error;

    if (!validateIdentityAndTime(message, impl.config, true, true, error)) {
        return failure(error.code, error.detail, std::move(message));
    }
    if (!validateProtection(message, impl.config.policy,
                            &impl.config.verifyProtection, true, error)) {
        return failure(error.code, error.detail, std::move(message));
    }

    if (message.header.implicitConfirm) {
        if (!impl.config.policy.allowImplicitConfirm) {
            return failure(ErrorCode::ImplicitConfirmForbidden,
                           "client requested implicit confirmation but policy forbids it",
                           std::move(message));
        }
        if (!isRequestType(message.body.type)) {
            return failure(ErrorCode::InvalidImplicitConfirm,
                           "implicitConfirm is only permitted in ir, cr and kur requests",
                           std::move(message));
        }
    }

    if (!nonceRequired(message, impl.config.policy, error)) {
        return failure(error.code, error.detail, std::move(message));
    }

    const std::optional<ByteBuffer>& transactionId = message.header.transactionId;
    if (impl.state.phase == SessionPhase::Fresh) {
        if (impl.config.policy.requireTransactionId &&
            (!transactionId || transactionId->empty())) {
            return failure(ErrorCode::MissingTransactionId,
                           "initial CMP request has no transactionID",
                           std::move(message));
        }
    } else {
        if (!transactionId || transactionId->empty()) {
            return failure(ErrorCode::MissingTransactionId,
                           "transactionID is missing from a continued transaction",
                           std::move(message));
        }
        if (!impl.state.transactionId || *impl.state.transactionId != *transactionId) {
            return failure(ErrorCode::TransactionIdMismatch,
                           "transactionID changed during the CMP transaction",
                           std::move(message));
        }
    }

    if (impl.state.lastOutboundSenderNonce) {
        if (!message.header.recipientNonce ||
            *message.header.recipientNonce != *impl.state.lastOutboundSenderNonce) {
            return failure(ErrorCode::RecipNonceMismatch,
                           "recipNonce does not exactly match the previous local senderNonce",
                           std::move(message));
        }
    } else if (message.header.recipientNonce) {
        return failure(ErrorCode::RecipNonceMismatch,
                       "recipNonce is present before the local side issued a senderNonce",
                       std::move(message));
    }

    MessageType nextExpected = MessageType::Other;
    SessionPhase nextPhase = impl.state.phase;
    bool nextImplicit = impl.state.clientRequestedImplicitConfirmation;

    switch (impl.state.phase) {
    case SessionPhase::Fresh:
        if (!isRequestType(message.body.type)) {
            return failure(ErrorCode::UnexpectedMessageType,
                           "fresh transaction must start with ir, cr or kur",
                           std::move(message));
        }
        nextExpected = responseFor(message.body.type);
        nextPhase = SessionPhase::AwaitingResponse;
        nextImplicit = message.header.implicitConfirm;
        break;
    case SessionPhase::AwaitingResponse:
        return failure(ErrorCode::UnexpectedMessageType,
                       "inbound message arrived before the host registered its response",
                       std::move(message));
    case SessionPhase::AwaitingCertificateConfirmation:
        if (message.body.type != MessageType::CertificateConfirm) {
            return failure(ErrorCode::MissingCertificateConfirmation,
                           "expected certConf before pkiConf or transaction completion",
                           std::move(message));
        }
        if (!verifyCertConfirmation(message, impl.state.issuedCertificates,
                                    impl.config.policy, error)) {
            return failure(error.code, error.detail, std::move(message));
        }
        nextPhase = SessionPhase::AwaitingPkiConfirmation;
        break;
    case SessionPhase::AwaitingPkiConfirmation:
        if (message.body.type != MessageType::PkiConfirm) {
            return failure(ErrorCode::UnexpectedMessageType,
                           "expected pkiConf after a valid certConf",
                           std::move(message));
        }
        nextPhase = SessionPhase::Complete;
        break;
    case SessionPhase::Complete:
        return failure(ErrorCode::InvalidSessionState,
                       "transaction is already complete",
                       std::move(message));
    }

    if (impl.state.phase == SessionPhase::Fresh) {
        impl.state.transactionId = message.header.transactionId;
    }
    impl.state.lastInboundSenderNonce = message.header.senderNonce;
    impl.state.expectedResponse = nextExpected;
    impl.state.clientRequestedImplicitConfirmation = nextImplicit;
    impl.state.phase = nextPhase;
    return success(std::move(message));
}

AuthResult CmpSession::observeOutbound(const ByteBuffer& der) {
    if (!impl_) {
        return failure(ErrorCode::InvalidSessionState, "session was moved from");
    }
    ParseResult parsed = parsePkiMessage(der);
    if (!parsed) {
        AuthResult result = failure(parsed.error.code,
                                    parsed.error.detail.empty() ? "parse failed" : parsed.error.detail);
        result.message = std::move(parsed.message);
        return result;
    }
    PkiMessage message = std::move(parsed.message);
    Impl& impl = *impl_;
    Error error;

    if (!validateIdentityAndTime(message, impl.config, false, false, error)) {
        return failure(error.code, error.detail, std::move(message));
    }
    if (!validateProtection(message, impl.config.policy, nullptr, false, error)) {
        return failure(error.code, error.detail, std::move(message));
    }
    if (message.header.implicitConfirm && !impl.config.policy.allowImplicitConfirm) {
        return failure(ErrorCode::ImplicitConfirmForbidden,
                       "outbound message grants implicit confirmation but policy forbids it",
                       std::move(message));
    }
    if (impl.state.phase == SessionPhase::Fresh ||
        impl.state.phase == SessionPhase::Complete) {
        return failure(ErrorCode::InvalidSessionState,
                       "no response is expected in the current session phase",
                       std::move(message));
    }
    if (!message.header.transactionId || message.header.transactionId->empty()) {
        return failure(ErrorCode::MissingTransactionId,
                       "outbound response has no transactionID",
                       std::move(message));
    }
    if (!impl.state.transactionId ||
        *message.header.transactionId != *impl.state.transactionId) {
        return failure(ErrorCode::TransactionIdMismatch,
                       "outbound response changed transactionID",
                       std::move(message));
    }
    if (!nonceRequired(message, impl.config.policy, error)) {
        return failure(error.code, error.detail, std::move(message));
    }
    if (!message.header.recipientNonce ||
        !impl.state.lastInboundSenderNonce ||
        *message.header.recipientNonce != *impl.state.lastInboundSenderNonce) {
        return failure(ErrorCode::OutboundRecipNonceMismatch,
                       "outbound recipNonce does not match the last inbound senderNonce",
                       std::move(message));
    }

    std::vector<IssuedCertificate> issued;
    SessionPhase nextPhase = impl.state.phase;
    switch (impl.state.phase) {
    case SessionPhase::AwaitingResponse:
        if (message.body.type != impl.state.expectedResponse) {
            return failure(ErrorCode::UnexpectedMessageType,
                           "outbound message type does not match the pending CMP request",
                           std::move(message));
        }
        issued = message.body.issuedCertificates;
        if (issued.empty()) {
            nextPhase = SessionPhase::Complete;
        } else if (impl.config.policy.allowImplicitConfirm &&
                   impl.state.clientRequestedImplicitConfirmation &&
                   message.header.implicitConfirm) {
            nextPhase = SessionPhase::Complete;
        } else {
            nextPhase = SessionPhase::AwaitingCertificateConfirmation;
        }
        break;
    case SessionPhase::AwaitingPkiConfirmation:
        if (message.body.type != MessageType::PkiConfirm) {
            return failure(ErrorCode::UnexpectedMessageType,
                           "outbound message must be pkiConf after a valid certConf",
                           std::move(message));
        }
        nextPhase = SessionPhase::Complete;
        break;
    default:
        return failure(ErrorCode::InvalidSessionState,
                       "outbound message is not valid in the current session phase",
                       std::move(message));
    }

    impl.state.lastOutboundSenderNonce = message.header.senderNonce;
    impl.state.issuedCertificates = std::move(issued);
    impl.state.phase = nextPhase;
    return success(std::move(message));
}

} // namespace cmp
