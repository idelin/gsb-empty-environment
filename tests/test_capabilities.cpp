#include "spdmv_test.hpp"

#include "spdmv/spdmv.hpp"

using namespace spdmv;

SPDMV_TEST(capability_full_legal_matrix) {
    // Every named capability in one consistent, dependency-satisfying mask:
    // cert+challenge+measurement, encrypted+MAC transport, mutual auth,
    // DHE key exchange, PSK field, heartbeat/update and handshake-in-clear.
    uint32_t flags = CAP_CERT | CAP_CHAL | CAP_MEAS | CAP_MEAS_FRESH |
                     CAP_ENCRYPT | CAP_MAC | CAP_MUT_AUTH | CAP_KEY_EX |
                     CAP_PSK | CAP_HEARTBEAT | CAP_KEY_UPDATE |
                     CAP_HANDSHAKE_IN_CLEAR;
    CapabilityReport report;
    Status st = validateCapabilityMatrix(flags, &report);
    CHECK_STATUS_OK(st);
    CHECK_TRUE(report.valid);
    CHECK_EQ(report.violations.size(), 0u);

    // The minimal legal session-establishment mask used by the handshake test.
    uint32_t minimal = CAP_CERT | CAP_CHAL | CAP_MEAS | CAP_ENCRYPT |
                       CAP_MAC | CAP_KEY_EX;
    CHECK_STATUS_OK(validateCapabilityMatrix(minimal));
}

SPDMV_TEST(capability_key_ex_without_encrypt_or_mac_rejected) {
    // Headline downgrade defect from the task: KEY_EX_CAP declared while
    // neither ENCRYPT_CAP nor MAC_CAP is enabled.
    uint32_t flags = CAP_CERT | CAP_CHAL | CAP_MEAS | CAP_KEY_EX;
    CapabilityReport report;
    Status st = validateCapabilityMatrix(flags, &report);
    CHECK_ERROR_CODE(st, CapabilityViolation);
    CHECK_FALSE(report.valid);
    bool found = false;
    for (const auto& v : report.violations) {
        if (v.find("KEY_EX_CAP requires ENCRYPT_CAP or MAC_CAP") != std::string::npos)
            found = true;
    }
    CHECK_TRUE(found);

    // Either transport flag alone satisfies the prerequisite.
    CHECK_STATUS_OK(validateCapabilityMatrix(CAP_KEY_EX | CAP_ENCRYPT));
    CHECK_STATUS_OK(validateCapabilityMatrix(CAP_KEY_EX | CAP_MAC));
}

SPDMV_TEST(capability_psk_without_transport_rejected) {
    uint32_t flags = CAP_PSK | CAP_CERT;
    CapabilityReport report;
    CHECK_ERROR_CODE(validateCapabilityMatrix(flags, &report), CapabilityViolation);
    bool found = false;
    for (const auto& v : report.violations)
        if (v.find("PSK_CAP requires ENCRYPT_CAP or MAC_CAP") != std::string::npos)
            found = true;
    CHECK_TRUE(found);
    CHECK_STATUS_OK(validateCapabilityMatrix(CAP_PSK | CAP_ENCRYPT | CAP_MAC));
}

SPDMV_TEST(capability_handshake_in_clear_requires_key_ex) {
    uint32_t flags = CAP_HANDSHAKE_IN_CLEAR | CAP_ENCRYPT | CAP_MAC;
    CapabilityReport report;
    CHECK_ERROR_CODE(validateCapabilityMatrix(flags, &report), CapabilityViolation);
    bool found = false;
    for (const auto& v : report.violations)
        if (v.find("HANDSHAKE_IN_THE_CLEAR_CAP requires KEY_EX_CAP") !=
            std::string::npos)
            found = true;
    CHECK_TRUE(found);

    // Legal when KEY_EX is also present.
    CHECK_STATUS_OK(validateCapabilityMatrix(
        CAP_HANDSHAKE_IN_CLEAR | CAP_KEY_EX | CAP_ENCRYPT | CAP_MAC));
}

SPDMV_TEST(capability_cert_and_pubkey_id_mutually_exclusive) {
    uint32_t flags = CAP_CERT | CAP_PUB_KEY_ID | CAP_CHAL | CAP_ENCRYPT |
                     CAP_MAC | CAP_KEY_EX;
    CapabilityReport report;
    CHECK_ERROR_CODE(validateCapabilityMatrix(flags, &report), CapabilityViolation);
    bool found = false;
    for (const auto& v : report.violations)
        if (v.find("mutually exclusive") != std::string::npos) found = true;
    CHECK_TRUE(found);
}

SPDMV_TEST(capability_chal_requires_identity_anchor) {
    CHECK_ERROR_CODE(validateCapabilityMatrix(CAP_CHAL), CapabilityViolation);
    CHECK_STATUS_OK(validateCapabilityMatrix(CAP_CHAL | CAP_PUB_KEY_ID));
    CHECK_STATUS_OK(validateCapabilityMatrix(CAP_CHAL | CAP_CERT));
}

SPDMV_TEST(capability_session_services_require_session) {
    CHECK_ERROR_CODE(validateCapabilityMatrix(CAP_HEARTBEAT), CapabilityViolation);
    CHECK_ERROR_CODE(validateCapabilityMatrix(CAP_KEY_UPDATE), CapabilityViolation);
    CHECK_STATUS_OK(validateCapabilityMatrix(CAP_HEARTBEAT | CAP_KEY_EX |
                                             CAP_ENCRYPT | CAP_MAC));
    CHECK_STATUS_OK(validateCapabilityMatrix(CAP_KEY_UPDATE | CAP_PSK |
                                             CAP_ENCRYPT));
}

SPDMV_TEST(capability_meas_fresh_requires_meas) {
    CHECK_ERROR_CODE(validateCapabilityMatrix(CAP_MEAS_FRESH), CapabilityViolation);
    CHECK_STATUS_OK(validateCapabilityMatrix(CAP_MEAS_FRESH | CAP_MEAS));
}

SPDMV_TEST(capability_reserved_bits_rejected) {
    // Reserved hole bit 0.
    CHECK_ERROR_CODE(validateCapabilityMatrix(CAP_KEY_EX | CAP_ENCRYPT | 0x1u),
                     CapabilityViolation);
    // Reserved hole bit 5.
    CHECK_ERROR_CODE(validateCapabilityMatrix(CAP_KEY_EX | CAP_ENCRYPT |
                                              (1u << 5)),
                     CapabilityViolation);
    // Undefined high bit (bit 31).
    CHECK_ERROR_CODE(validateCapabilityMatrix(CAP_KEY_EX | CAP_ENCRYPT |
                                              (1u << 31)),
                     CapabilityViolation);
}

SPDMV_TEST(capability_parse_then_matrix_end_to_end) {
    // Craft a CAPABILITIES response carrying the illegal KEY_EX-without-MAC
    // combination and run the full parse + matrix path used by the verifier.
    Bytes msg = buildCapabilitiesResponse(SPDM_VER_1_2, 18,
                                          CAP_KEY_EX | CAP_CERT | CAP_CHAL |
                                              CAP_MEAS);
    CapabilitiesResponse parsed;
    CHECK_STATUS_OK(parseCapabilitiesResponse(msg, parsed));
    CHECK_ERROR_CODE(validateCapabilityMatrix(parsed), CapabilityViolation);

    // The legal sibling passes both stages.
    Bytes legal = buildCapabilitiesResponse(
        SPDM_VER_1_2, 18, CAP_KEY_EX | CAP_CERT | CAP_CHAL | CAP_MEAS |
                              CAP_ENCRYPT | CAP_MAC);
    CapabilitiesResponse legalParsed;
    CHECK_STATUS_OK(parseCapabilitiesResponse(legal, legalParsed));
    CHECK_STATUS_OK(validateCapabilityMatrix(legalParsed));

    auto names = capabilityNames(
        CAP_CERT | CAP_CHAL | CAP_MEAS | CAP_KEY_EX | CAP_PSK |
        CAP_HANDSHAKE_IN_CLEAR);
    CHECK_TRUE(names.size() >= 5);
}
