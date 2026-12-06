#include "felica/reader.hpp"

#include "felica/crypto.hpp"
#include "felica/service_code.hpp"
#include "protocol_internal.hpp"

#include <algorithm>
#include <random>
#include <utility>

namespace felica {
namespace {

Challenge randomChallenge() {
    Challenge challenge{};
    std::random_device random;
    for (std::size_t i = 0; i < challenge.size(); i += 4) {
        const std::uint32_t value = random();
        challenge[i + 0] = static_cast<Byte>(value >> 24);
        challenge[i + 1] = static_cast<Byte>(value >> 16);
        challenge[i + 2] = static_cast<Byte>(value >> 8);
        challenge[i + 3] = static_cast<Byte>(value);
    }
    return challenge;
}

bool hasDuplicateBlocks(const std::vector<std::uint16_t>& blocks) {
    std::vector<std::uint16_t> sorted = blocks;
    std::sort(sorted.begin(), sorted.end());
    return std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end();
}

Block encryptedBlock(const Key& key, const Block& iv, const Block& plaintext) {
    const std::vector<Byte> ciphertext =
        aes128CbcEncryptExact(key, iv, std::vector<Byte>(plaintext.begin(), plaintext.end()));
    Block result{};
    std::copy(ciphertext.begin(), ciphertext.end(), result.begin());
    return result;
}

Block decryptedBlock(const Key& key, const Block& iv, const Block& ciphertext) {
    const std::vector<Byte> plaintext =
        aes128CbcDecryptExact(key, iv, std::vector<Byte>(ciphertext.begin(), ciphertext.end()));
    Block result{};
    std::copy(plaintext.begin(), plaintext.end(), result.begin());
    return result;
}

}  // namespace

ReaderSecurityModule::ReaderSecurityModule(Config config)
    : master_key_(config.master_key),
      failure_threshold_(config.failure_threshold == 0 ? 1 : config.failure_threshold),
      timeout_ms_(config.timeout_ms),
      initial_wcnt_(config.initial_wcnt & kWcntMask),
      local_wcnt_(config.initial_wcnt & kWcntMask) {}

Status ReaderSecurityModule::beginAuthentication(
    const Idm& idm,
    const std::vector<std::uint16_t>& node_codes,
    const std::vector<std::uint16_t>& service_codes,
    std::uint64_t now_ms,
    Authentication1& out) {
    const Challenge m1c = randomChallenge();
    const Challenge m2c = randomChallenge();
    return beginAuthentication(idm, node_codes, service_codes, m1c, m2c, now_ms, out);
}

Status ReaderSecurityModule::beginAuthentication(
    const Idm& idm,
    const std::vector<std::uint16_t>& node_codes,
    const std::vector<std::uint16_t>& service_codes,
    const Challenge& m1c,
    const Challenge& m2c,
    std::uint64_t now_ms,
    Authentication1& out) {
    const Status expiry = expireIfNeeded(now_ms);
    if (!expiry.ok()) {
        return expiry;
    }

    if (state_ != State::Idle) {
        if (idm != idm_) {
            resetToIdle();
            return errorStatus(ErrorCode::IdmMismatch);
        }
        return errorStatus(ErrorCode::InvalidState);
    }

    std::vector<std::uint16_t> canonical_nodes;
    std::vector<std::uint16_t> canonical_services;
    const Status node_status = canonicalizeNodeCodes(node_codes, canonical_nodes);
    if (!node_status.ok()) {
        return node_status;
    }
    const Status service_status =
        canonicalizeServiceCodes(service_codes, canonical_services);
    if (!service_status.ok()) {
        return service_status;
    }

    resetToIdle();
    idm_ = idm;
    node_codes_ = std::move(canonical_nodes);
    service_codes_ = std::move(canonical_services);
    m1c_ = m1c;
    m2c_ = m2c;
    keys_ = deriveSessionKeys(master_key_, idm_, service_codes_, m1c_, m2c_);

    authentication1_ = Authentication1{};
    authentication1_.idm = idm_;
    authentication1_.node_codes = node_codes_;
    authentication1_.service_codes = service_codes_;
    authentication1_.m1c = m1c_;
    authentication1_.m2c = m2c_;
    out = authentication1_;

    state_ = State::Auth1Sent;
    auth1_response_verified_ = false;
    auth2_sent_ = false;
    touch(now_ms);
    return okStatus();
}

Status ReaderSecurityModule::processAuthentication1Response(
    const Authentication1Response& response,
    std::uint64_t now_ms) {
    const Status expiry = expireIfNeeded(now_ms);
    if (!expiry.ok()) {
        return expiry;
    }
    if (state_ != State::Auth1Sent || auth1_response_verified_) {
        return errorStatus(ErrorCode::InvalidState);
    }

    const Block iv = internal::authIv(keys_.sk1,
                                      idm_,
                                      service_codes_,
                                      m1c_,
                                      m2c_,
                                      internal::Direction::CardToReader,
                                      internal::AuthIvPurpose::M2r);
    const Block decrypted =
        decryptedBlock(keys_.sk1, iv, response.m2r_encrypted);
    const Block expected_m2r =
        internal::computeM2r(keys_.sk1, idm_, service_codes_, m1c_, m2c_);

    if (!constantTimeEqual(decrypted, expected_m2r)) {
        return recordFailure(ErrorCode::AuthenticationFailed);
    }

    const Block clear_m3r = decryptedBlock(
        keys_.sk1,
        internal::authIv(keys_.sk1,
                         idm_,
                         service_codes_,
                         m1c_,
                         m2c_,
                         internal::Direction::CardToReader,
                         internal::AuthIvPurpose::M3r),
        response.m3r_encrypted);
    const Block expected_m3r =
        internal::computeM3r(keys_.sk1, idm_, service_codes_, m1c_, m2c_, expected_m2r);
    if (!constantTimeEqual(clear_m3r, expected_m3r)) {
        return recordFailure(ErrorCode::ReflectionDetected);
    }

    m2r_ = expected_m2r;
    auth1_response_verified_ = true;
    touch(now_ms);
    return okStatus();
}

Status ReaderSecurityModule::buildAuthentication2(std::uint64_t now_ms,
                                                  Authentication2& out) {
    const Status expiry = expireIfNeeded(now_ms);
    if (!expiry.ok()) {
        return expiry;
    }
    if (state_ != State::Auth1Sent || !auth1_response_verified_ || auth2_sent_) {
        return errorStatus(ErrorCode::InvalidState);
    }

    m3c_ = internal::computeM3c(keys_.sk1, idm_, service_codes_, m1c_, m2c_, m2r_);
    const Block iv = internal::authIv(keys_.sk1,
                                      idm_,
                                      service_codes_,
                                      m1c_,
                                      m2c_,
                                      internal::Direction::ReaderToCard,
                                      internal::AuthIvPurpose::M3c);
    out = Authentication2{};
    out.m3c_encrypted = encryptedBlock(keys_.sk1, iv, m3c_);
    auth2_sent_ = true;
    touch(now_ms);
    return okStatus();
}

Status ReaderSecurityModule::processAuthentication2Response(
    const Authentication2Response& response,
    std::uint64_t now_ms) {
    const Status expiry = expireIfNeeded(now_ms);
    if (!expiry.ok()) {
        return expiry;
    }
    if (state_ != State::Auth1Sent || !auth1_response_verified_ || !auth2_sent_) {
        return errorStatus(ErrorCode::InvalidState);
    }
    if (response.status != cardStatusByte(CardStatus::Success)) {
        return recordFailure(internal::errorFromCardStatus(response.status));
    }

    const Block expected_m4r =
        internal::computeM4r(keys_.sk2, idm_, service_codes_, m1c_, m2c_, m2r_, m3c_);
    if (!constantTimeEqual(response.m4r, expected_m4r)) {
        return recordFailure(ErrorCode::AuthenticationFailed);
    }

    state_ = State::Authenticated;
    consecutive_failures_ = 0;
    local_wcnt_ = initial_wcnt_;
    wcnt_exhausted_ = local_wcnt_ >= kWcntExhausted;
    pending_kind_ = PendingKind::None;

    secureZero(m1c_);
    secureZero(m2c_);
    secureZero(m2r_);
    secureZero(m3c_);
    touch(now_ms);
    return okStatus();
}

Status ReaderSecurityModule::buildReadWithMAC(
    std::uint16_t service_code,
    const std::vector<std::uint16_t>& block_numbers,
    std::uint64_t now_ms,
    ReadWithMAC& out) {
    const Status expiry = expireIfNeeded(now_ms);
    if (!expiry.ok()) {
        return expiry;
    }
    if (state_ != State::Authenticated) {
        return errorStatus(ErrorCode::NotAuthenticated);
    }
    if (pending_kind_ != PendingKind::None) {
        return errorStatus(ErrorCode::PendingOperation);
    }

    const Status service_status = validateServiceForRead(service_code);
    if (!service_status.ok()) {
        return service_status;
    }
    if (block_numbers.empty() || block_numbers.size() > 255 ||
        hasDuplicateBlocks(block_numbers)) {
        return errorStatus(ErrorCode::InvalidArgument);
    }

    PendingRead pending;
    pending.service_code = service_code;
    pending.blocks = block_numbers;
    pending.wcnt = local_wcnt_;

    out = ReadWithMAC{};
    out.idm = idm_;
    out.service_code = service_code;
    out.block_numbers = block_numbers;
    out.wcnt = local_wcnt_;
    out.mac = internal::readRequestMac(keys_.sk2,
                                       idm_,
                                       service_code,
                                       block_numbers,
                                       local_wcnt_);

    pending_read_ = std::move(pending);
    pending_kind_ = PendingKind::Read;
    touch(now_ms);
    return okStatus();
}

Status ReaderSecurityModule::processReadWithMACResponse(
    const ReadWithMACResponse& response,
    std::uint64_t now_ms,
    std::vector<Block>& data) {
    const Status expiry = expireIfNeeded(now_ms);
    if (!expiry.ok()) {
        return expiry;
    }
    if (state_ != State::Authenticated || pending_kind_ != PendingKind::Read) {
        return errorStatus(ErrorCode::NoPendingOperation);
    }

    if (response.idm != idm_) {
        resetToIdle();
        return errorStatus(ErrorCode::IdmMismatch);
    }
    if (response.service_code != pending_read_.service_code ||
        response.block_numbers != pending_read_.blocks ||
        response.wcnt != pending_read_.wcnt ||
        response.data.size() != pending_read_.blocks.size()) {
        pending_kind_ = PendingKind::None;
        return recordFailure(ErrorCode::MalformedFrame);
    }

    const CardStatus status = static_cast<CardStatus>(response.status);
    const Mac expected_mac = internal::readResponseMac(keys_.sk2,
                                                       status,
                                                       response.idm,
                                                       response.service_code,
                                                       response.block_numbers,
                                                       response.wcnt,
                                                       response.data);
    if (!constantTimeEqual(response.mac, expected_mac)) {
        pending_kind_ = PendingKind::None;
        return recordFailure(ErrorCode::MacMismatch);
    }

    const ErrorCode card_error = internal::errorFromCardStatus(response.status);
    if (card_error != ErrorCode::Ok) {
        pending_kind_ = PendingKind::None;
        if (card_error == ErrorCode::WcntReplay ||
            card_error == ErrorCode::WcntSkip ||
            card_error == ErrorCode::WcntExhausted ||
            card_error == ErrorCode::MacMismatch) {
            return recordFailure(card_error);
        }
        return errorStatus(card_error);
    }

    data = response.data;
    local_wcnt_ = response.wcnt;
    pending_kind_ = PendingKind::None;
    touch(now_ms);
    return okStatus();
}

Status ReaderSecurityModule::buildWriteWithMAC(
    std::uint16_t service_code,
    std::uint16_t block_number,
    const Block& data,
    std::uint64_t now_ms,
    WriteWithMAC& out) {
    const Status expiry = expireIfNeeded(now_ms);
    if (!expiry.ok()) {
        return expiry;
    }
    if (state_ != State::Authenticated) {
        return errorStatus(ErrorCode::NotAuthenticated);
    }
    if (pending_kind_ != PendingKind::None) {
        return errorStatus(ErrorCode::PendingOperation);
    }

    const Status service_status = validateServiceForWrite(service_code);
    if (!service_status.ok()) {
        return service_status;
    }
    if (wcnt_exhausted_ || local_wcnt_ >= kWcntExhausted) {
        wcnt_exhausted_ = true;
        return errorStatus(ErrorCode::WcntExhausted);
    }

    const std::uint32_t next_wcnt = local_wcnt_ + 1;
    PendingWrite pending;
    pending.service_code = service_code;
    pending.block_number = block_number;
    pending.wcnt = next_wcnt;

    out = WriteWithMAC{};
    out.idm = idm_;
    out.service_code = service_code;
    out.block_number = block_number;
    out.wcnt = next_wcnt;
    out.data = data;
    out.mac = internal::writeRequestMac(keys_.sk2,
                                        idm_,
                                        service_code,
                                        block_number,
                                        next_wcnt,
                                        data);

    pending_write_ = pending;
    pending_kind_ = PendingKind::Write;
    touch(now_ms);
    return okStatus();
}

Status ReaderSecurityModule::processWriteWithMACResponse(
    const WriteWithMACResponse& response,
    std::uint64_t now_ms) {
    const Status expiry = expireIfNeeded(now_ms);
    if (!expiry.ok()) {
        return expiry;
    }
    if (state_ != State::Authenticated || pending_kind_ != PendingKind::Write) {
        return errorStatus(ErrorCode::NoPendingOperation);
    }

    if (response.idm != idm_) {
        resetToIdle();
        return errorStatus(ErrorCode::IdmMismatch);
    }
    if (response.service_code != pending_write_.service_code ||
        response.block_number != pending_write_.block_number ||
        response.wcnt != pending_write_.wcnt) {
        pending_kind_ = PendingKind::None;
        return recordFailure(ErrorCode::MalformedFrame);
    }

    const CardStatus status = static_cast<CardStatus>(response.status);
    const Mac expected_mac = internal::writeResponseMac(keys_.sk2,
                                                        status,
                                                        response.idm,
                                                        response.service_code,
                                                        response.block_number,
                                                        response.wcnt);
    if (!constantTimeEqual(response.mac, expected_mac)) {
        pending_kind_ = PendingKind::None;
        return recordFailure(ErrorCode::MacMismatch);
    }

    const ErrorCode card_error = internal::errorFromCardStatus(response.status);
    if (card_error != ErrorCode::Ok) {
        pending_kind_ = PendingKind::None;
        if (card_error == ErrorCode::WcntReplay ||
            card_error == ErrorCode::WcntSkip ||
            card_error == ErrorCode::WcntExhausted ||
            card_error == ErrorCode::MacMismatch) {
            return recordFailure(card_error);
        }
        return errorStatus(card_error);
    }

    local_wcnt_ = pending_write_.wcnt;
    if (local_wcnt_ >= kWcntExhausted) {
        wcnt_exhausted_ = true;
    }
    pending_kind_ = PendingKind::None;
    touch(now_ms);
    return okStatus();
}

Status ReaderSecurityModule::tick(std::uint64_t now_ms) {
    return expireIfNeeded(now_ms);
}

void ReaderSecurityModule::abort() noexcept {
    resetToIdle();
}

bool ReaderSecurityModule::sessionKeysZeroed() const noexcept {
    volatile Byte diff = 0;
    for (Byte value : keys_.sk1) {
        diff = static_cast<Byte>(diff | value);
    }
    for (Byte value : keys_.sk2) {
        diff = static_cast<Byte>(diff | value);
    }
    return diff == 0;
}

Status ReaderSecurityModule::expireIfNeeded(std::uint64_t now_ms) {
    if (state_ == State::Idle || timeout_ms_ == 0) {
        return okStatus();
    }
    if (now_ms > last_activity_ms_ && now_ms - last_activity_ms_ > timeout_ms_) {
        resetToIdle();
        return errorStatus(ErrorCode::Timeout);
    }
    return okStatus();
}

Status ReaderSecurityModule::recordFailure(ErrorCode primary_error) {
    ++consecutive_failures_;
    if (consecutive_failures_ >= failure_threshold_) {
        resetToIdle();
        return errorStatus(ErrorCode::TooManyFailures);
    }
    return errorStatus(primary_error);
}

void ReaderSecurityModule::resetToIdle() noexcept {
    secureZero(keys_.sk1);
    secureZero(keys_.sk2);
    secureZero(m1c_);
    secureZero(m2c_);
    secureZero(m2r_);
    secureZero(m3c_);
    idm_ = Idm{};
    node_codes_.clear();
    service_codes_.clear();
    authentication1_ = Authentication1{};
    auth1_response_verified_ = false;
    auth2_sent_ = false;
    pending_kind_ = PendingKind::None;
    pending_read_ = PendingRead{};
    pending_write_ = PendingWrite{};
    state_ = State::Idle;
    consecutive_failures_ = 0;
    last_activity_ms_ = 0;
    local_wcnt_ = initial_wcnt_;
    wcnt_exhausted_ = local_wcnt_ >= kWcntExhausted;
}

void ReaderSecurityModule::touch(std::uint64_t now_ms) noexcept {
    last_activity_ms_ = now_ms;
}

Status ReaderSecurityModule::validateServiceForRead(std::uint16_t service_code) const {
    if (!serviceIsAuthorized(service_codes_, service_code)) {
        return errorStatus(ErrorCode::ServiceNotAuthorized);
    }
    const ServiceCode code{service_code};
    if (code.kind() == ServiceKind::Invalid) {
        return errorStatus(ErrorCode::InvalidServiceCode);
    }
    if (!code.canRead()) {
        return errorStatus(ErrorCode::ServiceNotReadable);
    }
    return okStatus();
}

Status ReaderSecurityModule::validateServiceForWrite(std::uint16_t service_code) const {
    if (!serviceIsAuthorized(service_codes_, service_code)) {
        return errorStatus(ErrorCode::ServiceNotAuthorized);
    }
    const ServiceCode code{service_code};
    if (code.kind() == ServiceKind::Invalid) {
        return errorStatus(ErrorCode::InvalidServiceCode);
    }
    if (code.kind() == ServiceKind::Decrement) {
        return errorStatus(ErrorCode::DecrementOnly);
    }
    if (code.kind() == ServiceKind::ReadOnly) {
        return errorStatus(ErrorCode::ServiceReadOnly);
    }
    if (!code.canWrite()) {
        return errorStatus(ErrorCode::ServiceNotWritable);
    }
    return okStatus();
}

}  // namespace felica
