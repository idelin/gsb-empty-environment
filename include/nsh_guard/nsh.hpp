#pragma once

#include "nsh_guard/common.hpp"
#include "nsh_guard/status.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace nshguard {

constexpr std::size_t NSH_BASE_HEADER_SIZE = 4;
constexpr std::size_t NSH_PATH_HEADER_SIZE = 4;
constexpr std::size_t NSH_MD1_CONTEXT_SIZE = 16;
constexpr std::size_t NSH_MIN_HEADER_SIZE = NSH_BASE_HEADER_SIZE + NSH_PATH_HEADER_SIZE;
constexpr std::size_t NSH_MAX_LENGTH_WORDS = 0x3F;

constexpr std::uint16_t TLV_CLASS_STANDARD = 0x0000;
constexpr std::uint8_t TLV_TYPE_PERFORMANCE_POLICY_ID = 0x01;
constexpr std::uint8_t TLV_TYPE_MAC_RFC9145_MAC1 = 0x02;
constexpr std::uint8_t TLV_TYPE_MAC_RFC9145_MAC2 = 0x03;
constexpr std::uint16_t POLICY_CONTEXT_CLASS = 0x0001;
constexpr std::uint8_t POLICY_CONTEXT_TYPE = 0x10;

enum class MdType : std::uint8_t {
    FixedLength16 = 0x1,
    VariableTlv = 0x2
};

enum class NextProtocol : std::uint8_t {
    Ipv4 = 0x1,
    Ipv6 = 0x2,
    Ethernet = 0x3,
    Nsh = 0x4,
    Mpls = 0x5,
    Ioam = 0x6,
    SfcActiveOam = 0x7
};

struct Tlv {
    std::uint16_t metadata_class = TLV_CLASS_STANDARD;
    bool critical = false;
    std::uint8_t type = 0;
    Bytes value;
};

struct NshPacket {
    std::uint8_t version = 0;
    bool oam = false;
    std::uint8_t u_bit = 0;
    std::uint8_t ttl = 63;
    std::uint8_t md_type = static_cast<std::uint8_t>(MdType::VariableTlv);
    std::uint8_t next_protocol = static_cast<std::uint8_t>(NextProtocol::Ipv4);
    std::uint32_t spi = 0;
    std::uint8_t si = 0;
    std::array<std::uint8_t, NSH_MD1_CONTEXT_SIZE> fixed_context{};
    std::vector<Tlv> tlvs;
    Bytes payload;
    std::uint8_t declared_length_words = 0;
};

std::uint16_t readBe16(const std::uint8_t* data);
std::uint32_t readBe24(const std::uint8_t* data);
std::uint32_t readBe32(const std::uint8_t* data);

void writeBe16(std::uint8_t* data, std::uint16_t value);
void writeBe24(std::uint8_t* data, std::uint32_t value);
void writeBe32(std::uint8_t* data, std::uint32_t value);

std::size_t tlvPaddingSize(std::size_t value_size);
std::size_t tlvWireSize(const Tlv& tlv);
std::size_t nshHeaderSize(const NshPacket& packet);

bool isRfc9145MacTlv(const Tlv& tlv);
bool isSingletonPolicyTlv(const Tlv& tlv);
bool isKnownCriticalTlv(const Tlv& tlv);

Status encodeNshHeader(const NshPacket& packet, Bytes& output);
Status encodeFrame(const NshPacket& packet, Bytes& output);

struct ParseResult {
    Status status;
    NshPacket packet;
};

ParseResult parseFrame(const std::uint8_t* data, std::size_t size);
ParseResult parseFrame(const Bytes& frame);

void setTtlWire(Bytes& frame, std::uint8_t ttl);
void setSiWire(Bytes& frame, std::uint8_t si);
void setSpiWire(Bytes& frame, std::uint32_t spi);

}  // namespace nshguard
