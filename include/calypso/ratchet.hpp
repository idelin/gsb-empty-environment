#pragma once

#include <cstdint>

#include "calypso/common.hpp"
#include "calypso/crypto.hpp"

namespace calypso {

// Chain-of-CMAC transcript ratchet.
//
// Every authenticated record exchange is fed in exact wire order as
// (command APDU bytes, response APDU bytes). Length prefixes bind the frame
// boundaries, while the previous chain value makes insertion, deletion and
// reordering observable at Close Secure Session.
class SessionRatchet {
public:
    SessionRatchet(const Key16& session_key, const Bytes& open_binding);
    ~SessionRatchet();

    SessionRatchet(const SessionRatchet&) = delete;
    SessionRatchet& operator=(const SessionRatchet&) = delete;

    void observeExchange(const Bytes& command_wire, const Bytes& response_wire);
    void observeExchange(const Byte* command, std::size_t command_size,
                         const Byte* response, std::size_t response_size);

    Key16 chain() const;
    std::string chainHex() const;
    std::uint64_t exchangeCount() const noexcept;

    Key16 samCloseMac(Byte cla, Byte ins, Byte p1, Byte p2) const;
    Key16 cardCloseMac(const Key16& sam_mac, const Bytes& close_command_wire) const;

    bool verifySamCloseMac(const Key16& supplied, Byte cla, Byte ins, Byte p1, Byte p2) const;
    bool verifyCardCloseMac(const Key16& supplied, const Key16& sam_mac,
                            const Bytes& close_command_wire) const;

    void destroy();

private:
    Bytes stepMessage(const Bytes& command, const Bytes& response) const;

    Key16 session_key_{};
    Key16 chain_{};
    std::uint64_t exchange_count_ = 0;
    bool destroyed_ = false;
};

}  // namespace calypso
