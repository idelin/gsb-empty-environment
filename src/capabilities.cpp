#include "spdmv/capabilities.hpp"

#include <cstdio>

#include "spdmv/constants.hpp"

namespace spdmv {

std::vector<std::string> capabilityNames(uint32_t flags) {
    std::vector<std::string> names;
    auto add = [&](uint32_t bit, const char* name) {
        if ((flags & bit) != 0) names.emplace_back(name);
    };
    add(CAP_CERT, "CERT_CAP");
    add(CAP_CHAL, "CHAL_CAP");
    add(CAP_MEAS, "MEAS_CAP");
    add(CAP_MEAS_FRESH, "MEAS_FRESH_CAP");
    add(CAP_ENCRYPT, "ENCRYPT_CAP");
    add(CAP_MAC, "MAC_CAP");
    add(CAP_MUT_AUTH, "MUT_AUTH_CAP");
    add(CAP_KEY_EX, "KEY_EX_CAP");
    if ((flags & CAP_PSK_FIELD_MASK) == CAP_PSK) names.emplace_back("PSK_CAP");
    if ((flags & CAP_PSK_FIELD_MASK) == CAP_PSK_HINT) names.emplace_back("PSK_HINT_CAP");
    if ((flags & CAP_PSK_FIELD_MASK) == CAP_PSK_FIELD_MASK)
        names.emplace_back("PSK_CAP|PSK_HINT_CAP");
    add(CAP_ENCAP, "ENCAP_CAP");
    add(CAP_HEARTBEAT, "HEARTBEAT_CAP");
    add(CAP_KEY_UPDATE, "KEY_UPDATE_CAP");
    add(CAP_HANDSHAKE_IN_CLEAR, "HANDSHAKE_IN_THE_CLEAR_CAP");
    add(CAP_PUB_KEY_ID, "PUB_KEY_ID_CAP");
    return names;
}

Status validateCapabilityMatrix(uint32_t flags, CapabilityReport* report) {
    CapabilityReport local;
    CapabilityReport& r = report != nullptr ? *report : local;
    r.violations.clear();
    r.enabledNames = capabilityNames(flags);

    auto violate = [&](const std::string& message) {
        r.violations.push_back(message);
    };

    // 1. Reserved / undefined flag bits must be zero (includes reserved
    //    holes bit 0 and bit 5 and all bits above the v1.2 defined set).
    uint32_t reserved = flags & CAP_RESERVED_V12_MASK;
    if (reserved != 0) {
        violate("capability Flags contain reserved/undefined bits set: 0x" +
                [](uint32_t v) {
                    char buf[11];
                    std::snprintf(buf, sizeof(buf), "%08X", v);
                    return std::string(buf);
                }(reserved));
    }

    const bool cert = (flags & CAP_CERT) != 0;
    const bool chal = (flags & CAP_CHAL) != 0;
    const bool meas = (flags & CAP_MEAS) != 0;
    const bool measFresh = (flags & CAP_MEAS_FRESH) != 0;
    const bool encrypt = (flags & CAP_ENCRYPT) != 0;
    const bool mac = (flags & CAP_MAC) != 0;
    const bool mutAuth = (flags & CAP_MUT_AUTH) != 0;
    const bool keyEx = (flags & CAP_KEY_EX) != 0;
    const uint32_t pskField = flags & CAP_PSK_FIELD_MASK;
    const bool psk = pskField != 0;
    const bool heartbeat = (flags & CAP_HEARTBEAT) != 0;
    const bool keyUpdate = (flags & CAP_KEY_UPDATE) != 0;
    const bool handshakeInClear = (flags & CAP_HANDSHAKE_IN_CLEAR) != 0;
    const bool pubKeyId = (flags & CAP_PUB_KEY_ID) != 0;

    // 2. Mutual exclusion: certificate chains and raw public-key IDs are
    //    alternative responder identity mechanisms (DSP0274 matrix).
    if (cert && pubKeyId) {
        violate("CERT_CAP and PUB_KEY_ID_CAP are mutually exclusive");
    }

    // 3. Session establishment requires at least one protected transport
    //    capability.  Declaring KEY_EX_CAP without ENCRYPT_CAP/MAC_CAP is the
    //    canonical downgrade-to-unauthenticated-session defect.
    if (keyEx && !encrypt && !mac) {
        violate("KEY_EX_CAP requires ENCRYPT_CAP or MAC_CAP to protect the session");
    }
    if (psk && !encrypt && !mac) {
        violate("PSK_CAP requires ENCRYPT_CAP or MAC_CAP to protect the session");
    }

    // 4. Handshake-in-the-clear is only meaningful together with the DHE
    //    key-exchange capability (DSP0274 conformance assertion).
    if (handshakeInClear && !keyEx) {
        violate("HANDSHAKE_IN_THE_CLEAR_CAP requires KEY_EX_CAP");
    }

    // 5. Challenge authentication needs a responder identity mechanism.
    if (chal && !cert && !pubKeyId) {
        violate("CHAL_CAP requires CERT_CAP or PUB_KEY_ID_CAP");
    }

    // 6. Mutual authentication builds on the responder identity mechanism.
    if (mutAuth && !cert && !pubKeyId) {
        violate("MUT_AUTH_CAP requires CERT_CAP or PUB_KEY_ID_CAP");
    }

    // 7. Measurement freshness is a sub-feature of measurements.
    if (measFresh && !meas) {
        violate("MEAS_FRESH_CAP requires MEAS_CAP");
    }

    // 8. Session-only services require an established SPDM session.
    if (heartbeat && !keyEx && !psk) {
        violate("HEARTBEAT_CAP requires KEY_EX_CAP or PSK_CAP");
    }
    if (keyUpdate && !keyEx && !psk) {
        violate("KEY_UPDATE_CAP requires KEY_EX_CAP or PSK_CAP");
    }

    r.valid = r.violations.empty();
    if (!r.valid) {
        return Status::failure(Error::CapabilityViolation,
                               "illegal SPDM capability mask: " +
                                   r.violations.front());
    }
    return Status::success();
}

Status validateCapabilityMatrix(const CapabilitiesResponse& response,
                               CapabilityReport* report) {
    return validateCapabilityMatrix(response.flags, report);
}

}  // namespace spdmv
