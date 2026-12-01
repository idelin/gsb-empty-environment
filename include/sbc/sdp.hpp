#pragma once

#include "sbc/common.hpp"

#include <string>
#include <vector>

namespace sbc {

// Parsed a=crypto:<tag> <suite> <key-params> [session-params...] (RFC 4568).
struct SdpCrypto {
    std::string tag;
    std::string suite;
    std::string keyParams;
    std::vector<std::string> sessionParams;
    std::size_t lineIndex = 0;
    bool structurallyValid = true;
};

// Parsed a=fingerprint:<hash-alg> <digest> (RFC 4572).
struct SdpFingerprint {
    std::string algorithm; // lower-cased, e.g. "sha-256"
    std::string digest;    // colon/space-stripped lower-case hex
    std::size_t lineIndex = 0;
    bool sha256WellFormed = false;
};

// One m= media section (audio/video/...).
struct SdpMedia {
    std::size_t lineIndex = 0;
    std::string mediaType;   // "audio", "video", ...
    int port = -1;
    int portCount = 1;      // m=<port>/<num>
    std::string proto;       // transport profile, e.g. "RTP/SAVPF"
    std::vector<std::string> formats;

    bool hasOwnConnection = false;
    std::string connectionAddress; // first c= address host
    std::vector<std::string> connectionLines;

    std::vector<SdpCrypto> cryptos;
    std::vector<SdpFingerprint> fingerprints;
    std::vector<std::string> setupValues;
};

struct SdpDocument {
    int version = -1; // v= value
    bool hasVersion = false;

    bool hasSessionConnection = false;
    std::string sessionConnection;
    std::size_t sessionConnectionCount = 0;

    std::vector<SdpMedia> media;
    std::vector<SdpCrypto> sessionCryptos;
    std::vector<SdpFingerprint> sessionFingerprints;
    std::vector<std::string> sessionSetup;

    std::vector<Finding> findings;
};

struct SdpPolicy {
    // Transport profiles accepted for audio/video m-lines. Everything else is
    // rejected; plaintext AVP profiles get a dedicated downgrade code.
    std::vector<std::string> allowedTransportProfiles = {
        "RTP/SAVP",
        "RTP/SAVPF",
        "UDP/TLS/RTP/SAVP",
        "UDP/TLS/RTP/SAVPF",
        "TCP/TLS/RTP/SAVP",
        "TCP/TLS/RTP/SAVPF",
        "DCCP/TLS/RTP/SAVP",
        "DCCP/TLS/RTP/SAVPF",
    };

    // Strong SDES-SRTP crypto-suite whitelist (RFC 4568).
    std::vector<std::string> allowedCryptoSuites = {
        "AES_CM_128_HMAC_SHA1_80",
        "AES_CM_256_HMAC_SHA1_80",
        "AEAD_AES_128_GCM",
        "AEAD_AES_256_GCM",
        "AEAD_AES_128_GCM_8",
        "AEAD_AES_256_GCM_8",
    };

    bool enforceSecureTransport = true;
    bool enforceCryptoWhitelist = true;
    bool rejectUnencryptedSrtpParam = true;
    bool requireSha256Fingerprint = true;
    bool rejectDuplicateMediaSections = true;
};

// Parse an application/sdp body. Never throws on malformed input; structural
// problems are recorded in SdpDocument::findings.
SdpDocument parseSdp(std::string_view body);

// Run the media-security policy over a parsed document.
std::vector<Finding> auditSdp(const SdpDocument& document,
                              const SdpPolicy& policy = {});

// Convenience: parse + audit a raw SDP body.
std::vector<Finding> auditSdpBytes(std::string_view body,
                                   const SdpPolicy& policy = {});

// Test/helper: true when a transport profile is a plaintext RTP profile
// (RTP/AVP, RTP/AVPF, UDP/RTP/AVP, ...).
bool isPlaintextRtpProfile(std::string_view proto);

} // namespace sbc
