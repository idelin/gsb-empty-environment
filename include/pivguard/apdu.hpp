// Minimal APDU framing helpers for the PIV messages handled by PivSession.
// PIVGuard does not talk PC/SC itself: the host transports these command
// APDUs and feeds the raw response APDUs (data + SW1 SW2) back in.
#pragma once

#include "pivguard/result.hpp"

#include <cstdint>

namespace pivguard {

constexpr Byte kSwSuccess1 = 0x90;
constexpr Byte kSwSuccess2 = 0x00;
constexpr Byte kSwPinLocked1 = 0x69;
constexpr Byte kSwPinLocked2 = 0x83;

struct ApduResponse {
    Bytes data;          // response body (may be empty)
    Byte sw1 = 0;
    Byte sw2 = 0;

    bool isSuccess() const noexcept {
        return sw1 == kSwSuccess1 && sw2 == kSwSuccess2;
    }
    bool isPinLocked() const noexcept {
        return sw1 == kSwPinLocked1 && sw2 == kSwPinLocked2;
    }
    // VERIFY wrong-PIN counters use SW1=0x63, SW2 = 0xC0 | retries on many
    // cards (the low nibble carries the remaining retry count).
    bool isPinRetryCounter() const noexcept { return sw1 == 0x63; }
    int pinRetriesRemaining() const noexcept { return sw2 & 0x0F; }

    std::string statusHex() const;
};

// Split a raw response APDU into body + status words. Requires at least SW1/SW2.
VerifyResult parseApduResponse(const Bytes& raw, ApduResponse& response);

// Encode a command APDU with data field using short Lc (and extended Lc when
// the data exceeds 255 bytes). No Le byte is appended (callers that need an
// explicit Le can use encodeCommandApduWithLe).
Bytes encodeCommandApdu(Byte cla, Byte ins, Byte p1, Byte p2, const Bytes& data);

// Convenience builders for the fixed PIV flow.
Bytes buildSelectPivAidCommand(const Bytes& pivAid);
Bytes buildVerifyPinCommand(const std::string& pin);
Bytes buildGetChuidCommand();

// The canonical PIV AID from NIST SP 800-73-4.
Bytes pivDefaultAid();

}  // namespace pivguard
