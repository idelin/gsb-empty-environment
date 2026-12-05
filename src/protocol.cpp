#include "rplsec/protocol.hpp"

#include <algorithm>

namespace {

void appendU8(std::vector<std::uint8_t>& output, std::uint8_t value) {
    output.push_back(value);
}

void appendU16(std::vector<std::uint8_t>& output, std::uint16_t value) {
    output.push_back(static_cast<std::uint8_t>(value >> 8U));
    output.push_back(static_cast<std::uint8_t>(value));
}

std::uint16_t readU16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

} // namespace

namespace rplsec {

bool parseRplOptions(const std::uint8_t* data, std::size_t length,
                     std::size_t& offset, std::vector<RplOption>& options,
                     ErrorCode& error) {
    options.clear();
    while (offset < length) {
        const std::uint8_t type = data[offset];
        if (type == static_cast<std::uint8_t>(OptionType::Pad1)) {
            options.push_back(RplOption{type, {}});
            ++offset;
            continue;
        }
        if (length - offset < 2U) {
            error = ErrorCode::MalformedOption;
            return false;
        }
        const std::uint8_t optionLength = data[offset + 1U];
        if (static_cast<std::size_t>(optionLength) > length - offset - 2U) {
            error = ErrorCode::MalformedOption;
            return false;
        }
        RplOption option;
        option.type = type;
        option.value.assign(data + offset + 2U,
                            data + offset + 2U + optionLength);
        options.push_back(std::move(option));
        offset += 2U + optionLength;
    }
    error = ErrorCode::Ok;
    return true;
}

bool encodeRplOptions(const std::vector<RplOption>& options,
                      std::vector<std::uint8_t>& output, ErrorCode& error) {
    for (const RplOption& option : options) {
        if (option.type == static_cast<std::uint8_t>(OptionType::Pad1)) {
            if (!option.value.empty()) {
                error = ErrorCode::MalformedOption;
                return false;
            }
            output.push_back(option.type);
            continue;
        }
        if (option.value.size() > 255U) {
            error = ErrorCode::MalformedOption;
            return false;
        }
        output.push_back(option.type);
        output.push_back(static_cast<std::uint8_t>(option.value.size()));
        output.insert(output.end(), option.value.begin(), option.value.end());
    }
    error = ErrorCode::Ok;
    return true;
}

bool encodeControlBody(const RplControlMessage& message,
                       std::vector<std::uint8_t>& body, ErrorCode& error) {
    body.clear();
    switch (message.code) {
    case ControlCode::Dis:
    case ControlCode::SecureDis:
        appendU8(body, message.dis.flags);
        break;

    case ControlCode::Dio:
    case ControlCode::SecureDio: {
        if (message.dio.mop > 7U || message.dio.prf > 7U) {
            error = ErrorCode::InvalidArgument;
            return false;
        }
        appendU8(body, message.dio.instanceId);
        appendU8(body, message.dio.versionNumber);
        appendU16(body, message.dio.rank);
        const std::uint8_t gMopPrf = static_cast<std::uint8_t>(
            (message.dio.grounded ? 0x80U : 0U) |
            static_cast<std::uint8_t>((message.dio.mop & 0x07U) << 3U) |
            (message.dio.prf & 0x07U));
        appendU8(body, gMopPrf);
        appendU8(body, message.dio.dtsn);
        appendU8(body, message.dio.flags);
        appendU8(body, message.dio.reserved);
        body.insert(body.end(), message.dio.dodagId.begin(),
                    message.dio.dodagId.end());
        if (!encodeRplOptions(message.dio.options, body, error)) {
            return false;
        }
        break;
    }

    case ControlCode::Dao:
    case ControlCode::SecureDao: {
        appendU8(body, message.dao.instanceId);
        const std::uint8_t flags = static_cast<std::uint8_t>(
            (message.dao.daoAckRequested ? 0x80U : 0U) |
            (message.dao.dodagIdPresent ? 0x40U : 0U) |
            (message.dao.flags & 0x3FU));
        appendU8(body, flags);
        appendU8(body, message.dao.reserved);
        appendU8(body, message.dao.daoSequence);
        if (message.dao.dodagIdPresent) {
            body.insert(body.end(), message.dao.dodagId.begin(),
                        message.dao.dodagId.end());
        }
        if (!encodeRplOptions(message.dao.options, body, error)) {
            return false;
        }
        break;
    }

    case ControlCode::DaoAck:
    case ControlCode::SecureDaoAck: {
        appendU8(body, message.daoAck.instanceId);
        const std::uint8_t flags = static_cast<std::uint8_t>(
            (message.daoAck.dodagIdPresent ? 0x80U : 0U) |
            (message.daoAck.flags & 0x7FU));
        appendU8(body, flags);
        appendU8(body, message.daoAck.daoSequence);
        appendU8(body, message.daoAck.status);
        if (message.daoAck.dodagIdPresent) {
            body.insert(body.end(), message.daoAck.dodagId.begin(),
                        message.daoAck.dodagId.end());
        }
        if (!encodeRplOptions(message.daoAck.options, body, error)) {
            return false;
        }
        break;
    }

    case ControlCode::ConsistencyCheck:
        appendU8(body, message.cc.response ? 0x80U : 0x00U);
        body.insert(body.end(), message.cc.nonce.begin(),
                    message.cc.nonce.end());
        break;
    }
    error = ErrorCode::Ok;
    return true;
}

bool decodeControlBody(ControlCode code, const std::uint8_t* data,
                       std::size_t length, RplControlMessage& message,
                       ErrorCode& error) {
    if (data == nullptr && length != 0U) {
        error = ErrorCode::InvalidArgument;
        return false;
    }
    switch (code) {
    case ControlCode::Dis:
    case ControlCode::SecureDis:
        if (length != 1U) {
            error = ErrorCode::MalformedControlBody;
            return false;
        }
        message.dis.flags = data[0];
        error = ErrorCode::Ok;
        return true;

    case ControlCode::Dio:
    case ControlCode::SecureDio: {
        if (length < 24U) {
            error = ErrorCode::MalformedControlBody;
            return false;
        }
        message.dio.instanceId = data[0];
        message.dio.versionNumber = data[1];
        message.dio.rank = readU16(data + 2);
        message.dio.grounded = (data[4] & 0x80U) != 0U;
        message.dio.mop = static_cast<std::uint8_t>((data[4] >> 3U) & 0x07U);
        message.dio.prf = static_cast<std::uint8_t>(data[4] & 0x07U);
        message.dio.dtsn = data[5];
        message.dio.flags = data[6];
        message.dio.reserved = data[7];
        std::copy(data + 8, data + 24, message.dio.dodagId.begin());
        std::size_t offset = 24U;
        if (!parseRplOptions(data, length, offset, message.dio.options,
                             error)) {
            return false;
        }
        error = ErrorCode::Ok;
        return true;
    }

    case ControlCode::Dao:
    case ControlCode::SecureDao: {
        if (length < 4U) {
            error = ErrorCode::MalformedControlBody;
            return false;
        }
        message.dao.instanceId = data[0];
        message.dao.daoAckRequested = (data[1] & 0x80U) != 0U;
        message.dao.dodagIdPresent = (data[1] & 0x40U) != 0U;
        message.dao.flags = data[1];
        message.dao.reserved = data[2];
        message.dao.daoSequence = data[3];
        std::size_t offset = 4U;
        if (message.dao.dodagIdPresent) {
            if (length < 20U) {
                error = ErrorCode::MalformedControlBody;
                return false;
            }
            std::copy(data + 4, data + 20, message.dao.dodagId.begin());
            offset = 20U;
        }
        if (!parseRplOptions(data, length, offset, message.dao.options,
                             error)) {
            return false;
        }
        error = ErrorCode::Ok;
        return true;
    }

    case ControlCode::DaoAck:
    case ControlCode::SecureDaoAck: {
        if (length < 4U) {
            error = ErrorCode::MalformedControlBody;
            return false;
        }
        message.daoAck.instanceId = data[0];
        message.daoAck.dodagIdPresent = (data[1] & 0x80U) != 0U;
        message.daoAck.flags = data[1];
        message.daoAck.daoSequence = data[2];
        message.daoAck.status = data[3];
        message.daoAck.reserved = static_cast<std::uint8_t>(data[1] & 0x7FU);
        std::size_t offset = 4U;
        if (message.daoAck.dodagIdPresent) {
            if (length < 20U) {
                error = ErrorCode::MalformedControlBody;
                return false;
            }
            std::copy(data + 4, data + 20, message.daoAck.dodagId.begin());
            offset = 20U;
        }
        if (!parseRplOptions(data, length, offset, message.daoAck.options,
                             error)) {
            return false;
        }
        error = ErrorCode::Ok;
        return true;
    }

    case ControlCode::ConsistencyCheck:
        if (length != 17U) {
            error = ErrorCode::MalformedControlBody;
            return false;
        }
        message.cc.response = (data[0] & 0x80U) != 0U;
        std::copy(data + 1, data + 17, message.cc.nonce.begin());
        error = ErrorCode::Ok;
        return true;
    }
    error = ErrorCode::UnsupportedControlCode;
    return false;
}

CcmNonce makeCcmNonce(const SourceId& sourceId, std::uint32_t counter,
                      KeyIdMode kim, SecurityLevel level) noexcept {
    CcmNonce nonce{};
    std::copy(sourceId.begin(), sourceId.end(), nonce.begin());
    nonce[8] = static_cast<std::uint8_t>(counter >> 24U);
    nonce[9] = static_cast<std::uint8_t>(counter >> 16U);
    nonce[10] = static_cast<std::uint8_t>(counter >> 8U);
    nonce[11] = static_cast<std::uint8_t>(counter);
    nonce[12] = static_cast<std::uint8_t>(
        (static_cast<std::uint8_t>(kim) << 6U) |
        static_cast<std::uint8_t>(level));
    return nonce;
}

LollipopOrder compareLollipop(std::uint8_t candidate,
                              std::uint8_t current) noexcept {
    const bool candidateStartup = candidate >= 240U;
    const bool currentStartup = current >= 240U;
    const bool candidateNormal = candidate <= 127U;
    const bool currentNormal = current <= 127U;
    if ((!candidateStartup && !candidateNormal) ||
        (!currentStartup && !currentNormal)) {
        return LollipopOrder::Invalid;
    }
    if (candidateStartup && currentStartup) {
        if (candidate == current) {
            return LollipopOrder::Same;
        }
        return candidate > current ? LollipopOrder::Newer
                                   : LollipopOrder::Older;
    }
    if (candidateNormal && currentNormal) {
        if (candidate == current) {
            return LollipopOrder::Same;
        }
        const unsigned int forward =
            static_cast<unsigned int>(
                (static_cast<unsigned int>(candidate) + 128U -
                 static_cast<unsigned int>(current)) %
            128U);
        return forward <= 64U ? LollipopOrder::Newer : LollipopOrder::Older;
    }
    if (candidateNormal && currentStartup) {
        return LollipopOrder::Newer;
    }
    return LollipopOrder::Older;
}

bool decodeUnsecureControl(const std::uint8_t* data, std::size_t length,
                           RplControlMessage& message, ErrorCode& error) {
    if (data == nullptr || length < 5U) {
        error = ErrorCode::PacketTooShort;
        return false;
    }
    if (data[0] != kIcmpv6RplType) {
        error = ErrorCode::InvalidIcmpType;
        return false;
    }
    const std::uint8_t rawCode = data[1];
    ControlCode code = ControlCode::Dis;
    switch (rawCode) {
    case 0x00:
        code = ControlCode::Dis;
        break;
    case 0x01:
        code = ControlCode::Dio;
        break;
    case 0x02:
        code = ControlCode::Dao;
        break;
    case 0x03:
        code = ControlCode::DaoAck;
        break;
    default:
        error = ErrorCode::UnsupportedControlCode;
        return false;
    }
    message.code = code;
    message.icmpChecksum = readU16(data + 2);
    return decodeControlBody(code, data + 4, length - 4, message, error);
}

} // namespace rplsec
