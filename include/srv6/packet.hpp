#ifndef SRV6_PACKET_HPP
#define SRV6_PACKET_HPP

#include "srv6/address.hpp"
#include "srv6/bytes.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace srv6 {

class Packet {
public:
    Packet() = default;
    explicit Packet(Bytes bytes) : data_(std::move(bytes)) {}

    static Packet fromBytes(const std::uint8_t* data, std::size_t length);

    const Bytes& bytes() const noexcept { return data_; }
    Bytes& bytes() noexcept { return data_; }
    std::size_t size() const noexcept { return data_.size(); }
    bool empty() const noexcept { return data_.empty(); }

private:
    Bytes data_;
};

enum class ErrorCode : std::uint8_t {
    None = 0,
    PacketTooShort,
    BadIpv6Version,
    PayloadLengthTruncated,
    MalformedExtensionHeader,
    UnsupportedRoutingType,
    SrhTooShort,
    SrhSegmentListTruncated,
    SegmentsLeftExceedsLastEntry,
    MalformedSrhTlv,
    TlvAlignmentError,
    DuplicateSrh,
    NotSrv6Packet,
    BadInnerPacket,
    HopLimitExpired,
    NoLocalSid,
    NoRoute,
    UnsupportedBehavior,
    NoNextSegment,
    EncapsulationFailed,
    InvalidBehavior,
    InvalidArgument,
    UnexpectedSegmentsLeft,
};

const char* toString(ErrorCode code) noexcept;

// Strict: reject Segments Left > Last Entry.
// AllowReducedFirstHop: accept exactly Segments Left == Last Entry + 1, which
// is the on-the-wire form produced by H.Encaps.Red (the first SID lives only in
// the IPv6 Destination Address).  Anything larger is still rejected.
enum class SrhValidationMode : std::uint8_t {
    Strict = 0,
    AllowReducedFirstHop,
};

struct ParseOptions {
    SrhValidationMode srh_mode = SrhValidationMode::Strict;
    bool enforce_tlv_alignment = true;
    bool allow_trailing_bytes = true;
};

struct ExtHeaderView {
    std::uint8_t protocol = 0;  // Next Header value identifying this header
    std::size_t offset = 0;
    std::size_t length = 0;
    std::uint8_t next_header = 0;
    std::uint8_t routing_type = 0;
    std::size_t prev_next_header_offset = 0;
    bool is_srh = false;
};

struct SrhTlvView {
    std::uint8_t type = 0;
    std::uint8_t length = 0;
    std::size_t offset = 0;        // absolute packet offset of the TLV
    std::size_t total_length = 0;  // including type/length
    bool aligned = false;
};

struct SrhView {
    std::size_t offset = 0;
    std::size_t total_length = 0;
    std::size_t prev_next_header_offset = 0;
    std::uint8_t next_header = 0;
    std::uint8_t hdr_ext_len = 0;
    std::uint8_t routing_type = 0;
    std::uint8_t segments_left = 0;
    std::uint8_t last_entry = 0;
    std::uint8_t flags = 0;
    std::uint16_t tag = 0;
    std::size_t segment_list_offset = 0;
    std::size_t tlv_offset = 0;
    std::size_t tlv_length = 0;
    bool reduced_first_hop = false;
};

struct ParsedPacket {
    std::size_t packet_length = 0;  // 40 + Payload Length (excludes link padding)
    std::uint16_t payload_length = 0;
    std::uint8_t hop_limit = 0;
    Ipv6Address source;
    Ipv6Address destination;
    std::uint8_t first_next_header = 0;
    std::vector<ExtHeaderView> ext_headers;
    std::size_t upper_layer_offset = 0;
    std::uint8_t upper_layer_protocol = 0;
    bool has_srh = false;
    SrhView srh;
    std::vector<SrhTlvView> tlvs;
};

struct ParseResult {
    bool ok = false;
    ErrorCode error = ErrorCode::None;
    std::size_t error_offset = 0;
    std::string detail;
    ParsedPacket packet;
};

ParseResult parse(const Packet& packet, const ParseOptions& options = ParseOptions{});

// Begin/end offsets of the upper-layer payload (after all extension headers).
std::size_t upperLayerEnd(const ParsedPacket& parsed) noexcept;

Ipv6Address readSegment(const Packet& packet, const SrhView& srh, std::uint8_t index);

// Mutators.  All offsets are absolute within the packet buffer.
bool setByte(Packet& packet, std::size_t offset, std::uint8_t value);
bool setIpv6Destination(Packet& packet, const Ipv6Address& address);
bool setIpv6HopLimit(Packet& packet, std::uint8_t hop_limit);
bool setIpv6PayloadLength(Packet& packet, std::uint16_t payload_length);
bool setIpv6NextHeader(Packet& packet, std::uint8_t next_header);
std::uint8_t ipv6HopLimit(const Packet& packet);

// Remove [offset, offset+length) and adjust the IPv6 Payload Length.
bool eraseRange(Packet& packet, std::size_t offset, std::size_t length);

// Remove the SRH identified by `parsed`: rewrite the preceding header's Next
// Header field to the SRH's Next Header value, drop the SRH bytes and reduce
// Payload Length by the SRH's total length.
bool stripSrh(Packet& packet, const ParsedPacket& parsed);

// Drop the outer IPv6 header and every extension header, leaving the inner
// packet bytes in `packet`.  Returns false if there is no upper-layer payload.
bool decapsulateOuter(Packet& packet, const ParsedPacket& parsed);

}  // namespace srv6

#endif  // SRV6_PACKET_HPP
