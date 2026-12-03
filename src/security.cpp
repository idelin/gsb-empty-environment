#include "dlms/auth/security.hpp"

#include "dlms/auth/ber.hpp"

namespace dlms {
namespace auth {

Result<SecurityControl> decode_security_control(std::uint8_t raw) {
    SecurityControl control;
    control.raw = raw;
    control.authenticated = (raw & 0x10U) != 0;
    control.encrypted = (raw & 0x20U) != 0;
    control.broadcast_key_set = (raw & 0x40U) != 0;
    control.compressed = (raw & 0x80U) != 0;

    const std::uint8_t suite_id = static_cast<std::uint8_t>(raw & 0x0FU);
    if (suite_id > 2) {
        return Result<SecurityControl>::failure(
            ErrorCode::UnsupportedSecuritySuite,
            "Security Control references an unsupported security suite");
    }
    control.suite = static_cast<SecuritySuite>(suite_id);
    return Result<SecurityControl>::success(control);
}

std::uint8_t encode_security_control(const SecurityControl& control) {
    std::uint8_t raw = static_cast<std::uint8_t>(control.suite) & 0x0FU;
    if (control.authenticated) {
        raw = static_cast<std::uint8_t>(raw | 0x10U);
    }
    if (control.encrypted) {
        raw = static_cast<std::uint8_t>(raw | 0x20U);
    }
    if (control.broadcast_key_set) {
        raw = static_cast<std::uint8_t>(raw | 0x40U);
    }
    if (control.compressed) {
        raw = static_cast<std::uint8_t>(raw | 0x80U);
    }
    return raw;
}

Status enforce_security_policy(const SecurityControl& control,
                               const SecurityPolicy& policy) {
    if (policy.require_authentication && !control.authenticated) {
        return Status::failure(
            ErrorCode::AuthenticationBitRequired,
            "Security policy requires the authentication bit");
    }
    if (policy.require_encryption && !control.encrypted) {
        return Status::failure(
            ErrorCode::SecurityPolicyViolation,
            "Security policy requires encryption; authentication-only frame is a downgrade");
    }
    if (!policy.allow_compression && control.compressed) {
        return Status::failure(
            ErrorCode::SecurityPolicyViolation,
            "Compressed protected frames are not accepted by this association");
    }
    if (!policy.allow_broadcast_key_set && control.broadcast_key_set) {
        return Status::failure(
            ErrorCode::SecurityPolicyViolation,
            "Broadcast key-set frames are not valid on a unicast association");
    }
    return Status::success();
}

bool is_supported_protected_tag(std::uint8_t tag) {
    switch (tag) {
        case glo_initiate_request_tag:
        case glo_initiate_response_tag:
        case glo_get_request_tag:
        case glo_get_response_tag:
        case glo_set_request_tag:
        case glo_set_response_tag:
        case glo_event_notification_request_tag:
        case glo_event_notification_response_tag:
        case glo_action_request_tag:
        case glo_action_response_tag:
            return true;
        default:
            return false;
    }
}

ProtectedServiceClass classify_protected_tag(std::uint8_t tag) {
    switch (tag) {
        case glo_initiate_request_tag:
            return ProtectedServiceClass::InitiateRequest;
        case glo_initiate_response_tag:
            return ProtectedServiceClass::InitiateResponse;
        case glo_get_request_tag:
            return ProtectedServiceClass::GetRequest;
        case glo_get_response_tag:
            return ProtectedServiceClass::GetResponse;
        case glo_set_request_tag:
            return ProtectedServiceClass::SetRequest;
        case glo_set_response_tag:
            return ProtectedServiceClass::SetResponse;
        case glo_event_notification_request_tag:
            return ProtectedServiceClass::EventNotificationRequest;
        case glo_event_notification_response_tag:
            return ProtectedServiceClass::EventNotificationResponse;
        case glo_action_request_tag:
            return ProtectedServiceClass::ActionRequest;
        case glo_action_response_tag:
            return ProtectedServiceClass::ActionResponse;
        default:
            return ProtectedServiceClass::Unknown;
    }
}

Result<ProtectedFrame> parse_protected_frame(const Bytes& input) {
    constexpr std::size_t fixed_overhead = 1 + 1 + 4 + 12;
    if (input.size() < fixed_overhead) {
        return Result<ProtectedFrame>::failure(
            ErrorCode::MalformedProtectedFrame,
            "Protected frame is shorter than the Security Header and GMAC tag");
    }
    if (!is_supported_protected_tag(input[0])) {
        return Result<ProtectedFrame>::failure(
            ErrorCode::MalformedProtectedFrame,
            "Unsupported global-ciphering APDU tag");
    }

    auto control = decode_security_control(input[1]);
    if (!control) {
        return Result<ProtectedFrame>::failure(control.status.code,
                                               control.status.message);
    }

    ProtectedFrame frame;
    frame.tag = input[0];
    frame.control = control.value;
    frame.invocation_counter = read_u32_be(input.data() + 2);

    const std::size_t payload_length = input.size() - fixed_overhead;
    if (payload_length == 0) {
        return Result<ProtectedFrame>::failure(
            ErrorCode::MalformedProtectedFrame, "Protected frame has no payload");
    }
    frame.payload.assign(input.begin() + 6, input.begin() + 6 +
                                                  static_cast<std::ptrdiff_t>(payload_length));
    for (std::size_t i = 0; i < frame.authentication_tag.size(); ++i) {
        frame.authentication_tag[i] = input[6 + payload_length + i];
    }
    return Result<ProtectedFrame>::success(std::move(frame));
}

Bytes build_protected_frame(std::uint8_t tag, const SecurityControl& control,
                            std::uint32_t invocation_counter, const Bytes& payload,
                            const Tag12& authentication_tag) {
    Bytes output;
    output.push_back(tag);
    output.push_back(encode_security_control(control));
    Bytes counter = write_u32_be(invocation_counter);
    output.insert(output.end(), counter.begin(), counter.end());
    output.insert(output.end(), payload.begin(), payload.end());
    output.insert(output.end(), authentication_tag.begin(), authentication_tag.end());
    return output;
}

Bytes build_gcm_iv(const SystemTitle& sender_title, std::uint32_t invocation_counter) {
    Bytes iv = sender_title.toBytes();
    Bytes counter = write_u32_be(invocation_counter);
    iv.insert(iv.end(), counter.begin(), counter.end());
    return iv;
}

Bytes build_gcm_aad(std::uint8_t raw_security_control,
                    const Bytes& authentication_key) {
    Bytes aad;
    aad.push_back(raw_security_control);
    aad.insert(aad.end(), authentication_key.begin(), authentication_key.end());
    return aad;
}

}  // namespace auth
}  // namespace dlms
