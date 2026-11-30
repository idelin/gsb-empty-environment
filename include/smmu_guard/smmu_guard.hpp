#ifndef SMMU_GUARD_SMMU_GUARD_HPP
#define SMMU_GUARD_SMMU_GUARD_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace smmu {

using PhysicalAddress = std::uint64_t;
using StreamId = std::uint32_t;
using SubstreamId = std::uint32_t;
using Vmid = std::uint16_t;
using Asid = std::uint16_t;
using TenantId = std::uint64_t;

inline constexpr std::uint8_t kMaxStreamIdBits = 16;
inline constexpr std::uint8_t kMaxSubstreamIdBits = 20;
inline constexpr std::uint8_t kMaxAsidBits = 16;
inline constexpr std::uint8_t kMaxVmidBits = 16;

enum class ErrorCode : std::uint8_t {
  InvalidStreamTableConfig = 0,
  ReservedBitsSet,
  MisalignedPointer,
  AddressOutOfRange,
  InvalidStreamTableFormat,
  InvalidSplit,
  InvalidLog2Size,
  StreamIdOutOfRange,
  InvalidL1Descriptor,
  SpanOutOfRange,
  InvalidSteConfig,
  BypassForbidden,
  InactiveStreamTableEntry,
  InvalidS1Format,
  InvalidS1CdMax,
  InvalidContextPointer,
  ContextTableOutOfBounds,
  InvalidContextDescriptor,
  ContextDescriptorInvalid,
  Aarch64Required,
  InvalidTranslationGranule,
  InvalidT0Sz,
  InvalidSl0,
  InvalidStage2Root,
  InvalidStage2Descriptor,
  InvalidVmid,
  InvalidAsid,
  VmidConflict,
  AsidConflict,
  EpdMisconfiguration,
  MemoryReadFailed,
  InvalidCommand,
  UnknownCommand,
  CommandFieldOutOfRange,
  MissingInvalidation,
  MissingSync,
  CommandAfterSync,
  InvalidArgument,
};

std::string to_string(ErrorCode code);

struct Diagnostic {
  ErrorCode code = ErrorCode::InvalidArgument;
  std::string message;
  StreamId stream_id = 0;
  SubstreamId substream_id = 0;
  PhysicalAddress address = 0;
};

class ValidationResult {
 public:
  ValidationResult() = default;

  void add(ErrorCode code, std::string message, StreamId stream_id = 0,
           SubstreamId substream_id = 0, PhysicalAddress address = 0);
  bool ok() const noexcept;
  bool contains(ErrorCode code) const noexcept;
  const std::vector<Diagnostic>& diagnostics() const noexcept;
  void merge(const ValidationResult& other);
  std::string summary() const;

 private:
  std::vector<Diagnostic> diagnostics_;
};

template <typename T>
class Result {
 public:
  Result() = default;

  static Result success(T value);
  static Result failure(ValidationResult diagnostics);

  bool ok() const noexcept { return value_.has_value(); }
  const T& value() const noexcept { return *value_; }
  T& value() noexcept { return *value_; }
  const T* operator->() const noexcept { return &*value_; }
  T* operator->() noexcept { return &*value_; }
  const T& operator*() const noexcept { return *value_; }
  T& operator*() noexcept { return *value_; }
  const ValidationResult& diagnostics() const noexcept { return diagnostics_; }

 private:
  std::optional<T> value_;
  ValidationResult diagnostics_;
};

template <typename T>
Result<T> Result<T>::success(T value) {
  Result<T> result;
  result.value_.emplace(std::move(value));
  return result;
}

template <typename T>
Result<T> Result<T>::failure(ValidationResult diagnostics) {
  Result<T> result;
  result.diagnostics_ = std::move(diagnostics);
  return result;
}

struct PlatformProfile {
  std::uint8_t oas_bits = 48;
  std::uint8_t stream_id_bits = kMaxStreamIdBits;
  std::uint8_t substream_id_bits = kMaxSubstreamIdBits;
  std::uint8_t vmid_bits = kMaxVmidBits;
  std::uint8_t asid_bits = kMaxAsidBits;
  std::uint8_t min_input_address_bits = 25;
  std::uint8_t max_input_address_bits = 48;
};

struct ValidationPolicy {
  PlatformProfile platform{};
  bool reject_reserved_bits = true;
  bool require_unique_vmid = true;
  bool require_unique_vmid_per_tenant = true;
  bool forbid_both_epd = true;
  bool require_sync_terminator = true;
  std::uint8_t max_s1cdmax = kMaxSubstreamIdBits;
  std::uint64_t minimum_pointer_alignment = 64;
};

class MemoryReader {
 public:
  virtual ~MemoryReader() = default;
  virtual bool read(PhysicalAddress address, void* destination,
                    std::size_t length) const noexcept = 0;
};

struct MemoryRegion {
  PhysicalAddress base = 0;
  std::size_t size = 0;
  const std::uint8_t* data = nullptr;
};

class MemoryMap final : public MemoryReader {
 public:
  void add_region(PhysicalAddress base, const void* data, std::size_t size);
  bool read(PhysicalAddress address, void* destination,
            std::size_t length) const noexcept override;
  const std::vector<MemoryRegion>& regions() const noexcept;

 private:
  std::vector<MemoryRegion> regions_;
};

enum class StreamTableFormat : std::uint8_t {
  Linear = 0,
  TwoLevel = 1,
};

enum class TranslationGranule : std::uint8_t {
  FourKilobyte = 0,
  SixtyFourKilobyte = 1,
  SixteenKilobyte = 2,
  Reserved = 3,
};

enum class SteConfig : std::uint8_t {
  Abort = 0,
  S1BypassS2Abort = 1,
  S1BypassS2Translate = 2,
  S1TranslateS2Abort = 3,
  Bypass = 4,
  Stage1Only = 5,
  Stage2Only = 6,
  Nested = 7,
};

std::uint64_t encode_stream_table_base_cfg(StreamTableFormat format,
                                           std::uint8_t split,
                                           std::uint8_t log2size,
                                           std::uint64_t reserved_bits = 0);
PhysicalAddress extract_stream_table_base(std::uint64_t strtab_base_register);
TranslationGranule granule_from_field(std::uint8_t tg);
SteConfig ste_config_from_field(std::uint8_t config);

struct StreamTableLayout {
  PhysicalAddress base = 0;
  StreamTableFormat format = StreamTableFormat::Linear;
  std::uint8_t split = 0;
  std::uint8_t log2size = 0;
  std::uint8_t oas_bits = 0;
  std::uint8_t stream_id_bits = 0;
  std::uint64_t table_bytes = 0;
  std::uint64_t l1_entries = 0;
  std::uint64_t leaf_entries = 0;
  std::uint64_t capacity_stream_ids = 0;
};

Result<StreamTableLayout> decode_stream_table(PhysicalAddress base,
                                              std::uint64_t base_cfg,
                                              const ValidationPolicy& policy = {});

class StreamTableEntry {
 public:
  StreamTableEntry() = default;
  explicit StreamTableEntry(std::array<std::uint64_t, 8> words);

  static StreamTableEntry from_bytes(const std::uint8_t* bytes);
  std::array<std::uint8_t, 64> to_bytes() const;

  const std::array<std::uint64_t, 8>& words() const noexcept;
  std::uint64_t word(std::size_t index) const;
  bool valid() const noexcept;
  std::uint8_t config_field() const noexcept;
  SteConfig config() const noexcept;
  bool has_stage1() const noexcept;
  bool has_stage2() const noexcept;

  std::uint8_t s1_format() const noexcept;
  std::uint8_t s1_cd_max() const noexcept;
  PhysicalAddress s1_context_pointer() const noexcept;

  Vmid s2_vmid() const noexcept;
  std::uint8_t s2_t0sz() const noexcept;
  std::uint8_t s2_sl0() const noexcept;
  std::uint8_t s2_tg() const noexcept;
  bool s2_aa64() const noexcept;
  PhysicalAddress s2_ttb() const noexcept;
  std::uint64_t reserved_bits() const noexcept;

 private:
  std::array<std::uint64_t, 8> words_{};
};

class StreamTableEntryBuilder {
 public:
  StreamTableEntryBuilder& valid(bool value = true);
  StreamTableEntryBuilder& config(std::uint8_t value);
  StreamTableEntryBuilder& config(SteConfig value);
  StreamTableEntryBuilder& s1_format(std::uint8_t value);
  StreamTableEntryBuilder& s1_cd_max(std::uint8_t value);
  StreamTableEntryBuilder& s1_context_pointer(PhysicalAddress value);
  StreamTableEntryBuilder& s2_vmid(Vmid value);
  StreamTableEntryBuilder& s2_t0sz(std::uint8_t value);
  StreamTableEntryBuilder& s2_sl0(std::uint8_t value);
  StreamTableEntryBuilder& s2_tg(std::uint8_t value);
  StreamTableEntryBuilder& s2_aa64(bool value = true);
  StreamTableEntryBuilder& s2_ttb(PhysicalAddress value);
  StreamTableEntryBuilder& clear();
  StreamTableEntryBuilder& raw_word(std::size_t index, std::uint64_t value);
  StreamTableEntry build() const;

 private:
  std::array<std::uint64_t, 8> words_{};
};

class L1StreamTableDescriptor {
 public:
  L1StreamTableDescriptor() = default;
  explicit L1StreamTableDescriptor(std::uint64_t raw);

  static L1StreamTableDescriptor from_raw(std::uint64_t raw);
  static std::uint64_t encode(std::uint32_t span, PhysicalAddress l2_table,
                              std::uint64_t reserved_bits = 0);
  std::uint64_t raw() const noexcept;
  std::uint32_t span() const noexcept;
  PhysicalAddress l2_table() const noexcept;
  std::uint64_t reserved_bits() const noexcept;

 private:
  std::uint64_t raw_ = 0;
};

class CdL1Descriptor {
 public:
  CdL1Descriptor() = default;
  explicit CdL1Descriptor(std::uint64_t raw);

  static CdL1Descriptor from_raw(std::uint64_t raw);
  static std::uint64_t encode(bool valid, PhysicalAddress l2_table,
                              std::uint64_t reserved_bits = 0);
  std::uint64_t raw() const noexcept;
  bool valid() const noexcept;
  PhysicalAddress l2_table() const noexcept;
  std::uint64_t reserved_bits() const noexcept;

 private:
  std::uint64_t raw_ = 0;
};

class ContextDescriptor {
 public:
  ContextDescriptor() = default;
  explicit ContextDescriptor(std::array<std::uint64_t, 8> words);

  static ContextDescriptor from_bytes(const std::uint8_t* bytes);
  std::array<std::uint8_t, 64> to_bytes() const;

  const std::array<std::uint64_t, 8>& words() const noexcept;
  std::uint64_t word(std::size_t index) const;
  bool valid() const noexcept;
  std::uint8_t t0sz() const noexcept;
  std::uint8_t tg0() const noexcept;
  bool epd0() const noexcept;
  std::uint8_t t1sz() const noexcept;
  std::uint8_t tg1() const noexcept;
  bool epd1() const noexcept;
  bool aa64() const noexcept;
  Asid asid() const noexcept;
  PhysicalAddress ttb0() const noexcept;
  PhysicalAddress ttb1() const noexcept;
  std::uint64_t mair() const noexcept;
  std::uint64_t reserved_bits() const noexcept;

 private:
  std::array<std::uint64_t, 8> words_{};
};

class ContextDescriptorBuilder {
 public:
  ContextDescriptorBuilder& valid(bool value = true);
  ContextDescriptorBuilder& t0sz(std::uint8_t value);
  ContextDescriptorBuilder& tg0(std::uint8_t value);
  ContextDescriptorBuilder& epd0(bool value);
  ContextDescriptorBuilder& t1sz(std::uint8_t value);
  ContextDescriptorBuilder& tg1(std::uint8_t value);
  ContextDescriptorBuilder& epd1(bool value);
  ContextDescriptorBuilder& aa64(bool value = true);
  ContextDescriptorBuilder& asid(Asid value);
  ContextDescriptorBuilder& ttb0(PhysicalAddress value);
  ContextDescriptorBuilder& ttb1(PhysicalAddress value);
  ContextDescriptorBuilder& mair(std::uint64_t value);
  ContextDescriptorBuilder& raw_word(std::size_t index, std::uint64_t value);
  ContextDescriptor build() const;

 private:
  std::array<std::uint64_t, 8> words_{};
};

Result<StreamTableEntry> read_stream_table_entry(
    const StreamTableLayout& layout, const MemoryReader& memory,
    StreamId stream_id, const ValidationPolicy& policy = {});

ValidationResult validate_stream_table_entry(const StreamTableEntry& ste,
                                             StreamId stream_id,
                                             const ValidationPolicy& policy = {});

Result<ContextDescriptor> read_context_descriptor(
    const StreamTableEntry& ste, const MemoryReader& memory,
    SubstreamId substream_id, const ValidationPolicy& policy = {});

ValidationResult validate_context_descriptor(
    const ContextDescriptor& cd, const ValidationPolicy& policy = {});

enum class CmdOpcode : std::uint8_t {
  CfgiSte = 0x03,
  CfgiAll = 0x04,
  CfgiCd = 0x05,
  CfgiCdAll = 0x06,
  TlbiNhAll = 0x10,
  TlbiNhAsid = 0x11,
  TlbiNhVa = 0x12,
  TlbiEl2All = 0x20,
  TlbiEl2Asid = 0x21,
  TlbiS12Vmall = 0x28,
  TlbiS2Ipa = 0x2a,
  TlbiNsNhAll = 0x30,
  Sync = 0x46,
};

std::string to_string(CmdOpcode opcode);

class CommandEntry {
 public:
  CommandEntry() = default;
  explicit CommandEntry(std::array<std::uint64_t, 2> words);

  static Result<CommandEntry> from_bytes(const std::uint8_t* bytes,
                                         const ValidationPolicy& policy = {});
  std::array<std::uint8_t, 16> to_bytes() const;

  std::uint64_t word0() const noexcept;
  std::uint64_t word1() const noexcept;
  std::uint8_t opcode_field() const noexcept;
  CmdOpcode opcode() const noexcept;
  std::uint32_t sid_field() const noexcept;
  SubstreamId ssid_field() const noexcept;
  bool ssv() const noexcept;
  Vmid vmid_field() const noexcept;
  Asid asid_field() const noexcept;
  PhysicalAddress ipa_field() const noexcept;
  bool leaf() const noexcept;
  std::uint32_t range_field() const noexcept;
  std::uint64_t reserved_bits() const noexcept;

 private:
  std::array<std::uint64_t, 2> words_{};
};

struct CommandBuilder {
  static CommandEntry sync(std::uint64_t msi_address = 0);
  static CommandEntry cfgi_ste(StreamId stream_id, bool leaf = true);
  static CommandEntry cfgi_all();
  static CommandEntry cfgi_cd(StreamId stream_id, SubstreamId substream_id);
  static CommandEntry cfgi_cd_all(StreamId stream_id);
  static CommandEntry tlbi_nh_all();
  static CommandEntry tlbi_nh_asid(Vmid vmid, Asid asid);
  static CommandEntry tlbi_el2_all();
  static CommandEntry tlbi_s12_vmall(Vmid vmid);
  static CommandEntry tlbi_s2_ipa(Vmid vmid, PhysicalAddress ipa,
                                  bool leaf = true);
  static CommandEntry tlbi_nsnh_all();
};

ValidationResult validate_command_entry(const CommandEntry& command,
                                        const ValidationPolicy& policy = {});

class CommandSequenceValidator {
 public:
  explicit CommandSequenceValidator(ValidationPolicy policy = {});

  void require_ste_invalidation(StreamId stream_id);
  void require_cd_invalidation(StreamId stream_id, SubstreamId substream_id);
  void require_stage1_invalidation(Vmid vmid, Asid asid);
  void require_stage2_invalidation(Vmid vmid, PhysicalAddress ipa);
  void require_tenant_reclaim(Vmid vmid);
  void require_page_reuse(Vmid vmid, PhysicalAddress ipa, std::uint64_t bytes);

  void note_ste_write(StreamId stream_id);
  void note_substream_ste_write(StreamId stream_id, SubstreamId substream_id);
  void note_cd_write(StreamId stream_id, SubstreamId substream_id);
  void note_ste_write(StreamId stream_id, Vmid vmid, Asid asid,
                      bool invalidate_stage2 = false);
  void note_cd_write(StreamId stream_id, SubstreamId substream_id, Vmid vmid,
                     Asid asid);

  ValidationResult feed(const CommandEntry& command);
  ValidationResult finish();
  void reset();

 private:
  struct PendingSte {
    StreamId stream_id = 0;
  };
  struct PendingCd {
    StreamId stream_id = 0;
    SubstreamId substream_id = 0;
  };
  struct PendingStage1 {
    Vmid vmid = 0;
    Asid asid = 0;
  };
  struct PendingStage2 {
    Vmid vmid = 0;
    PhysicalAddress ipa = 0;
    bool whole_vmid = false;
  };
  struct PendingTenant {
    Vmid vmid = 0;
  };
  struct PendingPage {
    Vmid vmid = 0;
    PhysicalAddress ipa = 0;
    std::uint64_t bytes = 0;
  };

  std::vector<PendingSte> pending_ste_;
  std::vector<PendingCd> pending_cd_;
  std::vector<PendingStage1> pending_stage1_;
  std::vector<PendingStage2> pending_stage2_;
  std::vector<PendingTenant> pending_tenant_;
  std::vector<PendingPage> pending_page_;
  ValidationPolicy policy_;
  ValidationResult errors_;
  std::size_t command_count_ = 0;
  bool last_was_sync_ = false;
};

struct VerifiedStream {
  StreamId stream_id = 0;
  SubstreamId substream_id = 0;
  TenantId tenant = 0;
  StreamTableEntry ste;
  std::optional<ContextDescriptor> cd;
  std::optional<Vmid> vmid;
  std::optional<Asid> asid;
};

class IsolationAuditor {
 public:
  explicit IsolationAuditor(ValidationPolicy policy = {});

  Result<VerifiedStream> verify(const StreamTableLayout& layout,
                                const MemoryReader& memory,
                                StreamId stream_id, TenantId tenant,
                                SubstreamId substream_id = 0);

  ValidationResult verify_active_range(const StreamTableLayout& layout,
                                       const MemoryReader& memory,
                                       StreamId first_stream_id,
                                       std::uint32_t count,
                                       TenantId tenant,
                                       SubstreamId substream_id = 0);

  void reset();

 private:
  struct VmidBinding {
    TenantId tenant = 0;
    PhysicalAddress s2_ttb = 0;
    std::uint8_t s2_t0sz = 0;
    std::uint8_t s2_sl0 = 0;
    std::uint8_t s2_tg = 0;
  };
  struct AsidBinding {
    TenantId tenant = 0;
    StreamId stream_id = 0;
    SubstreamId substream_id = 0;
    std::uint64_t identity = 0;
  };

  ValidationPolicy policy_;
  std::map<Vmid, VmidBinding> vmid_bindings_;
  std::map<TenantId, Vmid> tenant_vmids_;
  std::map<std::uint64_t, AsidBinding> asid_bindings_;
};

}  // namespace smmu

#endif  // SMMU_GUARD_SMMU_GUARD_HPP
