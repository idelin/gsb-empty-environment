#include "ptp_security/verifier.hpp"

#include "ptp_security/aes_gmac.hpp"
#include "ptp_security/ptp_parser.hpp"
#include "ptp_security/sha256.hpp"

#include <cstring>
#include <stdexcept>
#include <utility>

namespace ptpsec {

namespace {

VerifyResult failureResult(Status status, std::string reason, const PtpMessage* message = nullptr,
                           const AuthenticationTlv* auth = nullptr) {
    VerifyResult result;
    result.status = status;
    result.reason = std::move(reason);
    if (message != nullptr) {
        result.domain_number = message->header.domain_number;
        result.source_port_identity = message->header.source_port_identity;
        result.message_type = message->header.message_type;
        result.sequence_id = message->header.sequence_id;
    }
    if (auth != nullptr) {
        result.spp = auth->spp;
        result.key_id = auth->key_id;
        result.icv = auth->icv;
        result.disclosed_key = auth->disclosed_key;
    }
    return result;
}

const Tlv* findAuthenticationTlv(const PtpMessage& message, Status& status,
                                std::string& error) {
    const Tlv* authentication = nullptr;
    std::size_t count = 0;
    for (const Tlv& tlv : message.tlvs) {
        if (tlv.type == kAuthenticationTlvType) {
            authentication = &tlv;
            ++count;
        }
    }

    if (count == 0) {
        status = Status::AuthenticationTlvMissing;
        error = "packet has no AUTHENTICATION TLV (tlvType 0x0008)";
        return nullptr;
    }
    if (count > 1) {
        status = Status::MultipleAuthenticationTlvs;
        error = "packet contains more than one AUTHENTICATION TLV";
        return nullptr;
    }
    if (&message.tlvs.back() != authentication) {
        status = Status::AuthenticationTlvNotLast;
        error = "AUTHENTICATION TLV must be the final TLV so its ICV covers all preceding data";
        return nullptr;
    }
    return authentication;
}

bool calculateIcv(MacAlgorithm algorithm, std::size_t icv_length, const ByteVector& key,
                  const ByteVector& covered_prefix, const ByteVector& gmac_iv,
                  ByteVector& icv, std::string& error) {
    try {
        if (algorithm == MacAlgorithm::HmacSha256_128) {
            ByteVector full = hmacSha256(key, covered_prefix);
            if (icv_length > full.size()) {
                error = "requested HMAC ICV length exceeds SHA-256 output";
                return false;
            }
            icv.assign(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(icv_length));
            return true;
        }

        if (algorithm == MacAlgorithm::Aes128Gmac && key.size() != 16) {
            error = "AES-128-GMAC requires a 16-byte key";
            return false;
        }
        icv = aes128Gmac(key, gmac_iv, covered_prefix, icv_length);
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

ReplayKey makeReplayKey(const PtpMessage& message, const AuthenticationTlv& auth) {
    ReplayKey key;
    key.domain_number = message.header.domain_number;
    key.source_port_identity = message.header.source_port_identity;
    key.message_type = message.header.message_type;
    key.spp = auth.spp;
    return key;
}

VerifyResult authenticatedResult(const PtpMessage& message, const AuthenticationTlv& auth,
                                 std::uint64_t ticket = 0) {
    VerifyResult result = failureResult(Status::Ok, "", &message, &auth);
    result.authenticated = true;
    result.ticket = ticket;
    return result;
}

} // namespace

bool PtpSecurityEngine::PendingLookup::operator<(const PendingLookup& other) const {
    if (sequence_id != other.sequence_id) return sequence_id < other.sequence_id;
    return key < other.key;
}

PtpSecurityEngine::PtpSecurityEngine(std::size_t window_capacity)
    : replay_windows_(window_capacity) {}

KeyStore& PtpSecurityEngine::keyStore() {
    return key_store_;
}

const KeyStore& PtpSecurityEngine::keyStore() const {
    return key_store_;
}

ReplayWindowRegistry& PtpSecurityEngine::replayWindows() {
    return replay_windows_;
}

void PtpSecurityEngine::setChainTrust(std::uint8_t domain_number, std::uint8_t spp,
                                    ChainTrust trust) {
    chain_trust_[{domain_number, spp}] = std::move(trust);
}

ByteVector PtpSecurityEngine::deriveGmacIv(std::uint8_t domain_number, std::uint8_t spp,
                                           std::uint8_t message_type,
                                           const PortIdentity& source,
                                           std::uint16_t sequence_id,
                                           std::uint32_t key_id) {
    static const char kLabel[] = "PTP-IEEE1588-2019-PRONG-A/AES-128-GMAC/IV/v1";
    Sha256 hasher;
    hasher.update(reinterpret_cast<const std::uint8_t*>(kLabel), std::strlen(kLabel));
    hasher.update(&domain_number, 1);
    hasher.update(&spp, 1);
    hasher.update(&message_type, 1);
    const ByteVector source_bytes = source.encode();
    hasher.update(source_bytes);
    std::uint8_t sequence_bytes[2];
    writeBe16(sequence_bytes, sequence_id);
    hasher.update(sequence_bytes, sizeof(sequence_bytes));
    std::uint8_t key_bytes[4];
    writeBe32(key_bytes, key_id);
    hasher.update(key_bytes, sizeof(key_bytes));
    ByteVector digest = hasher.finalize();
    digest.resize(12);
    return digest;
}

SealOutcome PtpSecurityEngine::sealPacket(const PtpPacketBuilder& builder,
                                         const SealOptions& options) const {
    SealOutcome outcome;
    const PtpHeader& header = builder.header();

    const SecurityAssociation* association =
        key_store_.findSecurityAssociation(header.domain_number, options.spp);
    if (association == nullptr) {
        outcome.status = Status::UnknownSecurityAssociation;
        outcome.error = "no security association for (domain=" +
                        std::to_string(header.domain_number) + ", spp=" +
                        std::to_string(options.spp) + ")";
        return outcome;
    }
    const KeyMaterial* key = key_store_.findKey(*association, options.key_id);
    if (key == nullptr) {
        outcome.status = Status::UnknownKeyId;
        outcome.error = "KeyID " + std::to_string(options.key_id) +
                        " is not registered for SPP " + std::to_string(options.spp);
        return outcome;
    }

    for (const RawTlv& tlv : builder.tlvs()) {
        if (tlv.type == kAuthenticationTlvType) {
            outcome.status = Status::InvalidArgument;
            outcome.error = "builder already contains an AUTHENTICATION TLV";
            return outcome;
        }
    }

    ByteVector packet = builder.build();
    const std::uint8_t indicator = options.disclosed_key.empty()
                                        ? 0
                                        : kAuthFlagDisclosedKeyPresent;
    ByteVector auth_prefix;
    auth_prefix.push_back(options.spp);
    auth_prefix.push_back(indicator);
    std::uint8_t key_id_bytes[4];
    writeBe32(key_id_bytes, options.key_id);
    auth_prefix.insert(auth_prefix.end(), key_id_bytes, key_id_bytes + 4);
    auth_prefix.insert(auth_prefix.end(), options.disclosed_key.begin(),
                       options.disclosed_key.end());

    const std::size_t total_length = packet.size() + kPtpTlvHeaderSize +
                                    auth_prefix.size() + association->icv_length;
    if (total_length > 0xFFFFU) {
        outcome.status = Status::InvalidArgument;
        outcome.error = "sealed PTP message exceeds 16-bit messageLength";
        return outcome;
    }

    writeBe16(packet.data() + 2, static_cast<std::uint16_t>(total_length));

    ByteVector auth_header(kPtpTlvHeaderSize);
    writeBe16(auth_header.data(), kAuthenticationTlvType);
    writeBe16(auth_header.data() + 2,
              static_cast<std::uint16_t>(auth_prefix.size() + association->icv_length));
    packet.insert(packet.end(), auth_header.begin(), auth_header.end());
    packet.insert(packet.end(), auth_prefix.begin(), auth_prefix.end());

    ByteVector iv = options.gmac_iv;
    if (association->algorithm == MacAlgorithm::Aes128Gmac && iv.empty()) {
        iv = deriveGmacIv(header.domain_number, options.spp, header.message_type,
                          header.source_port_identity, header.sequence_id, options.key_id);
    }

    ByteVector icv;
    std::string crypto_error;
    if (!calculateIcv(association->algorithm, association->icv_length, key->secret,
                      packet, iv, icv, crypto_error)) {
        outcome.status = Status::CryptoError;
        outcome.error = crypto_error;
        return outcome;
    }

    packet.insert(packet.end(), icv.begin(), icv.end());
    outcome.ok = true;
    outcome.status = Status::Ok;
    outcome.packet = std::move(packet);
    return outcome;
}

VerifyResult PtpSecurityEngine::verifyImmediate(const ByteVector& packet,
                                               const VerifyOptions& options) const {
    const ParseResult parsed = parsePtpMessage(packet);
    if (!parsed.ok) {
        return failureResult(parsed.status, parsed.error);
    }

    const PtpMessage& message = parsed.message;
    Status auth_status = Status::Ok;
    std::string auth_error;
    const Tlv* auth_tlv = findAuthenticationTlv(message, auth_status, auth_error);
    if (auth_tlv == nullptr) {
        const Status returned_status = auth_status == Status::AuthenticationTlvMissing
                                           ? Status::PlaintextMessageRejected
                                           : auth_status;
        return failureResult(returned_status, auth_error, &message);
    }

    AuthenticationTlv base = parseAuthenticationBase(*auth_tlv);
    const SecurityAssociation* association =
        key_store_.findSecurityAssociation(message.header.domain_number, base.spp);
    if (association == nullptr) {
        return failureResult(Status::UnknownSecurityAssociation,
                             "unknown SPP or domain/SPP security namespace: " +
                                 replayKeyString(message.header.domain_number,
                                                 message.header.source_port_identity,
                                                 message.header.message_type, base.spp),
                             &message, &base);
    }

    AuthLayout layout;
    layout.expected_icv_length = association->icv_length;
    const AuthDecodeResult decoded = decodeAuthenticationTlv(*auth_tlv, layout);
    if (!decoded.ok) {
        return failureResult(decoded.status, decoded.error, &message, &decoded.auth);
    }

    const AuthenticationTlv& auth = decoded.auth;
    const KeyMaterial* key = key_store_.findKey(*association, auth.key_id);
    if (key == nullptr) {
        return failureResult(Status::UnknownKeyId,
                             "KeyID " + std::to_string(auth.key_id) +
                                 " is unknown for domain/SPP",
                             &message, &auth);
    }

    ByteVector covered_prefix(message.raw.begin(),
                             message.raw.begin() + static_cast<std::ptrdiff_t>(auth.icv_offset));
    ByteVector iv;
    if (association->algorithm == MacAlgorithm::Aes128Gmac) {
        iv = options.gmac_iv;
        if (iv.empty()) {
            iv = deriveGmacIv(message.header.domain_number, auth.spp,
                               message.header.message_type,
                               message.header.source_port_identity,
                               message.header.sequence_id, auth.key_id);
        }
    }

    ByteVector calculated_icv;
    std::string crypto_error;
    if (!calculateIcv(association->algorithm, association->icv_length, key->secret,
                      covered_prefix, iv, calculated_icv, crypto_error)) {
        return failureResult(Status::CryptoError, crypto_error, &message, &auth);
    }
    if (!constantTimeEquals(calculated_icv, auth.icv)) {
        return failureResult(Status::AuthenticationFailed,
                             "ICV mismatch for " + replayKeyString(
                                 message.header.domain_number,
                                 message.header.source_port_identity,
                                 message.header.message_type, auth.spp),
                             &message, &auth);
    }

    const ReplayKey replay_key = makeReplayKey(message, auth);
    const SequenceWindow::Check window_check =
        replay_windows_.check(replay_key, message.header.sequence_id);
    if (window_check == SequenceWindow::Check::Replay) {
        return failureResult(Status::ReplayDetected,
                             "sequenceId " + std::to_string(message.header.sequence_id) +
                                 " is already present in the bounded replay window",
                             &message, &auth);
    }
    if (window_check == SequenceWindow::Check::OutsideWindow) {
        return failureResult(Status::SequenceOutsideWindow,
                             "sequenceId is outside the bounded modulo window",
                             &message, &auth);
    }
    replay_windows_.commit(replay_key, message.header.sequence_id);

    return authenticatedResult(message, auth);
}

VerifyResult PtpSecurityEngine::submitDelayed(const ByteVector& packet,
                                              std::uint64_t current_slot) {
    const ParseResult parsed = parsePtpMessage(packet);
    if (!parsed.ok) {
        return failureResult(parsed.status, parsed.error);
    }

    const PtpMessage& message = parsed.message;
    Status auth_status = Status::Ok;
    std::string auth_error;
    const Tlv* auth_tlv = findAuthenticationTlv(message, auth_status, auth_error);
    if (auth_tlv == nullptr) {
        const Status returned_status = auth_status == Status::AuthenticationTlvMissing
                                           ? Status::PlaintextMessageRejected
                                           : auth_status;
        return failureResult(returned_status, auth_error, &message);
    }

    AuthenticationTlv base = parseAuthenticationBase(*auth_tlv);
    const SecurityAssociation* association =
        key_store_.findSecurityAssociation(message.header.domain_number, base.spp);
    if (association == nullptr) {
        return failureResult(Status::UnknownSecurityAssociation,
                             "delayed packet uses unknown domain/SPP", &message, &base);
    }

    AuthLayout layout;
    layout.expected_icv_length = association->icv_length;
    const AuthDecodeResult decoded = decodeAuthenticationTlv(*auth_tlv, layout);
    if (!decoded.ok) {
        return failureResult(decoded.status, decoded.error, &message, &decoded.auth);
    }
    const AuthenticationTlv& auth = decoded.auth;

    const ReplayKey replay_key = makeReplayKey(message, auth);
    const PendingLookup lookup{replay_key, message.header.sequence_id};
    if (pending_index_.find(lookup) != pending_index_.end()) {
        return failureResult(Status::ReplayDetected,
                             "identical delayed packet is already pending disclosure",
                             &message, &auth);
    }
    if (replay_windows_.check(replay_key, message.header.sequence_id) ==
        SequenceWindow::Check::Replay) {
        return failureResult(Status::ReplayDetected,
                             "delayed sequenceId was already accepted", &message, &auth);
    }
    if (replay_windows_.check(replay_key, message.header.sequence_id) ==
        SequenceWindow::Check::OutsideWindow) {
        return failureResult(Status::SequenceOutsideWindow,
                             "delayed sequenceId is outside the bounded window",
                             &message, &auth);
    }

    PendingEntry entry;
    entry.ticket = next_ticket_++;
    entry.received_slot = current_slot;
    entry.replay_key = replay_key;
    entry.sequence_id = message.header.sequence_id;
    entry.key_id = auth.key_id;
    entry.algorithm = association->algorithm;
    entry.icv_length = association->icv_length;
    entry.covered_prefix.assign(message.raw.begin(),
                                message.raw.begin() + static_cast<std::ptrdiff_t>(auth.icv_offset));
    entry.icv = auth.icv;
    if (association->algorithm == MacAlgorithm::Aes128Gmac) {
        entry.gmac_iv = deriveGmacIv(message.header.domain_number, auth.spp,
                                     message.header.message_type,
                                     message.header.source_port_identity,
                                     message.header.sequence_id, auth.key_id);
    }
    entry.digest_snapshot = Sha256::hash(message.raw);
    entry.metadata = authenticatedResult(message, auth, entry.ticket);
    entry.metadata.status = Status::DelayedPending;
    entry.metadata.authenticated = false;
    entry.metadata.pending = true;
    entry.metadata.reason = "packet cached pending key-chain disclosure";

    const std::uint64_t ticket = entry.ticket;
    pending_[ticket] = std::move(entry);
    pending_index_[lookup] = ticket;
    return pending_[ticket].metadata;
}

DisclosureOutcome PtpSecurityEngine::processDisclosure(const DelayedDisclosure& disclosure) {
    DisclosureOutcome outcome;
    const auto trust_found = chain_trust_.find({disclosure.domain_number, disclosure.spp});
    if (trust_found == chain_trust_.end()) {
        outcome.status = Status::KeyChainAnchorMismatch;
        outcome.error = "no trust anchor configured for domain/SPP";
        return outcome;
    }
    const ChainTrust& trust = trust_found->second;

    const std::uint32_t required_slot =
        disclosure.key_index + trust.disclosure_delay_intervals;
    if (disclosure.slot < required_slot) {
        outcome.status = Status::PrematureKeyDisclosure;
        outcome.error = "key disclosure arrives before its scheduled disclosure slot";
        return outcome;
    }
    if (disclosure.key.size() != 32 && disclosure.key.size() != 16) {
        outcome.status = Status::KeyChainAnchorMismatch;
        outcome.error = "hash-chain disclosure key must be a SHA-256 chain output";
        return outcome;
    }

    ByteVector chain_candidate = disclosure.key;
    std::uint32_t steps = 0;
    if (disclosure.key_index >= trust.anchor_index) {
        steps = disclosure.key_index - trust.anchor_index;
    } else {
        outcome.status = Status::KeyChainAnchorMismatch;
        outcome.error = "disclosed key index precedes the configured anchor index";
        return outcome;
    }
    if (steps > trust.maximum_depth) {
        outcome.status = Status::KeyChainAnchorMismatch;
        outcome.error = "hash-chain verification exceeds bounded maximum depth";
        return outcome;
    }
    for (std::uint32_t i = 0; i < steps; ++i) {
        chain_candidate = Sha256::hash(chain_candidate);
    }
    if (!constantTimeEquals(chain_candidate, trust.anchor)) {
        outcome.status = Status::KeyChainAnchorMismatch;
        outcome.error = "disclosed key does not hash back to the trust anchor";
        return outcome;
    }

    std::vector<std::uint64_t> matching;
    for (const auto& [ticket, entry] : pending_) {
        if (entry.replay_key.domain_number == disclosure.domain_number &&
            entry.replay_key.spp == disclosure.spp && entry.key_id == disclosure.key_id) {
            matching.push_back(ticket);
        }
    }
    if (matching.empty()) {
        outcome.status = Status::DisclosureForUnknownPending;
        outcome.error = "disclosure matches no pending delayed message";
        return outcome;
    }

    bool all_ok = true;
    for (std::uint64_t ticket : matching) {
        PendingEntry& entry = pending_.at(ticket);
        KeyMaterial disclosure_key{disclosure.key_id, disclosure.key};
        ByteVector calculated;
        std::string crypto_error;
        if (!calculateIcv(entry.algorithm, entry.icv_length, disclosure_key.secret,
                         entry.covered_prefix, entry.gmac_iv, calculated, crypto_error)) {
            outcome.status = Status::CryptoError;
            outcome.error = crypto_error;
            all_ok = false;
            continue;
        }

        if (!constantTimeEquals(calculated, entry.icv)) {
            VerifyResult rejected = entry.metadata;
            rejected.status = Status::AuthenticationFailed;
            rejected.authenticated = false;
            rejected.pending = false;
            rejected.reason = "disclosed chain key failed ICV verification";
            outcome.results.push_back(rejected);
            outcome.status = Status::AuthenticationFailed;
            outcome.error = rejected.reason;
            all_ok = false;

            const PendingLookup lookup{entry.replay_key, entry.sequence_id};
            pending_index_.erase(lookup);
            pending_.erase(ticket);
            continue;
        }

        const SequenceWindow::Check window_check =
            replay_windows_.check(entry.replay_key, entry.sequence_id);
        if (window_check != SequenceWindow::Check::Accept) {
            VerifyResult rejected = entry.metadata;
            rejected.status = window_check == SequenceWindow::Check::Replay
                                   ? Status::ReplayDetected
                                   : Status::SequenceOutsideWindow;
            rejected.authenticated = false;
            rejected.pending = false;
            rejected.reason = "sequence window rejected released delayed message";
            outcome.results.push_back(rejected);
            outcome.status = rejected.status;
            outcome.error = rejected.reason;
            all_ok = false;

            const PendingLookup lookup{entry.replay_key, entry.sequence_id};
            pending_index_.erase(lookup);
            pending_.erase(ticket);
            continue;
        }

        replay_windows_.commit(entry.replay_key, entry.sequence_id);

        VerifyResult released = entry.metadata;
        released.status = Status::Ok;
        released.authenticated = true;
        released.pending = false;
        released.reason = "released after valid one-way key-chain disclosure";
        released.ticket = ticket;
        released.icv = entry.icv;
        outcome.released_tickets.push_back(ticket);
        outcome.results.push_back(released);
        released_[ticket] = released;

        const PendingLookup lookup{entry.replay_key, entry.sequence_id};
        pending_index_.erase(lookup);
        pending_.erase(ticket);
    }

    outcome.ok = all_ok && !outcome.released_tickets.empty();
    if (outcome.ok) {
        outcome.status = Status::Ok;
        outcome.error.clear();
    }
    return outcome;
}

std::optional<VerifyResult> PtpSecurityEngine::takeReleasedResult(std::uint64_t ticket) {
    auto found = released_.find(ticket);
    if (found == released_.end()) {
        return std::nullopt;
    }
    VerifyResult result = found->second;
    released_.erase(found);
    return result;
}

std::optional<PendingInfo> PtpSecurityEngine::pendingInfo(std::uint64_t ticket) const {
    auto found = pending_.find(ticket);
    if (found == pending_.end()) {
        return std::nullopt;
    }
    const PendingEntry& entry = found->second;
    PendingInfo info;
    info.ticket = entry.ticket;
    info.replay_key = entry.replay_key;
    info.sequence_id = entry.sequence_id;
    info.key_id = entry.key_id;
    info.received_slot = entry.received_slot;
    info.packet_digest_snapshot = entry.digest_snapshot;
    return info;
}

std::vector<std::uint64_t> PtpSecurityEngine::pendingTickets() const {
    std::vector<std::uint64_t> tickets;
    tickets.reserve(pending_.size());
    for (const auto& [ticket, entry] : pending_) {
        tickets.push_back(ticket);
    }
    return tickets;
}

std::size_t PtpSecurityEngine::pendingCount() const {
    return pending_.size();
}

void PtpSecurityEngine::clearReplayState() {
    replay_windows_.resetAll();
    pending_.clear();
    pending_index_.clear();
    released_.clear();
}

std::vector<ByteVector> generateSha256KeyChain(std::uint32_t depth,
                                               const ByteVector& terminal_seed) {
    std::vector<ByteVector> chain(depth + 1);
    chain[depth] = terminal_seed;
    for (std::uint32_t index = depth; index > 0; --index) {
        chain[index - 1] = Sha256::hash(chain[index]);
    }
    return chain;
}

ByteVector generateSha256KeyChainEntry(const ByteVector& terminal_seed,
                                       std::uint32_t index_from_terminal,
                                       std::uint32_t depth) {
    ByteVector current = terminal_seed;
    for (std::uint32_t i = 0; i < index_from_terminal && i < depth; ++i) {
        current = Sha256::hash(current);
    }
    return current;
}

} // namespace ptpsec
