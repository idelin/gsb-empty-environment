#pragma once

#include "secoc/bitstream.hpp"

#include <cstdint>
#include <map>
#include <string>

namespace secoc {

// Per-Data-ID SecOC bit-layout and verification policy.
//
// Wire layout inside the Secured I-PDU (bit offsets from frame start, fields
// packed back-to-back):
//
//   +-------------------+------------------------+----------------------+
//   | Secured Payload   | Truncated Freshness    | Truncated            |
//   | payloadBits       | Value fvTxLength bits  | Authenticator        |
//   |                   | (low bits of full FV)  | authTxLength bits    |
//   +-------------------+------------------------+----------------------+
//
// The complete 64-bit Freshness Value is segmented (MSB -> LSB):
//
//   +--------------+----------------+-------------------+
//   | Trip Counter | Reset Counter  | Message Counter   |
//   | tripBits     | resetBits      | messageBits       |
//   +--------------+----------------+-------------------+
//   tripBits + resetBits + messageBits == 64.
//
// The on-wire truncated FV is the lowest freshnessValueTxLength bits of the
// full FV; configuration requires freshnessValueTxLength <= messageBits so
// that it is exactly the low part of the Message Counter.
struct DataIdConfig {
    uint16_t dataId = 0;
    BitOrder bitOrder = BitOrder::BigEndian;

    unsigned payloadBits = 0;
    unsigned authInfoTxLength = 32;        // truncated MAC length in bits (top bits)
    unsigned freshnessValueTxLength = 12;  // truncated FV length in bits (low bits)

    unsigned tripCounterBits = 16;
    unsigned resetCounterBits = 16;
    unsigned messageCounterBits = 32;

    unsigned verifyAttempts = 8;  // hard cap on CMAC evaluations per received frame
    unsigned maxDelta = 8;         // max backward block-steps during reconstruction
    unsigned cmacFullLength = 16;  // bytes the injected CMAC callback writes (AES-128-CMAC = 16)
    bool replayGate = true;        // reject MAC-valid FV not newer than committed high-water

    unsigned totalLayoutBits() const {
        return payloadBits + freshnessValueTxLength + authInfoTxLength;
    }

    size_t layoutBytes() const {
        return static_cast<size_t>((totalLayoutBits() + 7u) / 8u);
    }

    // Fail-closed validation of all cross-field constraints.
    bool validate(std::string& error) const;
};

// Container of per-Data-ID configurations with a small dependency-free config
// file parser (INI-like, see config/secoc_example.conf for the grammar).
class SecOcConfig {
public:
    bool add(const DataIdConfig& config, std::string& error);
    const DataIdConfig* find(uint16_t dataId) const;
    const std::map<uint16_t, DataIdConfig>& all() const { return dataIds_; }
    size_t size() const { return dataIds_.size(); }

    bool loadString(const std::string& text, std::string& error);
    bool loadFile(const std::string& path, std::string& error);

private:
    std::map<uint16_t, DataIdConfig> dataIds_;
};

// Parses the documented config grammar into `config`. Exposed for unit tests.
bool parseSecOcConfigText(const std::string& text, SecOcConfig& config, std::string& error);

} // namespace secoc
