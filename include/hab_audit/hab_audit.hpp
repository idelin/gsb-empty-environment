#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace habaudit {

inline constexpr std::uint8_t IVT_TAG = 0xD1;
inline constexpr std::uint16_t IVT_HEADER_LENGTH = 0x0020;
inline constexpr std::uint8_t IVT_VERSION_MIN = 0x40;
inline constexpr std::uint8_t IVT_VERSION_MAX = 0x43;
inline constexpr std::size_t IVT_SIZE = 32;
inline constexpr std::size_t BOOT_DATA_SIZE = 12;

inline constexpr std::uint8_t DCD_TAG = 0xD2;
inline constexpr std::uint8_t CSF_TAG = 0xD4;

inline constexpr std::uint8_t DCD_WRITE_TAG = 0xCC;
inline constexpr std::uint8_t DCD_CHECK_TAG = 0xCF;
inline constexpr std::uint8_t DCD_NOP_TAG = 0xC0;

inline constexpr std::uint8_t CSF_INSTALL_SRK_TAG = 0x12;
inline constexpr std::uint8_t CSF_INSTALL_CSFK_TAG = 0x13;
inline constexpr std::uint8_t CSF_AUTHENTICATE_CSF_TAG = 0x15;
inline constexpr std::uint8_t CSF_INSTALL_KEY_TAG = 0x14;
inline constexpr std::uint8_t CSF_AUTHENTICATE_DATA_TAG = 0x16;
inline constexpr std::uint8_t CSF_UNLOCK_TAG = 0xB2;

enum class Lifecycle {
  Open,
  Closed,
};

enum class Severity {
  Info,
  Warning,
  Error,
};

struct Finding {
  Severity severity = Severity::Error;
  std::string code;
  std::string message;
  std::uint64_t image_offset = 0;
  std::uint64_t physical_address = 0;
};

struct RegisterWindow {
  std::uint32_t begin = 0;
  std::uint32_t end = 0;  // exclusive
  std::string name;
};

struct SignedRegionView {
  std::uint64_t physical_address = 0;
  std::uint64_t file_offset = 0;
  std::uint64_t length = 0;
  const std::uint8_t* data = nullptr;
};

struct SignatureRequest {
  std::uint8_t command_ordinal = 0;
  std::uint8_t key_index = 0;
  std::vector<SignedRegionView> regions;
  std::vector<std::uint8_t> signature;
};

using SignatureVerifier =
    std::function<bool(const SignatureRequest& request, std::string* error)>;

struct Policy {
  Lifecycle lifecycle = Lifecycle::Open;

  // DCD writes are accepted only when every byte of the write lies in one
  // of these half-open host-approved register windows.
  std::vector<RegisterWindow> allowed_dcd_ranges;

  // Fused OTP SRK_HASH. When have_srk_hash is false, SRK digest checking is
  // skipped only for explicit parser/unit tests that do not model a fuse.
  std::array<std::uint8_t, 32> srk_hash{};
  bool have_srk_hash = false;

  // Zero-based SRK table indices whose fuse revocation bits are set.
  std::vector<std::uint32_t> revoked_srk_indices;

  SignatureVerifier verify_signature;

  bool require_signature_verifier = true;
  bool enforce_complete_coverage = true;
  bool require_dcd = false;
  bool reject_unknown_csf_commands = true;
  std::uint64_t max_image_size = 64ull * 1024ull * 1024ull;
};

struct ParseOptions {
  std::uint64_t ivt_file_offset = 0;
};

struct IvtInfo {
  std::uint64_t file_offset = 0;
  std::uint8_t tag = 0;
  std::uint16_t header_length = 0;
  std::uint8_t version = 0;
  std::uint32_t entry = 0;
  std::uint32_t reserved_1 = 0;
  std::uint32_t dcd = 0;
  std::uint32_t boot_data = 0;
  std::uint32_t self = 0;
  std::uint32_t csf = 0;
  std::uint32_t reserved_2 = 0;
};

struct BootDataInfo {
  std::uint64_t file_offset = 0;
  std::uint32_t start = 0;
  std::uint32_t length = 0;
  std::uint32_t plugin = 0;
};

struct DcdCommandInfo {
  std::uint64_t offset = 0;
  std::uint8_t tag = 0;
  std::uint16_t length = 0;
  std::uint8_t parameter = 0;
};

struct DcdWriteInfo : DcdCommandInfo {
  std::uint8_t width = 0;
  std::uint32_t address = 0;
  std::uint64_t value = 0;
};

struct DcdCheckInfo : DcdCommandInfo {
  std::uint8_t width = 0;
  std::uint32_t address = 0;
  std::uint64_t mask = 0;
  std::uint64_t expected = 0;
  std::uint8_t count = 0;
};

struct DcdInfo {
  std::uint64_t file_offset = 0;
  std::uint32_t physical_address = 0;
  std::uint16_t total_length = 0;
  std::uint8_t version = 0;
  std::vector<DcdCommandInfo> commands;
  std::vector<DcdWriteInfo> writes;
  std::vector<DcdCheckInfo> checks;
};

struct SrkTableInfo {
  std::uint64_t file_offset = 0;
  std::uint32_t physical_address = 0;
  std::uint32_t size = 0;
  std::vector<std::uint8_t> table_bytes;
  std::vector<std::uint32_t> entry_indices;
  std::array<std::uint8_t, 32> sha256{};
};

struct AuthBlockInfo {
  std::uint32_t physical_address = 0;
  std::uint32_t length = 0;
  std::uint64_t file_offset = 0;
};

struct AuthenticateDataInfo {
  std::uint64_t command_offset = 0;
  std::uint8_t version = 0;
  std::uint8_t key_index = 0;
  std::vector<AuthBlockInfo> blocks;
  std::uint64_t signature_offset = 0;
  std::vector<std::uint8_t> signature;
};

struct CsfCommandInfo {
  std::uint64_t offset = 0;
  std::uint8_t tag = 0;
  std::uint16_t length = 0;
  std::uint8_t version = 0;
};

struct CsfInfo {
  std::uint64_t file_offset = 0;
  std::uint32_t physical_address = 0;
  std::uint16_t total_length = 0;
  std::uint8_t version = 0;
  std::vector<CsfCommandInfo> commands;
  std::vector<SrkTableInfo> srk_tables;
  std::vector<AuthenticateDataInfo> authenticate_data;
  std::vector<std::uint64_t> unlock_offsets;
};

struct CoverageSpan {
  std::string label;
  std::uint64_t file_offset = 0;
  std::uint64_t length = 0;
  std::uint64_t physical_address = 0;
};

struct CoverageGap {
  std::uint64_t file_offset = 0;
  std::uint64_t length = 0;
  std::string context;
};

struct CoverageReport {
  std::vector<CoverageSpan> required;
  std::vector<CoverageSpan> authenticated;
  std::vector<CoverageGap> gaps;
  bool complete = false;
};

struct AuditReport {
  bool accepted = false;
  std::vector<Finding> findings;
  IvtInfo ivt;
  BootDataInfo boot_data;
  bool has_boot_data = false;
  DcdInfo dcd;
  bool has_dcd = false;
  CsfInfo csf;
  bool has_csf = false;
  CoverageReport coverage;
  std::array<std::uint8_t, 32> srk_digest{};
  bool srk_digest_present = false;
  bool srk_hash_matches = false;
  bool signature_verified = false;

  bool has_error() const;
  std::vector<Finding> errors() const;
};

std::array<std::uint8_t, 32> sha256(const std::vector<std::uint8_t>& data);
std::array<std::uint8_t, 32> sha256(const std::uint8_t* data,
                                  std::size_t size);

bool constant_time_equal(const std::array<std::uint8_t, 32>& left,
                        const std::array<std::uint8_t, 32>& right);

std::string to_hex(const std::array<std::uint8_t, 32>& digest);

// Runs the complete static admission audit. The image vector must remain
// unchanged and alive for the duration of the call; signature callbacks only
// receive pointers into it during the call.
AuditReport audit_image(const std::vector<std::uint8_t>& image,
                       const Policy& policy,
                       ParseOptions options = {});

// Reads a raw image file and audits it. If the file cannot be opened, the
// returned report contains an IMAGE_READ_FAILED error and accepted == false.
AuditReport audit_file(const std::string& path,
                       const Policy& policy,
                       ParseOptions options = {});

}  // namespace habaudit
