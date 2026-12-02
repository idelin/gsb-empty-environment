// Test frame builders for well-formed KNX cEMI frames and ISO 22510
// Secure Wrapper frames. They use the test-only AES-128-CCM implementation
// and therefore produce frames that the library's injected callback accepts
// when the library assembles Nonce/AAD exactly per the specification.

#pragma once

#include "knx_firewall/cemi.hpp"
#include "support/aes128_ccm.hpp"

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace knxtest {

using knxfw::Byte;
using knxfw::ByteVector;

constexpr Aes128Key kTestSessionKey = {
    {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
     0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F}};

// Lighting gateway 1.1.1, serial 00:11:22:33:44:55.
constexpr std::array<Byte, 6> kLightingGatewaySerial = {
    {0x00, 0x11, 0x22, 0x33, 0x44, 0x55}};
// Fire control panel 2.1.1, serial 00:AA:BB:CC:DD:EE.
constexpr std::array<Byte, 6> kFireControllerSerial = {
    {0x00, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE}};

// 1/1/1 lighting group -> 0x0901 ; 1/1/2 -> 0x0902.
constexpr std::uint16_t kLightingGroupA = 0x0901;
constexpr std::uint16_t kLightingGroupB = 0x0902;
// 3/1/1 fire linkage group -> 0x1901 (area/main group 3).
constexpr std::uint16_t kFireGroup = 0x1901;

constexpr std::uint16_t kLightingGatewayAddress = 0x1101;  // 1.1.1
constexpr std::uint16_t kFireControllerAddress = 0x2101;  // 2.1.1

std::array<Byte, 6> serialFromU64(std::uint64_t value);

struct TlvSpec {
    Byte type;
    ByteVector data;
};

struct CemiSpec {
    Byte messageCode = knxfw::kCemiMessageCodeLDataReq;
    std::vector<TlvSpec> additionalInfo;
    Byte controlField1 = 0xBC;  // standard frame, no-repeat flag, broadcast,
                                 // low priority, reserved bit clear
    Byte controlField2 = 0xE0;  // group destination + hop count 6
    std::uint16_t sourceAddress = kLightingGatewayAddress;
    std::uint16_t destinationAddress = kLightingGroupA;
    ByteVector npdu = {0x00, 0x81};  // TPCI=0; GroupValueWrite + DPT1 on
};

// Build a syntactically valid cEMI L_Data frame (TLV chain length is computed).
ByteVector buildCemiFrame(const CemiSpec& spec);

// Build one TLV additional-information item.
TlvSpec makeTlv(Byte type, ByteVector data);

struct WrapperSpec {
    std::uint16_t sessionId = 0x0001;
    std::uint64_t sequence = 1;
    std::array<Byte, 6> serial = kLightingGatewaySerial;
    std::uint16_t messageTag = 0x0001;
    Aes128Key key = kTestSessionKey;
    ByteVector cemi;
};

// Build a complete 0x0950 Secure Wrapper around the given cEMI payload.
ByteVector buildSecureWrapperFrame(const WrapperSpec& spec);

// Convenience: build cEMI + wrapper in one call.
ByteVector buildSecuredCemi(const CemiSpec& cemiSpec,
                            std::uint64_t sequence,
                            std::uint16_t sessionId = 0x0001,
                            const std::array<Byte, 6>& serial =
                                kLightingGatewaySerial,
                            std::uint16_t messageTag = 0x0001,
                            const Aes128Key& key = kTestSessionKey);

}  // namespace knxtest
