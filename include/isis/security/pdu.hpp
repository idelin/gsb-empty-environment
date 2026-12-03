#pragma once

#include "isis/security/bytes.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace isis::security {

inline constexpr Byte kProtocolDiscriminator = 0x83;
inline constexpr Byte kAuthenticationTlvType = 10;
inline constexpr Byte kCryptoAuthenticationType = 3;
inline constexpr Byte kExtendedSequenceTlvType = 11;

enum class IsoLevel : std::uint8_t {
    Level1,
    Level2,
};

enum class PduFamily : std::uint8_t {
    Lsp,
    Csnp,
    Psnp,
    Unsupported,
};

enum class PduType : std::uint8_t {
    Level1Lsp = 18,
    Level2Lsp = 20,
    Level1Csnp = 24,
    Level2Csnp = 25,
    Level1Psnp = 26,
    Level2Psnp = 27,
};

struct LspId {
    SystemId system_id{};
    Byte pseudonode_id = 0;
    Byte fragment = 0;

    bool operator==(const LspId& other) const noexcept;
    bool operator<(const LspId& other) const noexcept;
};

struct PduLayout {
    PduType type = PduType::Level1Lsp;
    PduFamily family = PduFamily::Unsupported;
    IsoLevel level = IsoLevel::Level1;
    std::uint8_t id_length = 0;
    std::uint16_t declared_length = 0;
    std::size_t effective_length = 0;
    std::size_t tlv_offset = 0;
    std::size_t lsp_id_offset = 0;
    std::size_t source_id_offset = 0;
    std::size_t remaining_lifetime_offset = 0;
    std::size_t sequence_offset = 0;
    std::size_t checksum_offset = 0;
};

// Parses Level 1/2 LSP, CSNP, and PSNP headers.  IIH is outside this
// library's authentication scope.
std::optional<PduLayout> parse_pdu_layout(const Bytes& pdu) noexcept;

struct TlvView {
    Byte type = 0;
    std::size_t offset = 0;
    std::size_t length = 0;
    std::size_t value_offset = 0;
};

struct TlvScan {
    std::vector<TlvView> tlvs;
    bool complete = false;
};

TlvScan scan_tlvs(const Bytes& pdu, const PduLayout& layout) noexcept;

struct AuthTlvView {
    Byte auth_type = 0;
    std::uint16_t key_id = 0;
    std::size_t digest_offset = 0;
    std::size_t digest_length = 0;
};

std::optional<AuthTlvView> parse_auth_tlv(const Bytes& pdu,
                                          const TlvView& tlv) noexcept;

struct ExtendedSequence {
    std::uint64_t essn = 0;
    std::uint32_t psn = 0;
};

struct EsnLookup {
    bool present = false;
    bool valid = false;
    ExtendedSequence sequence{};
};

EsnLookup find_extended_sequence(const Bytes& pdu,
                                 const TlvScan& scan) noexcept;

std::optional<LspId> parse_lsp_id(const Bytes& pdu,
                                  const PduLayout& layout) noexcept;
std::optional<SystemId> parse_source_id(const Bytes& pdu,
                                        const PduLayout& layout) noexcept;

bool is_purge_lsp(const Bytes& pdu, const PduLayout& layout) noexcept;

} // namespace isis::security
