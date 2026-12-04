#include "gsb/mesh/mesh_types.hpp"

#include <cstring>

namespace gsb::mesh {

const char* status_name(MeshStatus status) noexcept {
    switch (status) {
        case MeshStatus::Ok: return "Ok";
        case MeshStatus::InvalidArgument: return "InvalidArgument";
        case MeshStatus::AesCallbackMissing: return "AesCallbackMissing";
        case MeshStatus::PduTooShort: return "PduTooShort";
        case MeshStatus::PduTooLong: return "PduTooLong";
        case MeshStatus::BadLength: return "BadLength";
        case MeshStatus::UnknownNid: return "UnknownNid";
        case MeshStatus::NidMismatch: return "NidMismatch";
        case MeshStatus::IvIndexOutOfWindow: return "IvIndexOutOfWindow";
        case MeshStatus::InvalidSourceAddress: return "InvalidSourceAddress";
        case MeshStatus::InvalidDestinationAddress: return "InvalidDestinationAddress";
        case MeshStatus::TtlOutOfRange: return "TtlOutOfRange";
        case MeshStatus::MicMismatch: return "MicMismatch";
        case MeshStatus::NetMicMismatch: return "NetMicMismatch";
        case MeshStatus::TransMicMismatch: return "TransMicMismatch";
        case MeshStatus::InvalidCtlMicLength: return "InvalidCtlMicLength";
        case MeshStatus::InvalidTransportHeader: return "InvalidTransportHeader";
        case MeshStatus::InvalidAid: return "InvalidAid";
        case MeshStatus::AppKeyNotFound: return "AppKeyNotFound";
        case MeshStatus::DevKeyNotFound: return "DevKeyNotFound";
        case MeshStatus::KeyDomainMismatch: return "KeyDomainMismatch";
        case MeshStatus::InvalidSegmentHeader: return "InvalidSegmentHeader";
        case MeshStatus::SegmentOffsetOutOfRange: return "SegmentOffsetOutOfRange";
        case MeshStatus::SegmentConflict: return "SegmentConflict";
        case MeshStatus::SegmentIncomplete: return "SegmentIncomplete";
        case MeshStatus::Replay: return "Replay";
        case MeshStatus::SeqZeroMismatch: return "SeqZeroMismatch";
        case MeshStatus::SubnetNotAllowed: return "SubnetNotAllowed";
        case MeshStatus::SourceNotAllowed: return "SourceNotAllowed";
        case MeshStatus::DestinationNotAllowed: return "DestinationNotAllowed";
        case MeshStatus::InternalError: return "InternalError";
    }
    return "Unknown";
}

std::string status_message(MeshStatus status) {
    return std::string(status_name(status));
}

bool is_success(MeshStatus status) noexcept {
    return status == MeshStatus::Ok;
}

std::uint16_t read_be16(const Byte* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t read_be24(const Byte* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 16) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           static_cast<std::uint32_t>(p[2]);
}

std::uint32_t read_be32(const Byte* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

void write_be16(Byte* p, std::uint16_t value) noexcept {
    p[0] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[1] = static_cast<Byte>(value & 0xFFu);
}

void write_be24(Byte* p, std::uint32_t value) noexcept {
    p[0] = static_cast<Byte>((value >> 16) & 0xFFu);
    p[1] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[2] = static_cast<Byte>(value & 0xFFu);
}

void write_be32(Byte* p, std::uint32_t value) noexcept {
    p[0] = static_cast<Byte>((value >> 24) & 0xFFu);
    p[1] = static_cast<Byte>((value >> 16) & 0xFFu);
    p[2] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[3] = static_cast<Byte>(value & 0xFFu);
}

bool constant_time_equal(ByteSpan left, ByteSpan right) noexcept {
    if (left.size() != right.size()) {
        return false;
    }

    Byte difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        difference = static_cast<Byte>(difference ^ left[i] ^ right[i]);
    }
    return difference == 0;
}

bool is_valid_unicast_address(std::uint16_t address) noexcept {
    return address >= 0x0001u && address <= 0x7FFFu;
}

} // namespace gsb::mesh
