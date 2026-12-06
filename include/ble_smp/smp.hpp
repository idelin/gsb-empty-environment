#pragma once

#include "ble_smp/p256.hpp"
#include "ble_smp/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace ble_smp {

RandomSource makeDefaultRandomSource();

enum class Role : std::uint8_t {
    Initiator,
    Responder
};

enum class IoCapability : std::uint8_t {
    DisplayOnly = 0x00,
    DisplayYesNo = 0x01,
    KeyboardOnly = 0x02,
    NoInputNoOutput = 0x03,
    KeyboardDisplay = 0x04
};

namespace AuthReqFlag {
constexpr std::uint8_t Bonding = 0x01U;
constexpr std::uint8_t Mitm = 0x04U;
constexpr std::uint8_t SecureConnections = 0x08U;
constexpr std::uint8_t Keypress = 0x10U;
constexpr std::uint8_t Ct2 = 0x20U;
} // namespace AuthReqFlag

enum class SmpOpcode : std::uint8_t {
    PairingRequest = 0x01U,
    PairingResponse = 0x02U,
    PairingConfirm = 0x03U,
    PairingRandom = 0x04U,
    PairingFailed = 0x05U,
    PairingPublicKey = 0x0CU,
    PairingDhKeyCheck = 0x0DU
};

enum class PairingFailureReason : std::uint8_t {
    PasskeyEntryFailed = 0x01U,
    OobDataNotAvailable = 0x02U,
    AuthenticationRequirements = 0x03U,
    ConfirmValueFailed = 0x04U,
    PairingNotSupported = 0x05U,
    EncryptionKeySize = 0x06U,
    CommandNotSupported = 0x07U,
    UnspecifiedReason = 0x08U,
    RepeatedAttempts = 0x09U,
    InvalidParameters = 0x0AU,
    DhKeyCheckFailed = 0x0BU,
    NumericComparisonFailed = 0x0CU,
    Timeout = 0x0DU
};

struct PairingFeatures {
    std::uint8_t ioCapability = static_cast<std::uint8_t>(IoCapability::DisplayYesNo);
    std::uint8_t oobDataFlag = 0x00U;
    std::uint8_t authReq = AuthReqFlag::Bonding | AuthReqFlag::Mitm |
                           AuthReqFlag::SecureConnections;
    std::uint8_t maxEncryptionKeySize = 0x10U;
    std::uint8_t initiatorKeyDistribution = 0x00U;
    std::uint8_t responderKeyDistribution = 0x00U;
};

struct DeviceAddress {
    Bytes6 address{};
    std::uint8_t type = 0x00U;

    AddressParameter toAddressParameter() const;
};

struct Packet {
    std::array<std::uint8_t, 65> bytes{};
    std::size_t length = 0;
};

struct LockedPairingParameters {
    Role localRole = Role::Initiator;
    PairingFeatures initiatorFeatures{};
    PairingFeatures responderFeatures{};
    DeviceAddress initiatorAddress{};
    DeviceAddress responderAddress{};
    bool numericComparison = true;
};

enum class PairingState : std::uint8_t {
    Created,
    RequestSent,
    FeaturesLocked,
    PublicKeyReady,
    PublicKeyAccepted,
    ConfirmCreated,
    PeerConfirmReceived,
    RandomVerified,
    AwaitingNumericConfirmation,
    NumericAccepted,
    DhKeyCheckCreated,
    Completed,
    Failed
};

const char *pairingStateName(PairingState state);
const char *pairingFailureReasonName(PairingFailureReason reason);

Status encodePairingFeaturesPacket(SmpOpcode opcode, const PairingFeatures &features,
                                   Packet &packet);
Status decodePairingFeaturesPacket(const std::uint8_t *data, std::size_t length,
                                   SmpOpcode expectedOpcode, PairingFeatures &features);

Status encodeConfirmPacket(const Bytes16 &confirm, Packet &packet);
Status decodeConfirmPacket(const std::uint8_t *data, std::size_t length, Bytes16 &confirm);

Status encodeRandomPacket(const Bytes16 &random, Packet &packet);
Status decodeRandomPacket(const std::uint8_t *data, std::size_t length, Bytes16 &random);

Status encodePublicKeyPacket(const P256PublicKey &publicKey, Packet &packet);
Status decodePublicKeyPacket(const std::uint8_t *data, std::size_t length,
                             P256PublicKey &publicKey);

Status encodeDhKeyCheckPacket(const Bytes16 &check, Packet &packet);
Status decodeDhKeyCheckPacket(const std::uint8_t *data, std::size_t length, Bytes16 &check);

Status encodePairingFailedPacket(PairingFailureReason reason, Packet &packet);
Status decodePairingFailedPacket(const std::uint8_t *data, std::size_t length,
                                 PairingFailureReason &reason);

struct PairingArbitration {
    static bool numericComparisonCapable(std::uint8_t initiatorIoCapability,
                                        std::uint8_t responderIoCapability);
    static Status lockNumericComparisonParameters(const PairingFeatures &initiator,
                                                   const PairingFeatures &responder);
    static Status validatePeerPublicKey(const P256PublicKey &peerPublicKey,
                                        const P256PublicKey &localPublicKey);
    static Status validateRandomsDistinct(const Bytes16 &localRandom,
                                          const Bytes16 &peerRandom);
};

class NumericComparisonEngine {
public:
    NumericComparisonEngine(Role role, PairingFeatures localFeatures,
                           DeviceAddress localAddress, RandomSource randomSource,
                           DeviceAddress peerAddress = DeviceAddress{});

    Status setPeerAddress(const DeviceAddress &peerAddress);

    Status createPairingRequest(Packet &packet);
    Status handlePairingRequest(const Packet &request, Packet &response);
    Status handlePairingResponse(const Packet &response);

    Status createPublicKeyPacket(Packet &packet);
    Status handlePeerPublicKey(const Packet &packet);

    Status createPairingConfirm(Packet &packet);
    Status handlePairingConfirm(const Packet &packet);

    Status createPairingRandom(Packet &packet);
    Status handlePairingRandom(const Packet &packet);

    Status confirmNumericComparison(bool userAccepted);
    Status createDhKeyCheckPacket(Packet &packet);
    Status handleDhKeyCheck(const Packet &packet);
    Status createPairingFailedPacket(PairingFailureReason reason, Packet &packet);

    PairingState state() const;
    Status lastError() const;
    PairingFailureReason failureReason() const;
    const LockedPairingParameters &lockedParameters() const;

    std::uint32_t numericCode() const;
    std::array<char, 7> numericCodeText() const;
    const Bytes16 &macKeyWire() const;
    const Bytes16 &ltkWire() const;
    const P256PublicKey &localPublicKey() const;
    const P256PublicKey &peerPublicKey() const;

private:
    Status fail(Status status, PairingFailureReason reason =
                                  PairingFailureReason::UnspecifiedReason);
    Status lockFeatures(const PairingFeatures &initiator, const PairingFeatures &responder);
    const Bytes16 &localRandom() const;
    const PairingFeatures &roleLocalFeatures() const;
    const DeviceAddress &roleLocalAddress() const;
    const DeviceAddress &rolePeerAddress() const;
    void roleOrientedRandoms(Bytes16 *initiatorRandom, Bytes16 *responderRandom) const;

    Role role_;
    PairingFeatures localFeatures_;
    DeviceAddress localAddress_;
    DeviceAddress peerAddress_;
    RandomSource randomSource_;

    PairingState state_ = PairingState::Created;
    Status lastError_ = Status::Ok;
    PairingFailureReason failureReason_ = PairingFailureReason::UnspecifiedReason;
    LockedPairingParameters locked_;
    bool parametersLocked_ = false;

    P256KeyPair localKeyPair_{};
    bool hasLocalKeyPair_ = false;
    P256PublicKey peerPublicKey_{};
    bool hasPeerPublicKey_ = false;
    Bytes32 dhKeyWire_{};

    Bytes16 initiatorRandom_{};
    Bytes16 responderRandom_{};
    bool hasInitiatorRandom_ = false;
    bool hasResponderRandom_ = false;
    std::array<Bytes16, 8> consumedPeerRandoms_{};
    std::size_t consumedPeerRandomCount_ = 0;

    Bytes16 localConfirm_{};
    Bytes16 peerConfirm_{};
    bool hasLocalConfirm_ = false;
    bool hasPeerConfirm_ = false;

    Bytes16 macKeyWire_{};
    Bytes16 ltkWire_{};
    bool keysDerived_ = false;
    std::uint32_t numericCode_ = 0;
    bool userConfirmationAccepted_ = false;

    Bytes16 localDhKeyCheck_{};
    Bytes16 peerDhKeyCheck_{};
    bool hasLocalDhKeyCheck_ = false;
    bool hasPeerDhKeyCheck_ = false;
};

} // namespace ble_smp
