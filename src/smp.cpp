#include "ble_smp/smp.hpp"

#include "ble_smp/smp_crypto.hpp"

#include <cstring>
#include <random>

namespace ble_smp {

AddressParameter DeviceAddress::toAddressParameter() const {
    AddressParameter parameter{};
    std::memcpy(parameter.data(), address.data(), address.size());
    parameter[6] = type;
    return parameter;
}

const char *pairingStateName(PairingState state) {
    switch (state) {
    case PairingState::Created: return "created";
    case PairingState::RequestSent: return "request-sent";
    case PairingState::FeaturesLocked: return "features-locked";
    case PairingState::PublicKeyReady: return "public-key-ready";
    case PairingState::PublicKeyAccepted: return "public-key-accepted";
    case PairingState::ConfirmCreated: return "confirm-created";
    case PairingState::PeerConfirmReceived: return "peer-confirm-received";
    case PairingState::RandomVerified: return "random-verified";
    case PairingState::AwaitingNumericConfirmation: return "awaiting-numeric-confirmation";
    case PairingState::NumericAccepted: return "numeric-accepted";
    case PairingState::DhKeyCheckCreated: return "dhkey-check-created";
    case PairingState::Completed: return "completed";
    case PairingState::Failed: return "failed";
    }
    return "unknown";
}

const char *pairingFailureReasonName(PairingFailureReason reason) {
    switch (reason) {
    case PairingFailureReason::PasskeyEntryFailed: return "passkey entry failed";
    case PairingFailureReason::OobDataNotAvailable: return "OOB data not available";
    case PairingFailureReason::AuthenticationRequirements: return "authentication requirements";
    case PairingFailureReason::ConfirmValueFailed: return "confirm value failed";
    case PairingFailureReason::PairingNotSupported: return "pairing not supported";
    case PairingFailureReason::EncryptionKeySize: return "encryption key size";
    case PairingFailureReason::CommandNotSupported: return "command not supported";
    case PairingFailureReason::UnspecifiedReason: return "unspecified reason";
    case PairingFailureReason::RepeatedAttempts: return "repeated attempts";
    case PairingFailureReason::InvalidParameters: return "invalid parameters";
    case PairingFailureReason::DhKeyCheckFailed: return "DHKey check failed";
    case PairingFailureReason::NumericComparisonFailed: return "numeric comparison failed";
    case PairingFailureReason::Timeout: return "timeout";
    }
    return "unknown reason";
}

RandomSource makeDefaultRandomSource() {
    return [](std::uint8_t *buffer, std::size_t length) -> bool {
        static std::random_device randomDevice;
        std::uniform_int_distribution<unsigned int> distribution(0, 255);
        for (std::size_t index = 0; index < length; ++index) {
            buffer[index] = static_cast<std::uint8_t>(distribution(randomDevice));
        }
        return true;
    };
}

namespace {

Status checkOpcodeAndLength(const std::uint8_t *data, std::size_t length,
                            SmpOpcode expectedOpcode, std::size_t expectedLength) {
    if (data == nullptr) {
        return Status::InvalidPacket;
    }
    if (length != expectedLength) {
        return Status::InvalidLength;
    }
    if (data[0] != static_cast<std::uint8_t>(expectedOpcode)) {
        return Status::InvalidOpcode;
    }
    return Status::Ok;
}

PairingFailureReason reasonForStatus(Status status) {
    switch (status) {
    case Status::DowngradeDetected:
    case Status::AssociationModelUnavailable:
        return PairingFailureReason::AuthenticationRequirements;
    case Status::InvalidLength:
    case Status::InvalidOpcode:
    case Status::InvalidPacket:
    case Status::InvalidParameter:
        return PairingFailureReason::InvalidParameters;
    case Status::ConfirmMismatch:
        return PairingFailureReason::ConfirmValueFailed;
    case Status::DhKeyCheckMismatch:
        return PairingFailureReason::DhKeyCheckFailed;
    case Status::NumericComparisonMismatch:
    case Status::UserRejected:
        return PairingFailureReason::NumericComparisonFailed;
    case Status::RandomReplay:
    case Status::RandomEqual:
        return PairingFailureReason::RepeatedAttempts;
    case Status::UnsupportedFeature:
        return PairingFailureReason::PairingNotSupported;
    default:
        return PairingFailureReason::UnspecifiedReason;
    }
}

} // namespace

Status encodePairingFeaturesPacket(SmpOpcode opcode, const PairingFeatures &features,
                                  Packet &packet) {
    if (opcode != SmpOpcode::PairingRequest && opcode != SmpOpcode::PairingResponse) {
        return Status::InvalidOpcode;
    }
    packet.bytes.fill(0);
    packet.bytes[0] = static_cast<std::uint8_t>(opcode);
    packet.bytes[1] = features.ioCapability;
    packet.bytes[2] = features.oobDataFlag;
    packet.bytes[3] = features.authReq;
    packet.bytes[4] = features.maxEncryptionKeySize;
    packet.bytes[5] = features.initiatorKeyDistribution;
    packet.bytes[6] = features.responderKeyDistribution;
    packet.length = 7;
    return Status::Ok;
}

Status decodePairingFeaturesPacket(const std::uint8_t *data, std::size_t length,
                                   SmpOpcode expectedOpcode, PairingFeatures &features) {
    const Status check = checkOpcodeAndLength(data, length, expectedOpcode, 7);
    if (check != Status::Ok) {
        return check;
    }
    features.ioCapability = data[1];
    features.oobDataFlag = data[2];
    features.authReq = data[3];
    features.maxEncryptionKeySize = data[4];
    features.initiatorKeyDistribution = data[5];
    features.responderKeyDistribution = data[6];
    return Status::Ok;
}

Status encodeConfirmPacket(const Bytes16 &confirm, Packet &packet) {
    packet.bytes.fill(0);
    packet.bytes[0] = static_cast<std::uint8_t>(SmpOpcode::PairingConfirm);
    std::memcpy(packet.bytes.data() + 1, confirm.data(), confirm.size());
    packet.length = 17;
    return Status::Ok;
}

Status decodeConfirmPacket(const std::uint8_t *data, std::size_t length, Bytes16 &confirm) {
    const Status check = checkOpcodeAndLength(data, length, SmpOpcode::PairingConfirm, 17);
    if (check != Status::Ok) {
        return check;
    }
    std::memcpy(confirm.data(), data + 1, confirm.size());
    return Status::Ok;
}

Status encodeRandomPacket(const Bytes16 &random, Packet &packet) {
    packet.bytes.fill(0);
    packet.bytes[0] = static_cast<std::uint8_t>(SmpOpcode::PairingRandom);
    std::memcpy(packet.bytes.data() + 1, random.data(), random.size());
    packet.length = 17;
    return Status::Ok;
}

Status decodeRandomPacket(const std::uint8_t *data, std::size_t length, Bytes16 &random) {
    const Status check = checkOpcodeAndLength(data, length, SmpOpcode::PairingRandom, 17);
    if (check != Status::Ok) {
        return check;
    }
    std::memcpy(random.data(), data + 1, random.size());
    return Status::Ok;
}

Status encodePublicKeyPacket(const P256PublicKey &publicKey, Packet &packet) {
    packet.bytes.fill(0);
    packet.bytes[0] = static_cast<std::uint8_t>(SmpOpcode::PairingPublicKey);
    std::memcpy(packet.bytes.data() + 1, publicKey.x.data(), publicKey.x.size());
    std::memcpy(packet.bytes.data() + 33, publicKey.y.data(), publicKey.y.size());
    packet.length = 65;
    return Status::Ok;
}

Status decodePublicKeyPacket(const std::uint8_t *data, std::size_t length,
                             P256PublicKey &publicKey) {
    const Status check = checkOpcodeAndLength(data, length, SmpOpcode::PairingPublicKey, 65);
    if (check != Status::Ok) {
        return check;
    }
    std::memcpy(publicKey.x.data(), data + 1, publicKey.x.size());
    std::memcpy(publicKey.y.data(), data + 33, publicKey.y.size());
    return Status::Ok;
}

Status encodeDhKeyCheckPacket(const Bytes16 &check, Packet &packet) {
    packet.bytes.fill(0);
    packet.bytes[0] = static_cast<std::uint8_t>(SmpOpcode::PairingDhKeyCheck);
    std::memcpy(packet.bytes.data() + 1, check.data(), check.size());
    packet.length = 17;
    return Status::Ok;
}

Status decodeDhKeyCheckPacket(const std::uint8_t *data, std::size_t length,
                              Bytes16 &check) {
    const Status status = checkOpcodeAndLength(data, length, SmpOpcode::PairingDhKeyCheck, 17);
    if (status != Status::Ok) {
        return status;
    }
    std::memcpy(check.data(), data + 1, check.size());
    return Status::Ok;
}

Status encodePairingFailedPacket(PairingFailureReason reason, Packet &packet) {
    packet.bytes.fill(0);
    packet.bytes[0] = static_cast<std::uint8_t>(SmpOpcode::PairingFailed);
    packet.bytes[1] = static_cast<std::uint8_t>(reason);
    packet.length = 2;
    return Status::Ok;
}

Status decodePairingFailedPacket(const std::uint8_t *data, std::size_t length,
                                 PairingFailureReason &reason) {
    const Status check = checkOpcodeAndLength(data, length, SmpOpcode::PairingFailed, 2);
    if (check != Status::Ok) {
        return check;
    }
    reason = static_cast<PairingFailureReason>(data[1]);
    return Status::Ok;
}

bool PairingArbitration::numericComparisonCapable(std::uint8_t initiatorIoCapability,
                                                 std::uint8_t responderIoCapability) {
    auto supportsMutualConfirmation = [](std::uint8_t capability) {
        return capability == static_cast<std::uint8_t>(IoCapability::DisplayYesNo) ||
               capability == static_cast<std::uint8_t>(IoCapability::KeyboardDisplay);
    };
    return supportsMutualConfirmation(initiatorIoCapability) &&
           supportsMutualConfirmation(responderIoCapability);
}

Status PairingArbitration::lockNumericComparisonParameters(
    const PairingFeatures &initiator, const PairingFeatures &responder) {
    if ((initiator.authReq & AuthReqFlag::SecureConnections) == 0 ||
        (responder.authReq & AuthReqFlag::SecureConnections) == 0) {
        return Status::DowngradeDetected;
    }
    if ((initiator.authReq & AuthReqFlag::Mitm) == 0 ||
        (responder.authReq & AuthReqFlag::Mitm) == 0) {
        return Status::DowngradeDetected;
    }
    if (initiator.oobDataFlag != 0 || responder.oobDataFlag != 0) {
        return Status::AssociationModelUnavailable;
    }
    if (!numericComparisonCapable(initiator.ioCapability, responder.ioCapability)) {
        return Status::AssociationModelUnavailable;
    }
    if (initiator.maxEncryptionKeySize < 7 || initiator.maxEncryptionKeySize > 16 ||
        responder.maxEncryptionKeySize < 7 || responder.maxEncryptionKeySize > 16) {
        return Status::InvalidParameter;
    }
    return Status::Ok;
}

Status PairingArbitration::validatePeerPublicKey(const P256PublicKey &peerPublicKey,
                                                const P256PublicKey &localPublicKey) {
    const Status curveStatus = P256::validatePublicKey(peerPublicKey);
    if (curveStatus != Status::Ok) {
        return curveStatus;
    }
    if (peerPublicKey == localPublicKey) {
        return Status::PublicKeyReflection;
    }
    return Status::Ok;
}

Status PairingArbitration::validateRandomsDistinct(const Bytes16 &localRandom,
                                                  const Bytes16 &peerRandom) {
    if (constantTimeEqual(localRandom.data(), peerRandom.data(), localRandom.size())) {
        return Status::RandomEqual;
    }
    return Status::Ok;
}

NumericComparisonEngine::NumericComparisonEngine(Role role, PairingFeatures localFeatures,
                                                 DeviceAddress localAddress,
                                                 RandomSource randomSource,
                                                 DeviceAddress peerAddress)
    : role_(role),
      localFeatures_(localFeatures),
      localAddress_(localAddress),
      peerAddress_(peerAddress),
      randomSource_(std::move(randomSource)) {
    locked_.localRole = role_;
}

Status NumericComparisonEngine::setPeerAddress(const DeviceAddress &peerAddress) {
    if (parametersLocked_) {
        return fail(Status::ParameterLocked);
    }
    peerAddress_ = peerAddress;
    return Status::Ok;
}

PairingState NumericComparisonEngine::state() const {
    return state_;
}

Status NumericComparisonEngine::lastError() const {
    return lastError_;
}

PairingFailureReason NumericComparisonEngine::failureReason() const {
    return failureReason_;
}

const LockedPairingParameters &NumericComparisonEngine::lockedParameters() const {
    return locked_;
}

std::uint32_t NumericComparisonEngine::numericCode() const {
    return numericCode_;
}

std::array<char, 7> NumericComparisonEngine::numericCodeText() const {
    return smp_crypto::formatNumericComparison(numericCode_);
}

const Bytes16 &NumericComparisonEngine::macKeyWire() const {
    return macKeyWire_;
}

const Bytes16 &NumericComparisonEngine::ltkWire() const {
    return ltkWire_;
}

const P256PublicKey &NumericComparisonEngine::localPublicKey() const {
    return localKeyPair_.publicKey;
}

const P256PublicKey &NumericComparisonEngine::peerPublicKey() const {
    return peerPublicKey_;
}

Status NumericComparisonEngine::fail(Status status, PairingFailureReason reason) {
    lastError_ = status;
    failureReason_ = reason;
    state_ = PairingState::Failed;
    return status;
}

Status NumericComparisonEngine::lockFeatures(const PairingFeatures &initiator,
                                              const PairingFeatures &responder) {
    if (parametersLocked_) {
        return fail(Status::ParameterLocked);
    }

    const Status arbitration =
        PairingArbitration::lockNumericComparisonParameters(initiator, responder);
    if (arbitration != Status::Ok) {
        return fail(arbitration, reasonForStatus(arbitration));
    }

    locked_.localRole = role_;
    locked_.initiatorFeatures = initiator;
    locked_.responderFeatures = responder;
    locked_.initiatorAddress = (role_ == Role::Initiator) ? localAddress_ : peerAddress_;
    locked_.responderAddress = (role_ == Role::Initiator) ? peerAddress_ : localAddress_;
    locked_.numericComparison = true;
    parametersLocked_ = true;
    lastError_ = Status::Ok;
    state_ = PairingState::FeaturesLocked;
    return Status::Ok;
}

const Bytes16 &NumericComparisonEngine::localRandom() const {
    return role_ == Role::Initiator ? initiatorRandom_ : responderRandom_;
}

const PairingFeatures &NumericComparisonEngine::roleLocalFeatures() const {
    return localFeatures_;
}

const DeviceAddress &NumericComparisonEngine::roleLocalAddress() const {
    return localAddress_;
}

const DeviceAddress &NumericComparisonEngine::rolePeerAddress() const {
    return peerAddress_;
}

void NumericComparisonEngine::roleOrientedRandoms(Bytes16 *initiatorRandom,
                                                  Bytes16 *responderRandom) const {
    if (initiatorRandom != nullptr) {
        *initiatorRandom = initiatorRandom_;
    }
    if (responderRandom != nullptr) {
        *responderRandom = responderRandom_;
    }
}

Status NumericComparisonEngine::createPairingRequest(Packet &packet) {
    if (role_ != Role::Initiator || state_ != PairingState::Created) {
        return fail(Status::StateError);
    }

    const bool localSc = (localFeatures_.authReq & AuthReqFlag::SecureConnections) != 0;
    const bool localMitm = (localFeatures_.authReq & AuthReqFlag::Mitm) != 0;
    if (!localSc || !localMitm ||
        !PairingArbitration::numericComparisonCapable(localFeatures_.ioCapability,
                                                       localFeatures_.ioCapability) ||
        localFeatures_.maxEncryptionKeySize < 7 ||
        localFeatures_.maxEncryptionKeySize > 16) {
        return fail(Status::DowngradeDetected,
                    PairingFailureReason::AuthenticationRequirements);
    }

    const Status encoded =
        encodePairingFeaturesPacket(SmpOpcode::PairingRequest, localFeatures_, packet);
    if (encoded != Status::Ok) {
        return fail(encoded);
    }

    locked_.localRole = Role::Initiator;
    locked_.initiatorFeatures = localFeatures_;
    locked_.initiatorAddress = localAddress_;
    state_ = PairingState::RequestSent;
    lastError_ = Status::Ok;
    return Status::Ok;
}

Status NumericComparisonEngine::handlePairingRequest(const Packet &request,
                                                     Packet &response) {
    if (role_ != Role::Responder || state_ != PairingState::Created) {
        return fail(Status::StateError);
    }

    PairingFeatures requestFeatures{};
    const Status decoded = decodePairingFeaturesPacket(
        request.bytes.data(), request.length, SmpOpcode::PairingRequest, requestFeatures);
    if (decoded != Status::Ok) {
        return fail(decoded, PairingFailureReason::InvalidParameters);
    }

    const Status locked = lockFeatures(requestFeatures, localFeatures_);
    if (locked != Status::Ok) {
        return locked;
    }

    const Status encoded =
        encodePairingFeaturesPacket(SmpOpcode::PairingResponse, localFeatures_, response);
    if (encoded != Status::Ok) {
        return fail(encoded);
    }
    return Status::Ok;
}

Status NumericComparisonEngine::handlePairingResponse(const Packet &response) {
    if (role_ != Role::Initiator || state_ != PairingState::RequestSent) {
        return fail(Status::StateError);
    }

    PairingFeatures responseFeatures{};
    const Status decoded = decodePairingFeaturesPacket(
        response.bytes.data(), response.length, SmpOpcode::PairingResponse,
        responseFeatures);
    if (decoded != Status::Ok) {
        return fail(decoded, PairingFailureReason::InvalidParameters);
    }

    return lockFeatures(localFeatures_, responseFeatures);
}

Status NumericComparisonEngine::createPublicKeyPacket(Packet &packet) {
    if (!parametersLocked_ || hasLocalKeyPair_) {
        return fail(Status::StateError);
    }

    P256KeyPair keyPair{};
    const Status keyStatus = P256::generateKeyPair(randomSource_, keyPair);
    if (keyStatus != Status::Ok) {
        return fail(keyStatus, PairingFailureReason::UnspecifiedReason);
    }

    localKeyPair_ = keyPair;
    hasLocalKeyPair_ = true;

    const Status encoded = encodePublicKeyPacket(localKeyPair_.publicKey, packet);
    if (encoded != Status::Ok) {
        return fail(encoded);
    }

    state_ = PairingState::PublicKeyReady;
    lastError_ = Status::Ok;
    return Status::Ok;
}

Status NumericComparisonEngine::handlePeerPublicKey(const Packet &packet) {
    if (!parametersLocked_ || !hasLocalKeyPair_ || hasPeerPublicKey_) {
        return fail(Status::StateError);
    }

    P256PublicKey peerPublicKey{};
    const Status decoded = decodePublicKeyPacket(
        packet.bytes.data(), packet.length, peerPublicKey);
    if (decoded != Status::Ok) {
        return fail(decoded, PairingFailureReason::InvalidParameters);
    }

    const Status arbitration = PairingArbitration::validatePeerPublicKey(
        peerPublicKey, localKeyPair_.publicKey);
    if (arbitration != Status::Ok) {
        return fail(arbitration, reasonForStatus(arbitration));
    }

    Bytes32 sharedSecret{};
    const Status ecdhStatus = P256::deriveSharedSecret(
        localKeyPair_.privateKey, peerPublicKey, sharedSecret);
    if (ecdhStatus != Status::Ok) {
        return fail(ecdhStatus, reasonForStatus(ecdhStatus));
    }

    peerPublicKey_ = peerPublicKey;
    hasPeerPublicKey_ = true;
    dhKeyWire_ = sharedSecret;
    state_ = PairingState::PublicKeyAccepted;
    lastError_ = Status::Ok;
    return Status::Ok;
}

Status NumericComparisonEngine::createPairingConfirm(Packet &packet) {
    if (state_ != PairingState::PublicKeyAccepted || hasLocalConfirm_) {
        return fail(Status::StateError);
    }

    Bytes16 random{};
    if (!randomSource_(random.data(), random.size())) {
        return fail(Status::RngFailure);
    }

    if (role_ == Role::Initiator) {
        initiatorRandom_ = random;
        hasInitiatorRandom_ = true;
    } else {
        responderRandom_ = random;
        hasResponderRandom_ = true;
    }

    if (!smp_crypto::f4(localKeyPair_.publicKey.x, peerPublicKey_.x, random, 0,
                         localConfirm_)) {
        return fail(Status::CryptoFailure);
    }

    const Status encoded = encodeConfirmPacket(localConfirm_, packet);
    if (encoded != Status::Ok) {
        return fail(encoded);
    }

    hasLocalConfirm_ = true;
    state_ = PairingState::ConfirmCreated;
    lastError_ = Status::Ok;
    return Status::Ok;
}

Status NumericComparisonEngine::handlePairingConfirm(const Packet &packet) {
    if (!hasPeerPublicKey_ || hasPeerConfirm_) {
        return fail(Status::StateError);
    }

    const Status decoded = decodeConfirmPacket(
        packet.bytes.data(), packet.length, peerConfirm_);
    if (decoded != Status::Ok) {
        return fail(decoded, PairingFailureReason::InvalidParameters);
    }

    hasPeerConfirm_ = true;
    state_ = PairingState::PeerConfirmReceived;
    return Status::Ok;
}

Status NumericComparisonEngine::createPairingRandom(Packet &packet) {
    if (!hasLocalConfirm_) {
        return fail(Status::StateError);
    }
    return encodeRandomPacket(localRandom(), packet);
}

Status NumericComparisonEngine::handlePairingRandom(const Packet &packet) {
    if (!hasPeerConfirm_ || !hasPeerPublicKey_) {
        return fail(Status::StateError);
    }

    Bytes16 receivedRandom{};
    const Status decoded = decodeRandomPacket(
        packet.bytes.data(), packet.length, receivedRandom);
    if (decoded != Status::Ok) {
        return fail(decoded, PairingFailureReason::InvalidParameters);
    }

    const Bytes16 &localRandomValue = localRandom();
    const Status distinct =
        PairingArbitration::validateRandomsDistinct(localRandomValue, receivedRandom);
    if (distinct != Status::Ok) {
        return fail(distinct, PairingFailureReason::RepeatedAttempts);
    }

    const bool peerRandomAlreadyPresent = (role_ == Role::Initiator)
        ? hasResponderRandom_
        : hasInitiatorRandom_;
    if (peerRandomAlreadyPresent) {
        return fail(Status::RandomReplay, PairingFailureReason::RepeatedAttempts);
    }

    for (std::size_t index = 0; index < consumedPeerRandomCount_; ++index) {
        if (constantTimeEqual(consumedPeerRandoms_[index].data(), receivedRandom.data(),
                              receivedRandom.size())) {
            return fail(Status::RandomReplay, PairingFailureReason::RepeatedAttempts);
        }
    }

    Bytes16 expectedConfirm{};
    if (!smp_crypto::f4(peerPublicKey_.x, localKeyPair_.publicKey.x, receivedRandom, 0,
                        expectedConfirm)) {
        return fail(Status::CryptoFailure);
    }
    if (!constantTimeEqual(expectedConfirm.data(), peerConfirm_.data(),
                          expectedConfirm.size())) {
        return fail(Status::ConfirmMismatch, PairingFailureReason::ConfirmValueFailed);
    }

    if (consumedPeerRandomCount_ < consumedPeerRandoms_.size()) {
        consumedPeerRandoms_[consumedPeerRandomCount_++] = receivedRandom;
    } else {
        for (std::size_t index = 1; index < consumedPeerRandoms_.size(); ++index) {
            consumedPeerRandoms_[index - 1] = consumedPeerRandoms_[index];
        }
        consumedPeerRandoms_.back() = receivedRandom;
    }

    if (role_ == Role::Initiator) {
        responderRandom_ = receivedRandom;
        hasResponderRandom_ = true;
    } else {
        initiatorRandom_ = receivedRandom;
        hasInitiatorRandom_ = true;
    }

    if (!hasInitiatorRandom_ || !hasResponderRandom_) {
        return fail(Status::StateError);
    }

    smp_crypto::F5Keys keys{};
    const AddressParameter initiatorAddress =
        locked_.initiatorAddress.toAddressParameter();
    const AddressParameter responderAddress =
        locked_.responderAddress.toAddressParameter();
    if (!smp_crypto::f5(dhKeyWire_, initiatorRandom_, responderRandom_,
                        initiatorAddress, responderAddress, keys)) {
        return fail(Status::CryptoFailure);
    }
    macKeyWire_ = keys.macKey;
    ltkWire_ = keys.ltk;
    keysDerived_ = true;

    const P256PublicKey &initiatorPublicKey =
        (role_ == Role::Initiator) ? localKeyPair_.publicKey : peerPublicKey_;
    const P256PublicKey &responderPublicKey =
        (role_ == Role::Initiator) ? peerPublicKey_ : localKeyPair_.publicKey;
    numericCode_ = smp_crypto::numericComparisonCode(
        initiatorPublicKey.x, responderPublicKey.x,
        initiatorRandom_, responderRandom_);

    state_ = PairingState::AwaitingNumericConfirmation;
    lastError_ = Status::Ok;
    return Status::Ok;
}

Status NumericComparisonEngine::confirmNumericComparison(bool userAccepted) {
    if (state_ == PairingState::NumericAccepted ||
        state_ == PairingState::DhKeyCheckCreated ||
        state_ == PairingState::Completed) {
        return Status::Ok;
    }
    if (state_ != PairingState::AwaitingNumericConfirmation) {
        return fail(Status::NumericConfirmationRequired);
    }
    if (!userAccepted) {
        return fail(Status::UserRejected,
                     PairingFailureReason::NumericComparisonFailed);
    }

    userConfirmationAccepted_ = true;
    state_ = PairingState::NumericAccepted;
    lastError_ = Status::Ok;
    return Status::Ok;
}

Status NumericComparisonEngine::createDhKeyCheckPacket(Packet &packet) {
    if (!keysDerived_ || !userConfirmationAccepted_) {
        return fail(Status::NumericConfirmationRequired,
                    PairingFailureReason::NumericComparisonFailed);
    }

    const IoCapabilitiesOctets localIo = {
        localFeatures_.ioCapability,
        localFeatures_.oobDataFlag,
        localFeatures_.authReq
    };
    const AddressParameter localAddressParameter =
        (role_ == Role::Initiator)
            ? locked_.initiatorAddress.toAddressParameter()
            : locked_.responderAddress.toAddressParameter();
    const AddressParameter peerAddressParameter =
        (role_ == Role::Initiator)
            ? locked_.responderAddress.toAddressParameter()
            : locked_.initiatorAddress.toAddressParameter();
    const Bytes16 &firstRandom =
        (role_ == Role::Initiator) ? initiatorRandom_ : responderRandom_;
    const Bytes16 &secondRandom =
        (role_ == Role::Initiator) ? responderRandom_ : initiatorRandom_;
    const Bytes16 zeroR{};

    if (!smp_crypto::f6(macKeyWire_, firstRandom, secondRandom, zeroR, localIo,
                        localAddressParameter, peerAddressParameter,
                        localDhKeyCheck_)) {
        return fail(Status::CryptoFailure);
    }

    const Status encoded = encodeDhKeyCheckPacket(localDhKeyCheck_, packet);
    if (encoded != Status::Ok) {
        return fail(encoded);
    }

    hasLocalDhKeyCheck_ = true;
    state_ = PairingState::DhKeyCheckCreated;
    lastError_ = Status::Ok;
    return Status::Ok;
}

Status NumericComparisonEngine::handleDhKeyCheck(const Packet &packet) {
    if (!keysDerived_ || !userConfirmationAccepted_ || !hasLocalDhKeyCheck_ ||
        hasPeerDhKeyCheck_) {
        return fail(Status::StateError);
    }

    Bytes16 receivedCheck{};
    const Status decoded = decodeDhKeyCheckPacket(
        packet.bytes.data(), packet.length, receivedCheck);
    if (decoded != Status::Ok) {
        return fail(decoded, PairingFailureReason::InvalidParameters);
    }

    const IoCapabilitiesOctets peerIo = (role_ == Role::Initiator)
        ? IoCapabilitiesOctets{locked_.responderFeatures.ioCapability,
                               locked_.responderFeatures.oobDataFlag,
                               locked_.responderFeatures.authReq}
        : IoCapabilitiesOctets{locked_.initiatorFeatures.ioCapability,
                               locked_.initiatorFeatures.oobDataFlag,
                               locked_.initiatorFeatures.authReq};
    const AddressParameter peerAddressParameter = (role_ == Role::Initiator)
        ? locked_.responderAddress.toAddressParameter()
        : locked_.initiatorAddress.toAddressParameter();
    const AddressParameter localAddressParameter = (role_ == Role::Initiator)
        ? locked_.initiatorAddress.toAddressParameter()
        : locked_.responderAddress.toAddressParameter();
    const Bytes16 &peerFirstRandom =
        (role_ == Role::Initiator) ? responderRandom_ : initiatorRandom_;
    const Bytes16 &peerSecondRandom =
        (role_ == Role::Initiator) ? initiatorRandom_ : responderRandom_;
    const Bytes16 zeroR{};

    Bytes16 expectedCheck{};
    if (!smp_crypto::f6(macKeyWire_, peerFirstRandom, peerSecondRandom, zeroR,
                        peerIo, peerAddressParameter, localAddressParameter,
                        expectedCheck)) {
        return fail(Status::CryptoFailure);
    }

    if (!constantTimeEqual(expectedCheck.data(), receivedCheck.data(),
                          expectedCheck.size())) {
        return fail(Status::DhKeyCheckMismatch,
                    PairingFailureReason::DhKeyCheckFailed);
    }

    peerDhKeyCheck_ = receivedCheck;
    hasPeerDhKeyCheck_ = true;
    state_ = PairingState::Completed;
    lastError_ = Status::Ok;
    return Status::Ok;
}

Status NumericComparisonEngine::createPairingFailedPacket(PairingFailureReason reason,
                                                         Packet &packet) {
    return encodePairingFailedPacket(reason, packet);
}

} // namespace ble_smp
