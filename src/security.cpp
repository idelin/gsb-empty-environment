#include "dlms/security.hpp"
#include "dlms/constants.hpp"
#include "dlms/aarq.hpp"

#include <cstring>

namespace dlms {

Result<SecurityControl> SecurityControl::parse(std::uint8_t byte) {
    SecurityControl sc;
    sc.raw = byte;
    sc.suite = static_cast<std::uint8_t>(byte & constants::kScSuiteMask);
    sc.authentication = (byte & constants::kScAuthentication) != 0;
    sc.encryption = (byte & constants::kScEncryption) != 0;
    sc.broadcast_key_set = (byte & constants::kScKeySetBroadcast) != 0;
    sc.compression = (byte & constants::kScCompression) != 0;
    if (sc.suite > constants::kMaxSecuritySuite) {
        return make_fail<SecurityControl>(
            ErrorCode::UnsupportedSecuritySuite,
            "Security Control suite id " + std::to_string(sc.suite) +
                " is not one of Suite 0/1/2");
    }
    return make_ok(sc);
}

std::uint8_t SecurityControl::encode() const {
    std::uint8_t byte = static_cast<std::uint8_t>(suite & constants::kScSuiteMask);
    if (authentication) byte |= constants::kScAuthentication;
    if (encryption) byte |= constants::kScEncryption;
    if (broadcast_key_set) byte |= constants::kScKeySetBroadcast;
    if (compression) byte |= constants::kScCompression;
    return byte;
}

Bytes SecurityHeader::bytes() const {
    Bytes out;
    out.push_back(control.encode());
    write_be32(out, invocation_counter);
    return out;
}

bool is_known_glo_tag(std::uint8_t tag) {
    switch (tag) {
        case constants::kGloInitiateRequest:
        case constants::kGloInitiateResponse:
        case constants::kGloReadRequest:
        case constants::kGloReadResponse:
        case constants::kGloWriteRequest:
        case constants::kGloWriteResponse:
        case constants::kGloActionRequest:
        case constants::kGloActionResponse:
            return true;
        default:
            return false;
    }
}

Result<GloFrame> parse_glo_frame(ByteView frame) {
    if (frame.size() < 2) {
        return make_fail<GloFrame>(ErrorCode::Truncated, "glo frame too short for tag+length");
    }

    std::size_t pos = 0;
    ber::Tlv outer;
    ErrorInfo err;
    if (!ber::read_tlv(frame, pos, outer, err)) {
        return make_fail<GloFrame>(err.code, err.message);
    }
    if (pos != frame.size()) {
        return make_fail<GloFrame>(ErrorCode::MalformedApdu,
                                   "trailing bytes after global protection frame");
    }

    ByteView content = outer.content;
    // SC(1) + IC(4) + payload(N) + Tag(12); minimum N == 0 gives 17 bytes.
    constexpr std::size_t kHeaderAndTag = 1 + kInvocationCounterSize + kGmacTagSize;
    if (content.size() < kHeaderAndTag) {
        return make_fail<GloFrame>(
            ErrorCode::Truncated,
            "glo content shorter than SC(1)+IC(4)+GMAC tag(12): " +
                std::to_string(content.size()) + " bytes");
    }

    auto sc_result = SecurityControl::parse(content[0]);
    if (!sc_result.ok()) {
        return make_fail<GloFrame>(sc_result.error().code, sc_result.error().message);
    }

    GloFrame glo;
    glo.raw = frame;
    glo.apdu_tag = outer.tag;
    glo.outer_header_length = outer.header_length;
    glo.control = sc_result.value();
    glo.ic = read_be32(content.data() + 1);

    std::size_t tag_offset = content.size() - kGmacTagSize;
    glo.payload = content.sub(5, tag_offset - 5);
    glo.tag = content.sub(tag_offset, kGmacTagSize);
    return make_ok(std::move(glo));
}

Result<Bytes> build_gcm_iv(ByteView sender_title, std::uint32_t ic) {
    Status title_check = validate_system_title(sender_title, "Sender System Title");
    if (!title_check.ok()) {
        return make_fail<Bytes>(title_check.error().code, title_check.error().message);
    }
    Bytes iv;
    iv.reserve(kGcmIvSize);
    iv.insert(iv.end(), sender_title.begin(), sender_title.end());
    write_be32(iv, ic);
    if (iv.size() != kGcmIvSize) {
        return make_fail<Bytes>(ErrorCode::InternalError, "bad IV size");
    }
    return make_ok(std::move(iv));
}

Bytes build_gcm_aad(std::uint8_t security_control, ByteView authentication_key) {
    Bytes aad;
    aad.reserve(1 + authentication_key.size());
    aad.push_back(security_control);
    aad.insert(aad.end(), authentication_key.begin(), authentication_key.end());
    return aad;
}

Result<HlsToken> parse_hls_token(ByteView token) {
    if (token.size() != 1 + kInvocationCounterSize + kGmacTagSize) {
        return make_fail<HlsToken>(ErrorCode::BadTagLength,
                                   "HLS token must be exactly 17 bytes (SC||IC||T), got " +
                                       std::to_string(token.size()));
    }
    HlsToken parsed;
    parsed.raw = token;
    parsed.security_control = token[0];
    parsed.ic = read_be32(token.data() + 1);
    parsed.tag = token.sub(5, kGmacTagSize);
    return make_ok(parsed);
}

namespace {

// xDLMS ACTION_REQUEST content is positional A-XDR after the outer tag and
// BER length: invoke-id(1) class-id(2 BE) instance-id(6) method-id(1)
// parameters(Data...).
Status parse_action_fields(ByteView content, bool is_request,
                          ActionRequestInfo& request, ActionResponseInfo& response) {
    if (content.size() < 1) {
        return fail_status(ErrorCode::BadAxdr, "action APDU missing invoke id");
    }
    std::size_t p = 0;
    std::uint8_t invoke = content[p++];

    if (is_request) {
        if (content.size() - p < 2 + 6 + 1) {
            return fail_status(ErrorCode::BadAxdr, "ACTION_REQUEST too short for fixed fields");
        }
        request.invoke_id_and_priority = invoke;
        request.class_id = read_be16(content.data() + p);
        p += 2;
        request.instance_id = Bytes(content.begin() + p, content.begin() + p + 6);
        p += 6;
        request.method_id = content[p++];
        request.parameters = content.sub(p, content.size() - p);
        return ok_status();
    }

    // ACTION_RESPONSE: invoke-id(1) action-result(1) parameters(Data...).
    if (content.size() - p < 1) {
        return fail_status(ErrorCode::BadAxdr, "ACTION_RESPONSE missing result");
    }
    response.invoke_id_and_priority = invoke;
    response.result = content[p++];
    response.parameters = content.sub(p, content.size() - p);
    return ok_status();
}

}  // namespace

Result<ActionRequestInfo> parse_action_request(ByteView apdu) {
    std::size_t pos = 0;
    ber::Tlv outer;
    ErrorInfo err;
    if (!ber::read_tlv(apdu, pos, outer, err)) {
        return make_fail<ActionRequestInfo>(err.code, err.message);
    }
    if (outer.tag != constants::kActionRequestTag) {
        return make_fail<ActionRequestInfo>(ErrorCode::BadTag,
                                           "expected ACTION_REQUEST tag 0xC3, got 0x" +
                                               hex_encode(ByteView(&outer.tag, 1)));
    }
    ActionRequestInfo info;
    ActionResponseInfo unused;
    Status status = parse_action_fields(outer.content, true, info, unused);
    if (!status.ok()) return make_fail<ActionRequestInfo>(status.error().code,
                                                         status.error().message);
    return make_ok(std::move(info));
}

Result<ActionResponseInfo> parse_action_response(ByteView apdu) {
    std::size_t pos = 0;
    ber::Tlv outer;
    ErrorInfo err;
    if (!ber::read_tlv(apdu, pos, outer, err)) {
        return make_fail<ActionResponseInfo>(err.code, err.message);
    }
    if (outer.tag != constants::kActionResponseTag) {
        return make_fail<ActionResponseInfo>(ErrorCode::BadTag,
                                             "expected ACTION_RESPONSE tag 0xC4, got 0x" +
                                                 hex_encode(ByteView(&outer.tag, 1)));
    }
    ActionRequestInfo unused;
    ActionResponseInfo info;
    Status status = parse_action_fields(outer.content, false, unused, info);
    if (!status.ok()) return make_fail<ActionResponseInfo>(status.error().code,
                                                           status.error().message);
    return make_ok(std::move(info));
}

Result<Bytes> extract_axdr_octet_string(ByteView data) {
    if (data.empty() || data[0] != constants::kAxdrOctetString) {
        return make_fail<Bytes>(ErrorCode::BadAxdr,
                                "A-XDR parameter is not an octet-string (tag 0x09)");
    }
    std::size_t p = 1;
    std::size_t length = 0;
    std::size_t length_octets = 0;
    ErrorInfo err;
    if (!ber::read_length(data, p, length, length_octets, err)) {
        return make_fail<Bytes>(err.code, err.message);
    }
    p += length_octets;
    if (length > data.size() - p) {
        return make_fail<Bytes>(ErrorCode::Truncated, "A-XDR octet-string exceeds data");
    }
    return make_ok(data.sub(p, length).to_bytes());
}

Result<Bytes> extract_hls_token_from_parameters(ByteView parameters) {
    // Fast path: a single octet-string Data carrying exactly 17 bytes.
    auto direct = extract_axdr_octet_string(parameters);
    if (direct.ok() && direct.value().size() == 17) {
        return direct;
    }

    // Fallback: scan the A-XDR blob for an octet-string TLV whose value is
    // exactly 17 bytes (handles structure/array wrappers and BER lengths).
    for (std::size_t i = 0; i + 2 < parameters.size(); ++i) {
        if (parameters[i] != constants::kAxdrOctetString) continue;
        std::size_t length = 0;
        std::size_t length_octets = 0;
        ErrorInfo err;
        if (!ber::read_length(parameters, i + 1, length, length_octets, err)) continue;
        std::size_t value_start = i + 1 + length_octets;
        if (length == 17 && value_start + 17 <= parameters.size()) {
            return make_ok(parameters.sub(value_start, 17).to_bytes());
        }
    }
    return make_fail<Bytes>(ErrorCode::MissingField,
                            "no 17-byte SC||IC||T HLS token found in action parameters");
}

}  // namespace dlms
