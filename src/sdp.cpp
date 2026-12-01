#include "sbc/sdp.hpp"

#include <cstdlib>
#include <map>

namespace sbc {

namespace {

std::vector<std::string> splitTokens(std::string_view line) {
    std::vector<std::string> tokens;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && isWsp(line[i])) {
            ++i;
        }
        if (i >= line.size()) {
            break;
        }
        std::size_t start = i;
        while (i < line.size() && !isWsp(line[i])) {
            ++i;
        }
        tokens.emplace_back(line.substr(start, i - start));
    }
    return tokens;
}

bool containsTokenCi(const std::vector<std::string>& tokens, std::string_view wanted) {
    for (const std::string& token : tokens) {
        if (iequalsAscii(token, wanted)) {
            return true;
        }
    }
    return false;
}

bool profileAllowed(const std::vector<std::string>& allowed, std::string_view proto) {
    for (const std::string& candidate : allowed) {
        if (iequalsAscii(candidate, proto)) {
            return true;
        }
    }
    return false;
}

bool suiteAllowed(const std::vector<std::string>& allowed, std::string_view suite) {
    const std::string upper = toLowerAscii(suite);
    for (const std::string& candidate : allowed) {
        if (toLowerAscii(candidate) == upper) {
            return true;
        }
    }
    return false;
}

bool isWeakSuite(std::string_view suite) {
    const std::string upper = toLowerAscii(suite);
    // 32-bit authentication tag variants and NULL-cipher suites are weak.
    return endsWithAscii(upper, "_32") ||
           upper.find("null") != std::string::npos ||
           upper.find("des_") != std::string::npos ||
           upper == "aes_cm_128_hmac_sha1_32";
}

bool validSetupValue(std::string_view value) {
    return iequalsAscii(value, "active") || iequalsAscii(value, "passive") ||
           iequalsAscii(value, "actpass") || iequalsAscii(value, "holdconn");
}

bool profileHasSegment(std::string_view proto, std::string_view wanted) {
    std::size_t start = 0;
    while (start <= proto.size()) {
        std::size_t slash = proto.find('/', start);
        std::string_view segment;
        if (slash == std::string_view::npos) {
            segment = proto.substr(start);
        } else {
            segment = proto.substr(start, slash - start);
        }
        if (iequalsAscii(segment, wanted)) {
            return true;
        }
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }
    return false;
}

} // namespace

bool isPlaintextRtpProfile(std::string_view proto) {
    // Profile is a '/' separated sequence; RTP/SAVP's segment is "SAVP" and
    // must not be mistaken for plaintext "AVP".
    std::size_t start = 0;
    while (start <= proto.size()) {
        std::size_t slash = proto.find('/', start);
        std::string_view segment;
        if (slash == std::string_view::npos) {
            segment = proto.substr(start);
        } else {
            segment = proto.substr(start, slash - start);
        }
        if (iequalsAscii(segment, "AVP") || iequalsAscii(segment, "AVPF")) {
            return true;
        }
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }
    return false;
}

SdpDocument parseSdp(std::string_view body) {
    SdpDocument doc;

    std::map<std::string, std::size_t> mediaTypeCounts;
    bool inMedia = false;
    SdpMedia* current = nullptr;

    std::size_t lineIndex = 0;
    std::size_t lineStart = 0;
    while (lineStart <= body.size()) {
        std::size_t lineEnd = body.find('\n', lineStart);
        std::string_view rawLine;
        if (lineEnd == std::string_view::npos) {
            rawLine = body.substr(lineStart);
        } else {
            rawLine = body.substr(lineStart, lineEnd - lineStart);
        }
        std::string line(rawLine);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }

        if (!line.empty()) {
            if (line.size() < 2 || line[1] != '=' ||
                !((line[0] >= 'a' && line[0] <= 'z') ||
                  (line[0] >= 'A' && line[0] <= 'Z'))) {
                addFinding(doc.findings, "SDP_MALFORMED_LINE",
                           "Malformed SDP line (expected 'x=value'): " +
                               (line.size() > 64 ? line.substr(0, 64) + "..." : line),
                           Severity::Error, {}, lineIndex);
            } else {
                const char type = line[0];
                std::string_view value = std::string_view(line).substr(2);

                if (type == 'v') {
                    unsigned long long versionValue = 0;
                    if (!parseDecimalU(value, versionValue) || versionValue > 2147483647ULL) {
                        addFinding(doc.findings, "SDP_VERSION_INVALID",
                                   "SDP version line must be 'v=0'", Severity::Error,
                                   "v", lineIndex);
                    } else {
                        doc.version = static_cast<int>(versionValue);
                        doc.hasVersion = true;
                        if (versionValue != 0) {
                            addFinding(doc.findings, "SDP_VERSION_INVALID",
                                       "Unsupported SDP version: " + std::string(value),
                                       Severity::Error, "v", lineIndex);
                        }
                    }
                } else if (type == 'm') {
                    std::vector<std::string> tokens = splitTokens(value);
                    if (tokens.size() < 4) {
                        addFinding(doc.findings, "SDP_MEDIA_LINE_MALFORMED",
                                   "m= line requires media, port, proto and at least one format",
                                   Severity::Error, "m", lineIndex);
                    } else {
                        SdpMedia media;
                        media.lineIndex = lineIndex;
                        media.mediaType = tokens[0];

                        std::string portToken = tokens[1];
                        std::string portPart = portToken;
                        std::string countPart;
                        const std::size_t slash = portToken.find('/');
                        if (slash != std::string::npos) {
                            portPart = portToken.substr(0, slash);
                            countPart = portToken.substr(slash + 1);
                        }
                        unsigned long long portValue = 0;
                        if (!parseDecimalU(portPart, portValue) || portValue > 65535ULL) {
                            addFinding(doc.findings, "SDP_MEDIA_PORT_INVALID",
                                       "Invalid media port in m=" + media.mediaType,
                                       Severity::Error, "m", lineIndex);
                            media.port = -1;
                        } else {
                            media.port = static_cast<int>(portValue);
                        }
                        if (!countPart.empty()) {
                            unsigned long long countValue = 0;
                            if (parseDecimalU(countPart, countValue) && countValue <= 255ULL) {
                                media.portCount = static_cast<int>(countValue);
                            }
                        }

                        media.proto = tokens[2];
                        for (std::size_t i = 3; i < tokens.size(); ++i) {
                            media.formats.push_back(tokens[i]);
                        }

                        const std::string lowerType = toLowerAscii(media.mediaType);
                        const std::size_t seen = mediaTypeCounts[lowerType];
                        mediaTypeCounts[lowerType] = seen + 1;
                        if (seen >= 1) {
                            addFinding(doc.findings, "SDP_DUPLICATE_M_LINE",
                                        "Duplicate m=" + lowerType +
                                            " section in SDP (possible media stream injection)",
                                        Severity::Error, "m", lineIndex);
                        }

                        doc.media.push_back(std::move(media));
                        current = &doc.media.back();
                        inMedia = true;
                    }
                } else if (type == 'c') {
                    std::vector<std::string> tokens = splitTokens(value);
                    if (tokens.size() < 3) {
                        addFinding(doc.findings, "SDP_CONNECTION_MALFORMED",
                                   "c= line requires nettype addrtype connection-address",
                                   Severity::Error, "c", lineIndex);
                    } else {
                        const std::string& addressToken = tokens[2];
                        std::string host = addressToken;
                        const std::size_t slash = addressToken.find('/');
                        if (slash != std::string::npos) {
                            host = addressToken.substr(0, slash);
                        }

                        if (inMedia && current != nullptr) {
                            current->connectionLines.push_back(host);
                            if (current->connectionLines.size() == 1) {
                                current->hasOwnConnection = true;
                                current->connectionAddress = host;
                            } else {
                                addFinding(doc.findings, "SDP_DUPLICATE_C_LINE",
                                            "Duplicate c= connection line inside m=" +
                                                current->mediaType +
                                                " section (media hijack attempt)",
                                            Severity::Error, "c", lineIndex);
                            }
                        } else {
                            doc.sessionConnectionCount++;
                            if (doc.sessionConnectionCount == 1) {
                                doc.hasSessionConnection = true;
                                doc.sessionConnection = host;
                            } else {
                                addFinding(doc.findings, "SDP_DUPLICATE_C_LINE",
                                           "Duplicate session-level c= connection line "
                                           "(media hijack attempt)",
                                           Severity::Error, "c", lineIndex);
                            }
                        }
                    }
                } else if (type == 'a') {
                    const std::string attr = std::string(value);
                    const std::size_t colon = attr.find(':');
                    std::string attrName;
                    std::string attrValue;
                    if (colon == std::string::npos) {
                        attrName = attr;
                    } else {
                        attrName = attr.substr(0, colon);
                        attrValue = attr.substr(colon + 1);
                    }

                    if (iequalsAscii(attrName, "crypto")) {
                        std::vector<std::string> tokens = splitTokens(attrValue);
                        SdpCrypto crypto;
                        crypto.lineIndex = lineIndex;
                        if (tokens.size() < 3) {
                            crypto.structurallyValid = false;
                            addFinding(doc.findings, "SDP_CRYPTO_MALFORMED",
                                       "a=crypto requires tag, suite and key parameters",
                                       Severity::Error, "a=crypto", lineIndex);
                        } else {
                            crypto.tag = tokens[0];
                            crypto.suite = tokens[1];
                            crypto.keyParams = tokens[2];
                            for (std::size_t i = 3; i < tokens.size(); ++i) {
                                crypto.sessionParams.push_back(tokens[i]);
                            }
                            unsigned long long tagValue = 0;
                            if (!parseDecimalU(crypto.tag, tagValue)) {
                                crypto.structurallyValid = false;
                                addFinding(doc.findings, "SDP_CRYPTO_MALFORMED",
                                           "a=crypto tag must be a decimal integer",
                                           Severity::Error, "a=crypto", lineIndex);
                            }
                            if (crypto.keyParams.rfind("inline:", 0) != 0 ||
                                crypto.keyParams.size() <= 7) {
                                crypto.structurallyValid = false;
                                addFinding(doc.findings, "SDP_CRYPTO_MALFORMED",
                                           "a=crypto key parameter must be 'inline:<key>'",
                                           Severity::Error, "a=crypto", lineIndex);
                            }
                        }
                        if (current != nullptr) {
                            current->cryptos.push_back(std::move(crypto));
                        } else {
                            doc.sessionCryptos.push_back(std::move(crypto));
                        }
                    } else if (iequalsAscii(attrName, "fingerprint")) {
                        std::vector<std::string> tokens = splitTokens(attrValue);
                        SdpFingerprint fp;
                        fp.lineIndex = lineIndex;
                        if (tokens.size() < 2) {
                            addFinding(doc.findings, "SDP_FINGERPRINT_MALFORMED",
                                       "a=fingerprint requires algorithm and digest",
                                       Severity::Error, "a=fingerprint", lineIndex);
                        } else {
                            fp.algorithm = toLowerAscii(tokens[0]);
                            const std::string& rawDigest = attrValue;
                            std::size_t digPos = 0;
                            while (digPos < rawDigest.size() &&
                                   isWsp(rawDigest[digPos])) {
                                ++digPos;
                            }
                            std::size_t algEnd = digPos;
                            while (algEnd < rawDigest.size() &&
                                   !isWsp(rawDigest[algEnd])) {
                                ++algEnd;
                            }
                            std::size_t digStart = algEnd;
                            while (digStart < rawDigest.size() &&
                                   isWsp(rawDigest[digStart])) {
                                ++digStart;
                            }
                            fp.digest = normalizeHexDigest(
                                std::string_view(rawDigest).substr(digStart));
                            if (fp.algorithm == "sha-256") {
                                fp.sha256WellFormed = fp.digest.size() == 64;
                                for (char c : fp.digest) {
                                    if (!isHexDigit(c)) {
                                        fp.sha256WellFormed = false;
                                    }
                                }
                            }
                        }
                        if (current != nullptr) {
                            current->fingerprints.push_back(std::move(fp));
                        } else {
                            doc.sessionFingerprints.push_back(std::move(fp));
                        }
                    } else if (iequalsAscii(attrName, "setup")) {
                        std::vector<std::string> tokens = splitTokens(attrValue);
                        const std::string setup = tokens.empty() ? std::string() : tokens[0];
                        if (current != nullptr) {
                            current->setupValues.push_back(setup);
                        } else {
                            doc.sessionSetup.push_back(setup);
                        }
                    }
                }
            }
        }

        if (lineEnd == std::string_view::npos) {
            break;
        }
        lineStart = lineEnd + 1;
        ++lineIndex;
    }

    if (!doc.hasVersion) {
        addFinding(doc.findings, "SDP_VERSION_MISSING",
                   "SDP document has no v= protocol version line", Severity::Error, "v");
    }
    if (doc.media.empty()) {
        addFinding(doc.findings, "SDP_NO_MEDIA",
                   "SDP document contains no m= media sections", Severity::Error, "m");
    }

    return doc;
}

namespace {

void auditCryptoList(const std::vector<SdpCrypto>& cryptos, const SdpPolicy& policy,
                     std::vector<Finding>& out, const std::string& mediaLabel) {
    for (const SdpCrypto& crypto : cryptos) {
        if (policy.rejectUnencryptedSrtpParam &&
            (containsTokenCi(crypto.sessionParams, "UNENCRYPTED_SRTP") ||
             containsTokenCi(crypto.sessionParams, "UNENCRYPTED_RTP"))) {
            addFinding(out, "SDP_CRYPTO_UNENCRYPTED_SRTP",
                       mediaLabel + ": a=crypto carries an UNENCRYPTED_SRTP/"
                       "UNENCRYPTED_RTP session parameter; SRTP encryption is "
                       "disabled (bypass attempt)",
                       Severity::Error, "a=crypto", crypto.lineIndex);
        }
        if (!crypto.structurallyValid) {
            // Structural finding already emitted during parsing.
            continue;
        }
        if (policy.enforceCryptoWhitelist) {
            if (isWeakSuite(crypto.suite)) {
                addFinding(out, "SDP_CRYPTO_WEAK_SUITE",
                           mediaLabel + ": weak/legacy SRTP crypto suite '" +
                               crypto.suite + "' is not permitted",
                           Severity::Error, "a=crypto", crypto.lineIndex);
            } else if (!suiteAllowed(policy.allowedCryptoSuites, crypto.suite)) {
                addFinding(out, "SDP_CRYPTO_SUITE_NOT_ALLOWED",
                           mediaLabel + ": SRTP suite '" + crypto.suite +
                               "' is not on the allowed whitelist",
                           Severity::Error, "a=crypto", crypto.lineIndex);
            }
        }
    }
}

void auditDtls(const SdpMedia& media, const SdpPolicy& policy,
               std::vector<Finding>& out) {
    bool hasValidFingerprint = false;
    for (const SdpFingerprint& fp : media.fingerprints) {
        if (policy.requireSha256Fingerprint && fp.algorithm != "sha-256") {
            addFinding(out, "SDP_FINGERPRINT_WEAK_ALGORITHM",
                       "m=" + media.mediaType + ": DTLS fingerprint uses '" +
                           fp.algorithm + "'; only sha-256 is accepted",
                       Severity::Error, "a=fingerprint", fp.lineIndex);
        }
        if (fp.algorithm == "sha-256" && !fp.sha256WellFormed) {
            addFinding(out, "SDP_FINGERPRINT_MALFORMED",
                       "m=" + media.mediaType + ": malformed sha-256 fingerprint "
                       "(expected 64 hex digits)",
                       Severity::Error, "a=fingerprint", fp.lineIndex);
        }
        if (fp.algorithm == "sha-256" && fp.sha256WellFormed) {
            hasValidFingerprint = true;
        }
    }

    bool hasValidSetup = false;
    for (const std::string& setup : media.setupValues) {
        if (!validSetupValue(setup)) {
            addFinding(out, "SDP_SETUP_INVALID",
                       "m=" + media.mediaType + ": illegal a=setup value '" +
                           setup + "' (expected active/passive/actpass/holdconn)",
                       Severity::Error, "a=setup");
        } else {
            hasValidSetup = true;
        }
    }

    const bool tlsProfile = profileHasSegment(media.proto, "TLS");

    if (tlsProfile) {
        if (media.fingerprints.empty()) {
            addFinding(out, "SDP_DTLS_FINGERPRINT_MISSING",
                       "m=" + media.mediaType + ": TLS transport requires "
                       "a=fingerprint:sha-256",
                       Severity::Error, "a=fingerprint", media.lineIndex);
        } else if (!hasValidFingerprint) {
            // Specific fingerprint findings already emitted.
        }
        if (media.setupValues.empty()) {
            addFinding(out, "SDP_DTLS_SETUP_MISSING",
                       "m=" + media.mediaType + ": TLS transport requires a=setup",
                       Severity::Error, "a=setup", media.lineIndex);
        }
    }

    if (media.fingerprints.empty() && !media.setupValues.empty()) {
        addFinding(out, "SDP_DTLS_FINGERPRINT_MISSING",
                   "m=" + media.mediaType + ": a=setup without a=fingerprint",
                   Severity::Error, "a=fingerprint", media.lineIndex);
    }
    (void)hasValidFingerprint;
    (void)hasValidSetup;
}

} // namespace

std::vector<Finding> auditSdp(const SdpDocument& document, const SdpPolicy& policy) {
    std::vector<Finding> findings = document.findings;

    // Session-level crypto attributes are validated as well.
    auditCryptoList(document.sessionCryptos, policy, findings, "session");

    for (const SdpMedia& media : document.media) {
        const std::string label = "m=" + media.mediaType + " (line " +
                                  std::to_string(media.lineIndex + 1) + ")";
        const std::string lowerType = toLowerAscii(media.mediaType);
        const bool enforcedMedia = (lowerType == "audio" || lowerType == "video");

        if (!enforcedMedia) {
            // Structural checks still apply; transport policy targets RTP
            // audio/video media as required by the SBC policy.
            auditCryptoList(media.cryptos, policy, findings, label);
            auditDtls(media, policy, findings);
            continue;
        }

        if (policy.enforceSecureTransport) {
            if (isPlaintextRtpProfile(media.proto)) {
                addFinding(findings, "SDP_PLAINTEXT_RTP_DOWNGRADE",
                           label + ": media transport '" + media.proto +
                               "' is plaintext RTP; MITM can downgrade SRTP and "
                               "eavesdrop/inject media",
                           Severity::Error, "m", media.lineIndex);
            } else if (!profileAllowed(policy.allowedTransportProfiles, media.proto)) {
                addFinding(findings, "SDP_UNSAFE_TRANSPORT_PROFILE",
                           label + ": transport profile '" + media.proto +
                               "' is not in the secure whitelist "
                               "(RTP/SAVP or UDP/TLS/RTP/SAVPF required)",
                           Severity::Error, "m", media.lineIndex);
            }
        }

        auditCryptoList(media.cryptos, policy, findings, label);
        auditDtls(media, policy, findings);

        const bool hasStrongSdes =
            !media.cryptos.empty() &&
            [&]() {
                for (const SdpCrypto& crypto : media.cryptos) {
                    const bool unenc =
                        policy.rejectUnencryptedSrtpParam &&
                        (containsTokenCi(crypto.sessionParams, "UNENCRYPTED_SRTP") ||
                         containsTokenCi(crypto.sessionParams, "UNENCRYPTED_RTP"));
                    if (crypto.structurallyValid && !unenc &&
                        (!policy.enforceCryptoWhitelist ||
                         (suiteAllowed(policy.allowedCryptoSuites, crypto.suite) &&
                          !isWeakSuite(crypto.suite)))) {
                        return true;
                    }
                }
                return false;
            }();

        const bool hasDtls =
            [&]() {
                bool fpOk = false;
                bool setupOk = false;
                for (const SdpFingerprint& fp : media.fingerprints) {
                    if (fp.algorithm == "sha-256" && fp.sha256WellFormed) {
                        fpOk = true;
                    }
                }
                for (const std::string& setup : media.setupValues) {
                    if (validSetupValue(setup)) {
                        setupOk = true;
                    }
                }
                return fpOk && setupOk;
            }();

        const bool sdesProfile = iequalsAscii(media.proto, "RTP/SAVP");
        const bool tlsProfile = profileHasSegment(media.proto, "TLS");

        if (policy.enforceSecureTransport) {
            if (sdesProfile && !hasStrongSdes) {
                addFinding(findings, "SDP_SDES_CRYPTO_REQUIRED",
                           label + ": RTP/SAVP requires at least one whitelisted "
                           "a=crypto SDES-SRTP suite without UNENCRYPTED_SRTP",
                           Severity::Error, "a=crypto", media.lineIndex);
            } else if (tlsProfile && !hasDtls) {
                addFinding(findings, "SDP_DTLS_REQUIRED",
                           label + ": TLS-SRTP profile requires a valid "
                           "sha-256 fingerprint and a=setup",
                           Severity::Error, "a=fingerprint", media.lineIndex);
            } else if (!sdesProfile && !tlsProfile && !hasStrongSdes && !hasDtls &&
                       !isPlaintextRtpProfile(media.proto)) {
                addFinding(findings, "SDP_MEDIA_NO_PROTECTION",
                           label + ": secure profile but no usable SDES crypto "
                           "or DTLS-SRTP fingerprint/setup",
                           Severity::Error, "a=crypto", media.lineIndex);
            }
        }

        // Media connection address sanity: malformed literals were not checked
        // at parse time beyond token count; validate the recorded host.
        if (media.hasOwnConnection && !media.connectionAddress.empty()) {
            int octets[4] = {0, 0, 0, 0};
            const bool v4 = parseIpv4Literal(media.connectionAddress, octets);
            const bool v6 = media.connectionAddress.find(':') != std::string::npos;
            if (!v4 && !v6) {
                addFinding(findings, "SDP_CONNECTION_ADDRESS_INVALID",
                           label + ": c= connection address '" +
                               media.connectionAddress + "' is not a valid IP literal",
                           Severity::Warning, "c", media.lineIndex);
            }
        }
    }

    return findings;
}

std::vector<Finding> auditSdpBytes(std::string_view body, const SdpPolicy& policy) {
    SdpDocument doc = parseSdp(body);
    return auditSdp(doc, policy);
}

} // namespace sbc
