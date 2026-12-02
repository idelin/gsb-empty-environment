#include "zmtp/command.hpp"

#include <cstring>
#include <limits>

namespace zmtp {

Bytes Command::encodeBody() const {
    if (name.size() > 0xFFu) {
        // ZMTP command names are length-prefixed by one octet.
        return {};
    }
    Bytes body;
    body.reserve(1 + name.size() + data.size());
    body.push_back(static_cast<Byte>(name.size()));
    body.insert(body.end(), name.begin(), name.end());
    body.insert(body.end(), data.begin(), data.end());
    return body;
}

Bytes Command::encodeFrame() const {
    Bytes body = encodeBody();
    return zmtp::encodeFrame(body, /*more=*/false, /*command=*/true);
}

bool Command::parseBody(const Byte* data, std::size_t length, Command& out,
                        std::string& error) {
    if (data == nullptr || length < 1) {
        error = "command body too short";
        return false;
    }
    const std::size_t nameLength = data[0];
    if (length < 1 + nameLength) {
        error = "command name truncated";
        return false;
    }
    out.name.assign(reinterpret_cast<const char*>(data + 1), nameLength);
    const std::size_t dataOffset = 1 + nameLength;
    out.data.assign(data + dataOffset, data + length);
    return true;
}

bool Command::parseFrame(const Frame& frame, Command& out, std::string& error) {
    if (!frame.command) {
        error = "frame is not a command frame";
        return false;
    }
    return parseBody(frame.payload.data(), frame.payload.size(), out, error);
}

void Metadata::set(std::string name, std::string value) {
    for (auto& property : properties) {
        if (property.first == name) {
            property.second = std::move(value);
            return;
        }
    }
    properties.emplace_back(std::move(name), std::move(value));
}

const std::string* Metadata::get(const std::string& name) const {
    for (const auto& property : properties) {
        if (property.first == name) return &property.second;
    }
    return nullptr;
}

std::string Metadata::getOr(const std::string& name,
                            const std::string& fallback) const {
    const std::string* value = get(name);
    return value ? *value : fallback;
}

Bytes Metadata::encode() const {
    Bytes out;
    for (const auto& property : properties) {
        const std::string& name = property.first;
        const std::string& value = property.second;
        if (name.size() > 0xFFu || value.size() > 0xFFFFFFFFu) continue;
        out.push_back(static_cast<Byte>(name.size()));
        out.insert(out.end(), name.begin(), name.end());
        const std::uint32_t valueLength = static_cast<std::uint32_t>(value.size());
        out.push_back(static_cast<Byte>((valueLength >> 24) & 0xFFu));
        out.push_back(static_cast<Byte>((valueLength >> 16) & 0xFFu));
        out.push_back(static_cast<Byte>((valueLength >> 8) & 0xFFu));
        out.push_back(static_cast<Byte>(valueLength & 0xFFu));
        out.insert(out.end(), value.begin(), value.end());
    }
    return out;
}

bool Metadata::decode(const Byte* data, std::size_t length, Metadata& out,
                      std::string& error) {
    if (data == nullptr) {
        error = "metadata null";
        return false;
    }
    std::size_t offset = 0;
    Metadata parsed;
    while (offset < length) {
        if (length - offset < 1) {
            error = "metadata name length truncated";
            return false;
        }
        const std::size_t nameLength = data[offset++];
        if (length - offset < nameLength) {
            error = "metadata name truncated";
            return false;
        }
        std::string name(reinterpret_cast<const char*>(data + offset), nameLength);
        offset += nameLength;

        if (length - offset < 4) {
            error = "metadata value length truncated";
            return false;
        }
        std::uint32_t valueLength = 0;
        for (int i = 0; i < 4; ++i) {
            valueLength = (valueLength << 8) | data[offset++];
        }
        if (static_cast<std::uint64_t>(offset) + valueLength > length) {
            error = "metadata value truncated";
            return false;
        }
        std::string value(reinterpret_cast<const char*>(data + offset),
                          valueLength);
        offset += valueLength;
        parsed.properties.emplace_back(std::move(name), std::move(value));
    }
    out = std::move(parsed);
    return true;
}

ReadyCommand ReadyCommand::forSocket(std::string socketType,
                                      std::string identity) {
    ReadyCommand ready;
    ready.metadata.set(PROP_SOCKET_TYPE, std::move(socketType));
    if (!identity.empty()) {
        ready.metadata.set(PROP_IDENTITY, std::move(identity));
    }
    return ready;
}

Bytes ReadyCommand::encodeFrame() const {
    Command command;
    command.name = NAME;
    command.data = metadata.encode();
    return command.encodeFrame();
}

bool ReadyCommand::parse(const Command& command, ReadyCommand& out,
                        std::string& error) {
    if (command.name != NAME) {
        error = "not a READY command: " + command.name;
        return false;
    }
    Metadata metadata;
    if (!Metadata::decode(command.data, metadata, error)) return false;
    out.metadata = std::move(metadata);
    return true;
}

bool ReadyCommand::parseFrame(const Frame& frame, ReadyCommand& out,
                              std::string& error) {
    Command command;
    if (!Command::parseFrame(frame, command, error)) return false;
    return parse(command, out, error);
}

std::string ReadyCommand::routingId() const {
    if (const std::string* id = metadata.get(PROP_ROUTING_ID)) return *id;
    if (const std::string* id = metadata.get(PROP_IDENTITY)) return *id;
    return {};
}

std::string ReadyCommand::socketType() const {
    return metadata.getOr(PROP_SOCKET_TYPE);
}

}  // namespace zmtp
