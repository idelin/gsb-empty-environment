#include "felica/card.hpp"

#include "felica/crypto.hpp"
#include "felica/service_code.hpp"
#include "protocol_internal.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace felica {
namespace {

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

ReadWithMACResponse readResponse(const ReadWithMAC& request,
                                 CardStatus status,
                                 std::vector<Block> data,
                                 const Key& sk2) {
    ReadWithMACResponse response;
    response.status = cardStatusByte(status);
    response.idm = request.idm;
    response.service_code = request.service_code;
    response.block_numbers = request.block_numbers;
    response.wcnt = request.wcnt;
    response.data = std::move(data);
    response.mac = internal::readResponseMac(sk2,
                                             status,
                                             response.idm,
                                             response.service_code,
                                             response.block_numbers,
                                             response.wcnt,
                                             response.data);
    return response;
}

WriteWithMACResponse writeResponse(const WriteWithMAC& request,
                                   CardStatus status,
                                   const Key& sk2) {
    WriteWithMACResponse response;
    response.status = cardStatusByte(status);
    response.idm = request.idm;
    response.service_code = request.service_code;
    response.block_number = request.block_number;
    response.wcnt = request.wcnt;
    response.mac = internal::writeResponseMac(sk2,
                                              status,
                                              response.idm,
                                              response.service_code,
                                              response.block_number,
                                              response.wcnt);
    return response;
}

std::vector<Block> emptyDataFor(const ReadWithMAC& request) {
    return std::vector<Block>(request.block_numbers.size());
}

bool hasDuplicateBlocks(const std::vector<std::uint16_t>& blocks) {
    std::vector<std::uint16_t> sorted = blocks;
    std::sort(sorted.begin(), sorted.end());
    return std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end();
}

}  // namespace

CardEmulator::CardEmulator(Config config)
    : idm_(config.idm),
      master_key_(config.master_key),
      failure_threshold_(config.failure_threshold == 0 ? 1 : config.failure_threshold),
      timeout_ms_(config.timeout_ms),
      wcnt_(config.initial_wcnt & kWcntMask),
      wcnt_exhausted_(wcnt_ >= kWcntExhausted) {
    for (ServiceRecord& service : config.services) {
        if (ServiceCode{service.service_code}.kind() == ServiceKind::Invalid) {
            throw std::invalid_argument("invalid provisioned service code");
        }
        if (services_.find(service.service_code) != services_.end()) {
            throw std::invalid_argument("duplicate provisioned service code");
        }
        services_.emplace(service.service_code, std::move(service));
    }
}

FrameResult<Authentication1Response> CardEmulator::processAuthentication1(
    const Authentication1& request,
    std::uint64_t now_ms) {
    FrameResult<Authentication1Response> result;
    result.status = expireIfNeeded(now_ms);
    if (!result.status.ok()) {
        return result;
    }
    if (state_ != State::Idle) {
        result.status = errorStatus(ErrorCode::InvalidState);
        return result;
    }
    if (request.idm != idm_) {
        reset();
        result.status = errorStatus(ErrorCode::IdmMismatch);
        return result;
    }
    std::vector<std::uint16_t> canonical_nodes;
    std::vector<std::uint16_t> canonical_services;
    result.status = canonicalizeNodeCodes(request.node_codes, canonical_nodes);
    if (!result.status.ok()) {
        return result;
    }
    result.status = canonicalizeServiceCodes(request.service_codes, canonical_services);
    if (!result.status.ok()) {
        return result;
    }
    for (std::uint16_t service_code : canonical_services) {
        if (findService(service_code) == nullptr) {
            result.status = errorStatus(ErrorCode::ServiceNotAuthorized);
            return result;
        }
    }

    session_services_ = std::move(canonical_services);
    m1c_ = request.m1c;
    m2c_ = request.m2c;
    keys_ = deriveSessionKeys(master_key_, idm_, session_services_, m1c_, m2c_);
    m2r_ = internal::computeM2r(keys_.sk1, idm_, session_services_, m1c_, m2c_);
    const Block m3r =
        internal::computeM3r(keys_.sk1, idm_, session_services_, m1c_, m2c_, m2r_);
    const Block iv = internal::authIv(keys_.sk1,
                                      idm_,
                                      session_services_,
                                      m1c_,
                                      m2c_,
                                      internal::Direction::CardToReader,
                                      internal::AuthIvPurpose::M2r);
    const Block m3r_iv = internal::authIv(keys_.sk1,
                                          idm_,
                                          session_services_,
                                          m1c_,
                                          m2c_,
                                          internal::Direction::CardToReader,
                                          internal::AuthIvPurpose::M3r);

    result.frame = Authentication1Response{};
    result.frame.m2r_encrypted = encryptedBlock(keys_.sk1, iv, m2r_);
    result.frame.m3r_encrypted = encryptedBlock(keys_.sk1, m3r_iv, m3r);
    state_ = State::Auth1Done;
    consecutive_failures_ = 0;
    touch(now_ms);
    return result;
}

FrameResult<Authentication2Response> CardEmulator::processAuthentication2(
    const Authentication2& request,
    std::uint64_t now_ms) {
    FrameResult<Authentication2Response> result;
    result.status = expireIfNeeded(now_ms);
    if (!result.status.ok()) {
        return result;
    }
    if (state_ != State::Auth1Done) {
        result.status = errorStatus(ErrorCode::InvalidState);
        return result;
    }

    const Block iv = internal::authIv(keys_.sk1,
                                      idm_,
                                      session_services_,
                                      m1c_,
                                      m2c_,
                                      internal::Direction::ReaderToCard,
                                      internal::AuthIvPurpose::M3c);
    const Block decrypted = decryptedBlock(keys_.sk1, iv, request.m3c_encrypted);
    const Block expected_m3c =
        internal::computeM3c(keys_.sk1, idm_, session_services_, m1c_, m2c_, m2r_);
    if (!constantTimeEqual(decrypted, expected_m3c)) {
        result.status = recordFailure(ErrorCode::ReflectionDetected);
        return result;
    }

    m3c_ = expected_m3c;
    const Block m4r =
        internal::computeM4r(keys_.sk2, idm_, session_services_, m1c_, m2c_, m2r_, m3c_);
    result.frame = Authentication2Response{};
    result.frame.status = cardStatusByte(CardStatus::Success);
    result.frame.m4r = m4r;
    state_ = State::Authenticated;
    consecutive_failures_ = 0;

    secureZero(m1c_);
    secureZero(m2c_);
    secureZero(m2r_);
    secureZero(m3c_);
    touch(now_ms);
    return result;
}

FrameResult<ReadWithMACResponse> CardEmulator::processReadWithMAC(
    const ReadWithMAC& request,
    std::uint64_t now_ms) {
    FrameResult<ReadWithMACResponse> result;
    result.status = expireIfNeeded(now_ms);
    if (!result.status.ok()) {
        return result;
    }
    if (state_ != State::Authenticated) {
        result.status = errorStatus(ErrorCode::NotAuthenticated);
        return result;
    }
    if (request.idm != idm_) {
        reset();
        result.status = errorStatus(ErrorCode::IdmMismatch);
        return result;
    }
    if (request.wcnt > kWcntMask || request.block_numbers.empty() ||
        request.block_numbers.size() > 255 ||
        hasDuplicateBlocks(request.block_numbers)) {
        result.status = errorStatus(ErrorCode::MalformedFrame);
        return result;
    }

    const Mac expected_mac = internal::readRequestMac(keys_.sk2,
                                                      request.idm,
                                                      request.service_code,
                                                      request.block_numbers,
                                                      request.wcnt);
    if (!constantTimeEqual(request.mac, expected_mac)) {
        result.status = recordFailure(ErrorCode::MacMismatch);
        return result;
    }

    CardStatus card_status = CardStatus::Success;
    ErrorCode error = ErrorCode::Ok;
    if (!serviceAuthorized(request.service_code)) {
        card_status = CardStatus::UnauthorizedService;
        error = ErrorCode::ServiceNotAuthorized;
    } else {
        const ServiceCode code{request.service_code};
        if (!code.canRead()) {
            card_status = code.kind() == ServiceKind::Decrement
                              ? CardStatus::UnsupportedOperation
                              : CardStatus::ServiceReadOnly;
            error = code.kind() == ServiceKind::Decrement
                        ? ErrorCode::DecrementOnly
                        : ErrorCode::ServiceNotReadable;
        }
    }

    if (error == ErrorCode::Ok && request.wcnt != wcnt_) {
        if (request.wcnt < wcnt_) {
            card_status = CardStatus::WcntReplay;
            error = ErrorCode::WcntReplay;
        } else {
            card_status = CardStatus::WcntSkip;
            error = ErrorCode::WcntSkip;
        }
    }

    std::vector<Block> data;
    if (error == ErrorCode::Ok) {
        data.reserve(request.block_numbers.size());
        const ServiceRecord* service = findService(request.service_code);
        for (std::uint16_t block_number : request.block_numbers) {
            if (service == nullptr) {
                card_status = CardStatus::UnauthorizedService;
                error = ErrorCode::ServiceNotAuthorized;
                break;
            }
            auto block = service->blocks.find(block_number);
            if (block == service->blocks.end()) {
                card_status = CardStatus::InvalidBlock;
                error = ErrorCode::BlockNotFound;
                break;
            }
            data.push_back(block->second);
        }
    }
    if (error != ErrorCode::Ok) {
        data = emptyDataFor(request);
    }

    result.frame = readResponse(request, card_status, std::move(data), keys_.sk2);
    result.status = errorStatus(error);
    if (error == ErrorCode::Ok) {
        touch(now_ms);
    }
    return result;
}

FrameResult<WriteWithMACResponse> CardEmulator::processWriteWithMAC(
    const WriteWithMAC& request,
    std::uint64_t now_ms) {
    FrameResult<WriteWithMACResponse> result;
    result.status = expireIfNeeded(now_ms);
    if (!result.status.ok()) {
        return result;
    }
    if (state_ != State::Authenticated) {
        result.status = errorStatus(ErrorCode::NotAuthenticated);
        return result;
    }
    if (request.idm != idm_) {
        reset();
        result.status = errorStatus(ErrorCode::IdmMismatch);
        return result;
    }
    if (request.wcnt > kWcntMask) {
        result.status = errorStatus(ErrorCode::MalformedFrame);
        return result;
    }

    const Mac expected_mac = internal::writeRequestMac(keys_.sk2,
                                                       request.idm,
                                                       request.service_code,
                                                       request.block_number,
                                                       request.wcnt,
                                                       request.data);
    if (!constantTimeEqual(request.mac, expected_mac)) {
        result.status = recordFailure(ErrorCode::MacMismatch);
        return result;
    }

    CardStatus card_status = CardStatus::Success;
    ErrorCode error = ErrorCode::Ok;
    if (!serviceAuthorized(request.service_code)) {
        card_status = CardStatus::UnauthorizedService;
        error = ErrorCode::ServiceNotAuthorized;
    } else {
        const ServiceCode code{request.service_code};
        if (code.kind() == ServiceKind::Decrement) {
            card_status = CardStatus::DecrementOnly;
            error = ErrorCode::DecrementOnly;
        } else if (!code.canWrite()) {
            card_status = CardStatus::ServiceReadOnly;
            error = ErrorCode::ServiceReadOnly;
        }
    }

    ServiceRecord* service = findService(request.service_code);
    if (error == ErrorCode::Ok && service == nullptr) {
        card_status = CardStatus::UnauthorizedService;
        error = ErrorCode::ServiceNotAuthorized;
    }
    if (error == ErrorCode::Ok &&
        service->blocks.find(request.block_number) == service->blocks.end()) {
        card_status = CardStatus::InvalidBlock;
        error = ErrorCode::BlockNotFound;
    }

    if (error == ErrorCode::Ok) {
        if (wcnt_exhausted_ || wcnt_ >= kWcntExhausted) {
            card_status = CardStatus::WcntExhausted;
            error = ErrorCode::WcntExhausted;
        } else if (request.wcnt <= wcnt_) {
            card_status = CardStatus::WcntReplay;
            error = ErrorCode::WcntReplay;
        } else if (request.wcnt != wcnt_ + 1) {
            card_status = CardStatus::WcntSkip;
            error = ErrorCode::WcntSkip;
        }
    }

    if (error == ErrorCode::Ok) {
        service->blocks[request.block_number] = request.data;
        wcnt_ = request.wcnt;
        if (wcnt_ >= kWcntExhausted) {
            wcnt_exhausted_ = true;
        }
        touch(now_ms);
    }

    result.frame = writeResponse(request, card_status, keys_.sk2);
    result.status = errorStatus(error);
    return result;
}

Status CardEmulator::tick(std::uint64_t now_ms) {
    return expireIfNeeded(now_ms);
}

void CardEmulator::reset() noexcept {
    secureZero(keys_.sk1);
    secureZero(keys_.sk2);
    secureZero(m1c_);
    secureZero(m2c_);
    secureZero(m2r_);
    secureZero(m3c_);
    session_services_.clear();
    state_ = State::Idle;
    consecutive_failures_ = 0;
    last_activity_ms_ = 0;
}

bool CardEmulator::sessionKeysZeroed() const noexcept {
    volatile Byte diff = 0;
    for (Byte value : keys_.sk1) {
        diff = static_cast<Byte>(diff | value);
    }
    for (Byte value : keys_.sk2) {
        diff = static_cast<Byte>(diff | value);
    }
    return diff == 0;
}

const Block* CardEmulator::findBlock(std::uint16_t service_code,
                                     std::uint16_t block_number) const {
    const ServiceRecord* service = findService(service_code);
    if (service == nullptr) {
        return nullptr;
    }
    auto block = service->blocks.find(block_number);
    return block == service->blocks.end() ? nullptr : &block->second;
}

const CardEmulator::ServiceRecord* CardEmulator::findService(
    std::uint16_t service_code) const noexcept {
    auto service = services_.find(service_code);
    return service == services_.end() ? nullptr : &service->second;
}

CardEmulator::ServiceRecord* CardEmulator::findService(
    std::uint16_t service_code) noexcept {
    auto service = services_.find(service_code);
    return service == services_.end() ? nullptr : &service->second;
}

bool CardEmulator::serviceAuthorized(std::uint16_t service_code) const noexcept {
    return serviceIsAuthorized(session_services_, service_code) &&
           services_.find(service_code) != services_.end();
}

Status CardEmulator::expireIfNeeded(std::uint64_t now_ms) {
    if (state_ == State::Idle || timeout_ms_ == 0) {
        return okStatus();
    }
    if (now_ms > last_activity_ms_ && now_ms - last_activity_ms_ > timeout_ms_) {
        reset();
        return errorStatus(ErrorCode::Timeout);
    }
    return okStatus();
}

Status CardEmulator::recordFailure(ErrorCode primary_error) {
    ++consecutive_failures_;
    if (consecutive_failures_ >= failure_threshold_) {
        reset();
        return errorStatus(ErrorCode::TooManyFailures);
    }
    return errorStatus(primary_error);
}

void CardEmulator::touch(std::uint64_t now_ms) noexcept {
    last_activity_ms_ = now_ms;
}

}  // namespace felica
