#pragma once

#include <cstdint>
#include <vector>

#include "tcg_opal/packet.hpp"
#include "tcg_opal/token.hpp"
#include "tcg_opal/types.hpp"

namespace tcg::opal {

// Library control-plane command profile carried inside the TCG SubPacket
// token stream. The transport (ComPacket/Packet/SubPacket + atom encoding)
// follows TCG Opal 2.01; these command tags define the firmware control plane
// operations used by the embedded library.
enum class CommandId : std::uint8_t {
    Ping = 0,

    // Session lifecycle (StartSession is sent on the zero control session).
    StartSession = 1,
    Authenticate = 2,
    CloseSession = 3,

    // Locking range policy.
    ConfigureRange = 10,
    RemoveRange = 11,
    SetRangeLock = 12,
    LockRange = 13,
    UnlockRange = 14,
    QueryRange = 15,
    CheckAccess = 16,

    // MBR shadowing.
    MbrProvision = 20,
    MbrRead = 21,
    MbrVerify = 22,
    MbrPatch = 23,
};

const char* commandName(CommandId id);

struct CommandRequest {
    CommandId id = CommandId::Ping;
    std::vector<Token> params;
};

struct CommandResponse {
    OpalError status = OpalError::Ok;
    std::vector<Token> results;
};

// Request token stream: [tiny uint CommandId] + parameter tokens.
std::vector<Token> buildCommandTokens(CommandId id, std::vector<Token> params);
Result<CommandRequest> parseCommandTokens(const std::vector<Token>& tokens);

// Response token stream: [uint status code] + result tokens. Status 0 is Ok;
// otherwise the token carries the numeric OpalError code.
std::vector<Token> buildResponseTokens(OpalError status, std::vector<Token> results);
Result<CommandResponse> parseResponseTokens(const std::vector<Token>& tokens);

// Typed parameter helpers with strict type checking.
Result<std::uint64_t> paramUint(const Token& token, const char* name);
Result<std::int64_t> paramSInt(const Token& token, const char* name);
Result<std::vector<Byte>> paramBytes(const Token& token, const char* name);
Result<std::uint8_t> paramU8(const Token& token, const char* name);

// Build a complete ComPacket carrying a command token stream for a session.
// For StartSession pass zero session ids (control session).
std::vector<Byte> buildCommandComPacket(std::uint16_t comId,
                                        std::uint32_t tperSessionNumber,
                                        std::uint32_t hostSessionNumber,
                                        std::uint32_t sequenceNumber,
                                        const std::vector<Token>& commandTokens);

// Build a response ComPacket echoing the request session numbers/sequence.
std::vector<Byte> buildResponseComPacket(std::uint16_t comId,
                                         std::uint32_t tperSessionNumber,
                                         std::uint32_t hostSessionNumber,
                                         std::uint32_t sequenceNumber,
                                         const std::vector<Token>& responseTokens);

} // namespace tcg::opal
