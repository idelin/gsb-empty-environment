#pragma once

#include "pkmv2/bytes.hpp"
#include "pkmv2/error.hpp"
#include "pkmv2/window.hpp"

#include <vector>

namespace pkmv2 {

enum class Role : std::uint8_t {
    Ms = 0,
    Bs = 1
};

enum class Suite : std::uint8_t {
    AesCcm128 = 0x01
};

enum class ControlType : std::uint8_t {
    SaTekChallenge = 1,
    SaTekRequest = 2,
    SaTekResponse = 3,
    KeyRequest = 4,
    KeyReply = 5
};

enum class Direction : std::uint8_t {
    Downlink = 0,
    Uplink = 1
};

constexpr std::uint8_t kControlVersion = 1;
constexpr std::uint32_t kPnRekeyWarning = 0x7FFFFF00U;
constexpr std::uint32_t kPnHardLimit = 0x7FFFFFFFU;
constexpr std::uint32_t kUplinkPnBit = 0x80000000U;

const char* toString(Role role);
const char* toString(Suite suite);
const char* toString(ControlType type);
const char* toString(Direction direction);

struct TekOffer {
    std::uint8_t eks = 0;
    std::uint64_t lifetimeMillis = 0;
    FixedBytes<kCcmNonceLength> wrapNonce{};
    Bytes wrappedKey;
};

struct ControlMessage {
    ControlType type = ControlType::SaTekChallenge;
    std::uint16_t said = 0;
    Bytes akId;
    FixedBytes<kRandomSize> bsRandom{};
    FixedBytes<kRandomSize> msRandom{};
    Suite suite = Suite::AesCcm128;
    std::uint8_t eks = 0;
    std::uint32_t sequence = 0;
    std::vector<TekOffer> teks;
    FixedBytes<kCmacTagSize> mac{};
};

struct DataFrame {
    std::uint16_t said = 0;
    std::uint8_t eks = 0;
    Direction direction = Direction::Downlink;
    std::uint32_t wirePn = 0;
    Bytes macHeaderAad;
    Bytes sealedPayload;
};

Bytes encodeControlFields(const ControlMessage& message);
Bytes buildControlMacInput(const ControlMessage& message);
Bytes encodeControlMessage(const ControlMessage& message);
Status decodeControlMessage(const Bytes& wire, ControlMessage& message);

std::uint32_t encodeWirePn(Direction direction, std::uint32_t sequencePn);
std::uint32_t decodeWirePn(Direction direction, std::uint32_t wirePn);
bool wirePnMatchesDirection(Direction direction, std::uint32_t wirePn);

Bytes buildDataAad(const DataFrame& frame, Suite suite);
FixedBytes<kCcmNonceLength> dataNonce(const DataFrame& frame);

}  // namespace pkmv2
