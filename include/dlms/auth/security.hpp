#pragma once

#include <cstdint>

#include "dlms/auth/common.hpp"
#include "dlms/auth/crypto.hpp"

namespace dlms {
namespace auth {

constexpr std::uint8_t glo_initiate_request_tag = 0x21;
constexpr std::uint8_t glo_initiate_response_tag = 0x22;
constexpr std::uint8_t glo_get_request_tag = 0xC8;
constexpr std::uint8_t glo_get_response_tag = 0xCC;
constexpr std::uint8_t glo_set_request_tag = 0xC9;
constexpr std::uint8_t glo_set_response_tag = 0xCD;
constexpr std::uint8_t glo_event_notification_request_tag = 0xCA;
constexpr std::uint8_t glo_event_notification_response_tag = 0xCE;
constexpr std::uint8_t glo_action_request_tag = 0xCB;
constexpr std::uint8_t glo_action_response_tag = 0xCF;

enum class ProtectedServiceClass {
    InitiateRequest,
    InitiateResponse,
    GetRequest,
    GetResponse,
    SetRequest,
    SetResponse,
    EventNotificationRequest,
    EventNotificationResponse,
    ActionRequest,
    ActionResponse,
    Unknown
};

struct SecurityControl {
    bool authenticated = false;
    bool encrypted = false;
    bool compressed = false;
    bool broadcast_key_set = false;
    SecuritySuite suite = SecuritySuite::Suite0;
    std::uint8_t raw = 0;
};

Result<SecurityControl> decode_security_control(std::uint8_t raw);

std::uint8_t encode_security_control(const SecurityControl& control);

struct SecurityPolicy {
    bool require_authentication = true;
    bool require_encryption = true;
    bool allow_compression = false;
    bool allow_broadcast_key_set = false;
};

Status enforce_security_policy(const SecurityControl& control,
                               const SecurityPolicy& policy);

struct ProtectedFrame {
    std::uint8_t tag = 0;
    SecurityControl control;
    std::uint32_t invocation_counter = 0;
    Bytes payload;
    Tag12 authentication_tag{};
};

bool is_supported_protected_tag(std::uint8_t tag);

ProtectedServiceClass classify_protected_tag(std::uint8_t tag);

Result<ProtectedFrame> parse_protected_frame(const Bytes& input);

Bytes build_protected_frame(std::uint8_t tag, const SecurityControl& control,
                            std::uint32_t invocation_counter, const Bytes& payload,
                            const Tag12& authentication_tag);

Bytes build_gcm_iv(const SystemTitle& sender_title, std::uint32_t invocation_counter);

Bytes build_gcm_aad(std::uint8_t raw_security_control,
                    const Bytes& authentication_key);

}  // namespace auth
}  // namespace dlms
