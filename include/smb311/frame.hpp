#ifndef SMB311_FRAME_HPP
#define SMB311_FRAME_HPP

#include "smb311/bytes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace smb311 {

constexpr std::size_t kNetbiosHeaderSize = 4;
constexpr std::size_t kSmb2HeaderSize = 64;
constexpr std::uint8_t kNetbiosSessionMessage = 0x00;
constexpr std::uint32_t kSmb2ProtocolId = 0x424D53FEU;
constexpr std::uint32_t kTransformProtocolId = 0x424D53FDU;
constexpr std::uint32_t kCompressionTransformProtocolId = 0x424D53FCU;

constexpr std::uint16_t kSmb2Negotiate = 0x0000;
constexpr std::uint16_t kSmb2SessionSetup = 0x0001;
constexpr std::uint16_t kSmb2Logoff = 0x0002;
constexpr std::uint16_t kSmb2TreeConnect = 0x0003;
constexpr std::uint16_t kSmb2TreeDisconnect = 0x0004;
constexpr std::uint16_t kSmb2Create = 0x0005;
constexpr std::uint16_t kSmb2Close = 0x0006;
constexpr std::uint16_t kSmb2Flush = 0x0007;
constexpr std::uint16_t kSmb2Read = 0x0008;
constexpr std::uint16_t kSmb2Write = 0x0009;
constexpr std::uint16_t kSmb2Lock = 0x000A;
constexpr std::uint16_t kSmb2Ioctl = 0x000B;
constexpr std::uint16_t kSmb2Cancel = 0x000C;
constexpr std::uint16_t kSmb2Echo = 0x000D;
constexpr std::uint16_t kSmb2QueryDirectory = 0x000E;
constexpr std::uint16_t kSmb2ChangeNotify = 0x000F;
constexpr std::uint16_t kSmb2QueryInfo = 0x0010;
constexpr std::uint16_t kSmb2SetInfo = 0x0011;
constexpr std::uint16_t kSmb2OplockBreak = 0x0012;

constexpr std::uint32_t kSmb2FlagServerToRedir = 0x00000001U;
constexpr std::uint32_t kSmb2FlagAsyncCommand = 0x00000002U;
constexpr std::uint32_t kSmb2FlagRelatedOperations = 0x00000004U;
constexpr std::uint32_t kSmb2FlagSigned = 0x00000008U;
constexpr std::uint32_t kSmb2FlagDfsOperations = 0x10000000U;

constexpr std::uint16_t kDialectSmb2002 = 0x0202U;
constexpr std::uint16_t kDialectSmb21 = 0x0210U;
constexpr std::uint16_t kDialectSmb30 = 0x0300U;
constexpr std::uint16_t kDialectSmb302 = 0x0302U;
constexpr std::uint16_t kDialectSmb311 = 0x0311U;

constexpr std::uint32_t kStatusSuccess = 0x00000000U;
constexpr std::uint32_t kStatusMoreProcessingRequired = 0xC0000016U;

struct FrameParseOptions {
    std::size_t max_frame_size = 16U * 1024U * 1024U;
    std::size_t max_compound_messages = 64U;
};

struct NetbiosFrame {
    std::uint8_t message_type;
    std::uint32_t declared_size;
    ByteSpan payload;
};

struct Smb2Header {
    std::uint16_t structure_size;
    std::uint16_t credit_charge;
    std::uint32_t status;
    std::uint16_t command;
    std::uint16_t credit_request;
    std::uint32_t flags;
    std::uint32_t next_command;
    std::uint64_t message_id;
    std::uint64_t async_id;
    std::uint32_t tree_id;
    std::uint64_t session_id;
    std::array<std::uint8_t, 16> signature;
};

struct Smb2Segment {
    std::size_t offset;
    std::size_t size;
    Smb2Header header;
};

struct Smb2Frame {
    std::vector<Smb2Segment> messages;
};

struct ParsedSessionFrame {
    NetbiosFrame netbios;
    Smb2Frame smb2;
};

Result<NetbiosFrame> parse_netbios_frame(
    ByteSpan wire,
    const FrameParseOptions& options = FrameParseOptions{});

Result<Smb2Header> parse_smb2_header(ByteSpan message);

Result<Smb2Frame> parse_smb2_frame(
    ByteSpan smb2_payload,
    const FrameParseOptions& options = FrameParseOptions{});

Result<ParsedSessionFrame> parse_session_frame(
    ByteSpan wire,
    const FrameParseOptions& options = FrameParseOptions{});

inline bool is_server_response(const Smb2Header& header) noexcept {
    return (header.flags & kSmb2FlagServerToRedir) != 0U;
}

inline bool is_related_operation(const Smb2Header& header) noexcept {
    return (header.flags & kSmb2FlagRelatedOperations) != 0U;
}

}  // namespace smb311

#endif
