#ifndef SSHV_KEXINIT_HPP
#define SSHV_KEXINIT_HPP

#include "sshv/namelist.hpp"
#include "sshv/packet.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace sshv {

// Parsed SSH_MSG_KEXINIT (message type 20), RFC 4253 section 7.1.
struct KexInitMessage {
    std::array<std::uint8_t, 16> cookie{};
    AlgorithmLists algorithms;
    bool firstKexPacketFollows = false;
    std::uint32_t reserved = 0;  // reserved uint32, must be zero on the wire
};

// Parse a full SSH payload whose first byte is SSH_MSG_KEXINIT (20).
// The payload must be exactly the KEXINIT structure (no trailing bytes).
Error parseKexInit(ByteView payload, KexInitMessage& out);

// Encode a KEXINIT into a complete SSH payload (including the type byte).
std::vector<std::uint8_t> encodeKexInitPayload(const KexInitMessage& message);

// Encode and frame a KEXINIT as a valid binary transport packet.
std::vector<std::uint8_t> buildKexInitFrame(const KexInitMessage& message,
                                            std::size_t blockSize = kDefaultBlockSize);

}  // namespace sshv

#endif  // SSHV_KEXINIT_HPP
