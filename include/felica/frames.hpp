#pragma once

#include "felica/types.hpp"

#include <cstdint>
#include <iosfwd>
#include <vector>

namespace felica {

namespace commands {
constexpr Byte Polling = 0x00;
constexpr Byte PollingResponse = 0x01;
constexpr Byte Authentication1 = 0x10;
constexpr Byte Authentication1Response = 0x11;
constexpr Byte Authentication2 = 0x12;
constexpr Byte Authentication2Response = 0x13;
constexpr Byte ReadWithMAC = 0x14;
constexpr Byte ReadWithMACResponse = 0x15;
constexpr Byte WriteWithMAC = 0x16;
constexpr Byte WriteWithMACResponse = 0x17;
}  // namespace commands

struct PollingRequest {
    std::uint16_t system_code = 0;
    Byte request_code = 0;
    Byte time_slot = 0;

    std::vector<Byte> encode() const;
    static bool decode(const std::vector<Byte>& bytes, PollingRequest& out);
};

struct PollingResponse {
    Idm idm{};
    Pmm pmm{};
    std::uint16_t request_data = 0;

    std::vector<Byte> encode() const;
    static bool decode(const std::vector<Byte>& bytes, PollingResponse& out);
};

struct Authentication1 {
    Idm idm{};
    std::vector<std::uint16_t> node_codes;
    std::vector<std::uint16_t> service_codes;
    Challenge m1c{};
    Challenge m2c{};

    std::vector<Byte> encode() const;
    static bool decode(const std::vector<Byte>& bytes, Authentication1& out);
};

struct Authentication1Response {
    Block m2r_encrypted{};
    Block m3r_encrypted{};

    std::vector<Byte> encode() const;
    static bool decode(const std::vector<Byte>& bytes, Authentication1Response& out);
};

struct Authentication2 {
    Block m3c_encrypted{};

    std::vector<Byte> encode() const;
    static bool decode(const std::vector<Byte>& bytes, Authentication2& out);
};

struct Authentication2Response {
    Byte status = 0;
    Block m4r{};

    std::vector<Byte> encode() const;
    static bool decode(const std::vector<Byte>& bytes, Authentication2Response& out);
};

struct ReadWithMAC {
    Idm idm{};
    std::uint16_t service_code = 0;
    std::vector<std::uint16_t> block_numbers;
    std::uint32_t wcnt = 0;
    Mac mac{};

    std::vector<Byte> encode() const;
    static bool decode(const std::vector<Byte>& bytes, ReadWithMAC& out);
};

struct ReadWithMACResponse {
    Byte status = 0;
    Idm idm{};
    std::uint16_t service_code = 0;
    std::vector<std::uint16_t> block_numbers;
    std::uint32_t wcnt = 0;
    std::vector<Block> data;
    Mac mac{};

    std::vector<Byte> encode() const;
    static bool decode(const std::vector<Byte>& bytes, ReadWithMACResponse& out);
};

struct WriteWithMAC {
    Idm idm{};
    std::uint16_t service_code = 0;
    std::uint16_t block_number = 0;
    std::uint32_t wcnt = 0;
    Block data{};
    Mac mac{};

    std::vector<Byte> encode() const;
    static bool decode(const std::vector<Byte>& bytes, WriteWithMAC& out);
};

struct WriteWithMACResponse {
    Byte status = 0;
    Idm idm{};
    std::uint16_t service_code = 0;
    std::uint16_t block_number = 0;
    std::uint32_t wcnt = 0;
    Mac mac{};

    std::vector<Byte> encode() const;
    static bool decode(const std::vector<Byte>& bytes, WriteWithMACResponse& out);
};

}  // namespace felica
