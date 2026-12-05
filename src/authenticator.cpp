#include "eigrpsec/authenticator.hpp"

#include "eigrpsec/checksum.hpp"

#include <algorithm>
#include <sstream>

namespace eigrpsec {

namespace {

AuthVerdict reject(RejectReason reason, const std::string& detail) {
    AuthVerdict verdict;
    verdict.authenticated = false;
    verdict.reason = reason;
    verdict.detail = detail.empty() ? rejectReasonMessage(reason) : detail;
    return verdict;
}

} // namespace

AuthVerdict verifyAuthentication(const ParsedPacket& packet,
                                 const IpAddress& sourceAddress,
                                 const KeyChain& keyChain,
                                 uint64_t nowMs,
                                 AuthMode mode) {
    (void)mode; // Only RequireSha256 is implemented; it is the secure default.

    if (packet.authenticationTlvIndex == static_cast<std::size_t>(-1)) {
        return reject(RejectReason::MissingAuthentication,
                      "packet has no Authentication TLV (Type 0x0002)");
    }

    const ParsedTlv& authTlv = packet.tlvs[packet.authenticationTlvIndex];
    AuthTlv auth;
    std::string decodeError;
    if (!decodeAuthTlv(authTlv, auth, decodeError)) {
        return reject(RejectReason::AuthTlvMalformed, decodeError);
    }

    if (auth.authType == kAuthTypeMd5Legacy) {
        std::ostringstream stream;
        stream << "Authentication TLV offers legacy MD5 (Auth Type 2, Key ID "
               << auth.keyId << "); mandatory mode requires SHA-256 (Auth Type 3)";
        return reject(RejectReason::AuthDowngradeMd5, stream.str());
    }
    if (auth.authType != kAuthTypeSha256) {
        std::ostringstream stream;
        stream << "unsupported Authentication Type " << auth.authType
               << " (only SHA-256 type 3 is accepted)";
        return reject(RejectReason::UnsupportedAuthType, stream.str());
    }
    if (auth.keySize != kSha256DigestLength || auth.digest.size() != kSha256DigestLength) {
        return reject(RejectReason::AuthTlvMalformed,
                      "SHA-256 Authentication TLV must carry exactly 32 digest octets");
    }

    const Key* key = keyChain.find(auth.keyId);
    if (key == nullptr) {
        std::ostringstream stream;
        stream << "no local key with Key ID " << auth.keyId;
        return reject(RejectReason::UnknownKeyId, stream.str());
    }
    if (!key->acceptsAt(nowMs)) {
        std::ostringstream stream;
        stream << "Key ID " << auth.keyId << " is outside its accept-lifetime window at t="
               << nowMs << "ms";
        return reject(RejectReason::KeyOutsideValidityWindow, stream.str());
    }

    const Sha256Digest expected = computeEigrpHmac(
        packet.raw, authTlv, sourceAddress, packet.header.autonomousSystem, key->secret);

    if (!constantTimeEqual(expected.data(), auth.digest.data(), kSha256DigestLength)) {
        std::ostringstream stream;
        stream << "HMAC-SHA256 mismatch for Key ID " << auth.keyId
               << " and source " << sourceAddress.toString();
        return reject(RejectReason::BadDigest, stream.str());
    }

    AuthVerdict verdict;
    verdict.authenticated = true;
    verdict.reason = RejectReason::None;
    verdict.auth = auth;
    verdict.keyId = auth.keyId;
    verdict.keySequence = auth.keySequence;
    verdict.detail = "HMAC-SHA256 authentication verified";
    return verdict;
}

std::vector<uint8_t> buildUnsignedPacket(const EigrpHeader& header,
                                         const std::vector<Tlv>& tlvs) {
    return buildEigrpPacket(header, tlvs, true);
}

std::vector<uint8_t> signEigrpPacket(const EigrpHeader& header,
                                      const std::vector<Tlv>& otherTlvs,
                                      const IpAddress& sourceAddress,
                                      const Key& signingKey,
                                      uint32_t keySequence) {
    AuthTlv auth;
    auth.authType = kAuthTypeSha256;
    auth.keySize = kSha256DigestLength;
    auth.keyId = signingKey.id;
    auth.keySequence = keySequence;
    auth.reserved.fill(0);
    auth.digest.assign(kSha256DigestLength, 0);

    std::vector<Tlv> tlvs;
    tlvs.reserve(otherTlvs.size() + 1);
    tlvs.push_back(Tlv{kAuthTlvType, auth.encodeValue()});
    tlvs.insert(tlvs.end(), otherTlvs.begin(), otherTlvs.end());

    // Serialize with the checksum field zero so the MAC input matches the
    // receiver's canonicalization exactly.
    EigrpHeader signingHeader = header;
    signingHeader.checksum = 0;
    std::vector<uint8_t> packet = buildEigrpPacket(signingHeader, tlvs, false);

    ParseResult parsed = parseEigrpPacket(packet.data(), packet.size(), false);
    if (!parsed.valid || parsed.packet.authenticationTlvIndex == static_cast<std::size_t>(-1)) {
        return {};
    }
    const ParsedTlv& authTlv = parsed.packet.tlvs[parsed.packet.authenticationTlvIndex];

    const Sha256Digest mac = computeEigrpHmac(
        packet, authTlv, sourceAddress, header.autonomousSystem, signingKey.secret);

    const std::size_t digestOffset = authDigestAbsoluteOffset(authTlv);
    if (digestOffset + mac.size() > packet.size()) {
        return {};
    }
    std::copy(mac.begin(), mac.end(), packet.begin() + static_cast<std::ptrdiff_t>(digestOffset));

    // The digest is now final; compute the unkeyed RFC 1071 checksum over it.
    patchEigrpChecksum(packet);
    return packet;
}

} // namespace eigrpsec
