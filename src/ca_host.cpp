#include "bissca/ca_host.hpp"

namespace bissca {

void KeyVault::upsert(uint16_t pid, uint32_t cp, Bytes cwEven, Bytes cwOdd) {
    PidCryptoState& state = entries_[pid];
    state.hasAcceptedCp = true;
    state.lastAcceptedCp = cp;
    state.cwEven = std::move(cwEven);
    state.cwOdd = std::move(cwOdd);
}

const PidCryptoState* KeyVault::find(uint16_t pid) const {
    auto it = entries_.find(pid);
    return (it == entries_.end()) ? nullptr : &it->second;
}

PidCryptoState* KeyVault::findMutable(uint16_t pid) {
    auto it = entries_.find(pid);
    return (it == entries_.end()) ? nullptr : &it->second;
}

const Bytes& KeyVault::selectCw(uint16_t pid, uint8_t tsc) const {
    const PidCryptoState* state = find(pid);
    if (state == nullptr) {
        throwError(ErrorCode::NoKeyForPid, "no CW schedule installed for PID " +
                                              std::to_string(pid));
    }
    if (tsc == static_cast<uint8_t>(ts::Tsc::Even)) return state->cwEven;
    if (tsc == static_cast<uint8_t>(ts::Tsc::Odd)) return state->cwOdd;
    throwError(ErrorCode::ReservedTsc, "TSC value does not select an even/odd CW");
}

void KeyVault::assertCwBound(uint16_t pid, uint8_t parity, const Bytes& cw) const {
    const PidCryptoState* state = find(pid);
    bool matches = false;
    if (state != nullptr) {
        const Bytes& bound = (parity == 0) ? state->cwEven : state->cwOdd;
        matches = (cw.size() == CW_LEN && constantTimeEqual(bound, cw));
    }
    if (!matches) {
        throwError(ErrorCode::CrossPidKey,
                   "control word is not bound to PID " + std::to_string(pid) +
                       " parity " + std::to_string(parity));
    }
}

CaHost::CaHost(ReceiverConfig receiver, std::vector<uint16_t> encryptedPids)
    : receiver_(std::move(receiver)) {
    for (uint16_t pid : encryptedPids) addEncryptedPid(pid);
}

void CaHost::addEncryptedPid(uint16_t pid) {
    if (pid > ts::PID_MASK) throwError(ErrorCode::InvalidArgument, "PID exceeds 13 bits");
    encryptedPids_.insert(pid);
}

bool CaHost::isEncryptedPid(uint16_t pid) const {
    return encryptedPids_.count(pid) != 0;
}

EmmAcceptance CaHost::processEmm(const Bytes& emm) {
    ParsedEmm message = parseEmm(emm);

    Bytes localDigest = receiver_.identity.digest();
    if (!constantTimeEqual(message.targetDigest, localDigest)) {
        throwError(ErrorCode::EmmTargetMismatch,
                   "EMM receiver digest does not match this receiver identity");
    }

    if (bitmapBitSet(message.revocationBitmap, receiver_.identity.index)) {
        revoked_ = true; // fail-closed: the receiver is on the revocation list
        throwError(ErrorCode::ReceiverRevoked,
                   "receiver index " + std::to_string(receiver_.identity.index) +
                       " is revoked by EMM seq " + std::to_string(message.seq));
    }

    Bytes esw = rsaOaepDecrypt(receiver_.rsa, message.oaepCiphertext);
    if (esw.size() != ESW_LEN) {
        throwError(ErrorCode::EswLengthInvalid, "unwrapped ESW is not 16 bytes");
    }

    esw_ = std::move(esw);
    emmSeq_ = message.seq;
    return EmmAcceptance{message.seq, esw_};
}

EcmAcceptance CaHost::processEcm(const Bytes& ecm,
                                 std::optional<uint16_t> expectedPid) {
    if (revoked_) {
        throwError(ErrorCode::ReceiverRevoked, "receiver is revoked; ECM processing blocked");
    }
    if (esw_.empty()) {
        throwError(ErrorCode::NoSessionKey, "accept an EMM and unwrap ESW before processing ECM");
    }

    ParsedEcm message = parseEcm(ecm);
    EcmKeys keys = deriveEcmKeys(esw_);

    if (!verifyEcmMac(ecm, message, keys)) {
        throwError(ErrorCode::EcmMacFailed, "ECM HMAC-SHA-256 integrity check failed");
    }

    if (expectedPid.has_value() && message.pid != *expectedPid) {
        throwError(ErrorCode::EcmPidMismatch,
                   "ECM target PID " + std::to_string(message.pid) +
                       " does not match routing PID " + std::to_string(*expectedPid));
    }

    const PidCryptoState* existing = vault_.find(message.pid);
    if (existing != nullptr && existing->hasAcceptedCp &&
        message.cp <= existing->lastAcceptedCp) {
        throwError(ErrorCode::EcmCpReplay,
                   "CP " + std::to_string(message.cp) + " is not strictly greater than " +
                       std::to_string(existing->lastAcceptedCp) + " for PID " +
                       std::to_string(message.pid));
    }

    DecryptedCws cws = decryptEcmCws(message, keys);
    vault_.upsert(message.pid, message.cp, std::move(cws.cwEven), std::move(cws.cwOdd));
    return EcmAcceptance{message.pid, message.cp};
}

PacketResult CaHost::processPacket(const Bytes& packet) {
    ts::TsPacket parsed = ts::parsePacket(packet);
    return processPacket(parsed);
}

PacketResult CaHost::processPacket(const ts::TsPacket& packet) {
    if (revoked_) {
        throwError(ErrorCode::ReceiverRevoked, "receiver is revoked; frame processing blocked");
    }

    const ts::TsHeader& header = packet.header;
    const bool mandatoryEncrypted = encryptedPids_.count(header.pid) != 0;

    if (header.tsc == static_cast<uint8_t>(ts::Tsc::Reserved)) {
        throwError(ErrorCode::ReservedTsc,
                   "TSC=01 reserved scrambling control on PID " +
                       std::to_string(header.pid));
    }

    if (header.tsc == static_cast<uint8_t>(ts::Tsc::Clear)) {
        if (mandatoryEncrypted) {
            throwError(ErrorCode::CleartextDowngrade,
                       "TSC=00 cleartext downgrade on encryption-mandatory PID " +
                           std::to_string(header.pid));
        }
        PacketResult result;
        result.pid = header.pid;
        result.tsc = 0;
        result.scrambled = false;
        result.payload = packet.payload;
        result.packet = packet.raw;
        return result;
    }

    // TSC=10 (even) or TSC=11 (odd): select the CW bound to THIS PID only.
    const uint8_t parity = static_cast<uint8_t>(header.tsc - 2);
    const Bytes& cw = vault_.selectCw(header.pid, header.tsc);

    Bytes plain = ts::descramblePayload(header, cw, packet.payload);
    Bytes clearPacket = ts::withClearPayload(packet, plain);
    const PidCryptoState* state = vault_.find(header.pid);

    PacketResult result;
    result.pid = header.pid;
    result.tsc = header.tsc;
    result.scrambled = true;
    result.parity = parity;
    result.cp = (state != nullptr) ? state->lastAcceptedCp : 0;
    result.payload = std::move(plain);
    result.packet = std::move(clearPacket);
    return result;
}

} // namespace bissca
