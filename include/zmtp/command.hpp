#pragma once

#include "zmtp/codec.hpp"
#include "zmtp/types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace zmtp {

// A ZMTP command frame body: 1-octet name length, name, then command data.
struct Command {
    std::string name;
    Bytes data;

    // Encode the command body (name-length prefix + name + data).
    Bytes encodeBody() const;
    // Encode the complete ZMTP COMMAND frame (flags + length + body).
    Bytes encodeFrame() const;

    static bool parseBody(const Byte* data, std::size_t length, Command& out,
                          std::string& error);
    static bool parseFrame(const Frame& frame, Command& out, std::string& error);
};

// ZMTP metadata block used by READY and other commands:
//   repeated property = name-length(u8) name value-length(u32 BE) value
struct Metadata {
    std::vector<std::pair<std::string, std::string>> properties;

    void set(std::string name, std::string value);
    // Returns the value for `name` (case-sensitive), or nullptr.
    const std::string* get(const std::string& name) const;
    std::string getOr(const std::string& name,
                       const std::string& fallback = {}) const;

    Bytes encode() const;
    static bool decode(const Byte* data, std::size_t length, Metadata& out,
                       std::string& error);
    static bool decode(const Bytes& bytes, Metadata& out, std::string& error) {
        return decode(bytes.data(), bytes.size(), out, error);
    }
};

// READY command (NULL mechanism handshake). Carries Socket-Type and optionally
// Identity / Routing-Id metadata.
struct ReadyCommand {
    static constexpr const char* NAME = "READY";
    static constexpr const char* PROP_SOCKET_TYPE = "Socket-Type";
    static constexpr const char* PROP_IDENTITY = "Identity";
    static constexpr const char* PROP_ROUTING_ID = "Routing-Id";

    Metadata metadata;

    ReadyCommand() = default;
    explicit ReadyCommand(Metadata meta) : metadata(std::move(meta)) {}

    static ReadyCommand forSocket(std::string socketType,
                                  std::string identity = {});

    // Full ZMTP command frame bytes (COMMAND flag set).
    Bytes encodeFrame() const;

    static bool parse(const Command& command, ReadyCommand& out,
                      std::string& error);
    static bool parseFrame(const Frame& frame, ReadyCommand& out,
                           std::string& error);

    // Peer-advertised routing id: prefers Routing-Id, then Identity.
    std::string routingId() const;
    std::string socketType() const;
};

}  // namespace zmtp
