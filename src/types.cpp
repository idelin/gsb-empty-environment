#include "ble_smp/types.hpp"

namespace ble_smp {

const char *statusName(Status status) {
    switch (status) {
    case Status::Ok: return "ok";
    case Status::InvalidLength: return "invalid packet length";
    case Status::InvalidOpcode: return "invalid SMP opcode";
    case Status::InvalidPacket: return "malformed SMP packet";
    case Status::InvalidParameter: return "invalid parameter";
    case Status::UnsupportedFeature: return "unsupported feature";
    case Status::CurveInvalid: return "peer public key is not on P-256";
    case Status::PointAtInfinity: return "public key is the point at infinity";
    case Status::PublicKeyReflection: return "peer public key equals local public key";
    case Status::RandomEqual: return "pairing random values are equal";
    case Status::RandomReplay: return "pairing random was already used";
    case Status::ParameterLocked: return "pairing parameters are already locked";
    case Status::DowngradeDetected: return "Secure Connections/MITM downgrade detected";
    case Status::AssociationModelUnavailable:
        return "IO capabilities do not select Numeric Comparison";
    case Status::NumericConfirmationRequired:
        return "numeric comparison confirmation is required";
    case Status::NumericComparisonMismatch: return "numeric comparison values differ";
    case Status::ConfirmMismatch: return "Pairing Confirm verification failed";
    case Status::DhKeyCheckMismatch: return "Pairing DHKey Check verification failed";
    case Status::StateError: return "invalid SMP state transition";
    case Status::UserRejected: return "user rejected numeric comparison";
    case Status::CryptoFailure: return "cryptographic operation failed";
    case Status::RngFailure: return "random source failed";
    }
    return "unknown status";
}

bool constantTimeEqual(const std::uint8_t *left, const std::uint8_t *right,
                       std::size_t length) {
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < length; ++index) {
        difference = static_cast<std::uint8_t>(
            difference | (left[index] ^ right[index]));
    }
    return difference == 0;
}

void reverseOctets(const std::uint8_t *input, std::uint8_t *output,
                   std::size_t length) {
    for (std::size_t index = 0; index < length; ++index) {
        output[index] = input[length - 1 - index];
    }
}

Bytes16 reversedBytes(const Bytes16 &value) {
    Bytes16 result{};
    reverseOctets(value.data(), result.data(), result.size());
    return result;
}

Bytes32 reversedBytes(const Bytes32 &value) {
    Bytes32 result{};
    reverseOctets(value.data(), result.data(), result.size());
    return result;
}

AddressParameter reversedBytes(const AddressParameter &value) {
    AddressParameter result{};
    reverseOctets(value.data(), result.data(), result.size());
    return result;
}

} // namespace ble_smp
