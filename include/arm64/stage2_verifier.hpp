#ifndef ARM64_STAGE2_VERIFIER_HPP
#define ARM64_STAGE2_VERIFIER_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace arm64::stage2 {

enum class Granule : std::uint8_t {
  k4KiB = 4,
  k16KiB = 16,
  k64KiB = 64,
};

enum class Severity : std::uint8_t {
  warning,
  error,
};

enum class DiagnosticCode : std::uint16_t {
  reserved_vtcr_bits,
  invalid_tg0,
  invalid_ps,
  unsupported_ipa_width,
  invalid_sl0,
  sl0_inconsistent,
  initial_table_count_invalid,
  invalid_vttbr_address,
  baddr_misaligned,
  baddr_out_of_range,
  missing_table_page,
  malformed_table_page,
  table_misaligned,
  invalid_table_level,
  reserved_descriptor_bits,
  table_loop,
  block_misaligned,
  missing_access_flag,
  invalid_memattr,
  device_memory_rejected,
  host_shared_writable,
  writable_executable,
  contiguous_unaligned,
  contiguous_incomplete,
  contiguous_attr_mismatch,
  contiguous_pa_mismatch,
  output_out_of_range,
  output_outside_allowed,
  host_frame_overlap,
  cross_tenant_overlap,
  overlapping_ipa,
  vmid_alias,
};

enum class MemoryType : std::uint8_t {
  device,
  normal,
};

const char* to_string(Granule granule) noexcept;
const char* to_string(Severity severity) noexcept;
const char* to_string(DiagnosticCode code) noexcept;
const char* to_string(MemoryType type) noexcept;

struct AddressRange {
  std::uint64_t base = 0;
  std::uint64_t size = 0;

  [[nodiscard]] bool empty() const noexcept;
  [[nodiscard]] bool contains(std::uint64_t address,
                              std::uint64_t length) const noexcept;
  [[nodiscard]] bool overlaps(std::uint64_t address,
                              std::uint64_t length) const noexcept;
};

struct Diagnostic {
  DiagnosticCode code = DiagnosticCode::reserved_vtcr_bits;
  Severity severity = Severity::error;
  std::uint16_t vmid = 0;
  std::uint8_t level = 0;
  std::uint64_t table_pa = 0;
  std::uint64_t ipa = 0;
  std::uint64_t pa = 0;
  std::uint64_t descriptor = 0;
  std::string message;
};

struct Vtcr {
  std::uint64_t raw = 0;
  std::uint8_t t0sz = 0;
  std::uint8_t sl0 = 0;
  std::uint8_t irgn0 = 0;
  std::uint8_t orgn0 = 0;
  std::uint8_t sh0 = 0;
  std::uint8_t ps = 0;
  std::uint8_t vs = 0;
  bool ha = false;
  bool hd = false;
  Granule granule = Granule::k4KiB;
  std::uint8_t physical_address_bits = 0;
  std::uint8_t input_address_bits = 0;
  std::uint8_t initial_level = 0;
  std::uint8_t initial_table_count = 0;
  std::uint8_t granule_shift = 0;
  std::uint8_t index_stride = 0;
  std::uint32_t entries_per_table = 0;
  std::uint64_t initial_table_bytes = 0;
  std::uint64_t baddr_alignment = 0;
  std::uint64_t baddr_mask = 0;
};

struct Vttbr {
  std::uint64_t raw = 0;
  std::uint16_t vmid = 0;
  std::uint64_t baddr = 0;
  bool cnp = false;
};

struct VtcrDecodeResult {
  std::optional<Vtcr> value;
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool ok() const noexcept;
};

struct VttbrDecodeResult {
  std::optional<Vttbr> value;
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool ok() const noexcept;
};

struct AccessPermissions {
  std::uint8_t s2ap = 0;
  bool readable = false;
  bool writable = false;
  bool el0_executable = false;
  bool el1_executable = false;
};

struct Mapping {
  std::uint16_t vmid = 0;
  std::uint64_t ipa = 0;
  std::uint64_t pa = 0;
  std::uint64_t size = 0;
  std::uint8_t level = 0;
  std::uint8_t memattr = 0;
  MemoryType memory_type = MemoryType::normal;
  AccessPermissions access;
  bool contiguous = false;
};

struct ValidationPolicy {
  std::vector<AddressRange> host_reserved;
  std::vector<AddressRange> host_shared;
  std::vector<AddressRange> forbidden_pa;
  std::vector<AddressRange> allowed_pa;
  std::vector<AddressRange> expected_device_pa;
  std::vector<AddressRange> expected_normal_pa;
  bool require_access_flag = true;
  bool enforce_wxorx = true;
  bool enforce_contiguous = true;
  bool enforce_host_shared_read_only = true;
  bool detect_overlapping_mappings = true;
  bool allow_device_memory = true;
};

struct VmImage {
  std::string name;
  std::uint64_t vtcr = 0;
  std::uint64_t vttbr = 0;
  std::vector<AddressRange> owned_pa;
};

struct VerificationReport {
  std::string name;
  std::optional<Vtcr> vtcr;
  std::optional<Vttbr> vttbr;
  std::vector<Mapping> mappings;
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool ok() const noexcept;
  [[nodiscard]] bool has_code(DiagnosticCode code) const noexcept;
};

struct BatchVerificationReport {
  std::map<std::uint16_t, std::vector<Mapping>> mappings_by_vmid;
  std::vector<VerificationReport> reports;
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool ok() const noexcept;
  [[nodiscard]] bool has_code(DiagnosticCode code) const noexcept;
};

class PhysicalPageStore {
 public:
  bool add_page(std::uint64_t pa, const std::uint8_t* data, std::size_t size);
  bool add_page(std::uint64_t pa, const std::vector<std::uint8_t>& bytes);

  [[nodiscard]] const std::vector<std::uint8_t>* find_page(
      std::uint64_t pa) const noexcept;
  [[nodiscard]] std::size_t page_count() const noexcept;
  void clear() noexcept;

 private:
  struct Page {
    std::uint64_t pa = 0;
    std::vector<std::uint8_t> bytes;
  };

  std::vector<Page> pages_;
};

VtcrDecodeResult decode_vtcr(std::uint64_t raw);
VttbrDecodeResult decode_vttbr(std::uint64_t raw, const Vtcr& vtcr);

VerificationReport verify_stage2(const VmImage& image,
                                 const PhysicalPageStore& pages,
                                 const ValidationPolicy& policy = {});

BatchVerificationReport verify_stage2_batch(
    const std::vector<VmImage>& images, const PhysicalPageStore& pages,
    const ValidationPolicy& policy = {});

std::uint64_t read_little_endian_u64(const std::uint8_t* data) noexcept;
void write_little_endian_u64(std::uint8_t* data, std::uint64_t value) noexcept;

}  // namespace arm64::stage2

#endif  // ARM64_STAGE2_VERIFIER_HPP
