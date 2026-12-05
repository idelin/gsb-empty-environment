#include "cmp/cmp.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <ctime>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

int failures = 0;

#define CHECK(condition)                                                           \
    do {                                                                           \
        if (!(condition)) {                                                        \
            std::cerr << __FILE__ << ":" << __LINE__                               \
                      << ": CHECK failed: " #condition << "\n";                    \
            ++failures;                                                            \
        }                                                                          \
    } while (false)

cmp::ByteBuffer bytes(const std::string& text) {
    return cmp::ByteBuffer(text.begin(), text.end());
}

cmp::ByteBuffer derLength(std::size_t length) {
    if (length < 128) {
        return {static_cast<std::uint8_t>(length)};
    }
    cmp::ByteBuffer encoded;
    while (length != 0) {
        encoded.push_back(static_cast<std::uint8_t>(length & 0xFFU));
        length >>= 8U;
    }
    std::reverse(encoded.begin(), encoded.end());
    cmp::ByteBuffer out;
    out.push_back(static_cast<std::uint8_t>(0x80U | encoded.size()));
    out.insert(out.end(), encoded.begin(), encoded.end());
    return out;
}

cmp::ByteBuffer tlv(std::uint8_t tag, const cmp::ByteBuffer& content) {
    cmp::ByteBuffer out;
    out.push_back(tag);
    cmp::ByteBuffer length = derLength(content.size());
    out.insert(out.end(), length.begin(), length.end());
    out.insert(out.end(), content.begin(), content.end());
    return out;
}

cmp::ByteBuffer sequence(const std::vector<cmp::ByteBuffer>& fields) {
    cmp::ByteBuffer content;
    for (const auto& field : fields) {
        content.insert(content.end(), field.begin(), field.end());
    }
    return tlv(0x30U, content);
}

cmp::ByteBuffer integer(std::int64_t value) {
    std::uint64_t raw = static_cast<std::uint64_t>(value);
    cmp::ByteBuffer content;
    for (int shift = 56; shift >= 0; shift -= 8) {
        content.push_back(static_cast<std::uint8_t>(raw >> static_cast<unsigned>(shift)));
    }
    if (value >= 0) {
        while (content.size() > 1U && content[0] == 0x00U &&
               (content[1] & 0x80U) == 0) {
            content.erase(content.begin());
        }
        if ((content[0] & 0x80U) != 0) {
            content.insert(content.begin(), 0x00U);
        }
    } else {
        while (content.size() > 1U && content[0] == 0xFFU &&
               (content[1] & 0x80U) != 0) {
            content.erase(content.begin());
        }
    }
    return tlv(0x02U, content);
}

cmp::ByteBuffer octet(const cmp::ByteBuffer& value) {
    return tlv(0x04U, value);
}

cmp::ByteBuffer octet(const std::string& value) {
    return octet(bytes(value));
}

cmp::ByteBuffer nullValue() {
    return tlv(0x05U, {});
}

cmp::ByteBuffer bitString(const cmp::ByteBuffer& value) {
    cmp::ByteBuffer content{0x00U};
    content.insert(content.end(), value.begin(), value.end());
    return tlv(0x03U, content);
}

cmp::ByteBuffer context(std::uint32_t tag, const cmp::ByteBuffer& content) {
    return tlv(static_cast<std::uint8_t>(0xA0U | tag), content);
}

cmp::ByteBuffer primitiveContext(std::uint32_t tag, const cmp::ByteBuffer& content) {
    return tlv(static_cast<std::uint8_t>(0x80U | tag), content);
}

cmp::ByteBuffer base128(std::uint64_t value) {
    cmp::ByteBuffer tmp;
    do {
        tmp.push_back(static_cast<std::uint8_t>(value & 0x7FU));
        value >>= 7U;
    } while (value != 0);
    for (std::size_t i = 0; i < tmp.size() / 2U; ++i) {
        std::swap(tmp[i], tmp[tmp.size() - 1U - i]);
    }
    for (std::size_t i = 0; i + 1U < tmp.size(); ++i) {
        tmp[i] |= 0x80U;
    }
    return tmp;
}

cmp::ByteBuffer oid(const std::string& text) {
    std::vector<std::uint64_t> arcs;
    std::uint64_t current = 0;
    for (char c : text) {
        if (c == '.') {
            arcs.push_back(current);
            current = 0;
        } else {
            current = current * 10U + static_cast<unsigned>(c - '0');
        }
    }
    arcs.push_back(current);
    cmp::ByteBuffer content;
    cmp::ByteBuffer first = base128(arcs[0] * 40U + arcs[1]);
    content.insert(content.end(), first.begin(), first.end());
    for (std::size_t i = 2; i < arcs.size(); ++i) {
        cmp::ByteBuffer component = base128(arcs[i]);
        content.insert(content.end(), component.begin(), component.end());
    }
    return tlv(0x06U, content);
}

cmp::ByteBuffer algId(const std::string& oidText,
                      const std::optional<cmp::ByteBuffer>& parameters = std::nullopt) {
    if (parameters) {
        return sequence({oid(oidText), *parameters});
    }
    return sequence({oid(oidText)});
}

cmp::ByteBuffer dnsName(const std::string& value) {
    return primitiveContext(2, bytes(value));
}

std::string currentGeneralizedTime() {
    std::time_t now = std::time(nullptr);
    std::tm utc = {};
#if defined(_WIN32)
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), "%Y%m%d%H%M%SZ", &utc);
    return buffer;
}

constexpr const char* kSha1 = "1.3.14.3.2.26";
constexpr const char* kSha256 = "2.16.840.1.101.3.4.2.1";
constexpr const char* kHmacSha1 = "1.2.840.113549.2.7";
constexpr const char* kHmacSha256 = "1.2.840.113549.2.9";
constexpr const char* kPasswordBasedMac = "1.2.840.113533.7.66.13";
constexpr const char* kPbmac1 = "1.2.840.113549.1.5.14";
constexpr const char* kPbkdf2 = "1.2.840.113549.1.5.12";
constexpr const char* kImplicitConfirm = "1.3.6.1.5.5.7.4.13";

cmp::ByteBuffer fakeCertificate(int serial) {
    return sequence({integer(serial), sequence({})});
}

struct ConfirmEntry {
    std::int64_t certReqId = 0;
    cmp::ByteBuffer hash;
};

struct IssuedCert {
    std::int64_t certReqId = 0;
    cmp::ByteBuffer der;
};

enum class ProtectionMode {
    Pbmac,
    Pbmac1,
    Signature,
    None,
};

struct MessageSpec {
    int version = 3;
    cmp::MessageType type = cmp::MessageType::InitialRequest;
    std::string sender = "device.example";
    std::string recipient = "ca.example";
    std::string time;
    std::string transactionId;
    std::string senderNonce;
    std::optional<std::string> recipientNonce;
    bool implicitConfirm = false;
    bool includeProtectionAlg = true;
    bool includeProtection = true;
    ProtectionMode protection = ProtectionMode::Pbmac;
    std::uint64_t iterations = 1000;
    std::string digestOid = kSha256;
    std::string macOid = kHmacSha256;
    cmp::ByteBuffer macValue = bytes("mac");
    std::vector<std::int64_t> requestIds;
    std::vector<IssuedCert> issued;
    std::vector<ConfirmEntry> confirmations;
    std::optional<std::string> certStatusHashAlg;
    std::optional<std::int64_t> overrideCertReqId;
};

std::uint32_t bodyTag(cmp::MessageType type) {
    switch (type) {
    case cmp::MessageType::InitialRequest: return 0;
    case cmp::MessageType::InitialResponse: return 1;
    case cmp::MessageType::CertificateRequest: return 2;
    case cmp::MessageType::CertificateResponse: return 3;
    case cmp::MessageType::KeyUpdateRequest: return 7;
    case cmp::MessageType::KeyUpdateResponse: return 8;
    case cmp::MessageType::PkiConfirm: return 19;
    case cmp::MessageType::CertificateConfirm: return 24;
    default: return 4;
    }
}

cmp::ByteBuffer encodeProtection(const MessageSpec& spec) {
    if (!spec.includeProtectionAlg) {
        return {};
    }
    switch (spec.protection) {
    case ProtectionMode::None:
        return {};
    case ProtectionMode::Signature:
        return algId("1.3.101.112");
    case ProtectionMode::Pbmac: {
        cmp::ByteBuffer params = sequence({
            octet("0123456789abcdef"),
            algId(spec.digestOid),
            integer(static_cast<std::int64_t>(spec.iterations)),
            algId(spec.macOid),
        });
        return algId(kPasswordBasedMac, params);
    }
    case ProtectionMode::Pbmac1: {
        cmp::ByteBuffer pbkdf2Params = sequence({
            octet("0123456789abcdef"),
            integer(static_cast<std::int64_t>(spec.iterations)),
            algId(spec.macOid),
        });
        cmp::ByteBuffer params = sequence({
            algId(kPbkdf2, pbkdf2Params),
            algId(spec.macOid),
        });
        return algId(kPbmac1, params);
    }
    }
    return {};
}

cmp::ByteBuffer encodeBody(const MessageSpec& spec) {
    cmp::ByteBuffer content;
    switch (spec.type) {
    case cmp::MessageType::InitialRequest:
    case cmp::MessageType::CertificateRequest:
    case cmp::MessageType::KeyUpdateRequest: {
        std::vector<cmp::ByteBuffer> messages;
        for (std::int64_t id : spec.requestIds.empty()
                                   ? std::vector<std::int64_t>{0}
                                   : spec.requestIds) {
            cmp::ByteBuffer certRequest = sequence({integer(id), sequence({})});
            messages.push_back(sequence({certRequest}));
        }
        content = sequence(messages);
        break;
    }
    case cmp::MessageType::InitialResponse:
    case cmp::MessageType::CertificateResponse:
    case cmp::MessageType::KeyUpdateResponse: {
        std::vector<cmp::ByteBuffer> responses;
        for (const IssuedCert& issued : spec.issued) {
            cmp::ByteBuffer certifiedKeyPair =
                sequence({context(0, issued.der)});
            cmp::ByteBuffer certResponse = sequence({
                integer(issued.certReqId),
                sequence({integer(0)}),
                certifiedKeyPair,
            });
            responses.push_back(certResponse);
        }
        if (responses.empty()) {
            responses.push_back(sequence({
                integer(-1),
                sequence({integer(2)}),
            }));
        }
        content = sequence({sequence(responses)});
        break;
    }
    case cmp::MessageType::CertificateConfirm: {
        std::vector<cmp::ByteBuffer> statuses;
        for (const ConfirmEntry& entry : spec.confirmations) {
            std::int64_t id = spec.overrideCertReqId.value_or(entry.certReqId);
            std::vector<cmp::ByteBuffer> fields = {
                octet(entry.hash),
                integer(id),
            };
            if (spec.certStatusHashAlg) {
                fields.push_back(context(0, algId(*spec.certStatusHashAlg)));
            }
            statuses.push_back(sequence(fields));
        }
        content = sequence(statuses);
        break;
    }
    case cmp::MessageType::PkiConfirm:
        content = nullValue();
        break;
    default:
        content = nullValue();
        break;
    }
    return context(bodyTag(spec.type), content);
}

cmp::ByteBuffer buildMessage(const MessageSpec& spec) {
    std::vector<cmp::ByteBuffer> headerFields = {
        integer(spec.version),
        dnsName(spec.sender),
        dnsName(spec.recipient),
    };
    std::string messageTime = spec.time.empty() ? currentGeneralizedTime() : spec.time;
    headerFields.push_back(context(0, tlv(0x18U, bytes(messageTime))));
    if (spec.includeProtectionAlg && spec.protection != ProtectionMode::None) {
        headerFields.push_back(context(1, encodeProtection(spec)));
    }
    if (!spec.transactionId.empty()) {
        headerFields.push_back(context(4, octet(spec.transactionId)));
    }
    if (!spec.senderNonce.empty()) {
        headerFields.push_back(context(5, octet(spec.senderNonce)));
    }
    if (spec.recipientNonce) {
        headerFields.push_back(context(6, octet(*spec.recipientNonce)));
    }
    if (spec.implicitConfirm) {
        cmp::ByteBuffer item = sequence({oid(kImplicitConfirm), nullValue()});
        headerFields.push_back(context(8, sequence({item})));
    }
    cmp::ByteBuffer header = sequence(headerFields);
    cmp::ByteBuffer body = encodeBody(spec);
    std::vector<cmp::ByteBuffer> fields = {header, body};
    if (spec.includeProtection) {
        fields.push_back(context(0, bitString(spec.macValue)));
    }
    return sequence(fields);
}

cmp::SessionConfig baseConfig() {
    cmp::SessionConfig config;
    config.localIdentity = cmp::GeneralName::dns("ca.example");
    config.expectedPeer = cmp::GeneralName::dns("device.example");
    config.policy.minimumIterationCount = 1000;
    config.policy.minimumDigest = cmp::HashAlgorithm::Sha256;
    config.policy.certificateHashAlgorithm = cmp::HashAlgorithm::Sha256;
    config.verifyProtection = [](const cmp::ProtectionVerificationContext& context) {
        return context.message.protection == bytes("mac");
    };
    config.clock = [] { return std::chrono::system_clock::now(); };
    return config;
}

void expectOk(const cmp::AuthResult& result, int line) {
    if (!result.ok) {
        std::cerr << __FILE__ << ":" << line << ": expected success, got "
                  << cmp::errorCodeName(result.error.code) << ": "
                  << result.error.detail << "\n";
        ++failures;
    }
}

void expectError(const cmp::AuthResult& result, cmp::ErrorCode expected, int line) {
    if (result.ok) {
        std::cerr << __FILE__ << ":" << line << ": expected "
                  << cmp::errorCodeName(expected) << ", got success\n";
        ++failures;
    } else if (result.error.code != expected) {
        std::cerr << __FILE__ << ":" << line << ": expected "
                  << cmp::errorCodeName(expected) << ", got "
                  << cmp::errorCodeName(result.error.code) << ": "
                  << result.error.detail << "\n";
        ++failures;
    }
}

MessageSpec inboundMessage(cmp::MessageType type, const std::string& txid,
                           const std::string& senderNonce,
                           std::optional<std::string> recipNonce = std::nullopt) {
    MessageSpec spec;
    spec.type = type;
    spec.transactionId = txid;
    spec.senderNonce = senderNonce;
    spec.recipientNonce = std::move(recipNonce);
    return spec;
}

MessageSpec outboundMessage(cmp::MessageType type, const std::string& txid,
                            const std::string& senderNonce,
                            const std::string& recipNonce) {
    MessageSpec spec;
    spec.type = type;
    spec.sender = "ca.example";
    spec.recipient = "device.example";
    spec.transactionId = txid;
    spec.senderNonce = senderNonce;
    spec.recipientNonce = recipNonce;
    return spec;
}

void runHappyFlow(int version, ProtectionMode mode) {
    cmp::CmpSession session(baseConfig());
    cmp::ByteBuffer cert = fakeCertificate(11);
    std::vector<IssuedCert> issued{{11, cert}};

    MessageSpec ir = inboundMessage(cmp::MessageType::InitialRequest, "T1", "A");
    ir.version = version;
    ir.protection = mode;
    ir.requestIds = {11};
    expectOk(session.acceptInbound(buildMessage(ir)), __LINE__);

    MessageSpec ip = outboundMessage(cmp::MessageType::InitialResponse,
                                     "T1", "B", "A");
    ip.version = version;
    ip.protection = mode;
    ip.issued = issued;
    expectOk(session.observeOutbound(buildMessage(ip)), __LINE__);
    CHECK(session.state().phase == cmp::SessionPhase::AwaitingCertificateConfirmation);

    MessageSpec certConf = inboundMessage(cmp::MessageType::CertificateConfirm,
                                          "T1", "C", "B");
    certConf.version = version;
    certConf.protection = mode;
    certConf.confirmations = {{11, cmp::calculateDigest(cmp::HashAlgorithm::Sha256, cert)}};
    if (version == 3) {
        certConf.certStatusHashAlg = kSha256;
    }
    expectOk(session.acceptInbound(buildMessage(certConf)), __LINE__);
    CHECK(session.state().phase == cmp::SessionPhase::AwaitingPkiConfirmation);

    MessageSpec pkiConf = outboundMessage(cmp::MessageType::PkiConfirm,
                                          "T1", "D", "C");
    pkiConf.version = version;
    pkiConf.protection = mode;
    expectOk(session.observeOutbound(buildMessage(pkiConf)), __LINE__);
    CHECK(session.state().phase == cmp::SessionPhase::Complete);
}

void testShaVectors() {
    auto hexOf = [](const cmp::ByteBuffer& value) {
        static const char digits[] = "0123456789abcdef";
        std::string text;
        for (std::uint8_t byte : value) {
            text.push_back(digits[byte >> 4U]);
            text.push_back(digits[byte & 0x0FU]);
        }
        return text;
    };
    CHECK(hexOf(cmp::calculateDigest(cmp::HashAlgorithm::Sha1, bytes("abc"))) ==
          "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(hexOf(cmp::calculateDigest(cmp::HashAlgorithm::Sha256, bytes("abc"))) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hexOf(cmp::calculateDigest(cmp::HashAlgorithm::Sha384, bytes("abc"))) ==
          "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
          "8086072ba1e7cc2358baeca134c825a7");
    CHECK(hexOf(cmp::calculateDigest(cmp::HashAlgorithm::Sha512, bytes("abc"))) ==
          "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
          "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
}

void testHappyFlows() {
    runHappyFlow(2, ProtectionMode::Pbmac);
    runHappyFlow(3, ProtectionMode::Pbmac1);
    runHappyFlow(3, ProtectionMode::Signature);
}

void testTransactionHijack() {
    cmp::CmpSession session(baseConfig());
    cmp::ByteBuffer cert = fakeCertificate(21);
    MessageSpec ir = inboundMessage(cmp::MessageType::InitialRequest, "T1", "A");
    ir.requestIds = {21};
    expectOk(session.acceptInbound(buildMessage(ir)), __LINE__);

    MessageSpec ip = outboundMessage(cmp::MessageType::InitialResponse,
                                     "T1", "B", "A");
    ip.issued = {{21, cert}};
    expectOk(session.observeOutbound(buildMessage(ip)), __LINE__);

    MessageSpec hijack = inboundMessage(cmp::MessageType::CertificateConfirm,
                                        "T2", "C", "B");
    hijack.confirmations = {{21, cmp::calculateDigest(cmp::HashAlgorithm::Sha256, cert)}};
    expectError(session.acceptInbound(buildMessage(hijack)),
                cmp::ErrorCode::TransactionIdMismatch, __LINE__);
    CHECK(session.state().phase == cmp::SessionPhase::AwaitingCertificateConfirmation);
}

void testNonceMismatch() {
    cmp::CmpSession session(baseConfig());
    cmp::ByteBuffer cert = fakeCertificate(31);
    MessageSpec ir = inboundMessage(cmp::MessageType::InitialRequest, "T1", "A");
    ir.requestIds = {31};
    expectOk(session.acceptInbound(buildMessage(ir)), __LINE__);

    MessageSpec ip = outboundMessage(cmp::MessageType::InitialResponse,
                                     "T1", "B", "A");
    ip.issued = {{31, cert}};
    expectOk(session.observeOutbound(buildMessage(ip)), __LINE__);

    MessageSpec certConf = inboundMessage(cmp::MessageType::CertificateConfirm,
                                          "T1", "C", "WRONG");
    certConf.confirmations = {
        {31, cmp::calculateDigest(cmp::HashAlgorithm::Sha256, cert)},
    };
    expectError(session.acceptInbound(buildMessage(certConf)),
                cmp::ErrorCode::RecipNonceMismatch, __LINE__);
}

void testWeakPolicy() {
    {
        MessageSpec weakIteration =
            inboundMessage(cmp::MessageType::InitialRequest, "T1", "A");
        weakIteration.iterations = 999;
        cmp::CmpSession session(baseConfig());
        expectError(session.acceptInbound(buildMessage(weakIteration)),
                    cmp::ErrorCode::IterationCountBelowPolicy, __LINE__);
    }
    {
        MessageSpec weakIteration = inboundMessage(
            cmp::MessageType::InitialRequest, "T1", "A");
        weakIteration.protection = ProtectionMode::Pbmac1;
        weakIteration.iterations = 999;
        cmp::CmpSession session(baseConfig());
        expectError(session.acceptInbound(buildMessage(weakIteration)),
                    cmp::ErrorCode::IterationCountBelowPolicy, __LINE__);
    }
    {
        MessageSpec weakHash = inboundMessage(cmp::MessageType::InitialRequest,
                                              "T1", "A");
        weakHash.digestOid = kSha1;
        weakHash.macOid = kHmacSha1;
        cmp::CmpSession session(baseConfig());
        expectError(session.acceptInbound(buildMessage(weakHash)),
                    cmp::ErrorCode::WeakDigestAlgorithm, __LINE__);
    }
    {
        MessageSpec weakHash = inboundMessage(cmp::MessageType::InitialRequest,
                                              "T1", "A");
        weakHash.protection = ProtectionMode::Pbmac1;
        weakHash.macOid = kHmacSha1;
        cmp::CmpSession session(baseConfig());
        expectError(session.acceptInbound(buildMessage(weakHash)),
                    cmp::ErrorCode::WeakDigestAlgorithm, __LINE__);
    }
}

void testStrippedProtectionAndVerifier() {
    MessageSpec stripped = inboundMessage(cmp::MessageType::InitialRequest,
                                          "T1", "A");
    stripped.includeProtection = false;
    cmp::CmpSession session(baseConfig());
    expectError(session.acceptInbound(buildMessage(stripped)),
                cmp::ErrorCode::MissingProtection, __LINE__);

    cmp::SessionConfig badVerifier = baseConfig();
    badVerifier.verifyProtection = [](const cmp::ProtectionVerificationContext&) {
        return false;
    };
    MessageSpec message = inboundMessage(cmp::MessageType::InitialRequest,
                                         "T1", "A");
    cmp::CmpSession rejected(badVerifier);
    expectError(rejected.acceptInbound(buildMessage(message)),
                cmp::ErrorCode::ProtectionVerificationFailed, __LINE__);
}

void testImplicitConfirmBypass() {
    MessageSpec ir = inboundMessage(cmp::MessageType::InitialRequest, "T1", "A");
    ir.implicitConfirm = true;
    cmp::CmpSession session(baseConfig());
    expectError(session.acceptInbound(buildMessage(ir)),
                cmp::ErrorCode::ImplicitConfirmForbidden, __LINE__);
    CHECK(session.state().phase == cmp::SessionPhase::Fresh);
}

void testConfirmationCannotBeSkipped() {
    cmp::CmpSession session(baseConfig());
    cmp::ByteBuffer cert = fakeCertificate(41);
    MessageSpec ir = inboundMessage(cmp::MessageType::InitialRequest, "T1", "A");
    ir.requestIds = {41};
    expectOk(session.acceptInbound(buildMessage(ir)), __LINE__);
    MessageSpec ip = outboundMessage(cmp::MessageType::InitialResponse,
                                     "T1", "B", "A");
    ip.issued = {{41, cert}};
    expectOk(session.observeOutbound(buildMessage(ip)), __LINE__);

    MessageSpec pkiConf = inboundMessage(cmp::MessageType::PkiConfirm,
                                         "T1", "C", "B");
    expectError(session.acceptInbound(buildMessage(pkiConf)),
                cmp::ErrorCode::MissingCertificateConfirmation, __LINE__);
    CHECK(session.state().phase == cmp::SessionPhase::AwaitingCertificateConfirmation);
}

void testCertBinding() {
    {
        cmp::CmpSession session(baseConfig());
        cmp::ByteBuffer cert = fakeCertificate(51);
        MessageSpec ir = inboundMessage(cmp::MessageType::InitialRequest, "T1", "A");
        ir.requestIds = {51};
        expectOk(session.acceptInbound(buildMessage(ir)), __LINE__);
        MessageSpec ip = outboundMessage(cmp::MessageType::InitialResponse,
                                         "T1", "B", "A");
        ip.issued = {{51, cert}};
        expectOk(session.observeOutbound(buildMessage(ip)), __LINE__);

        MessageSpec certConf = inboundMessage(cmp::MessageType::CertificateConfirm,
                                              "T1", "C", "B");
        certConf.confirmations = {
            {51, cmp::calculateDigest(cmp::HashAlgorithm::Sha256, cert)},
        };
        certConf.overrideCertReqId = 52;
        expectError(session.acceptInbound(buildMessage(certConf)),
                    cmp::ErrorCode::CertReqIdMismatch, __LINE__);
    }
    {
        cmp::CmpSession session(baseConfig());
        cmp::ByteBuffer cert = fakeCertificate(61);
        MessageSpec ir = inboundMessage(cmp::MessageType::InitialRequest, "T1", "A");
        ir.requestIds = {61};
        expectOk(session.acceptInbound(buildMessage(ir)), __LINE__);
        MessageSpec ip = outboundMessage(cmp::MessageType::InitialResponse,
                                         "T1", "B", "A");
        ip.issued = {{61, cert}};
        expectOk(session.observeOutbound(buildMessage(ip)), __LINE__);

        cmp::ByteBuffer wrongHash = cmp::calculateDigest(cmp::HashAlgorithm::Sha256, cert);
        wrongHash[0] ^= 0x80U;
        MessageSpec certConf = inboundMessage(cmp::MessageType::CertificateConfirm,
                                              "T1", "C", "B");
        certConf.confirmations = {{61, wrongHash}};
        expectError(session.acceptInbound(buildMessage(certConf)),
                    cmp::ErrorCode::CertHashMismatch, __LINE__);
    }
}

void testCertificateHashInference() {
    cmp::CmpSession session(baseConfig());
    cmp::ByteBuffer cert = sequence({
        sequence({integer(1)}),
        algId("1.2.840.113549.1.1.12"), // sha384WithRSAEncryption
        bitString(bytes("signature")),
    });

    MessageSpec ir = inboundMessage(cmp::MessageType::InitialRequest, "T1", "A");
    ir.version = 2;
    ir.requestIds = {71};
    expectOk(session.acceptInbound(buildMessage(ir)), __LINE__);

    MessageSpec ip = outboundMessage(cmp::MessageType::InitialResponse,
                                     "T1", "B", "A");
    ip.version = 2;
    ip.issued = {{71, cert}};
    expectOk(session.observeOutbound(buildMessage(ip)), __LINE__);

    MessageSpec certConf = inboundMessage(cmp::MessageType::CertificateConfirm,
                                          "T1", "C", "B");
    certConf.version = 2;
    certConf.confirmations = {
        {71, cmp::calculateDigest(cmp::HashAlgorithm::Sha384, cert)},
    };
    expectOk(session.acceptInbound(buildMessage(certConf)), __LINE__);
}

void testIdentityAndTime() {
    {
        MessageSpec wrongSender = inboundMessage(cmp::MessageType::InitialRequest,
                                                 "T1", "A");
        wrongSender.sender = "rogue.example";
        cmp::CmpSession session(baseConfig());
        expectError(session.acceptInbound(buildMessage(wrongSender)),
                    cmp::ErrorCode::SenderIdentityMismatch, __LINE__);
    }
    {
        MessageSpec wrongRecipient = inboundMessage(cmp::MessageType::InitialRequest,
                                                    "T1", "A");
        wrongRecipient.recipient = "other-ca.example";
        cmp::CmpSession session(baseConfig());
        expectError(session.acceptInbound(buildMessage(wrongRecipient)),
                    cmp::ErrorCode::RecipientIdentityMismatch, __LINE__);
    }
    {
        MessageSpec old = inboundMessage(cmp::MessageType::InitialRequest,
                                         "T1", "A");
        old.time = "20000101000000Z";
        cmp::CmpSession session(baseConfig());
        expectError(session.acceptInbound(buildMessage(old)),
                    cmp::ErrorCode::MessageTimeOutsideWindow, __LINE__);
    }
}

void testDerRejection() {
    MessageSpec spec = inboundMessage(cmp::MessageType::InitialRequest,
                                      "T1", "A");
    cmp::ByteBuffer encoded = buildMessage(spec);
    encoded.push_back(0x00U);
    cmp::ParseResult parsed = cmp::parsePkiMessage(encoded);
    CHECK(!parsed.ok);
    CHECK(parsed.error.code == cmp::ErrorCode::InvalidDer);

    cmp::ByteBuffer badBitString;
    {
        MessageSpec invalid = spec;
        invalid.macValue = bytes("mac");
        invalid.includeProtection = true;
        // Build a protection field with one unused bit, which CMP forbids.
        std::vector<cmp::ByteBuffer> fields = {
            sequence({
                integer(invalid.version),
                dnsName(invalid.sender),
                dnsName(invalid.recipient),
                context(0, tlv(0x18U, bytes(currentGeneralizedTime()))),
                context(1, encodeProtection(invalid)),
                context(4, octet(invalid.transactionId)),
                context(5, octet(invalid.senderNonce)),
            }),
            encodeBody(invalid),
        };
        cmp::ByteBuffer bitContent{0x01U, 0x00U};
        fields.push_back(context(0, tlv(0x03U, bitContent)));
        badBitString = sequence(fields);
    }
    parsed = cmp::parsePkiMessage(badBitString);
    CHECK(!parsed.ok);
    CHECK(parsed.error.code == cmp::ErrorCode::InvalidDer);
}

void testRequestVariants() {
    for (cmp::MessageType type : {cmp::MessageType::CertificateRequest,
                                  cmp::MessageType::KeyUpdateRequest}) {
        cmp::CmpSession session(baseConfig());
        MessageSpec request = inboundMessage(type, "T1", "A");
        request.requestIds = {5};
        expectOk(session.acceptInbound(buildMessage(request)), __LINE__);
        cmp::MessageType response =
            type == cmp::MessageType::CertificateRequest
                ? cmp::MessageType::CertificateResponse
                : cmp::MessageType::KeyUpdateResponse;
        MessageSpec reply = outboundMessage(response, "T1", "B", "A");
        reply.issued = {{5, fakeCertificate(5)}};
        expectOk(session.observeOutbound(buildMessage(reply)), __LINE__);
        CHECK(session.state().phase ==
              cmp::SessionPhase::AwaitingCertificateConfirmation);
    }
}

} // namespace

int main() {
    testShaVectors();
    testHappyFlows();
    testTransactionHijack();
    testNonceMismatch();
    testWeakPolicy();
    testStrippedProtectionAndVerifier();
    testImplicitConfirmBypass();
    testConfirmationCannotBeSkipped();
    testCertBinding();
    testCertificateHashInference();
    testIdentityAndTime();
    testDerRejection();
    testRequestVariants();

    if (failures == 0) {
        std::cout << "all CMP authentication tests passed\n";
        return 0;
    }
    std::cerr << failures << " test check(s) failed\n";
    return 1;
}
