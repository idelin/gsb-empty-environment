#include "smb311/frame.hpp"

#include <limits>
#include <string>
#include <unordered_set>

namespace smb311 {

Result<NetbiosFrame> parse_netbios_frame(ByteSpan wire,
                                          const FrameParseOptions& options) {
    if (wire.size < kNetbiosHeaderSize) {
        return make_error(ErrorCode::truncated, wire.size,
                          "NetBIOS session header is truncated");
    }
    if (wire.data[0] != kNetbiosSessionMessage) {
        return make_error(ErrorCode::invalid_netbios_type, 0,
                          "only NetBIOS session message type 0x00 is accepted");
    }

    const std::uint32_t declared_size = load_be24(wire.data + 1);
    if (declared_size > options.max_frame_size) {
        return make_error(ErrorCode::frame_too_large, 1,
                          "NetBIOS frame exceeds the configured limit");
    }
    const std::size_t total_size =
        static_cast<std::size_t>(declared_size) + kNetbiosHeaderSize;
    if (wire.size < total_size) {
        return make_error(ErrorCode::truncated, wire.size,
                          "NetBIOS payload is shorter than its declared size");
    }
    if (wire.size != total_size) {
        return make_error(ErrorCode::trailing_data, total_size,
                          "bytes follow the declared NetBIOS payload");
    }

    NetbiosFrame frame{};
    frame.message_type = wire.data[0];
    frame.declared_size = declared_size;
    frame.payload = wire.subspan(kNetbiosHeaderSize,
                                 static_cast<std::size_t>(declared_size));
    return frame;
}

Result<Smb2Header> parse_smb2_header(ByteSpan message) {
    if (message.size < kSmb2HeaderSize) {
        return make_error(ErrorCode::truncated, message.size,
                          "SMB2 header is truncated");
    }
    if (load_le32(message.data) != kSmb2ProtocolId) {
        return make_error(ErrorCode::invalid_magic, 0,
                          "SMB2 protocol magic must be FE 53 4D 42");
    }

    Smb2Header header{};
    header.structure_size = load_le16(message.data + 4);
    if (header.structure_size != kSmb2HeaderSize) {
        return make_error(ErrorCode::invalid_structure_size, 4,
                          "SMB2 StructureSize must be 64");
    }
    header.credit_charge = load_le16(message.data + 6);
    header.status = load_le32(message.data + 8);
    header.command = load_le16(message.data + 12);
    header.credit_request = load_le16(message.data + 14);
    header.flags = load_le32(message.data + 16);
    header.next_command = load_le32(message.data + 20);
    header.message_id = load_le64(message.data + 24);
    header.async_id = load_le64(message.data + 32);
    header.tree_id = load_le32(message.data + 36);
    header.session_id = load_le64(message.data + 40);
    for (std::size_t index = 0; index < header.signature.size(); ++index) {
        header.signature[index] = message.data[48U + index];
    }
    return header;
}

Result<Smb2Frame> parse_smb2_frame(ByteSpan smb2_payload,
                                   const FrameParseOptions& options) {
    if (smb2_payload.size > options.max_frame_size) {
        return make_error(ErrorCode::frame_too_large, 0,
                          "SMB2 frame exceeds the configured limit");
    }
    if (smb2_payload.size < kSmb2HeaderSize) {
        return make_error(ErrorCode::truncated, smb2_payload.size,
                          "SMB2 frame is shorter than one header");
    }

    Smb2Frame frame{};
    std::unordered_set<std::uint32_t> visited;
    std::size_t current = 0;

    for (;;) {
        if (frame.messages.size() >= options.max_compound_messages) {
            return make_error(ErrorCode::too_many_compound_messages, current,
                              "compound message limit exceeded");
        }
        if (current > smb2_payload.size ||
            smb2_payload.size - current < kSmb2HeaderSize) {
            return make_error(ErrorCode::next_command_out_of_bounds, current,
                              "compound message header lies outside the frame");
        }

        auto header_result = parse_smb2_header(
            smb2_payload.subspan(current, smb2_payload.size - current));
        if (!header_result) {
            return header_result.error();
        }
        const Smb2Header header = header_result.value();
        const std::uint32_t next_command = header.next_command;

        if (next_command == 0U) {
            Smb2Segment segment{};
            segment.offset = current;
            segment.size = smb2_payload.size - current;
            segment.header = header;
            frame.messages.push_back(segment);
            return frame;
        }

        if ((next_command & 7U) != 0U) {
            return make_error(ErrorCode::misaligned_next_command, current + 20U,
                              "NextCommand must be 8-byte aligned");
        }
        if (next_command < kSmb2HeaderSize) {
            return make_error(ErrorCode::next_command_out_of_bounds, current + 20U,
                              "NextCommand points into an SMB2 header");
        }
        if (next_command <= current) {
            return make_error(ErrorCode::compound_loop, current + 20U,
                              "NextCommand does not advance in the frame");
        }
        if (next_command > smb2_payload.size ||
            smb2_payload.size - next_command < kSmb2HeaderSize) {
            return make_error(ErrorCode::next_command_out_of_bounds, current + 20U,
                              "NextCommand points outside the SMB2 frame");
        }
        if (!visited.insert(next_command).second) {
            return make_error(ErrorCode::compound_loop, current + 20U,
                              "NextCommand cycle detected");
        }

        Smb2Segment segment{};
        segment.offset = current;
        segment.size = next_command - current;
        segment.header = header;
        frame.messages.push_back(segment);
        current = static_cast<std::size_t>(next_command);
    }
}

Result<ParsedSessionFrame> parse_session_frame(
    ByteSpan wire,
    const FrameParseOptions& options) {
    auto netbios_result = parse_netbios_frame(wire, options);
    if (!netbios_result) {
        return netbios_result.error();
    }
    auto smb2_result = parse_smb2_frame(netbios_result.value().payload, options);
    if (!smb2_result) {
        return smb2_result.error();
    }

    ParsedSessionFrame parsed{};
    parsed.netbios = netbios_result.value();
    parsed.smb2 = std::move(smb2_result.value());
    return parsed;
}

}  // namespace smb311
