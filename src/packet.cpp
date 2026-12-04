#include "scion_epic/scion_epic.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace scion_epic {
namespace {

std::uint16_t read_u16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

std::uint32_t read_u32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t read_u48(const std::uint8_t* data) {
    return (static_cast<std::uint64_t>(data[0]) << 40U) |
           (static_cast<std::uint64_t>(data[1]) << 32U) |
           (static_cast<std::uint64_t>(data[2]) << 24U) |
           (static_cast<std::uint64_t>(data[3]) << 16U) |
           (static_cast<std::uint64_t>(data[4]) << 8U) |
           static_cast<std::uint64_t>(data[5]);
}

void write_u16(std::uint8_t* data, std::uint16_t value) {
    data[0] = static_cast<std::uint8_t>(value >> 8U);
    data[1] = static_cast<std::uint8_t>(value);
}

void write_u32(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>(value >> 24U);
    data[1] = static_cast<std::uint8_t>(value >> 16U);
    data[2] = static_cast<std::uint8_t>(value >> 8U);
    data[3] = static_cast<std::uint8_t>(value);
}

void write_u64(std::uint8_t* data, std::uint64_t value) {
    write_u32(data, static_cast<std::uint32_t>(value >> 32U));
    write_u32(data + 4, static_cast<std::uint32_t>(value));
}

void write_u48(std::uint8_t* data, std::uint64_t value) {
    data[0] = static_cast<std::uint8_t>(value >> 40U);
    data[1] = static_cast<std::uint8_t>(value >> 32U);
    data[2] = static_cast<std::uint8_t>(value >> 24U);
    data[3] = static_cast<std::uint8_t>(value >> 16U);
    data[4] = static_cast<std::uint8_t>(value >> 8U);
    data[5] = static_cast<std::uint8_t>(value);
}

std::size_t address_length(std::uint8_t code) {
    return 4U * (static_cast<std::size_t>(code) + 1U);
}

std::uint8_t address_length_code(std::size_t length) {
    if (length == 4 || length == 8 || length == 12 || length == 16) {
        return static_cast<std::uint8_t>(length / 4U - 1U);
    }
    return 0xffU;
}

bool is_contiguous_segment_layout(const Packet& packet) {
    bool seen_zero = false;
    for (std::size_t i = 0; i < packet.path.seg_len.size(); ++i) {
        if (packet.path.seg_len[i] == 0) {
            seen_zero = true;
        } else if (seen_zero) {
            return false;
        }
    }
    return true;
}

Result<bool> validate_packet_structure(const Packet& packet) {
    if (packet.common.version != 0) {
        return Result<bool>::failure(ErrorCode::BadVersion,
                                     "only SCION version 0 is supported");
    }
    if (packet.common.path_type != kPathTypeScion &&
        packet.common.path_type != kPathTypeEpic) {
        return Result<bool>::failure(ErrorCode::UnsupportedPathType,
                                     "unsupported SCION path type");
    }
    if (packet.common.path_type == kPathTypeEpic && !packet.epic.has_value()) {
        return Result<bool>::failure(ErrorCode::MissingEpicHeader,
                                     "EPIC path type requires an EPIC header");
    }
    if (packet.common.path_type != kPathTypeEpic && packet.epic.has_value()) {
        return Result<bool>::failure(ErrorCode::BadEpicHeader,
                                     "non-EPIC path type carries EPIC fields");
    }
    if (!is_contiguous_segment_layout(packet)) {
        return Result<bool>::failure(
            ErrorCode::BadSegmentLengths,
            "non-empty path segments must form a contiguous prefix");
    }

    std::size_t total_hops = 0;
    std::size_t info_count = 0;
    for (std::uint8_t length : packet.path.seg_len) {
        total_hops += length;
        if (length != 0) {
            ++info_count;
        }
    }
    if (total_hops > kMaxHopFields || info_count > kMaxInfoFields) {
        return Result<bool>::failure(ErrorCode::BadSegmentLengths,
                                     "path exceeds the SCION hop-field limit");
    }
    if (packet.hop_fields.size() != total_hops ||
        packet.info_fields.size() != info_count) {
        return Result<bool>::failure(
            ErrorCode::InvalidPathLayout,
            "path header vector sizes do not match the path-meta lengths");
    }
    if (info_count == 0 || total_hops == 0) {
        return Result<bool>::failure(ErrorCode::InvalidPathLayout,
                                     "a forwarding path must not be empty");
    }
    if (packet.path.curr_inf >= info_count) {
        return Result<bool>::failure(ErrorCode::InvalidCurrentInfo,
                                     "CurrINF is outside the path");
    }
    if (packet.path.curr_hf >= total_hops) {
        return Result<bool>::failure(ErrorCode::InvalidCurrentHop,
                                     "CurrHF is outside the path");
    }

    std::size_t segment_start = 0;
    for (std::size_t i = 0; i < packet.path.seg_len.size(); ++i) {
        const std::size_t length = packet.path.seg_len[i];
        if (i == packet.path.curr_inf &&
            packet.path.curr_hf < segment_start) {
            return Result<bool>::failure(
                ErrorCode::InvalidCurrentHop,
                "CurrHF does not belong to the current segment");
        }
        if (i == packet.path.curr_inf &&
            packet.path.curr_hf >= segment_start + length) {
            return Result<bool>::failure(
                ErrorCode::InvalidCurrentHop,
                "CurrHF does not belong to the current segment");
        }
        segment_start += length;
    }

    if (packet.address.dst_host.size() !=
            address_length(packet.common.dst_len_code) ||
        packet.address.src_host.size() !=
            address_length(packet.common.src_len_code)) {
        return Result<bool>::failure(ErrorCode::BadAddressHeader,
                                     "host address lengths do not match DT/DL/ST/SL");
    }
    return Result<bool>::success(true);
}

}  // namespace

ByteSpan ByteSpan::subspan(std::size_t offset, std::size_t count) const {
    if (offset > size_ || count > size_ - offset) {
        return ByteSpan();
    }
    return ByteSpan(data_ + offset, count);
}

std::size_t Packet::total_hops() const {
    return hop_fields.size();
}

std::size_t Packet::total_info_fields() const {
    return info_fields.size();
}

std::size_t Packet::segment_start(std::uint8_t segment) const {
    std::size_t start = 0;
    for (std::uint8_t i = 0; i < segment && i < 3; ++i) {
        start += path.seg_len[i];
    }
    return start;
}

std::size_t Packet::segment_hops(std::uint8_t segment) const {
    return segment < 3 ? path.seg_len[segment] : 0;
}

std::size_t Packet::segment_for_hop(std::size_t hop_index) const {
    std::size_t start = 0;
    for (std::size_t i = 0; i < 3; ++i) {
        if (hop_index < start + path.seg_len[i]) {
            return i;
        }
        start += path.seg_len[i];
    }
    return 3;
}

const HopField* Packet::current_hop() const {
    if (path.curr_hf >= hop_fields.size()) {
        return nullptr;
    }
    return &hop_fields[path.curr_hf];
}

const InfoField* Packet::current_info() const {
    if (path.curr_inf >= info_fields.size()) {
        return nullptr;
    }
    return &info_fields[path.curr_inf];
}

bool Packet::is_epic() const {
    return common.path_type == kPathTypeEpic;
}

std::vector<std::uint8_t> Packet::source_origin() const {
    std::vector<std::uint8_t> origin;
    origin.reserve(2 + 8 + address.src_host.size());
    origin.resize(10);
    write_u16(origin.data(), address.src_isd);
    write_u64(origin.data() + 2, address.src_as & 0x0000ffffffffffffULL);
    origin.insert(origin.end(), address.src_host.begin(), address.src_host.end());
    return origin;
}

Result<Packet> parse_scion_packet(ByteSpan raw, const ParseOptions& options) {
    if (raw.size() < kCommonHeaderSize) {
        return Result<Packet>::failure(ErrorCode::BufferTooSmall,
                                       "SCION common header is truncated");
    }

    Packet packet;
    const std::uint32_t first_word = read_u32(raw.data());
    packet.common.version = static_cast<std::uint8_t>(first_word >> 28U);
    packet.common.traffic_class =
        static_cast<std::uint8_t>((first_word >> 20U) & 0xffU);
    packet.common.flow_id = first_word & 0x000fffffU;
    packet.common.next_header = raw[4];
    packet.common.header_length = raw[5];
    packet.common.payload_length = read_u16(raw.data() + 6);
    packet.common.path_type = raw[8];

    const std::uint8_t type_length = raw[9];
    packet.common.dst_type = static_cast<std::uint8_t>(type_length >> 6U);
    packet.common.dst_len_code =
        static_cast<std::uint8_t>((type_length >> 4U) & 0x03U);
    packet.common.src_type =
        static_cast<std::uint8_t>((type_length >> 2U) & 0x03U);
    packet.common.src_len_code = static_cast<std::uint8_t>(type_length & 0x03U);
    packet.common.reserved = read_u16(raw.data() + 10);

    if (packet.common.version != 0) {
        return Result<Packet>::failure(ErrorCode::BadVersion,
                                       "only SCION version 0 is supported", 0);
    }
    if (packet.common.path_type != kPathTypeScion &&
        packet.common.path_type != kPathTypeEpic) {
        return Result<Packet>::failure(ErrorCode::UnsupportedPathType,
                                       "only SCION and EPIC path types are supported",
                                       8);
    }

    const std::size_t declared_header_size =
        static_cast<std::size_t>(packet.common.header_length) * 4U;
    if (declared_header_size < kCommonHeaderSize) {
        return Result<Packet>::failure(ErrorCode::BadHeaderLength,
                                       "HdrLen is smaller than the common header", 5);
    }
    if (raw.size() < declared_header_size) {
        return Result<Packet>::failure(ErrorCode::BufferTooSmall,
                                       "SCION header is truncated", 5);
    }

    const std::size_t dst_host_size = address_length(packet.common.dst_len_code);
    const std::size_t src_host_size = address_length(packet.common.src_len_code);
    const std::size_t address_size = kAddressFixedSize + dst_host_size + src_host_size;
    std::size_t offset = kCommonHeaderSize;
    if (declared_header_size < offset + address_size) {
        return Result<Packet>::failure(ErrorCode::BadHeaderLength,
                                       "HdrLen is smaller than the address header", 5);
    }

    packet.address.dst_isd = read_u16(raw.data() + offset);
    packet.address.dst_as = read_u48(raw.data() + offset + 2);
    packet.address.src_isd = read_u16(raw.data() + offset + 8);
    packet.address.src_as = read_u48(raw.data() + offset + 10);
    offset += kAddressFixedSize;

    packet.address.dst_host.assign(raw.data() + offset,
                                   raw.data() + offset + dst_host_size);
    offset += dst_host_size;
    packet.address.src_host.assign(raw.data() + offset,
                                   raw.data() + offset + src_host_size);
    offset += src_host_size;

    if (packet.common.path_type == kPathTypeEpic) {
        if (declared_header_size < offset + kEpicHeaderSize) {
            return Result<Packet>::failure(ErrorCode::BadEpicHeader,
                                           "EPIC header is truncated", offset);
        }
        EpicHeader epic;
        epic.epic_ts = read_u32(raw.data() + offset);
        epic.counter = read_u32(raw.data() + offset + 4);
        std::copy_n(raw.data() + offset + 8, 4, epic.phvf.begin());
        std::copy_n(raw.data() + offset + 12, 4, epic.lhvf.begin());
        packet.epic = epic;
        offset += kEpicHeaderSize;
    }

    if (declared_header_size < offset + kPathMetaSize) {
        return Result<Packet>::failure(ErrorCode::BadPathMeta,
                                       "path-meta header is truncated", offset);
    }
    packet.path.curr_inf = static_cast<std::uint8_t>(raw[offset] >> 6U);
    packet.path.curr_hf = static_cast<std::uint8_t>(raw[offset] & 0x3fU);
    packet.path.seg_len = {{raw[offset + 1], raw[offset + 2],
                            raw[offset + 3]}};
    offset += kPathMetaSize;

    std::size_t total_hops = 0;
    std::size_t info_count = 0;
    for (std::uint8_t length : packet.path.seg_len) {
        total_hops += length;
        if (length != 0) {
            ++info_count;
        }
    }
    if (total_hops > kMaxHopFields || info_count > kMaxInfoFields ||
        total_hops == 0) {
        return Result<Packet>::failure(ErrorCode::BadSegmentLengths,
                                       "invalid SCION path segment lengths", offset - 3);
    }

    const std::size_t info_bytes = info_count * kInfoFieldSize;
    const std::size_t hop_bytes = total_hops * kHopFieldSize;
    const std::size_t path_end = offset + info_bytes + hop_bytes;
    if (path_end > declared_header_size ||
        (options.require_exact_header_length && path_end != declared_header_size)) {
        return Result<Packet>::failure(
            ErrorCode::InvalidPathLayout,
            "path header size does not match HdrLen", offset);
    }

    packet.info_fields.reserve(info_count);
    for (std::size_t i = 0; i < info_count; ++i) {
        InfoField info;
        info.flags = raw[offset];
        info.reserved = raw[offset + 1];
        info.seg_id = read_u16(raw.data() + offset + 2);
        info.timestamp = read_u32(raw.data() + offset + 4);
        packet.info_fields.push_back(info);
        offset += kInfoFieldSize;
    }

    packet.hop_fields.reserve(total_hops);
    for (std::size_t i = 0; i < total_hops; ++i) {
        HopField hop;
        hop.flags = raw[offset];
        hop.exp_time = raw[offset + 1];
        hop.cons_ingress = read_u16(raw.data() + offset + 2);
        hop.cons_egress = read_u16(raw.data() + offset + 4);
        std::copy_n(raw.data() + offset + 6, 6, hop.mac.begin());
        packet.hop_fields.push_back(hop);
        offset += kHopFieldSize;
    }

    const std::size_t payload_bytes = std::min<std::size_t>(
        packet.common.payload_length, raw.size() - declared_header_size);
    packet.payload.assign(raw.data() + declared_header_size,
                          raw.data() + declared_header_size + payload_bytes);

    auto structure = validate_packet_structure(packet);
    if (!structure.ok()) {
        return Result<Packet>::failure(structure.error().code,
                                       structure.error().message,
                                       structure.error().offset);
    }
    return Result<Packet>::success(std::move(packet));
}

Block hop_mac_input(const InfoField& info, const HopField& hop,
                    std::uint16_t accumulated_seg_id) {
    Block input{};
    input[0] = 0;
    input[1] = 0;
    write_u16(input.data() + 2, accumulated_seg_id);
    write_u32(input.data() + 4, info.timestamp);
    input[8] = 0;
    input[9] = hop.exp_time;
    write_u16(input.data() + 10, hop.cons_ingress);
    write_u16(input.data() + 12, hop.cons_egress);
    input[14] = 0;
    input[15] = 0;
    return input;
}

Mac6 calculate_hop_mac(const Key& forwarding_key, const InfoField& info,
                       const HopField& hop, std::uint16_t accumulated_seg_id) {
    return calculate_hop_mac_using(HopMacAlgorithm::Aes128Cmac, forwarding_key,
                                   info, hop, accumulated_seg_id);
}

Mac6 calculate_hop_mac_using(HopMacAlgorithm algorithm,
                             const Key& forwarding_key,
                             const InfoField& info, const HopField& hop,
                             std::uint16_t accumulated_seg_id) {
    const Block input = hop_mac_input(info, hop, accumulated_seg_id);
    const Block full_mac =
        algorithm == HopMacAlgorithm::Aes128CbcMac
            ? aes128_cbc_mac(forwarding_key, input.data(), input.size())
            : aes128_cmac(forwarding_key, input.data(), input.size());
    Mac6 mac{};
    std::copy_n(full_mac.begin(), 6, mac.begin());
    return mac;
}

std::uint16_t advance_seg_id(std::uint16_t seg_id, const Mac6& hop_mac) {
    return static_cast<std::uint16_t>(
        seg_id ^ (static_cast<std::uint16_t>(hop_mac[0]) << 8U) ^
        static_cast<std::uint16_t>(hop_mac[1]));
}

std::vector<std::uint8_t> epic_hvf_input(const Packet& packet,
                                         const EpicHeader& epic) {
    if (packet.info_fields.empty()) {
        return {};
    }
    std::vector<std::uint8_t> input;
    const auto origin = packet.source_origin();
    input.reserve(1 + 4 + 8 + origin.size() + 2);
    input.push_back(packet.info_fields.front().flags);

    std::array<std::uint8_t, 4> timestamp{};
    write_u32(timestamp.data(), packet.info_fields.front().timestamp);
    input.insert(input.end(), timestamp.begin(), timestamp.end());

    std::array<std::uint8_t, 8> pkt_id{};
    write_u32(pkt_id.data(), epic.epic_ts);
    write_u32(pkt_id.data() + 4, epic.counter);
    input.insert(input.end(), pkt_id.begin(), pkt_id.end());
    input.insert(input.end(), origin.begin(), origin.end());

    std::array<std::uint8_t, 2> payload_len{};
    write_u16(payload_len.data(), packet.common.payload_length);
    input.insert(input.end(), payload_len.begin(), payload_len.end());
    return input;
}

Mac4 calculate_phvf(const Key& epic_hop_key, const Packet& packet,
                    const EpicHeader& epic) {
    const auto input = epic_hvf_input(packet, epic);
    const Block cmac = aes128_cmac(epic_hop_key, input.data(), input.size());
    Mac4 result{};
    std::copy_n(cmac.begin(), 4, result.begin());
    return result;
}

Mac4 calculate_lhvf(const Key& epic_destination_key, const Packet& packet,
                    const EpicHeader& epic) {
    const auto input = epic_hvf_input(packet, epic);
    const Block cmac = aes128_cmac(epic_destination_key, input.data(), input.size());
    Mac4 result{};
    std::copy_n(cmac.begin(), 4, result.begin());
    return result;
}

Result<std::vector<std::uint8_t>> Packet::serialize() const {
    const std::size_t dst_code = address_length_code(address.dst_host.size());
    const std::size_t src_code = address_length_code(address.src_host.size());
    if (dst_code > 3 || src_code > 3) {
        return Result<std::vector<std::uint8_t>>::failure(
            ErrorCode::BadAddressType,
            "host address length must be 4, 8, 12, or 16 bytes");
    }

    Packet normalized = *this;
    normalized.common.dst_len_code = static_cast<std::uint8_t>(dst_code);
    normalized.common.src_len_code = static_cast<std::uint8_t>(src_code);
    auto structure = validate_packet_structure(normalized);
    if (!structure.ok()) {
        return Result<std::vector<std::uint8_t>>::failure(
            structure.error().code, structure.error().message,
            structure.error().offset);
    }

    const std::size_t address_size =
        kAddressFixedSize + address.dst_host.size() + address.src_host.size();
    const std::size_t epic_size = is_epic() ? kEpicHeaderSize : 0;
    const std::size_t path_size =
        kPathMetaSize + info_fields.size() * kInfoFieldSize +
        hop_fields.size() * kHopFieldSize;
    const std::size_t header_size =
        kCommonHeaderSize + address_size + epic_size + path_size;
    if (header_size > 255U * 4U) {
        return Result<std::vector<std::uint8_t>>::failure(
            ErrorCode::SerializationOverflow,
            "SCION header exceeds the 1020-byte HdrLen limit");
    }
    if (payload.size() > std::numeric_limits<std::uint16_t>::max()) {
        return Result<std::vector<std::uint8_t>>::failure(
            ErrorCode::SerializationOverflow,
            "payload exceeds the 16-bit PayloadLen field");
    }

    std::vector<std::uint8_t> output(header_size, 0);
    const std::uint32_t first_word =
        (static_cast<std::uint32_t>(common.version & 0x0fU) << 28U) |
        (static_cast<std::uint32_t>(common.traffic_class) << 20U) |
        (common.flow_id & 0x000fffffU);
    write_u32(output.data(), first_word);
    output[4] = common.next_header;
    output[5] = static_cast<std::uint8_t>(header_size / 4U);
    write_u16(output.data() + 6, static_cast<std::uint16_t>(payload.size()));
    output[8] = common.path_type;
    output[9] = static_cast<std::uint8_t>(
        (static_cast<std::uint8_t>(common.dst_type & 0x03U) << 6U) |
        (static_cast<std::uint8_t>(dst_code) << 4U) |
        (static_cast<std::uint8_t>(common.src_type & 0x03U) << 2U) |
        static_cast<std::uint8_t>(src_code));
    write_u16(output.data() + 10, common.reserved);

    std::size_t offset = kCommonHeaderSize;
    write_u16(output.data() + offset, address.dst_isd);
    write_u48(output.data() + offset + 2, address.dst_as);
    write_u16(output.data() + offset + 8, address.src_isd);
    write_u48(output.data() + offset + 10, address.src_as);
    offset += kAddressFixedSize;
    std::copy(address.dst_host.begin(), address.dst_host.end(),
              output.begin() + static_cast<std::ptrdiff_t>(offset));
    offset += address.dst_host.size();
    std::copy(address.src_host.begin(), address.src_host.end(),
              output.begin() + static_cast<std::ptrdiff_t>(offset));
    offset += address.src_host.size();

    if (is_epic()) {
        const EpicHeader& epic_value = *epic;
        write_u32(output.data() + offset, epic_value.epic_ts);
        write_u32(output.data() + offset + 4, epic_value.counter);
        std::copy(epic_value.phvf.begin(), epic_value.phvf.end(),
                  output.begin() + static_cast<std::ptrdiff_t>(offset + 8));
        std::copy(epic_value.lhvf.begin(), epic_value.lhvf.end(),
                  output.begin() + static_cast<std::ptrdiff_t>(offset + 12));
        offset += kEpicHeaderSize;
    }

    output[offset] = static_cast<std::uint8_t>(
        (static_cast<std::uint8_t>(path.curr_inf & 0x03U) << 6U) |
        static_cast<std::uint8_t>(path.curr_hf & 0x3fU));
    output[offset + 1] = path.seg_len[0];
    output[offset + 2] = path.seg_len[1];
    output[offset + 3] = path.seg_len[2];
    offset += kPathMetaSize;

    for (const InfoField& info : info_fields) {
        output[offset] = info.flags;
        output[offset + 1] = info.reserved;
        write_u16(output.data() + offset + 2, info.seg_id);
        write_u32(output.data() + offset + 4, info.timestamp);
        offset += kInfoFieldSize;
    }
    for (const HopField& hop : hop_fields) {
        output[offset] = hop.flags;
        output[offset + 1] = hop.exp_time;
        write_u16(output.data() + offset + 2, hop.cons_ingress);
        write_u16(output.data() + offset + 4, hop.cons_egress);
        std::copy(hop.mac.begin(), hop.mac.end(),
                  output.begin() + static_cast<std::ptrdiff_t>(offset + 6));
        offset += kHopFieldSize;
    }

    output.insert(output.end(), payload.begin(), payload.end());
    return Result<std::vector<std::uint8_t>>::success(std::move(output));
}

}  // namespace scion_epic
