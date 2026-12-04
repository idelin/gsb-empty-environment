#include "gs2/gss_token.hpp"

#include <vector>

#include "gs2/der.hpp"

namespace gs2 {

namespace {

constexpr std::uint8_t kInitialContextTokenTag = 0x60;  // [APPLICATION 0]
constexpr std::uint8_t kOidTag = 0x06;                   // UNIVERSAL OID
constexpr std::uint8_t kInnerTokenTag = 0xA0;            // [0] CONSTRUCTED

}  // namespace

Gs2Error parseInitialContextToken(std::string_view token,
                                  InitialContextToken& parsed) {
    if (token.empty()) {
        return Gs2Error::EmptyInput;
    }

    DerTlv outer;
    Gs2Error error = readTlv(token, outer);
    if (error != Gs2Error::Ok) {
        return error;
    }
    if (outer.tag != kInitialContextTokenTag) {
        return Gs2Error::InvalidDer;
    }
    if (outer.totalLength != token.size()) {
        return Gs2Error::InvalidDer;  // trailing bytes after outer token
    }

    std::string_view body = tlvContent(token, outer);
    if (body.empty()) {
        return Gs2Error::InvalidDer;
    }

    DerTlv mechTlv;
    error = readTlv(body, mechTlv);
    if (error != Gs2Error::Ok) {
        return error;
    }
    if (mechTlv.tag != kOidTag || mechTlv.contentLength == 0) {
        return Gs2Error::InvalidDer;
    }

    const std::string_view mechContent = tlvContent(body, mechTlv);
    std::vector<std::uint8_t> oidBytes(mechContent.begin(), mechContent.end());
    Oid mechanism;
    error = Oid::fromContent(std::move(oidBytes), mechanism);
    if (error != Gs2Error::Ok) {
        return error;
    }

    std::string_view rest = body.substr(mechTlv.totalLength);
    if (rest.empty()) {
        return Gs2Error::Truncated;  // innerContextToken is mandatory
    }

    DerTlv innerTlv;
    error = readTlv(rest, innerTlv);
    if (error != Gs2Error::Ok) {
        return error;
    }
    if (innerTlv.tag != kInnerTokenTag || innerTlv.contentLength == 0) {
        return Gs2Error::InvalidDer;
    }

    // Any further optional fields must themselves be well-formed TLVs.
    std::string_view remaining = rest.substr(innerTlv.totalLength);
    while (!remaining.empty()) {
        DerTlv extra;
        error = readTlv(remaining, extra);
        if (error != Gs2Error::Ok) {
            return error;
        }
        remaining.remove_prefix(extra.totalLength);
    }

    parsed.mechanism = std::move(mechanism);
    parsed.innerToken = tlvContent(rest, innerTlv);
    return Gs2Error::Ok;
}

}  // namespace gs2
