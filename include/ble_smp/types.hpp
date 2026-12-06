#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace ble_smp {

template <std::size_t Size>
using Octets = std::array<std::uint8_t, Size>;

using Bytes16 = Octets<16>;
using Bytes6 = Octets<6>;
using Bytes32 = Octets<32>;
using Bytes64 = Octets<64>;
using AddressParameter = Octets<7>;
using IoCapabilitiesOctets = Octets<3>;

using RandomSource = std::function<bool(std::uint8_t *buffer, std::size_t length)>;

enum class Status : std::uint8_t {
    Ok = 0,
    InvalidLength,
    InvalidOpcode,
    InvalidPacket,
    InvalidParameter,
    UnsupportedFeature,
    CurveInvalid,
    PointAtInfinity,
    PublicKeyReflection,
    RandomEqual,
    RandomReplay,
    ParameterLocked,
    DowngradeDetected,
    AssociationModelUnavailable,
    NumericConfirmationRequired,
    NumericComparisonMismatch,
    ConfirmMismatch,
    DhKeyCheckMismatch,
    StateError,
    UserRejected,
    CryptoFailure,
    RngFailure
};

const char *statusName(Status status);

bool constantTimeEqual(const std::uint8_t *left, const std::uint8_t *right, std::size_t length);

void reverseOctets(const std::uint8_t *input, std::uint8_t *output, std::size_t length);

Bytes16 reversedBytes(const Bytes16 &value);
Bytes32 reversedBytes(const Bytes32 &value);
AddressParameter reversedBytes(const AddressParameter &value);

} // namespace ble_smp
