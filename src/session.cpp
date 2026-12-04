#include "ldacs/session.hpp"

#include <cstring>
#include <utility>

#include "ldacs/hkdf.hpp"

namespace ldacs {

namespace {

constexpr char kKdfLabel[] = "LDACS-AUTH-KDF/v1";
constexpr uint8_t kInfoFormatVersion = 1;

} // namespace

AircraftSession::AircraftSession(AircraftProfile profile)
    : profile_(std::move(profile)), replay_(profile_.replayWindowBits) {
    handover_.attach(profile_.homeGsId);
}

Bytes AircraftSession::derivationInfo(Direction direction,
                                     ChannelClass channelClass,
                                     uint16_t gsId, uint8_t channelId) const {
    Bytes info;
    info.reserve(sizeof(kKdfLabel) - 1 + 1 + 1 + 1 + 1 + 3 + 2 + 1);
    info.insert(info.end(), kKdfLabel, kKdfLabel + sizeof(kKdfLabel) - 1);
    info.push_back(kInfoFormatVersion);
    info.push_back(static_cast<uint8_t>(direction));
    info.push_back(static_cast<uint8_t>(channelClass));
    info.push_back(profile_.keyEpoch & 0x01u);

    uint8_t fixed[3];
    putBe24(fixed, profile_.icaoAddress & 0xFFFFFFu);
    info.insert(info.end(), fixed, fixed + 3);

    uint8_t gs[2];
    putBe16(gs, gsId);
    info.insert(info.end(), gs, gs + 2);

    info.push_back(channelId);
    return info;
}

Key32 AircraftSession::controlMacKey(Direction direction, uint16_t gsId,
                                    uint8_t channelId) const {
    Bytes info = derivationInfo(direction, ChannelClass::Control, gsId, channelId);
    Bytes derived = hkdfSha256(profile_.makeRoot, info, HMAC_TAG_SIZE);
    Key32 key{};
    std::memcpy(key.data(), derived.data(), key.size());
    return key;
}

Key16 AircraftSession::dataAesKey(Direction direction, uint16_t gsId,
                                uint8_t channelId) const {
    Bytes info = derivationInfo(direction, ChannelClass::Data, gsId, channelId);
    Bytes derived = hkdfSha256(profile_.makeRoot, info, 16);
    Key16 key{};
    std::memcpy(key.data(), derived.data(), key.size());
    return key;
}

} // namespace ldacs
