#include "tcg_opal/command.hpp"

namespace tcg::opal {

const char* commandName(CommandId id) {
    switch (id) {
        case CommandId::Ping: return "Ping";
        case CommandId::StartSession: return "StartSession";
        case CommandId::Authenticate: return "Authenticate";
        case CommandId::CloseSession: return "CloseSession";
        case CommandId::ConfigureRange: return "ConfigureRange";
        case CommandId::RemoveRange: return "RemoveRange";
        case CommandId::SetRangeLock: return "SetRangeLock";
        case CommandId::LockRange: return "LockRange";
        case CommandId::UnlockRange: return "UnlockRange";
        case CommandId::QueryRange: return "QueryRange";
        case CommandId::CheckAccess: return "CheckAccess";
        case CommandId::MbrProvision: return "MbrProvision";
        case CommandId::MbrRead: return "MbrRead";
        case CommandId::MbrVerify: return "MbrVerify";
        case CommandId::MbrPatch: return "MbrPatch";
    }
    return "UnknownCommand";
}

std::vector<Token> buildCommandTokens(CommandId id, std::vector<Token> params) {
    std::vector<Token> tokens;
    tokens.reserve(params.size() + 1);
    tokens.push_back(Token::tinyUint(static_cast<std::uint8_t>(static_cast<unsigned>(id))));
    for (Token& param : params) {
        tokens.push_back(std::move(param));
    }
    return tokens;
}

Result<CommandRequest> parseCommandTokens(const std::vector<Token>& tokens) {
    if (tokens.empty()) {
        return Result<CommandRequest>(OpalError::MalformedCommand, "empty command stream");
    }
    Result<std::uint64_t> idValue = tokens[0].asUint();
    if (!idValue.ok()) {
        return Result<CommandRequest>(idValue.status());
    }
    const std::uint64_t id = idValue.value();
    if (id > 255) {
        return Result<CommandRequest>(OpalError::UnknownCommand, "command id out of range");
    }
    CommandRequest request;
    request.id = static_cast<CommandId>(static_cast<std::uint8_t>(id));
    request.params.assign(tokens.begin() + 1, tokens.end());
    return request;
}

std::vector<Token> buildResponseTokens(OpalError status, std::vector<Token> results) {
    std::vector<Token> tokens;
    tokens.reserve(results.size() + 1);
    tokens.push_back(Token::integer(static_cast<std::uint64_t>(static_cast<std::uint32_t>(status))));
    for (Token& result : results) {
        tokens.push_back(std::move(result));
    }
    return tokens;
}

Result<CommandResponse> parseResponseTokens(const std::vector<Token>& tokens) {
    if (tokens.empty()) {
        return Result<CommandResponse>(OpalError::MalformedCommand, "empty response stream");
    }
    Result<std::uint64_t> statusValue = tokens[0].asUint();
    if (!statusValue.ok()) {
        return Result<CommandResponse>(statusValue.status());
    }
    CommandResponse response;
    response.status = static_cast<OpalError>(static_cast<std::uint32_t>(statusValue.value()));
    response.results.assign(tokens.begin() + 1, tokens.end());
    return response;
}

Result<std::uint64_t> paramUint(const Token& token, const char* name) {
    Result<std::uint64_t> value = token.asUint();
    if (!value.ok()) {
        return Result<std::uint64_t>(Status(OpalError::MalformedCommand,
                                             std::string("parameter '") + name +
                                                 "' must be an unsigned integer"));
    }
    return value;
}

Result<std::int64_t> paramSInt(const Token& token, const char* name) {
    Result<std::int64_t> value = token.asSInt();
    if (!value.ok()) {
        return Result<std::int64_t>(Status(OpalError::MalformedCommand,
                                            std::string("parameter '") + name +
                                                "' must be a signed integer"));
    }
    return value;
}

Result<std::vector<Byte>> paramBytes(const Token& token, const char* name) {
    Result<std::vector<Byte>> value = token.asBytes();
    if (!value.ok()) {
        return Result<std::vector<Byte>>(Status(OpalError::MalformedCommand,
                                                 std::string("parameter '") + name +
                                                     "' must be a byte string"));
    }
    return value;
}

Result<std::uint8_t> paramU8(const Token& token, const char* name) {
    Result<std::uint64_t> value = paramUint(token, name);
    if (!value.ok()) {
        return Result<std::uint8_t>(value.status());
    }
    if (value.value() > 0xFF) {
        return Result<std::uint8_t>(Status(OpalError::InvalidArgument,
                                           std::string("parameter '") + name + "' exceeds u8"));
    }
    return static_cast<std::uint8_t>(value.value());
}

std::vector<Byte> buildCommandComPacket(std::uint16_t comId,
                                         std::uint32_t tperSessionNumber,
                                         std::uint32_t hostSessionNumber,
                                         std::uint32_t sequenceNumber,
                                         const std::vector<Token>& commandTokens) {
    const std::vector<Byte> tokenBytes = encodeTokenStream(commandTokens);
    PacketFields packet;
    packet.tperSessionNumber = tperSessionNumber;
    packet.hostSessionNumber = hostSessionNumber;
    packet.sequenceNumber = sequenceNumber;
    return buildLayeredComPacket(comId, packet, ByteView(tokenBytes));
}

std::vector<Byte> buildResponseComPacket(std::uint16_t comId,
                                         std::uint32_t tperSessionNumber,
                                         std::uint32_t hostSessionNumber,
                                         std::uint32_t sequenceNumber,
                                         const std::vector<Token>& responseTokens) {
    const std::vector<Byte> tokenBytes = encodeTokenStream(responseTokens);
    PacketFields packet;
    packet.tperSessionNumber = tperSessionNumber;
    packet.hostSessionNumber = hostSessionNumber;
    packet.sequenceNumber = sequenceNumber;
    // Responses carry no acknowledgement in this control-plane profile.
    packet.ackType = 0;
    packet.acknowledgement = 0;
    return buildLayeredComPacket(comId, packet, ByteView(tokenBytes));
}

} // namespace tcg::opal
