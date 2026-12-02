#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace zmtp {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

inline Bytes toBytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

inline std::string toString(const Bytes& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

// A complete ZMTP multi-frame message group. The group is the atomic unit of
// delivery: a receiver either observes every part or none of them.
struct Message {
    std::vector<Bytes> parts;

    Message() = default;
    explicit Message(std::vector<Bytes> parts_) : parts(std::move(parts_)) {}

    static Message single(std::string text) {
        Message message;
        message.parts.push_back(toBytes(text));
        return message;
    }

    void push(Bytes part) { parts.push_back(std::move(part)); }
    void pushString(const std::string& text) { parts.push_back(toBytes(text)); }

    bool empty() const { return parts.empty(); }
    std::size_t size() const { return parts.size(); }

    Bytes& operator[](std::size_t index) { return parts[index]; }
    const Bytes& operator[](std::size_t index) const { return parts[index]; }

    bool operator==(const Message& other) const { return parts == other.parts; }
    bool operator!=(const Message& other) const { return !(*this == other); }
};

enum class SocketType { Dealer, Router };

enum class SendStatus {
    Ok,            // Whole message enqueued into the peer connection pipe.
    HwmDrop,       // Per-peer high water mark reached; the whole group dropped.
    Unreachable,   // ROUTER_MANDATORY=1 and no peer owns the routing id.
    SilentDrop,    // ROUTER default: unknown routing id discarded silently.
    NoLink,        // Socket has no open connection (DEALER side).
    EmptyMessage   // ROUTER send requires at least the routing-id frame.
};

const char* sendStatusName(SendStatus status);

}  // namespace zmtp
