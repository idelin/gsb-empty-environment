#pragma once

#include "calypso/common.hpp"

namespace calypso {

// Synchronous APDU transport. A production SAM host adapts its PC/SC or
// proprietary SAM/contactless driver to this interface.
class IApduTransport {
public:
    virtual ~IApduTransport() = default;

    // Sends one complete command APDU and returns one complete response APDU,
    // including SW1/SW2. Implementations must not silently truncate frames.
    virtual Bytes transceive(const Bytes& command_apdu) = 0;
};

}  // namespace calypso
