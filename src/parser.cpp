#include "der.hpp"
#include "crypto.hpp"
#include "parser_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <limits>

namespace cmp {
using detail::DerElement;
namespace {

constexpr const char* kOidPasswordBasedMac = "1.2.840.113533.7.66.13";
constexpr const char* kOidPbmac1 = "1.2.840.113549.1.5.14";
constexpr const char* kOidPbkdf2 = "1.2.840.113549.1.5.12";
constexpr const char* kOidImplicitConfirm = "1.3.6.1.5.5.7.4.13";
constexpr const char* kOidHmacSha1 = "1.2.840.113549.2.7";

bool fail(Error& error, ErrorCode code, std::string detail) {
    error.code = code;
    error.detail = std::move(detail);
    return false;
}

ByteBuffer slice(const ByteBuffer& data, std::size_t begin, std::size_t end) {
    return ByteBuffer(data.begin() + static_cast<std::ptrdiff_t>(begin),
                      data.begin() + static_cast<std::ptrdiff_t>(end));
}

std::string safeText(const ByteBuffer& value) {
    std::string result;
    result.reserve(value.size());
    for (std::uint8_t byte : value) {
        result.push_back(static_cast<char>(byte));
    }
    return result;
}

std::string hex(const ByteBuffer& value) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(value.size() * 2U);
    for (std::uint8_t byte : value) {
        result.push_back(digits[byte >> 4U]);
        result.push_back(digits[byte & 0x0FU]);
    }
    return result;
}

bool parseGeneralName(const ByteBuffer& data, const DerElement& element,
                      GeneralName& name, Error& error) {
    if (element.tagClass != 2 || element.tagNumber > 8) {
        return fail(error, ErrorCode::InvalidGeneralName,
                    "GeneralName must use a context tag in the range 0..8");
    }

    name = GeneralName{};
    name.type = static_cast<GeneralNameType>(element.tagNumber);
    name.encoded = detail::toBytes(data, element);
    name.valueDer = slice(data, element.valueBegin, element.valueEnd);

    switch (name.type) {
    case GeneralNameType::Rfc822Name:
    case GeneralNameType::DnsName:
    case GeneralNameType::UniformResourceIdentifier: {
        if (element.constructed) {
            return fail(error, ErrorCode::InvalidGeneralName,
                        "IA5String GeneralName must be primitive");
        }
        name.value = safeText(name.valueDer);
        for (unsigned char c : name.value) {
            if (c > 0x7F) {
                return fail(error, ErrorCode::InvalidGeneralName,
                            "GeneralName IA5String contains non-ASCII data");
            }
        }
        break;
    }
    case GeneralNameType::IpAddress:
        if (element.constructed || (name.valueDer.size() != 4 && name.valueDer.size() != 16)) {
            return fail(error, ErrorCode::InvalidGeneralName,
                        "iPAddress GeneralName must contain 4 or 16 bytes");
        }
        name.value = hex(name.valueDer);
        break;
    case GeneralNameType::RegisteredId: {
        if (element.constructed) {
            return fail(error, ErrorCode::InvalidGeneralName,
                        "registeredID GeneralName must be primitive");
        }
        DerElement oidElement = element;
        oidElement.tagClass = 0;
        oidElement.tagNumber = 6;
        oidElement.constructed = false;
        if (!detail::parseOid(data, oidElement, name.value, error)) {
            return false;
        }
        break;
    }
    case GeneralNameType::DirectoryName: {
        if (!element.constructed) {
            return fail(error, ErrorCode::InvalidGeneralName,
                        "directoryName GeneralName must be constructed");
        }
        name.value = hex(name.valueDer);
        break;
    }
    case GeneralNameType::OtherName:
    case GeneralNameType::X400Address:
    case GeneralNameType::EdiPartyName:
        name.value = hex(name.valueDer);
        break;
    }
    return true;
}

bool parseInfoTypeAndValue(const ByteBuffer& data, const DerElement& element,
                           InfoTypeAndValue& item, Error& error,
                           bool& sawImplicitConfirm) {
    if (!element.isUniversal(16) || !element.constructed) {
        return fail(error, ErrorCode::InvalidHeader,
                    "InfoTypeAndValue must be a SEQUENCE");
    }
    std::vector<DerElement> children;
    if (!detail::parseChildren(data, element, children, error)) {
        return false;
    }
    if (children.size() < 1 || children.size() > 2) {
        return fail(error, ErrorCode::InvalidHeader,
                    "InfoTypeAndValue must contain an OID and optional value");
    }
    if (!detail::parseOid(data, children[0], item.infoType, error)) {
        return false;
    }
    item.infoValue.reset();
    if (children.size() == 2) {
        item.infoValue = detail::toBytes(data, children[1]);
        if (item.infoType == kOidImplicitConfirm) {
            if (!detail::parseNull(data, children[1], error)) {
                return fail(error, ErrorCode::InvalidImplicitConfirm,
                            "implicitConfirm value must be NULL");
            }
            sawImplicitConfirm = true;
        }
    } else if (item.infoType == kOidImplicitConfirm) {
        return fail(error, ErrorCode::InvalidImplicitConfirm,
                    "implicitConfirm must carry a NULL value");
    }
    return true;
}

bool decodePbkdf2(const AlgorithmIdentifier& kdf, Pbmac1Parameters& params,
                  Error& error) {
    if (kdf.oid != kOidPbkdf2) {
        return fail(error, ErrorCode::InvalidProtectionParameters,
                    "PBMAC1 keyDerivationFunc must be PBKDF2");
    }
    if (kdf.parameters.empty()) {
        return fail(error, ErrorCode::InvalidProtectionParameters,
                    "PBKDF2 parameters are missing");
    }

    DerElement seq;
    if (!detail::parseWholeElement(kdf.parameters, seq, error) ||
        !detail::expectUniversal(seq, 16, true, error, "PBKDF2-params SEQUENCE")) {
        return false;
    }
    std::vector<DerElement> children;
    if (!detail::parseChildren(kdf.parameters, seq, children, error)) {
        return false;
    }
    if (children.size() < 2 || children.size() > 4) {
        return fail(error, ErrorCode::InvalidProtectionParameters,
                    "PBKDF2-params must contain salt, iterationCount, optional keyLength and prf");
    }

    if (!detail::parseOctetString(kdf.parameters, children[0], params.salt, error)) {
        return fail(error, ErrorCode::InvalidProtectionParameters,
                    "PBKDF2 salt must be an OCTET STRING");
    }
    if (!detail::parseNonNegativeInteger(kdf.parameters, children[1],
                                         params.iterationCount, error)) {
        return false;
    }

    std::size_t index = 2;
    params.keyLength.reset();
    if (index < children.size() && children[index].isUniversal(2)) {
        std::uint64_t keyLength = 0;
        if (!detail::parseNonNegativeInteger(kdf.parameters, children[index], keyLength, error) ||
            keyLength == 0) {
            return fail(error, ErrorCode::InvalidProtectionParameters,
                        "PBKDF2 keyLength must be positive");
        }
        params.keyLength = keyLength;
        ++index;
    }

    params.prf.oid = kOidHmacSha1;
    params.prf.parameters.clear();
    if (index < children.size()) {
        if (!detail::parseAlgorithmIdentifier(kdf.parameters, children[index], params.prf, error)) {
            return false;
        }
        ++index;
    }
    if (index != children.size()) {
        return fail(error, ErrorCode::InvalidProtectionParameters,
                    "unexpected trailing PBKDF2 parameters");
    }
    return true;
}

bool decodePbmp(const AlgorithmIdentifier& algorithm, PbmpParameters& params,
                Error& error) {
    if (algorithm.parameters.empty()) {
        return fail(error, ErrorCode::InvalidProtectionParameters, "PBMParameter is missing");
    }
    DerElement seq;
    if (!detail::parseWholeElement(algorithm.parameters, seq, error) ||
        !detail::expectUniversal(seq, 16, true, error, "PBMParameter SEQUENCE")) {
        return false;
    }
    std::vector<DerElement> children;
    if (!detail::parseChildren(algorithm.parameters, seq, children, error)) {
        return false;
    }
    if (children.size() != 4) {
        return fail(error, ErrorCode::InvalidProtectionParameters,
                    "PBMParameter must contain salt, owf, iterationCount and mac");
    }
    if (!detail::parseOctetString(algorithm.parameters, children[0], params.salt, error)) {
        return false;
    }
    if (!detail::parseAlgorithmIdentifier(algorithm.parameters, children[1], params.owf, error)) {
        return false;
    }
    if (!detail::parseNonNegativeInteger(algorithm.parameters, children[2],
                                         params.iterationCount, error)) {
        return false;
    }
    if (!detail::parseAlgorithmIdentifier(algorithm.parameters, children[3], params.mac, error)) {
        return false;
    }
    return true;
}

bool decodePbmac1(const AlgorithmIdentifier& algorithm, Pbmac1Parameters& params,
                  Error& error) {
    if (algorithm.parameters.empty()) {
        return fail(error, ErrorCode::InvalidProtectionParameters,
                    "PBMAC1-params are missing");
    }
    DerElement seq;
    if (!detail::parseWholeElement(algorithm.parameters, seq, error) ||
        !detail::expectUniversal(seq, 16, true, error, "PBMAC1-params SEQUENCE")) {
        return false;
    }
    std::vector<DerElement> children;
    if (!detail::parseChildren(algorithm.parameters, seq, children, error)) {
        return false;
    }
    if (children.size() != 2) {
        return fail(error, ErrorCode::InvalidProtectionParameters,
                    "PBMAC1-params must contain keyDerivationFunc and messageAuthScheme");
    }
    if (!detail::parseAlgorithmIdentifier(algorithm.parameters, children[0],
                                          params.keyDerivationFunction, error)) {
        return false;
    }
    if (!detail::parseAlgorithmIdentifier(algorithm.parameters, children[1],
                                          params.messageAuthenticationScheme, error)) {
        return false;
    }
    return decodePbkdf2(params.keyDerivationFunction, params, error);
}

struct DecodedProtection {
    ProtectionMechanism mechanism = ProtectionMechanism::Signature;
    AlgorithmIdentifier algorithm;
    std::optional<PbmpParameters> pbmp;
    std::optional<Pbmac1Parameters> pbmac1;
};

bool decodeProtection(const AlgorithmIdentifier& algorithm,
                      DecodedProtection& decoded, Error& error) {
    decoded.algorithm = algorithm;
    if (algorithm.oid == kOidPasswordBasedMac) {
        decoded.mechanism = ProtectionMechanism::PasswordBasedMac;
        PbmpParameters params;
        if (!decodePbmp(algorithm, params, error)) {
            return false;
        }
        decoded.pbmp = std::move(params);
        return true;
    }
    if (algorithm.oid == kOidPbmac1) {
        decoded.mechanism = ProtectionMechanism::Pbmac1;
        Pbmac1Parameters params;
        if (!decodePbmac1(algorithm, params, error)) {
            return false;
        }
        decoded.pbmac1 = std::move(params);
        return true;
    }
    decoded.mechanism = ProtectionMechanism::Signature;
    return true;
}

bool parseHeader(const ByteBuffer& data, const DerElement& element,
                 PkiHeader& header, Error& error) {
    if (!element.isUniversal(16) || !element.constructed) {
        return fail(error, ErrorCode::InvalidHeader, "PKIHeader must be a SEQUENCE");
    }
    std::vector<DerElement> children;
    if (!detail::parseChildren(data, element, children, error)) {
        return false;
    }
    if (children.size() < 3) {
        return fail(error, ErrorCode::InvalidHeader,
                    "PKIHeader requires pvno, sender and recipient");
    }

    std::uint64_t version = 0;
    if (!detail::parseNonNegativeInteger(data, children[0], version, error)) {
        return fail(error, ErrorCode::InvalidHeader, "pvno must be a non-negative INTEGER");
    }
    if (version != 2 && version != 3) {
        return fail(error, ErrorCode::UnsupportedProtocolVersion,
                    "unsupported CMP pvno " + std::to_string(version));
    }
    header.version = static_cast<ProtocolVersion>(version);

    if (!parseGeneralName(data, children[1], header.sender, error)) {
        return false;
    }
    if (!parseGeneralName(data, children[2], header.recipient, error)) {
        return false;
    }

    header.messageTimeUtcEpoch.reset();
    header.protectionAlgorithm.reset();
    header.senderKeyId.reset();
    header.recipientKeyId.reset();
    header.transactionId.reset();
    header.senderNonce.reset();
    header.recipientNonce.reset();
    header.implicitConfirm = false;
    header.generalInfo.clear();

    int lastTag = -1;
    for (std::size_t i = 3; i < children.size(); ++i) {
        const DerElement& field = children[i];
        if (field.tagClass != 2 || !field.constructed ||
            field.tagNumber > 8 || static_cast<int>(field.tagNumber) <= lastTag) {
            return fail(error, ErrorCode::InvalidHeader,
                        "invalid or out-of-order optional PKIHeader field");
        }
        lastTag = static_cast<int>(field.tagNumber);
        std::vector<DerElement> inner;
        if (!detail::parseChildren(data, field, inner, error) || inner.size() != 1) {
            return fail(error, ErrorCode::InvalidHeader,
                        "each explicit PKIHeader field must contain one value");
        }

        switch (field.tagNumber) {
        case 0:
            if (!detail::parseGeneralizedTime(data, inner[0],
                                              header.messageTimeUtcEpoch.emplace(), error)) {
                return false;
            }
            break;
        case 1:
            if (!detail::parseAlgorithmIdentifier(data, inner[0],
                                                  header.protectionAlgorithm.emplace(), error)) {
                return false;
            }
            break;
        case 2:
            if (!detail::parseOctetString(data, inner[0], header.senderKeyId.emplace(), error)) {
                return false;
            }
            break;
        case 3:
            if (!detail::parseOctetString(data, inner[0], header.recipientKeyId.emplace(), error)) {
                return false;
            }
            break;
        case 4:
            if (!detail::parseOctetString(data, inner[0], header.transactionId.emplace(), error)) {
                return false;
            }
            break;
        case 5:
            if (!detail::parseOctetString(data, inner[0], header.senderNonce.emplace(), error)) {
                return false;
            }
            break;
        case 6:
            if (!detail::parseOctetString(data, inner[0], header.recipientNonce.emplace(), error)) {
                return false;
            }
            break;
        case 7: {
            if (!inner[0].isUniversal(16) || !inner[0].constructed) {
                return fail(error, ErrorCode::InvalidHeader,
                            "freeText must contain a SEQUENCE OF UTF8String");
            }
            std::vector<DerElement> strings;
            if (!detail::parseChildren(data, inner[0], strings, error)) {
                return false;
            }
            if (strings.empty()) {
                return fail(error, ErrorCode::InvalidHeader, "freeText must not be empty");
            }
            for (const DerElement& value : strings) {
                if (!value.isUniversal(12) || value.constructed) {
                    return fail(error, ErrorCode::InvalidHeader,
                                "freeText entries must be primitive UTF8String");
                }
            }
            break;
        }
        case 8: {
            if (header.generalInfo.size() > 0) {
                return fail(error, ErrorCode::InvalidHeader, "duplicate generalInfo");
            }
            if (!inner[0].isUniversal(16) || !inner[0].constructed) {
                return fail(error, ErrorCode::InvalidHeader,
                            "generalInfo must contain a SEQUENCE OF InfoTypeAndValue");
            }
            std::vector<DerElement> items;
            if (!detail::parseChildren(data, inner[0], items, error)) {
                return false;
            }
            if (items.empty()) {
                return fail(error, ErrorCode::InvalidHeader, "generalInfo must not be empty");
            }
            bool sawImplicit = false;
            for (const DerElement& itemElement : items) {
                InfoTypeAndValue item;
                if (!parseInfoTypeAndValue(data, itemElement, item, error, sawImplicit)) {
                    return false;
                }
                header.generalInfo.push_back(std::move(item));
            }
            if (sawImplicit) {
                header.implicitConfirm = true;
            }
            break;
        }
        default:
            return fail(error, ErrorCode::InvalidHeader, "unknown PKIHeader field");
        }
    }
    return true;
}

bool parseCertReqMessages(const ByteBuffer& data, const DerElement& sequence,
                          std::vector<std::int64_t>& requestIds, Error& error) {
    if (!sequence.isUniversal(16) || !sequence.constructed) {
        return fail(error, ErrorCode::InvalidBody, "CertReqMessages must be a SEQUENCE");
    }
    std::vector<DerElement> messages;
    if (!detail::parseChildren(data, sequence, messages, error)) {
        return false;
    }
    if (messages.empty()) {
        return fail(error, ErrorCode::InvalidBody, "CertReqMessages must not be empty");
    }

    requestIds.clear();
    for (const DerElement& certReqMsg : messages) {
        if (!certReqMsg.isUniversal(16) || !certReqMsg.constructed) {
            return fail(error, ErrorCode::InvalidBody,
                        "CertReqMsg must be a SEQUENCE");
        }
        std::vector<DerElement> msgChildren;
        if (!detail::parseChildren(data, certReqMsg, msgChildren, error) ||
            msgChildren.empty()) {
            return fail(error, ErrorCode::InvalidBody,
                        "CertReqMsg must contain a CertRequest");
        }
        const DerElement& certReq = msgChildren[0];
        if (!certReq.isUniversal(16) || !certReq.constructed) {
            return fail(error, ErrorCode::InvalidBody,
                        "CertRequest must be a SEQUENCE");
        }
        std::vector<DerElement> reqChildren;
        if (!detail::parseChildren(data, certReq, reqChildren, error) ||
            reqChildren.empty()) {
            return fail(error, ErrorCode::InvalidBody,
                        "CertRequest must contain certReqId");
        }
        std::int64_t certReqId = 0;
        if (!detail::parseInteger(data, reqChildren[0], certReqId, error)) {
            return fail(error, ErrorCode::InvalidBody, "invalid certReqId");
        }
        requestIds.push_back(certReqId);
    }
    return true;
}

bool parsePkiStatusInfo(const ByteBuffer& data, const DerElement& element,
                        Error& error) {
    if (!element.isUniversal(16) || !element.constructed) {
        return fail(error, ErrorCode::InvalidBody, "PKIStatusInfo must be a SEQUENCE");
    }
    std::vector<DerElement> children;
    if (!detail::parseChildren(data, element, children, error) || children.empty()) {
        return fail(error, ErrorCode::InvalidBody, "PKIStatusInfo must contain status");
    }
    std::int64_t status = 0;
    if (!detail::parseInteger(data, children[0], status, error)) {
        return false;
    }
    if (status < 0 || status > 7) {
        return fail(error, ErrorCode::InvalidBody, "PKIStatusInfo status is out of range");
    }
    for (std::size_t i = 1; i < children.size(); ++i) {
        if (!children[i].isUniversal(16) && !children[i].isUniversal(3)) {
            return fail(error, ErrorCode::InvalidBody,
                        "invalid optional PKIStatusInfo field");
        }
    }
    return true;
}

bool extractCertificateFromChoice(const ByteBuffer& data, const DerElement& element,
                                  ByteBuffer& certificateDer, Error& error,
                                  std::size_t depth = 0) {
    if (depth > 3) {
        return fail(error, ErrorCode::InvalidBody, "nested certificate choice is too deep");
    }
    if (element.isContext(0)) {
        std::vector<DerElement> inner;
        if (!detail::parseChildren(data, element, inner, error) || inner.size() != 1) {
            return fail(error, ErrorCode::InvalidBody,
                        "certificate choice must contain one value");
        }
        return extractCertificateFromChoice(data, inner[0], certificateDer, error, depth + 1);
    }
    if (!element.isUniversal(16) || !element.constructed) {
        return fail(error, ErrorCode::InvalidBody,
                    "certificate value must be a DER SEQUENCE");
    }
    certificateDer = detail::toBytes(data, element);
    return true;
}

bool parseCertifiedKeyPair(const ByteBuffer& data, const DerElement& element,
                           std::int64_t certReqId,
                           std::vector<IssuedCertificate>& issued, Error& error) {
    if (!element.isUniversal(16) || !element.constructed) {
        return fail(error, ErrorCode::InvalidBody,
                    "CertifiedKeyPair must be a SEQUENCE");
    }
    std::vector<DerElement> children;
    if (!detail::parseChildren(data, element, children, error) || children.empty()) {
        return false;
    }

    for (const DerElement& child : children) {
        if (!child.isContext(0)) {
            continue;
        }
        ByteBuffer certificate;
        if (!extractCertificateFromChoice(data, child, certificate, error)) {
            return false;
        }
        issued.push_back(IssuedCertificate{certReqId, std::move(certificate)});
        return true;
    }
    return true;
}

bool parseCertResponse(const ByteBuffer& data, const DerElement& element,
                       std::vector<IssuedCertificate>& issued, Error& error) {
    if (!element.isUniversal(16) || !element.constructed) {
        return fail(error, ErrorCode::InvalidBody, "CertResponse must be a SEQUENCE");
    }
    std::vector<DerElement> children;
    if (!detail::parseChildren(data, element, children, error) || children.size() < 2) {
        return false;
    }

    std::int64_t certReqId = 0;
    if (!detail::parseInteger(data, children[0], certReqId, error)) {
        return false;
    }
    if (!parsePkiStatusInfo(data, children[1], error)) {
        return false;
    }
    for (std::size_t i = 2; i < children.size(); ++i) {
        const DerElement& optional = children[i];
        if (optional.isUniversal(16) && optional.constructed) {
            if (!parseCertifiedKeyPair(data, optional, certReqId, issued, error)) {
                return false;
            }
            // A following sequence is rspInfo; like the certificate response
            // grammar, only the first sequence is CertifiedKeyPair.
            while (i + 1 < children.size() && children[i + 1].isUniversal(16)) {
                ++i;
            }
        } else if (optional.isContext(1)) {
            // publicationInfo is structurally an explicit wrapper.
            std::vector<DerElement> inner;
            if (!detail::parseChildren(data, optional, inner, error) || inner.size() != 1) {
                return fail(error, ErrorCode::InvalidBody,
                            "invalid CertifiedKeyPair publicationInfo");
            }
        } else {
            return fail(error, ErrorCode::InvalidBody,
                        "unexpected CertResponse field");
        }
    }
    return true;
}

bool parseCertRepMessage(const ByteBuffer& data, const DerElement& sequence,
                         std::vector<IssuedCertificate>& issued, Error& error) {
    if (!sequence.isUniversal(16) || !sequence.constructed) {
        return fail(error, ErrorCode::InvalidBody, "CertRepMessage must be a SEQUENCE");
    }
    std::vector<DerElement> children;
    if (!detail::parseChildren(data, sequence, children, error)) {
        return false;
    }
    if (children.empty()) {
        return fail(error, ErrorCode::InvalidBody, "CertRepMessage is empty");
    }

    std::size_t responseIndex = 0;
    if (children[0].isContext(1)) {
        std::vector<DerElement> inner;
        if (!detail::parseChildren(data, children[0], inner, error) || inner.size() != 1) {
            return fail(error, ErrorCode::InvalidBody, "invalid caPubs field");
        }
        if (!inner[0].isUniversal(16) || !inner[0].constructed) {
            return fail(error, ErrorCode::InvalidBody, "caPubs must contain a SEQUENCE");
        }
        responseIndex = 1;
    }
    if (responseIndex >= children.size()) {
        return fail(error, ErrorCode::InvalidBody, "CertRepMessage response is missing");
    }
    const DerElement& responses = children[responseIndex];
    if (!responses.isUniversal(16) || !responses.constructed) {
        return fail(error, ErrorCode::InvalidBody, "CertRepMessage response must be a SEQUENCE");
    }
    if (responseIndex + 1 != children.size()) {
        return fail(error, ErrorCode::InvalidBody,
                    "unexpected trailing CertRepMessage field");
    }

    std::vector<DerElement> entries;
    if (!detail::parseChildren(data, responses, entries, error) || entries.empty()) {
        return fail(error, ErrorCode::InvalidBody, "CertRepMessage response must not be empty");
    }
    issued.clear();
    for (const DerElement& entry : entries) {
        if (!parseCertResponse(data, entry, issued, error)) {
            return false;
        }
    }
    return true;
}

bool parseCertConfirm(const ByteBuffer& data, const DerElement& sequence,
                      std::vector<CertStatus>& statuses, Error& error) {
    if (!sequence.isUniversal(16) || !sequence.constructed) {
        return fail(error, ErrorCode::InvalidCertificateConfirmation,
                    "CertConfirmContent must be a SEQUENCE");
    }
    std::vector<DerElement> entries;
    if (!detail::parseChildren(data, sequence, entries, error) || entries.empty()) {
        return fail(error, ErrorCode::InvalidCertificateConfirmation,
                    "CertConfirmContent must not be empty");
    }

    statuses.clear();
    for (const DerElement& entry : entries) {
        if (!entry.isUniversal(16) || !entry.constructed) {
            return fail(error, ErrorCode::InvalidCertificateConfirmation,
                        "CertStatus must be a SEQUENCE");
        }
        std::vector<DerElement> children;
        if (!detail::parseChildren(data, entry, children, error) ||
            children.size() < 2 || children.size() > 4) {
            return fail(error, ErrorCode::InvalidCertificateConfirmation,
                        "CertStatus must contain certHash, certReqId and optional fields");
        }

        CertStatus status;
        if (!detail::parseOctetString(data, children[0], status.certHash, error)) {
            return fail(error, ErrorCode::InvalidCertificateConfirmation,
                        "certHash must be an OCTET STRING");
        }
        if (status.certHash.empty()) {
            return fail(error, ErrorCode::InvalidCertificateConfirmation,
                        "certHash must not be empty");
        }
        if (!detail::parseInteger(data, children[1], status.certReqId, error)) {
            return false;
        }

        std::size_t index = 2;
        if (index < children.size() && children[index].isUniversal(16)) {
            if (!parsePkiStatusInfo(data, children[index], error)) {
                return false;
            }
            ++index;
        }
        if (index < children.size()) {
            const DerElement& hashAlgField = children[index];
            if (!hashAlgField.isContext(0) || !hashAlgField.constructed) {
                return fail(error, ErrorCode::InvalidCertificateConfirmation,
                            "CertStatus hashAlg must use explicit context tag [0]");
            }
            std::vector<DerElement> inner;
            if (!detail::parseChildren(data, hashAlgField, inner, error) || inner.size() != 1) {
                return fail(error, ErrorCode::InvalidCertificateConfirmation,
                            "CertStatus hashAlg must contain one AlgorithmIdentifier");
            }
            if (!detail::parseAlgorithmIdentifier(data, inner[0],
                                                  status.hashAlgorithm.emplace(), error)) {
                return false;
            }
            ++index;
        }
        if (index != children.size()) {
            return fail(error, ErrorCode::InvalidCertificateConfirmation,
                        "unexpected trailing CertStatus field");
        }
        statuses.push_back(std::move(status));
    }
    return true;
}

bool parseBody(const ByteBuffer& data, const DerElement& wrapper,
               PkiBody& body, Error& error) {
    if (wrapper.tagClass != 2 || !wrapper.constructed) {
        return fail(error, ErrorCode::InvalidBody,
                    "PKIBody must be an explicit context-tagged CHOICE");
    }

    switch (wrapper.tagNumber) {
    case 0: body.type = MessageType::InitialRequest; break;
    case 1: body.type = MessageType::InitialResponse; break;
    case 2: body.type = MessageType::CertificateRequest; break;
    case 3: body.type = MessageType::CertificateResponse; break;
    case 7: body.type = MessageType::KeyUpdateRequest; break;
    case 8: body.type = MessageType::KeyUpdateResponse; break;
    case 19: body.type = MessageType::PkiConfirm; break;
    case 24: body.type = MessageType::CertificateConfirm; break;
    default: body.type = MessageType::Other; break;
    }

    body.requestIds.clear();
    body.certStatuses.clear();
    body.issuedCertificates.clear();
    body.valueDer = slice(data, wrapper.valueBegin, wrapper.valueEnd);

    std::vector<DerElement> inner;
    if (!detail::parseChildren(data, wrapper, inner, error) || inner.size() != 1) {
        return fail(error, ErrorCode::InvalidBody,
                    "PKIBody alternative must contain exactly one value");
    }
    const DerElement& value = inner[0];

    switch (body.type) {
    case MessageType::InitialRequest:
    case MessageType::CertificateRequest:
    case MessageType::KeyUpdateRequest:
        return parseCertReqMessages(data, value, body.requestIds, error);
    case MessageType::InitialResponse:
    case MessageType::CertificateResponse:
    case MessageType::KeyUpdateResponse:
        return parseCertRepMessage(data, value, body.issuedCertificates, error);
    case MessageType::CertificateConfirm:
        return parseCertConfirm(data, value, body.certStatuses, error);
    case MessageType::PkiConfirm:
        return detail::parseNull(data, value, error);
    case MessageType::Other:
        // Structurally valid, but not a body this authentication engine acts on.
        return true;
    }
    return false;
}

} // namespace

const char* errorCodeName(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::InvalidDer: return "InvalidDer";
    case ErrorCode::InvalidMessageEncoding: return "InvalidMessageEncoding";
    case ErrorCode::UnsupportedProtocolVersion: return "UnsupportedProtocolVersion";
    case ErrorCode::InvalidHeader: return "InvalidHeader";
    case ErrorCode::InvalidGeneralName: return "InvalidGeneralName";
    case ErrorCode::InvalidBody: return "InvalidBody";
    case ErrorCode::InvalidAlgorithmIdentifier: return "InvalidAlgorithmIdentifier";
    case ErrorCode::UnsupportedProtectionAlgorithm: return "UnsupportedProtectionAlgorithm";
    case ErrorCode::InvalidProtectionParameters: return "InvalidProtectionParameters";
    case ErrorCode::MissingProtection: return "MissingProtection";
    case ErrorCode::MissingProtectionAlgorithm: return "MissingProtectionAlgorithm";
    case ErrorCode::MissingProtectionVerifier: return "MissingProtectionVerifier";
    case ErrorCode::WeakDigestAlgorithm: return "WeakDigestAlgorithm";
    case ErrorCode::UnknownDigestAlgorithm: return "UnknownDigestAlgorithm";
    case ErrorCode::InvalidIterationCount: return "InvalidIterationCount";
    case ErrorCode::IterationCountBelowPolicy: return "IterationCountBelowPolicy";
    case ErrorCode::ProtectionVerificationFailed: return "ProtectionVerificationFailed";
    case ErrorCode::SenderIdentityMismatch: return "SenderIdentityMismatch";
    case ErrorCode::RecipientIdentityMismatch: return "RecipientIdentityMismatch";
    case ErrorCode::MissingMessageTime: return "MissingMessageTime";
    case ErrorCode::InvalidMessageTime: return "InvalidMessageTime";
    case ErrorCode::MessageTimeOutsideWindow: return "MessageTimeOutsideWindow";
    case ErrorCode::MissingTransactionId: return "MissingTransactionId";
    case ErrorCode::TransactionIdMismatch: return "TransactionIdMismatch";
    case ErrorCode::MissingSenderNonce: return "MissingSenderNonce";
    case ErrorCode::RecipNonceMismatch: return "RecipNonceMismatch";
    case ErrorCode::OutboundRecipNonceMismatch: return "OutboundRecipNonceMismatch";
    case ErrorCode::ImplicitConfirmForbidden: return "ImplicitConfirmForbidden";
    case ErrorCode::InvalidImplicitConfirm: return "InvalidImplicitConfirm";
    case ErrorCode::InvalidSessionState: return "InvalidSessionState";
    case ErrorCode::UnexpectedMessageType: return "UnexpectedMessageType";
    case ErrorCode::MissingCertificateConfirmation: return "MissingCertificateConfirmation";
    case ErrorCode::CertificateNotIssued: return "CertificateNotIssued";
    case ErrorCode::CertReqIdMismatch: return "CertReqIdMismatch";
    case ErrorCode::CertHashMismatch: return "CertHashMismatch";
    case ErrorCode::UnsupportedCertificateHashAlgorithm: return "UnsupportedCertificateHashAlgorithm";
    case ErrorCode::InvalidCertificateConfirmation: return "InvalidCertificateConfirmation";
    }
    return "UnknownError";
}

const char* messageTypeName(MessageType type) noexcept {
    switch (type) {
    case MessageType::InitialRequest: return "ir";
    case MessageType::InitialResponse: return "ip";
    case MessageType::CertificateRequest: return "cr";
    case MessageType::CertificateResponse: return "cp";
    case MessageType::KeyUpdateRequest: return "kur";
    case MessageType::KeyUpdateResponse: return "kup";
    case MessageType::CertificateConfirm: return "certConf";
    case MessageType::PkiConfirm: return "pkiConf";
    case MessageType::Other: break;
    }
    return "other";
}

ParseResult parsePkiMessage(const ByteBuffer& der) {
    ParseResult result;
    result.message.raw = der;

    if (der.empty()) {
        result.error = {ErrorCode::InvalidDer, "empty input"};
        return result;
    }

    DerElement top;
    if (!detail::parseWholeElement(der, top, result.error)) {
        return result;
    }
    if (!top.isUniversal(16) || !top.constructed) {
        result.error = {ErrorCode::InvalidMessageEncoding,
                        "PKIMessage must be a DER SEQUENCE"};
        return result;
    }

    std::vector<DerElement> children;
    if (!detail::parseChildren(der, top, children, result.error)) {
        return result;
    }
    if (children.size() < 2 || children.size() > 4) {
        result.error = {ErrorCode::InvalidMessageEncoding,
                        "PKIMessage must contain header, body and optional protection/extraCerts"};
        return result;
    }
    if (!children[0].isUniversal(16) || !children[0].constructed) {
        result.error = {ErrorCode::InvalidMessageEncoding, "first PKIMessage field must be PKIHeader"};
        return result;
    }
    if (!parseHeader(der, children[0], result.message.header, result.error)) {
        return result;
    }

    if (children[1].tagClass != 2 || !children[1].constructed) {
        result.error = {ErrorCode::InvalidMessageEncoding,
                        "second PKIMessage field must be PKIBody"};
        return result;
    }
    if (!parseBody(der, children[1], result.message.body, result.error)) {
        return result;
    }

    result.message.hasProtection = false;
    result.message.protection.clear();
    result.message.extraCertificates.clear();
    std::size_t index = 2;
    if (index < children.size() && children[index].isContext(0)) {
        if (!children[index].constructed) {
            result.error = {ErrorCode::InvalidMessageEncoding,
                            "PKIProtection must use an explicit constructed tag"};
            return result;
        }
        std::vector<DerElement> protectionChildren;
        if (!detail::parseChildren(der, children[index], protectionChildren, result.error) ||
            protectionChildren.size() != 1) {
            result.error = {ErrorCode::InvalidMessageEncoding,
                            "PKIProtection must contain one BIT STRING"};
            return result;
        }
        if (!detail::parseBitString(der, protectionChildren[0],
                                    result.message.protection, result.error)) {
            return result;
        }
        result.message.hasProtection = true;
        ++index;
    }
    if (index < children.size() && children[index].isContext(1)) {
        if (!children[index].constructed) {
            result.error = {ErrorCode::InvalidMessageEncoding,
                            "extraCerts must use an explicit constructed tag"};
            return result;
        }
        std::vector<DerElement> wrapperChildren;
        if (!detail::parseChildren(der, children[index], wrapperChildren, result.error) ||
            wrapperChildren.size() != 1 ||
            !wrapperChildren[0].isUniversal(16) || !wrapperChildren[0].constructed) {
            result.error = {ErrorCode::InvalidMessageEncoding,
                            "extraCerts must contain a non-empty SEQUENCE"};
            return result;
        }
        std::vector<DerElement> certificates;
        if (!detail::parseChildren(der, wrapperChildren[0], certificates, result.error) ||
            certificates.empty()) {
            result.error = {ErrorCode::InvalidMessageEncoding,
                            "extraCerts must contain a non-empty SEQUENCE"};
            return result;
        }
        result.message.extraCertificates =
            detail::toBytes(der, children[index]);
        ++index;
    }
    if (index != children.size()) {
        result.error = {ErrorCode::InvalidMessageEncoding,
                        "unexpected or out-of-order PKIMessage field"};
        return result;
    }

    result.message.protectedContent = slice(der, children[0].begin, children[1].end);
    result.ok = true;
    result.error = {};
    return result;
}

namespace detail {

bool decodeProtectionParameters(const AlgorithmIdentifier& algorithm,
                                ProtectionMechanism& mechanism,
                                std::optional<PbmpParameters>& pbmp,
                                std::optional<Pbmac1Parameters>& pbmac1,
                                Error& error) {
    DecodedProtection decoded;
    if (!decodeProtection(algorithm, decoded, error)) {
        return false;
    }
    mechanism = decoded.mechanism;
    pbmp = std::move(decoded.pbmp);
    pbmac1 = std::move(decoded.pbmac1);
    return true;
}

std::optional<HashAlgorithm> certificateSignatureHash(const ByteBuffer& certificateDer) {
    DerElement certificate;
    Error ignored;
    if (!parseWholeElement(certificateDer, certificate, ignored) ||
        !certificate.isUniversal(16) || !certificate.constructed) {
        return std::nullopt;
    }

    std::vector<DerElement> children;
    if (!parseChildren(certificateDer, certificate, children, ignored) ||
        children.size() < 2 || !children[1].isUniversal(16) ||
        !children[1].constructed) {
        return std::nullopt;
    }

    AlgorithmIdentifier signatureAlgorithm;
    if (!parseAlgorithmIdentifier(certificateDer, children[1],
                                  signatureAlgorithm, ignored)) {
        return std::nullopt;
    }
    if (signatureAlgorithm.oid == "1.3.101.112") {
        // RFC 9481 requires SHA-512 for certHash with Ed25519.
        return HashAlgorithm::Sha512;
    }
    auto inferred = hashAlgorithmFromOid(signatureAlgorithm.oid);
    if (inferred) {
        return inferred;
    }
    // A parseable but unrecognized signature algorithm requires an explicit
    // RFC 9480 hashAlg. Returning Unknown prevents a silent SHA-256 fallback.
    return HashAlgorithm::Unknown;
}

} // namespace detail
} // namespace cmp
