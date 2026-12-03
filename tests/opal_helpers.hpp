#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "tcg_opal/tcg_opal.hpp"
#include "opal_test.hpp"

using namespace tcg::opal;

// Small end-to-end wire client around ControlPlane for the test suite.
struct WireRig {
    explicit WireRig(DeviceConfig config = DeviceConfig{}) : plane(std::move(config)) {}

    ControlPlane plane;
    std::uint16_t comId = kOpalDiscoveryComId;
    std::uint32_t hostCounter = 1000;

    std::uint32_t nextHostId() { return ++hostCounter; }

    std::vector<Byte> rawFrame(std::uint32_t tper, std::uint32_t host, std::uint32_t seq,
                                CommandId id, std::vector<Token> params) {
        return buildCommandComPacket(comId, tper, host, seq,
                                      buildCommandTokens(id, std::move(params)));
    }

    // Send a command on an established session; seq is consumed/advanced.
    CommandResponse send(std::uint32_t tper, std::uint32_t host, std::uint32_t& seq,
                          CommandId id, std::vector<Token> params) {
        const std::uint32_t usedSequence = seq;
        ++seq;
        std::vector<Byte> frame =
            rawFrame(tper, host, usedSequence, id, std::move(params));
        Result<std::vector<Byte>> output = plane.processComPacket(ByteView(frame));
        OPAL_CHECK_OK(output);
        if (!output.ok()) {
            return CommandResponse{OpalError::InternalError, {}};
        }
        Result<ParsedComPacket> parsed = parseComPacket(ByteView(output.value()));
        OPAL_CHECK_OK(parsed);
        Result<std::vector<Token>> tokens = parseTokenStream(parsed->tokens);
        OPAL_CHECK_OK(tokens);
        Result<CommandResponse> response = parseResponseTokens(tokens.value());
        OPAL_CHECK_OK(response);
        return response.valueOr(CommandResponse{OpalError::InternalError, {}});
    }

    // Start a session through the zero control channel; returns tper id.
    std::uint32_t startSession(std::uint32_t hostId) {
        std::vector<Byte> frame = buildCommandComPacket(
            comId, 0, 0, 0,
            buildCommandTokens(CommandId::StartSession,
                               {Token::integer(static_cast<std::uint64_t>(hostId))}));
        Result<std::vector<Byte>> output = plane.processComPacket(ByteView(frame));
        OPAL_CHECK_OK(output);
        Result<ParsedComPacket> parsed = parseComPacket(ByteView(output.value()));
        OPAL_CHECK_OK(parsed);
        Result<std::vector<Token>> tokens = parseTokenStream(parsed->tokens);
        OPAL_CHECK_OK(tokens);
        Result<CommandResponse> response = parseResponseTokens(tokens.value());
        OPAL_CHECK_OK(response);
        OPAL_CHECK_EQ(response->status, OpalError::Ok);
        return response->results[0].asUint().value();
    }

    void authAdmin(std::uint32_t tper, std::uint32_t host, std::uint32_t& seq,
                    const std::string& password = "opal-admin") {
        CommandResponse response = send(
            tper, host, seq, CommandId::Authenticate,
            {Token::tinyUint(1), Token::tinyUint(0), Token::text(password)});
        OPAL_CHECK_EQ(response.status, OpalError::Ok);
    }

    void authUser(std::uint32_t tper, std::uint32_t host, std::uint32_t& seq,
                   std::uint32_t rangeId, const std::string& password = "opal-user") {
        CommandResponse response = send(
            tper, host, seq, CommandId::Authenticate,
            {Token::tinyUint(2), Token::tinyUint(static_cast<std::uint8_t>(rangeId)),
             Token::text(password)});
        OPAL_CHECK_EQ(response.status, OpalError::Ok);
    }

    LockingRange makeRange(std::uint32_t id, std::uint64_t start, std::uint64_t length,
                            std::string name = "range") const {
        LockingRange range;
        range.id = id;
        range.name = std::move(name);
        range.lba = LbaRange{start, length};
        range.enabled = true;
        range.readLockingEnabled = true;
        range.writeLockingEnabled = true;
        range.readLocked = true;
        range.writeLocked = true;
        return range;
    }
};
