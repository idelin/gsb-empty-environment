#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dotnet_audit {

using Sha256Digest = std::array<uint8_t, 32>;

enum class Severity {
    Error,
    Warning,
    Info
};

struct Finding {
    Severity severity = Severity::Error;
    std::string code;
    std::string message;
};

namespace finding_code {

inline constexpr const char* kPeDosSignature = "PE_DOS_SIGNATURE";
inline constexpr const char* kPeTruncated = "PE_TRUNCATED";
inline constexpr const char* kPeSignature = "PE_SIGNATURE";
inline constexpr const char* kPeOptionalMagic = "PE_OPTIONAL_MAGIC";
inline constexpr const char* kPeSectionBounds = "PE_SECTION_BOUNDS";
inline constexpr const char* kPeSectionWraparound = "PE_SECTION_WRAPAROUND";
inline constexpr const char* kPeSectionOverlap = "PE_SECTION_OVERLAP";
inline constexpr const char* kPeClrDirectory = "PE_CLR_DIRECTORY";
inline constexpr const char* kPeCor20Bounds = "PE_COR20_BOUNDS";
inline constexpr const char* kPeCor20Cb = "PE_COR20_CB";
inline constexpr const char* kPeCor20Section = "PE_COR20_SECTION";
inline constexpr const char* kPeMetadataBounds = "PE_METADATA_BOUNDS";
inline constexpr const char* kPeMetadataSection = "PE_METADATA_SECTION";

inline constexpr const char* kMdBsjbSignature = "MD_BSJB_SIGNATURE";
inline constexpr const char* kMdReserved = "MD_RESERVED";
inline constexpr const char* kMdVersion = "MD_VERSION";
inline constexpr const char* kMdStreamHeader = "MD_STREAM_HEADER";
inline constexpr const char* kMdStreamName = "MD_STREAM_NAME";
inline constexpr const char* kMdDuplicateStream = "MD_DUPLICATE_STREAM";
inline constexpr const char* kMdDualTableStream = "MD_DUAL_TABLE_STREAM";
inline constexpr const char* kMdStreamOutOfBounds = "MD_STREAM_OUT_OF_BOUNDS";
inline constexpr const char* kMdStreamOverlap = "MD_STREAM_OVERLAP";
inline constexpr const char* kMdMissingTables = "MD_MISSING_TABLES";
inline constexpr const char* kMdTablesHeader = "MD_TABLES_HEADER";
inline constexpr const char* kMdHeapSizes = "MD_HEAP_SIZES";
inline constexpr const char* kMdValidMask = "MD_VALID_MASK";
inline constexpr const char* kMdSortedMask = "MD_SORTED_MASK";
inline constexpr const char* kMdModuleRows = "MD_MODULE_ROWS";
inline constexpr const char* kMdAssemblyRows = "MD_ASSEMBLY_ROWS";
inline constexpr const char* kMdTableSizeMismatch = "MD_TABLE_SIZE_MISMATCH";
inline constexpr const char* kMdStringIndex = "MD_STRING_INDEX";
inline constexpr const char* kMdGuidIndex = "MD_GUID_INDEX";
inline constexpr const char* kMdBlobIndex = "MD_BLOB_INDEX";
inline constexpr const char* kMdBlobCompressed = "MD_BLOB_COMPRESSED";

inline constexpr const char* kSnNotSigned = "SN_NOT_SIGNED";
inline constexpr const char* kSnSize = "SN_SIZE";
inline constexpr const char* kSnRva = "SN_RVA";
inline constexpr const char* kSnSection = "SN_SECTION";
inline constexpr const char* kSnOverlap = "SN_OVERLAP";
inline constexpr const char* kSnAllZero = "SN_ALL_ZERO";
inline constexpr const char* kSnPublicKey = "SN_PUBLIC_KEY";
inline constexpr const char* kSnWhitelist = "SN_WHITELIST";

inline constexpr const char* kPolicyIlOnly = "POLICY_ILONLY";
inline constexpr const char* kPolicyNativeEntryPoint = "POLICY_NATIVE_ENTRYPOINT";

}  // namespace finding_code

// COMIMAGE_FLAGS values from CorHdr.h.
inline constexpr uint32_t kComImageFlagsIlOnly = 0x00000001u;
inline constexpr uint32_t kComImageFlagsStrongNameSigned = 0x00000008u;
inline constexpr uint32_t kComImageFlagsNativeEntryPoint = 0x00000010u;

struct AuditPolicy {
    // When true, an assembly without COMIMAGE_FLAGS_STRONGNAMESIGNED is rejected.
    bool require_strong_name = false;
    // Pure-managed policy: ILONLY must be set and NATIVE_ENTRYPOINT clear.
    bool require_il_only = true;
    // When true, the Assembly PublicKey SHA-256 must appear in the whitelist.
    bool enforce_public_key_whitelist = false;
    std::vector<Sha256Digest> allowed_public_key_hashes;
    uint32_t min_strong_name_size = 128;
};

struct AssemblyInfo {
    bool pe32_plus = false;
    uint32_t cor20_cb = 0;
    uint32_t cor20_flags = 0;
    uint32_t entry_point = 0;
    uint32_t metadata_rva = 0;
    uint32_t metadata_size = 0;
    uint32_t strong_name_rva = 0;
    uint32_t strong_name_size = 0;
    uint32_t stream_count = 0;
    uint32_t table_row_counts[64] = {};
    bool has_assembly_table = false;
    bool has_public_key = false;
    Sha256Digest public_key_sha256 = {};
};

struct AuditReport {
    bool ok() const;
    std::vector<Finding> findings;
    AssemblyInfo info;
};

// Audits a complete .NET PE image held in memory.
AuditReport audit_assembly(const uint8_t* data, std::size_t size,
                           const AuditPolicy& policy = AuditPolicy{});
AuditReport audit_assembly(const std::vector<uint8_t>& data,
                           const AuditPolicy& policy = AuditPolicy{});

// Self-contained SHA-256 implementation (no third-party dependencies).
Sha256Digest sha256(const uint8_t* data, std::size_t size);
Sha256Digest sha256(const std::vector<uint8_t>& data);

bool has_finding(const AuditReport& report, const std::string& code);

}  // namespace dotnet_audit
