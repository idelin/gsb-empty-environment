#include "calypso/ratchet.hpp"

#include <cstring>

namespace calypso {

namespace {

Bytes domain(const char* label) {
    const std::size_t length = std::strlen(label);
    return Bytes(reinterpret_cast<const Byte*>(label),
                 reinterpret_cast<const Byte*>(label) + length);
}

void appendBytes(Bytes& output, const Byte* data, std::size_t size) {
    output.insert(output.end(), data, data + size);
}

void appendKey(Bytes& output, const Key16& key) {
    appendBytes(output, key.data(), key.size());
}

}  // namespace

SessionRatchet::SessionRatchet(const Key16& session_key, const Bytes& open_binding)
    : session_key_(session_key) {
    Bytes initial_message = domain("CALYPSO-RATCHET-INIT-V1");
    appendBytes(initial_message, open_binding.data(), open_binding.size());
    chain_ = aesCmac(session_key_, initial_message);
}

SessionRatchet::~SessionRatchet() {
    destroy();
}

void SessionRatchet::observeExchange(const Bytes& command_wire, const Bytes& response_wire) {
    observeExchange(command_wire.data(), command_wire.size(),
                    response_wire.data(), response_wire.size());
}

void SessionRatchet::observeExchange(const Byte* command, std::size_t command_size,
                                     const Byte* response, std::size_t response_size) {
    if (destroyed_) throw CalypsoError(ErrorCode::SessionClosed, "session ratchet is destroyed");
    if ((command == nullptr && command_size != 0) ||
        (response == nullptr && response_size != 0)) {
        throw CalypsoError(ErrorCode::InvalidArgument, "ratchet received a null APDU buffer");
    }

    Bytes message = domain("CALYPSO-RATCHET-STEP-V1");
    appendKey(message, chain_);
    Bytes sequence = beU64(exchange_count_ + 1);
    appendBytes(message, sequence.data(), sequence.size());
    Bytes command_length = beU32(static_cast<std::uint32_t>(command_size));
    appendBytes(message, command_length.data(), command_length.size());
    appendBytes(message, command, command_size);
    Bytes response_length = beU32(static_cast<std::uint32_t>(response_size));
    appendBytes(message, response_length.data(), response_length.size());
    appendBytes(message, response, response_size);

    chain_ = aesCmac(session_key_, message);
    ++exchange_count_;
}

Key16 SessionRatchet::chain() const {
    if (destroyed_) throw CalypsoError(ErrorCode::SessionClosed, "session ratchet is destroyed");
    return chain_;
}

std::string SessionRatchet::chainHex() const {
    const Key16 current = chain();
    return hexEncode(current.data(), current.size());
}

std::uint64_t SessionRatchet::exchangeCount() const noexcept {
    return exchange_count_;
}

Key16 SessionRatchet::samCloseMac(Byte cla, Byte ins, Byte p1, Byte p2) const {
    if (destroyed_) throw CalypsoError(ErrorCode::SessionClosed, "session ratchet is destroyed");
    Bytes message = domain("CALYPSO-CLOSE-SAM-V1");
    Bytes count = beU64(exchange_count_);
    appendBytes(message, count.data(), count.size());
    appendKey(message, chain_);
    const Byte header[4] = {cla, ins, p1, p2};
    appendBytes(message, header, sizeof(header));
    return aesCmac(session_key_, message);
}

Key16 SessionRatchet::cardCloseMac(const Key16& sam_mac,
                                   const Bytes& close_command_wire) const {
    if (destroyed_) throw CalypsoError(ErrorCode::SessionClosed, "session ratchet is destroyed");
    Bytes message = domain("CALYPSO-CLOSE-CARD-V1");
    appendKey(message, sam_mac);
    appendBytes(message, close_command_wire.data(), close_command_wire.size());
    Bytes count = beU64(exchange_count_);
    appendBytes(message, count.data(), count.size());
    appendKey(message, chain_);
    return aesCmac(session_key_, message);
}

bool SessionRatchet::verifySamCloseMac(const Key16& supplied, Byte cla, Byte ins,
                                       Byte p1, Byte p2) const {
    const Key16 expected = samCloseMac(cla, ins, p1, p2);
    return constantTimeEqual(supplied, expected);
}

bool SessionRatchet::verifyCardCloseMac(const Key16& supplied, const Key16& sam_mac,
                                        const Bytes& close_command_wire) const {
    const Key16 expected = cardCloseMac(sam_mac, close_command_wire);
    return constantTimeEqual(supplied, expected);
}

void SessionRatchet::destroy() {
    if (destroyed_) return;
    secureWipe(session_key_);
    secureWipe(chain_);
    exchange_count_ = 0;
    destroyed_ = true;
}

}  // namespace calypso
