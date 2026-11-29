#ifndef PCAPNG_AUDIT_PCAPNG_AUDIT_HPP
#define PCAPNG_AUDIT_PCAPNG_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>

namespace pcapng_audit {

// Standardized PCAPNG block type codes.
constexpr uint32_t kBlockTypeShb = 0x0A0D0D0Au;
constexpr uint32_t kBlockTypeIdb = 0x00000001u;
constexpr uint32_t kBlockTypeSpb = 0x00000003u;
constexpr uint32_t kBlockTypeNrb = 0x00000004u;
constexpr uint32_t kBlockTypeIsb = 0x00000005u;
constexpr uint32_t kBlockTypeEpb = 0x00000006u;

// Well-known option codes.
constexpr uint16_t kOptEndOfOpt = 0x0000u;
constexpr uint16_t kOptComment = 0x0001u;
constexpr uint16_t kOptEpbHash = 0x0003u;
constexpr uint16_t kOptIfTsresol = 0x0009u;

// Algorithm identifier carried in the first byte of an epb_hash option.
// Per the audit requirement, 0x04 selects SHA-256 (32-byte digest,
// giving a total option length of 33).
constexpr uint8_t kEpbHashAlgSha256 = 0x04u;
constexpr uint16_t kEpbHashSha256Length = 33u;

// Machine-readable audit failure codes. AuditError::None means success.
enum class AuditError {
    None = 0,
    EmptyInput,
    TruncatedInput,
    FirstBlockNotShb,
    BadByteOrderMagic,
    BlockTooSmall,
    BlockNotAligned,
    BlockOutOfBounds,
    BlockLengthMismatch,
    UnsupportedVersion,
    BadSectionLength,
    SectionLengthMismatch,
    OptionOutOfBounds,
    OptionPaddingNonZero,
    MalformedOption,
    MissingEndOfOptions,
    TrailingBytesAfterEndOfOpt,
    EndOfOptWithNonZeroLength,
    DuplicateSingleValueOption,
    IdbReservedNonZero,
    BadInterfaceId,
    CapturedExceedsOriginal,
    CapturedExceedsSnapLen,
    PacketPaddingNonZero,
    BadBlockLayout,
    NrbRecordMalformed,
    EpbHashBadLength,
    EpbHashMismatch,
};

const char* error_string(AuditError error) noexcept;

// Per-interface metadata reconstructed from an Interface Description Block.
struct InterfaceInfo {
    uint32_t link_type = 0;
    uint16_t reserved = 0;
    uint32_t snap_len = 0;
    bool has_tsresol = false;
    uint8_t tsresol = 0;
};

// Aggregated structural counters of an audited capture.
struct AuditCounters {
    size_t sections = 0;
    size_t interfaces = 0;
    size_t blocks_total = 0;
    size_t shb_blocks = 0;
    size_t idb_blocks = 0;
    size_t epb_blocks = 0;
    size_t isb_blocks = 0;
    size_t nrb_blocks = 0;
    size_t unknown_blocks = 0;
    size_t epb_hash_verified = 0;
};

// Full audit outcome. On success ok == true and error == AuditError::None.
// On failure error_offset points at the first offending byte (best effort),
// block_index / section_index identify the containing block / section.
struct AuditReport {
    bool ok = false;
    AuditError error = AuditError::None;
    size_t error_offset = 0;
    size_t block_index = 0;
    size_t section_index = 0;
    std::string message;
    AuditCounters counters;
};

// Audits a complete in-memory PCAPNG byte stream. Never throws on
// malformed input; all structural violations are reported via AuditReport.
AuditReport audit(const uint8_t* data, size_t size);

// Convenience overload for owning byte buffers.
AuditReport audit(const std::string& data);

}  // namespace pcapng_audit

#endif  // PCAPNG_AUDIT_PCAPNG_AUDIT_HPP
