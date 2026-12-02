#include "dlms/aarq.hpp"
#include "dlms/constants.hpp"

#include <cstdio>

namespace dlms {

ApplicationContextKind classify_application_context(const std::string& oid) {
    using constants::kOidLnNoCiphering;
    using constants::kOidLnWithCiphering;
    using constants::kOidSnNoCiphering;
    using constants::kOidSnWithCiphering;
    if (oid == kOidLnWithCiphering) return ApplicationContextKind::LnWithCiphering;
    if (oid == kOidLnNoCiphering) return ApplicationContextKind::LnNoCiphering;
    if (oid == kOidSnWithCiphering) return ApplicationContextKind::SnWithCiphering;
    if (oid == kOidSnNoCiphering) return ApplicationContextKind::SnNoCiphering;
    return ApplicationContextKind::Unknown;
}

MechanismKind classify_mechanism(const std::string& oid) {
    if (oid == constants::kOidHlsGmacMechanism5 ||
        oid == constants::kOidHlsGmacLegacyAlias) {
        return MechanismKind::HlsGmacMechanism5;
    }
    return MechanismKind::Unknown;
}

Status validate_challenge(ByteView challenge, const char* direction) {
    if (challenge.size() < kMinChallengeSize) {
        return fail_status(ErrorCode::WeakChallenge,
                           std::string(direction) + " challenge too short: " +
                               std::to_string(challenge.size()) + " octets (minimum 8)");
    }
    if (challenge.size() > kMaxChallengeSize) {
        return fail_status(ErrorCode::ChallengeTooLong,
                           std::string(direction) + " challenge too long: " +
                               std::to_string(challenge.size()) + " octets (maximum 64)");
    }
    return ok_status();
}

Status validate_system_title(ByteView title, const char* field_name) {
    if (title.size() != kSystemTitleSize) {
        return fail_status(ErrorCode::BadSystemTitleLength,
                           std::string(field_name) + " System Title must be exactly 8 bytes, got " +
                               std::to_string(title.size()));
    }
    return ok_status();
}

namespace {

// Walks the SEQUENCE content of an AARQ/AARE and fills AssociationData.
// `is_aarq` selects the ACSE field tag map (AARQ mechanism=[2]/auth=[3]/
// caller title=[4]/called title=[8]; AARE result=[2]/diagnostic=[3]/
// responder title=[4]/mechanism=[9]/responding auth=[10]).
Status parse_association_content(ByteView content, bool is_aarq, AssociationData& out) {
    std::size_t pos = 0;
    while (pos < content.size()) {
        ber::Tlv tlv;
        ErrorInfo err;
        if (!ber::read_tlv(content, pos, tlv, err)) {
            return Status(err);
        }

        if (!ber::is_context_tag(tlv.tag)) {
            // Skip non-context fields (e.g. universal wrappers) defensively.
            continue;
        }

        const std::uint8_t number = ber::tag_number(tlv.tag);

        // Application context name is [1] in both AARQ and AARE.
        if (number == 1) {
            auto oid = ber::read_oid_value(tlv.content);
            if (!oid.ok()) return Status(oid.error());
            out.application_context_oid = oid.value().dotted();
            continue;
        }

        if (is_aarq) {
            switch (number) {
                case 2: {  // authentication-mechanism-name
                    auto oid = ber::read_oid_value(tlv.content);
                    if (!oid.ok()) return Status(oid.error());
                    out.mechanism_oid = oid.value().dotted();
                    break;
                }
                case 3: {  // calling-authentication-value (CtoS)
                    auto value = ber::read_octet_value(tlv.content);
                    if (!value.ok()) return Status(value.error());
                    out.calling_authentication_value = std::move(value.value());
                    break;
                }
                case 4: {  // calling-AP-title (client System Title)
                    auto value = ber::read_octet_value(tlv.content);
                    if (!value.ok()) return Status(value.error());
                    out.calling_ap_title = std::move(value.value());
                    break;
                }
                case 8: {  // called-AP-title (server System Title)
                    auto value = ber::read_octet_value(tlv.content);
                    if (!value.ok()) return Status(value.error());
                    out.called_ap_title = std::move(value.value());
                    break;
                }
                default:
                    break;
            }
        } else {
            switch (number) {
                case 2: {  // AssociationResult
                    auto value = ber::read_integer_value(tlv.content);
                    if (!value.ok()) return Status(value.error());
                    out.has_result = true;
                    out.association_result = value.value();
                    break;
                }
                case 3: {  // source-diagnostic
                    auto value = ber::read_integer_value(tlv.content);
                    if (!value.ok()) return Status(value.error());
                    out.has_diagnostic = true;
                    out.source_diagnostic = value.value();
                    break;
                }
                case 4: {  // responding-AP-title (server System Title)
                    auto value = ber::read_octet_value(tlv.content);
                    if (!value.ok()) return Status(value.error());
                    out.responding_ap_title = std::move(value.value());
                    break;
                }
                case 9: {  // authentication-mechanism-name
                    auto oid = ber::read_oid_value(tlv.content);
                    if (!oid.ok()) return Status(oid.error());
                    out.mechanism_oid = oid.value().dotted();
                    break;
                }
                case 10: {  // responding-authentication-value (StoC)
                    auto value = ber::read_octet_value(tlv.content);
                    if (!value.ok()) return Status(value.error());
                    out.responding_authentication_value = std::move(value.value());
                    break;
                }
                default:
                    break;
            }
        }
    }
    return ok_status();
}

Result<AssociationData> parse_association_apdu(ByteView apdu, std::uint8_t expected_tag,
                                              bool is_aarq) {
    if (apdu.empty()) {
        return make_fail<AssociationData>(ErrorCode::MalformedApdu, "empty APDU");
    }
    if (apdu[0] != expected_tag) {
        return make_fail<AssociationData>(ErrorCode::BadTag,
                                      std::string("expected APDU tag 0x") +
                                          hex_encode(ByteView(&expected_tag, 1)) +
                                          ", got 0x" + hex_encode(apdu.sub(0, 1)));
    }

    std::size_t pos = 0;
    ber::Tlv outer;
    ErrorInfo err;
    if (!ber::read_tlv(apdu, pos, outer, err)) {
        return make_fail<AssociationData>(err.code, err.message);
    }
    if (pos != apdu.size()) {
        return make_fail<AssociationData>(ErrorCode::MalformedApdu,
                                     "trailing bytes after association APDU");
    }

    AssociationData data;
    Status status = parse_association_content(outer.content, is_aarq, data);
    if (!status.ok()) {
        return make_fail<AssociationData>(status.error().code, status.error().message);
    }
    return make_ok(std::move(data));
}

}  // namespace

Result<AarqMessage> parse_aarq(ByteView apdu) {
    auto result = parse_association_apdu(apdu, constants::kAarqTag, true);
    if (!result.ok()) {
        return make_fail<AarqMessage>(result.error().code, result.error().message);
    }
    AarqMessage aarq;
    aarq.data = std::move(result.value());
    aarq.tag = constants::kAarqTag;
    aarq.total_length = apdu.size();
    return make_ok(std::move(aarq));
}

Result<AareMessage> parse_aare(ByteView apdu) {
    auto result = parse_association_apdu(apdu, constants::kAareTag, false);
    if (!result.ok()) {
        return make_fail<AareMessage>(result.error().code, result.error().message);
    }
    AareMessage message;
    message.tag = constants::kAareTag;
    message.data = std::move(result.value());
    message.total_length = apdu.size();
    return make_ok(std::move(message));
}

}  // namespace dlms
