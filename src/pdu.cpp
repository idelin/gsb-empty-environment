#include "isis/security/pdu.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <tuple>

namespace isis::security {
namespace {

std::uint16_t load_be16(const Byte* data) noexcept
{
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

std::uint32_t load_be32(const Byte* data) noexcept
{
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t load_be64(const Byte* data) noexcept
{
    return (static_cast<std::uint64_t>(data[0]) << 56U) |
           (static_cast<std::uint64_t>(data[1]) << 48U) |
           (static_cast<std::uint64_t>(data[2]) << 40U) |
           (static_cast<std::uint64_t>(data[3]) << 32U) |
           (static_cast<std::uint64_t>(data[4]) << 24U) |
           (static_cast<std::uint64_t>(data[5]) << 16U) |
           (static_cast<std::uint64_t>(data[6]) << 8U) |
           static_cast<std::uint64_t>(data[7]);
}

} // namespace

bool LspId::operator==(const LspId& other) const noexcept
{
    return system_id == other.system_id &&
           pseudonode_id == other.pseudonode_id &&
           fragment == other.fragment;
}

bool LspId::operator<(const LspId& other) const noexcept
{
    return std::tie(system_id, pseudonode_id, fragment) <
           std::tie(other.system_id, other.pseudonode_id, other.fragment);
}

std::optional<PduLayout> parse_pdu_layout(const Bytes& pdu) noexcept
{
    if (pdu.size() < 10 || pdu[0] != kProtocolDiscriminator) {
        return std::nullopt;
    }

    const std::uint8_t id_length = pdu[3];
    // The library exposes six-octet System IDs and therefore accepts the
    // standard six-octet IS-IS ID length only.
    if (id_length != 6) {
        return std::nullopt;
    }

    PduLayout layout;
    layout.id_length = id_length;
    switch (pdu[4]) {
    case static_cast<Byte>(PduType::Level1Lsp):
        layout.type = PduType::Level1Lsp;
        layout.family = PduFamily::Lsp;
        layout.level = IsoLevel::Level1;
        layout.tlv_offset = 12 + id_length + 2 + 4 + 2 + 1;
        layout.lsp_id_offset = 12;
        layout.remaining_lifetime_offset = 10;
        layout.sequence_offset = layout.lsp_id_offset + id_length + 2;
        layout.checksum_offset = layout.sequence_offset + 4;
        break;
    case static_cast<Byte>(PduType::Level2Lsp):
        layout.type = PduType::Level2Lsp;
        layout.family = PduFamily::Lsp;
        layout.level = IsoLevel::Level2;
        layout.tlv_offset = 12 + id_length + 2 + 4 + 2 + 1;
        layout.lsp_id_offset = 12;
        layout.remaining_lifetime_offset = 10;
        layout.sequence_offset = layout.lsp_id_offset + id_length + 2;
        layout.checksum_offset = layout.sequence_offset + 4;
        break;
    case static_cast<Byte>(PduType::Level1Csnp):
        layout.type = PduType::Level1Csnp;
        layout.family = PduFamily::Csnp;
        layout.level = IsoLevel::Level1;
        layout.tlv_offset = 10 + id_length + 4 + 4;
        layout.source_id_offset = 10;
        break;
    case static_cast<Byte>(PduType::Level2Csnp):
        layout.type = PduType::Level2Csnp;
        layout.family = PduFamily::Csnp;
        layout.level = IsoLevel::Level2;
        layout.tlv_offset = 10 + id_length + 4 + 4;
        layout.source_id_offset = 10;
        break;
    case static_cast<Byte>(PduType::Level1Psnp):
        layout.type = PduType::Level1Psnp;
        layout.family = PduFamily::Psnp;
        layout.level = IsoLevel::Level1;
        layout.tlv_offset = 10 + id_length;
        layout.source_id_offset = 10;
        break;
    case static_cast<Byte>(PduType::Level2Psnp):
        layout.type = PduType::Level2Psnp;
        layout.family = PduFamily::Psnp;
        layout.level = IsoLevel::Level2;
        layout.tlv_offset = 10 + id_length;
        layout.source_id_offset = 10;
        break;
    default:
        return std::nullopt;
    }

    layout.declared_length = load_be16(pdu.data() + 8);
    if (layout.declared_length < layout.tlv_offset ||
        layout.declared_length > pdu.size()) {
        return std::nullopt;
    }
    layout.effective_length = layout.declared_length;
    return layout;
}

TlvScan scan_tlvs(const Bytes& pdu, const PduLayout& layout) noexcept
{
    TlvScan result;
    std::size_t cursor = layout.tlv_offset;
    const std::size_t end = layout.effective_length;

    while (cursor < end) {
        if (end - cursor < 2) {
            result.complete = false;
            return result;
        }
        const Byte type = pdu[cursor];
        const std::size_t length = pdu[cursor + 1];
        const std::size_t value_offset = cursor + 2;
        if (length > end - value_offset) {
            result.complete = false;
            return result;
        }
        result.tlvs.push_back({type, cursor, length, value_offset});
        cursor = value_offset + length;
    }

    result.complete = true;
    return result;
}

std::optional<AuthTlvView> parse_auth_tlv(const Bytes& pdu,
                                          const TlvView& tlv) noexcept
{
    if (tlv.type != kAuthenticationTlvType || tlv.length < 3 ||
        tlv.value_offset > pdu.size() ||
        tlv.length > pdu.size() - tlv.value_offset) {
        return std::nullopt;
    }

    AuthTlvView auth;
    auth.auth_type = pdu[tlv.value_offset];
    auth.key_id = load_be16(pdu.data() + tlv.value_offset + 1);
    auth.digest_offset = tlv.value_offset + 3;
    auth.digest_length = tlv.length - 3;
    return auth;
}

EsnLookup find_extended_sequence(const Bytes& pdu, const TlvScan& scan) noexcept
{
    EsnLookup result;
    bool structurally_valid = true;
    std::size_t count = 0;

    for (const TlvView& tlv : scan.tlvs) {
        if (tlv.type != kExtendedSequenceTlvType) {
            continue;
        }
        ++count;
        if (tlv.length != 12 || tlv.value_offset > pdu.size() ||
            tlv.length > pdu.size() - tlv.value_offset) {
            structurally_valid = false;
            continue;
        }
        result.sequence.essn = load_be64(pdu.data() + tlv.value_offset);
        result.sequence.psn = load_be32(pdu.data() + tlv.value_offset + 8);
    }

    result.present = count != 0;
    result.valid = result.present && count == 1 && structurally_valid &&
                   scan.complete;
    return result;
}

std::optional<LspId> parse_lsp_id(const Bytes& pdu,
                                  const PduLayout& layout) noexcept
{
    if (layout.family != PduFamily::Lsp || layout.id_length != 6 ||
        layout.lsp_id_offset == 0 ||
        layout.lsp_id_offset + 8 > layout.effective_length) {
        return std::nullopt;
    }

    LspId id;
    for (std::size_t i = 0; i < id.system_id.size(); ++i) {
        id.system_id[i] = pdu[layout.lsp_id_offset + i];
    }
    id.pseudonode_id = pdu[layout.lsp_id_offset + 6];
    id.fragment = pdu[layout.lsp_id_offset + 7];
    return id;
}

std::optional<SystemId> parse_source_id(const Bytes& pdu,
                                        const PduLayout& layout) noexcept
{
    if ((layout.family != PduFamily::Csnp &&
         layout.family != PduFamily::Psnp) ||
        layout.id_length != 6 || layout.source_id_offset == 0 ||
        layout.source_id_offset + 6 > layout.effective_length) {
        return std::nullopt;
    }

    SystemId id{};
    for (std::size_t i = 0; i < id.size(); ++i) {
        id[i] = pdu[layout.source_id_offset + i];
    }
    return id;
}

bool is_purge_lsp(const Bytes& pdu, const PduLayout& layout) noexcept
{
    return layout.family == PduFamily::Lsp &&
           layout.remaining_lifetime_offset + 2 <= layout.effective_length &&
           load_be16(pdu.data() + layout.remaining_lifetime_offset) == 0;
}

} // namespace isis::security
