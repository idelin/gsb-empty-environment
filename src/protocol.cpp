#include "felica/protocol.hpp"

#include "felica/crypto.hpp"
#include "felica/service_code.hpp"
#include "protocol_internal.hpp"

#include <algorithm>
#include <cstddef>
#include <vector>

namespace felica {
namespace {

void appendU16(std::vector<Byte>& out, std::uint16_t value) {
    out.push_back(static_cast<Byte>(value >> 8));
    out.push_back(static_cast<Byte>(value & 0xFFU));
}

void appendU24(std::vector<Byte>& out, std::uint32_t value) {
    out.push_back(static_cast<Byte>((value >> 16) & 0xFFU));
    out.push_back(static_cast<Byte>((value >> 8) & 0xFFU));
    out.push_back(static_cast<Byte>(value & 0xFFU));
}

void appendIdm(std::vector<Byte>& out, const Idm& idm) {
    out.insert(out.end(), idm.begin(), idm.end());
}

void appendBlock(std::vector<Byte>& out, const Block& block) {
    out.insert(out.end(), block.begin(), block.end());
}

void appendServices(std::vector<Byte>& out, const std::vector<std::uint16_t>& services) {
    out.push_back(static_cast<Byte>(services.size()));
    for (std::uint16_t service : services) {
        appendU16(out, service);
    }
}

void appendDirection(std::vector<Byte>& out, internal::Direction direction) {
    if (direction == internal::Direction::CardToReader) {
        out.push_back('C');
        out.push_back('2');
        out.push_back('R');
    } else {
        out.push_back('R');
        out.push_back('2');
        out.push_back('C');
    }
}

void appendBlocks(std::vector<Byte>& out, const std::vector<std::uint16_t>& blocks) {
    out.push_back(static_cast<Byte>(blocks.size()));
    for (std::uint16_t block : blocks) {
        appendU16(out, block);
    }
}

}  // namespace

Status canonicalizeServiceCodes(const std::vector<std::uint16_t>& input,
                                std::vector<std::uint16_t>& output) {
    output.clear();
    if (input.empty()) {
        return errorStatus(ErrorCode::InvalidArgument);
    }
    if (input.size() > 255) {
        return errorStatus(ErrorCode::TooManyItems);
    }

    for (std::uint16_t value : input) {
        if (ServiceCode{value}.kind() == ServiceKind::Invalid) {
            return errorStatus(ErrorCode::InvalidServiceCode);
        }
    }

    output = input;
    std::sort(output.begin(), output.end());
    if (std::adjacent_find(output.begin(), output.end()) != output.end()) {
        output.clear();
        return errorStatus(ErrorCode::DuplicateService);
    }
    return okStatus();
}

Status canonicalizeNodeCodes(const std::vector<std::uint16_t>& input,
                             std::vector<std::uint16_t>& output) {
    output.clear();
    if (input.size() > 255) {
        return errorStatus(ErrorCode::TooManyItems);
    }
    output = input;
    std::sort(output.begin(), output.end());
    if (std::adjacent_find(output.begin(), output.end()) != output.end()) {
        output.clear();
        return errorStatus(ErrorCode::DuplicateNode);
    }
    return okStatus();
}

bool serviceIsAuthorized(const std::vector<std::uint16_t>& authorized_services,
                         std::uint16_t service_code) noexcept {
    return std::binary_search(authorized_services.begin(),
                              authorized_services.end(),
                              service_code);
}

SessionKeys deriveSessionKeys(const Key& master_key,
                              const Idm& idm,
                              const std::vector<std::uint16_t>& canonical_services,
                              const Challenge& m1c,
                              const Challenge& m2c) {
    SessionKeys keys;

    std::vector<Byte> sk1_input;
    sk1_input.reserve(1 + kIdmSize + 1 + canonical_services.size() * 2 + 32);
    sk1_input.push_back(0x01);
    appendIdm(sk1_input, idm);
    appendServices(sk1_input, canonical_services);
    sk1_input.insert(sk1_input.end(), m1c.begin(), m1c.end());
    sk1_input.insert(sk1_input.end(), m2c.begin(), m2c.end());
    keys.sk1 = aes128Cmac(master_key, sk1_input);

    std::vector<Byte> sk2_input;
    sk2_input.reserve(1 + kIdmSize + 1 + canonical_services.size() * 2 + 32 + 16);
    sk2_input.push_back(0x02);
    appendIdm(sk2_input, idm);
    appendServices(sk2_input, canonical_services);
    sk2_input.insert(sk2_input.end(), m1c.begin(), m1c.end());
    sk2_input.insert(sk2_input.end(), m2c.begin(), m2c.end());
    sk2_input.insert(sk2_input.end(), keys.sk1.begin(), keys.sk1.end());
    keys.sk2 = aes128Cmac(master_key, sk2_input);

    secureZero(sk1_input);
    secureZero(sk2_input);
    return keys;
}

namespace internal {

namespace {

std::vector<Byte> authMacInput(Byte label,
                               const Idm& idm,
                               const std::vector<std::uint16_t>& services,
                               Direction direction,
                               const Challenge& m1c,
                               const Challenge& m2c) {
    std::vector<Byte> input;
    input.reserve(1 + kIdmSize + 1 + services.size() * 2 + 3 + 32 + 32);
    input.push_back(label);
    appendIdm(input, idm);
    appendServices(input, services);
    appendDirection(input, direction);
    input.insert(input.end(), m1c.begin(), m1c.end());
    input.insert(input.end(), m2c.begin(), m2c.end());
    return input;
}

}  // namespace

Block computeM2r(const Key& sk1,
                 const Idm& idm,
                 const std::vector<std::uint16_t>& services,
                 const Challenge& m1c,
                 const Challenge& m2c) {
    const std::vector<Byte> input =
        authMacInput(0x21, idm, services, Direction::CardToReader, m1c, m2c);
    return aes128Cmac(sk1, input);
}

Block computeM3r(const Key& sk1,
                 const Idm& idm,
                 const std::vector<std::uint16_t>& services,
                 const Challenge& m1c,
                 const Challenge& m2c,
                 const Block& m2r) {
    std::vector<Byte> input =
        authMacInput(0x22, idm, services, Direction::CardToReader, m1c, m2c);
    appendBlock(input, m2r);
    return aes128Cmac(sk1, input);
}

Block computeM3c(const Key& sk1,
                 const Idm& idm,
                 const std::vector<std::uint16_t>& services,
                 const Challenge& m1c,
                 const Challenge& m2c,
                 const Block& m2r) {
    std::vector<Byte> input =
        authMacInput(0x23, idm, services, Direction::ReaderToCard, m1c, m2c);
    appendBlock(input, m2r);
    return aes128Cmac(sk1, input);
}

Block computeM4r(const Key& sk2,
                 const Idm& idm,
                 const std::vector<std::uint16_t>& services,
                 const Challenge& m1c,
                 const Challenge& m2c,
                 const Block& m2r,
                 const Block& m3c) {
    std::vector<Byte> input =
        authMacInput(0x24, idm, services, Direction::CardToReader, m1c, m2c);
    appendBlock(input, m2r);
    appendBlock(input, m3c);
    return aes128Cmac(sk2, input);
}

Block authIv(const Key& sk1,
             const Idm& idm,
             const std::vector<std::uint16_t>& services,
             const Challenge& m1c,
             const Challenge& m2c,
             Direction direction,
             AuthIvPurpose purpose) {
    std::vector<Byte> input =
        authMacInput(0x25, idm, services, direction, m1c, m2c);
    input.push_back(static_cast<Byte>(purpose));
    return aes128Cmac(sk1, input);
}

Mac readRequestMac(const Key& sk2,
                   const Idm& idm,
                   std::uint16_t service_code,
                   const std::vector<std::uint16_t>& blocks,
                   std::uint32_t wcnt) {
    std::vector<Byte> input;
    input.reserve(1 + kIdmSize + 2 + 1 + blocks.size() * 2 + 3 + 3);
    input.push_back(0x31);
    appendIdm(input, idm);
    appendU16(input, service_code);
    appendBlocks(input, blocks);
    appendU24(input, wcnt);
    appendDirection(input, Direction::ReaderToCard);
    return aes128CmacTruncated8(sk2, input);
}

Mac readResponseMac(const Key& sk2,
                    CardStatus status,
                    const Idm& idm,
                    std::uint16_t service_code,
                    const std::vector<std::uint16_t>& blocks,
                    std::uint32_t wcnt,
                    const std::vector<Block>& data) {
    std::vector<Byte> input;
    input.reserve(1 + 1 + kIdmSize + 2 + 1 + blocks.size() * 2 + 3 +
                  data.size() * kBlockSize + 3);
    input.push_back(0x32);
    input.push_back(cardStatusByte(status));
    appendIdm(input, idm);
    appendU16(input, service_code);
    appendBlocks(input, blocks);
    appendU24(input, wcnt);
    for (const Block& block : data) {
        appendBlock(input, block);
    }
    appendDirection(input, Direction::CardToReader);
    return aes128CmacTruncated8(sk2, input);
}

Mac writeRequestMac(const Key& sk2,
                    const Idm& idm,
                    std::uint16_t service_code,
                    std::uint16_t block_number,
                    std::uint32_t wcnt,
                    const Block& data) {
    std::vector<Byte> input;
    input.reserve(1 + kIdmSize + 2 + 2 + 3 + kBlockSize + 3);
    input.push_back(0x33);
    appendIdm(input, idm);
    appendU16(input, service_code);
    appendU16(input, block_number);
    appendU24(input, wcnt);
    appendBlock(input, data);
    appendDirection(input, Direction::ReaderToCard);
    return aes128CmacTruncated8(sk2, input);
}

Mac writeResponseMac(const Key& sk2,
                     CardStatus status,
                     const Idm& idm,
                     std::uint16_t service_code,
                     std::uint16_t block_number,
                     std::uint32_t wcnt) {
    std::vector<Byte> input;
    input.reserve(1 + 1 + kIdmSize + 2 + 2 + 3 + 3);
    input.push_back(0x34);
    input.push_back(cardStatusByte(status));
    appendIdm(input, idm);
    appendU16(input, service_code);
    appendU16(input, block_number);
    appendU24(input, wcnt);
    appendDirection(input, Direction::CardToReader);
    return aes128CmacTruncated8(sk2, input);
}

ErrorCode errorFromCardStatus(Byte status) noexcept {
    switch (static_cast<CardStatus>(status)) {
        case CardStatus::Success:
            return ErrorCode::Ok;
        case CardStatus::AuthenticationRequired:
            return ErrorCode::NotAuthenticated;
        case CardStatus::UnauthorizedService:
            return ErrorCode::ServiceNotAuthorized;
        case CardStatus::ServiceReadOnly:
            return ErrorCode::ServiceReadOnly;
        case CardStatus::InvalidBlock:
            return ErrorCode::BlockNotFound;
        case CardStatus::MacFailure:
            return ErrorCode::MacMismatch;
        case CardStatus::WcntReplay:
            return ErrorCode::WcntReplay;
        case CardStatus::WcntSkip:
            return ErrorCode::WcntSkip;
        case CardStatus::WcntExhausted:
            return ErrorCode::WcntExhausted;
        case CardStatus::DecrementOnly:
            return ErrorCode::DecrementOnly;
        case CardStatus::IdmMismatch:
            return ErrorCode::IdmMismatch;
        case CardStatus::InvalidFrame:
            return ErrorCode::MalformedFrame;
        case CardStatus::UnsupportedOperation:
            return ErrorCode::InvalidArgument;
    }
    return ErrorCode::MalformedFrame;
}

}  // namespace internal
}  // namespace felica
