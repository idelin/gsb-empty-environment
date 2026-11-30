#include "smmu_guard/smmu_guard.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <sstream>

namespace smmu {
namespace {

constexpr std::uint64_t kBits0To7 = 0x00000000000000FFULL;
constexpr std::uint64_t kBits4To51 = 0x000FFFFFFFFFFFFFF0ULL;
constexpr std::uint64_t kBits6To51 = 0x000FFFFFFFFFFFFC0ULL;
constexpr std::uint64_t kBits6To55 = 0x00FFFFFFFFFFFFC0ULL;
constexpr std::uint64_t kBits12To51 = 0x000FFFFFFFFFFFF000ULL;
constexpr std::uint64_t kBits16To31 = 0x00000000FFFF0000ULL;
constexpr std::uint64_t kBits32To47 = 0x0000FFFF00000000ULL;
constexpr std::uint64_t kBits32To63 = 0xFFFFFFFF00000000ULL;
constexpr std::uint64_t kBits48To63 = 0xFFFF000000000000ULL;
constexpr std::uint64_t kBits52To63 = 0xFFF0000000000000ULL;
constexpr std::uint64_t kBits56To58 = 0x0700000000000000ULL;
constexpr std::uint64_t kBits59To63 = 0xF800000000000000ULL;

constexpr std::uint64_t kCdValidMask = 1ULL << 31U;
constexpr std::uint64_t kCdAa64Mask = 1ULL << 41U;
constexpr std::uint64_t kCdEpd0Mask = 1ULL << 14U;
constexpr std::uint64_t kCdEpd1Mask = 1ULL << 30U;

constexpr std::uint64_t kSteValidMask = 1ULL << 0U;
constexpr std::uint64_t kSteConfigMask = 0x7ULL << 1U;
constexpr std::uint64_t kSteS1FmtMask = 0x3ULL << 4U;
constexpr std::uint64_t kSteS1CdMaxMask = 0x1FULL << 59U;
constexpr std::uint64_t kSteS2VmidMask = 0xFFFFULL;
constexpr std::uint64_t kSteS2T0SzMask = 0x3FULL << 32U;
constexpr std::uint64_t kSteS2Sl0Mask = 0x3ULL << 38U;
constexpr std::uint64_t kSteS2TgMask = 0x3ULL << 46U;
constexpr std::uint64_t kSteS2Aa64Mask = 1ULL << 51U;
constexpr std::uint64_t kSteS2TtbMask = kBits4To51;
constexpr std::uint64_t kSteQ2ReservedMask = kBits16To31 | kBits59To63;
constexpr std::uint64_t kSteQ3ReservedMask = 0xFULL | kBits52To63;

constexpr std::uint64_t kL1SpanMask = 0x1FULL;
constexpr std::uint64_t kL1ReservedMask = kBits52To63 | (1ULL << 5U);
constexpr std::uint64_t kCdL1ReservedMask = kBits52To63 | (0x7FFULL << 1U);
constexpr std::uint64_t kCdTtbReservedMask = kBits52To63 | 0xCULL;

constexpr std::uint64_t kCommandW0AllowedCfgi =
    kBits0To7 | (1ULL << 11U) | (0xFFFFFULL << 12U) | kBits32To63;
constexpr std::uint64_t kCommandW0AllowedTlbiAsid =
    kBits0To7 | kBits32To47 | kBits48To63;
constexpr std::uint64_t kCommandW0AllowedTlbiS2 = kBits0To7 | kBits32To47;
constexpr std::uint64_t kCommandW0AllowedOpcodeOnly = kBits0To7;

constexpr std::uint64_t kPageSize = 4096ULL;

std::uint64_t load_le64(const std::uint8_t* bytes) {
  std::uint64_t value = 0;
  for (unsigned index = 0; index < 8U; ++index) {
    const std::uint64_t byte =
        static_cast<std::uint64_t>(bytes[index]) << (8U * index);
    value |= byte;
  }
  return value;
}

void store_le64(std::uint8_t* bytes, std::uint64_t value) {
  for (unsigned index = 0; index < 8U; ++index) {
    bytes[index] = static_cast<std::uint8_t>((value >> (8U * index)) & 0xFFULL);
  }
}

std::uint64_t address_limit(std::uint8_t bits) {
  if (bits >= 64U) {
    return std::numeric_limits<std::uint64_t>::max();
  }
  return (1ULL << bits) - 1ULL;
}

bool range_in_oas(PhysicalAddress address, std::uint64_t size,
                  std::uint8_t oas_bits) {
  const std::uint64_t limit = address_limit(oas_bits);
  if (address > limit) {
    return false;
  }
  return size <= (limit - address);
}

bool add_checked(PhysicalAddress base, std::uint64_t offset,
                 PhysicalAddress* result) {
  if (offset > std::numeric_limits<std::uint64_t>::max() - base) {
    return false;
  }
  *result = base + offset;
  return true;
}

std::uint64_t field_bits(std::uint64_t value, unsigned shift,
                         std::uint64_t mask) {
  return (value >> shift) & mask;
}

constexpr std::uint64_t kSteContextPointerMask = kBits6To55;

std::uint64_t cd_identity(const ContextDescriptor& cd) {
  const std::array<std::uint64_t, 8>& words = cd.words();
  std::uint64_t hash = 1469598103934665603ULL;
  for (std::size_t index = 0; index < 4U; ++index) {
    hash ^= words[index];
    hash *= 1099511628211ULL;
  }
  return hash;
}

template <typename T, typename Predicate>
void erase_if(std::vector<T>& items, Predicate predicate) {
  items.erase(std::remove_if(items.begin(), items.end(), predicate),
              items.end());
}

}  // namespace

std::string to_string(ErrorCode code) {
  switch (code) {
    case ErrorCode::InvalidStreamTableConfig:
      return "invalid stream table configuration";
    case ErrorCode::ReservedBitsSet:
      return "reserved bits are non-zero";
    case ErrorCode::MisalignedPointer:
      return "pointer is not aligned";
    case ErrorCode::AddressOutOfRange:
      return "address is outside the OAS";
    case ErrorCode::InvalidStreamTableFormat:
      return "invalid stream table format";
    case ErrorCode::InvalidSplit:
      return "invalid stream table split";
    case ErrorCode::InvalidLog2Size:
      return "invalid LOG2SIZE";
    case ErrorCode::StreamIdOutOfRange:
      return "StreamID is outside the stream table";
    case ErrorCode::InvalidL1Descriptor:
      return "invalid L1 stream table descriptor";
    case ErrorCode::SpanOutOfRange:
      return "invalid or out-of-range L1STD Span";
    case ErrorCode::InvalidSteConfig:
      return "unsupported STE.Config";
    case ErrorCode::BypassForbidden:
      return "STE.Config bypass is forbidden";
    case ErrorCode::InactiveStreamTableEntry:
      return "active StreamID resolves to an STE with V == 0";
    case ErrorCode::InvalidS1Format:
      return "invalid Stage-1 CD table format";
    case ErrorCode::InvalidS1CdMax:
      return "invalid S1CDMax";
    case ErrorCode::InvalidContextPointer:
      return "invalid S1ContextPtr";
    case ErrorCode::ContextTableOutOfBounds:
      return "context descriptor lookup is out of bounds";
    case ErrorCode::InvalidContextDescriptor:
      return "context descriptor is malformed";
    case ErrorCode::ContextDescriptorInvalid:
      return "context descriptor V bit is zero";
    case ErrorCode::Aarch64Required:
      return "AArch64 translation is required";
    case ErrorCode::InvalidTranslationGranule:
      return "invalid translation granule";
    case ErrorCode::InvalidT0Sz:
      return "invalid T0SZ";
    case ErrorCode::InvalidSl0:
      return "invalid SL0";
    case ErrorCode::InvalidStage2Root:
      return "invalid Stage-2 root table pointer";
    case ErrorCode::InvalidStage2Descriptor:
      return "invalid Stage-2 descriptor";
    case ErrorCode::InvalidVmid:
      return "invalid VMID";
    case ErrorCode::InvalidAsid:
      return "invalid ASID";
    case ErrorCode::VmidConflict:
      return "VMID ownership or configuration conflict";
    case ErrorCode::AsidConflict:
      return "ASID alias conflict";
    case ErrorCode::EpdMisconfiguration:
      return "EPD0/EPD1 misconfiguration";
    case ErrorCode::MemoryReadFailed:
      return "physical memory read failed";
    case ErrorCode::InvalidCommand:
      return "invalid command queue entry";
    case ErrorCode::UnknownCommand:
      return "unknown command queue opcode";
    case ErrorCode::CommandFieldOutOfRange:
      return "command field is out of range";
    case ErrorCode::MissingInvalidation:
      return "missing covering invalidation";
    case ErrorCode::MissingSync:
      return "missing terminating CMD_SYNC";
    case ErrorCode::CommandAfterSync:
      return "command issued after CMD_SYNC";
    case ErrorCode::InvalidArgument:
      return "invalid argument";
  }
  return "unknown error";
}

void ValidationResult::add(ErrorCode code, std::string message,
                           StreamId stream_id, SubstreamId substream_id,
                           PhysicalAddress address) {
  Diagnostic diagnostic;
  diagnostic.code = code;
  diagnostic.message = std::move(message);
  diagnostic.stream_id = stream_id;
  diagnostic.substream_id = substream_id;
  diagnostic.address = address;
  diagnostics_.push_back(std::move(diagnostic));
}

bool ValidationResult::ok() const noexcept { return diagnostics_.empty(); }

bool ValidationResult::contains(ErrorCode code) const noexcept {
  return std::any_of(diagnostics_.begin(), diagnostics_.end(),
                     [code](const Diagnostic& diagnostic) {
                       return diagnostic.code == code;
                     });
}

const std::vector<Diagnostic>& ValidationResult::diagnostics() const noexcept {
  return diagnostics_;
}

void ValidationResult::merge(const ValidationResult& other) {
  diagnostics_.insert(diagnostics_.end(), other.diagnostics_.begin(),
                      other.diagnostics_.end());
}

std::string ValidationResult::summary() const {
  std::ostringstream stream;
  for (std::size_t index = 0; index < diagnostics_.size(); ++index) {
    if (index != 0U) {
      stream << "; ";
    }
    stream << to_string(diagnostics_[index].code) << ": "
           << diagnostics_[index].message;
  }
  return stream.str();
}

void MemoryMap::add_region(PhysicalAddress base, const void* data,
                           std::size_t size) {
  if (data == nullptr || size == 0U) {
    return;
  }
  if (static_cast<std::uint64_t>(size) >
      std::numeric_limits<std::uint64_t>::max() - base) {
    return;
  }
  MemoryRegion region;
  region.base = base;
  region.size = size;
  region.data = static_cast<const std::uint8_t*>(data);
  regions_.push_back(region);
}

bool MemoryMap::read(PhysicalAddress address, void* destination,
                     std::size_t length) const noexcept {
  if (length == 0U) {
    return true;
  }
  if (destination == nullptr) {
    return false;
  }
  if (static_cast<std::uint64_t>(length) >
      std::numeric_limits<std::uint64_t>::max() - address) {
    return false;
  }

  std::uint8_t* output = static_cast<std::uint8_t*>(destination);
  std::size_t copied = 0;
  while (copied < length) {
    const PhysicalAddress current =
        address + static_cast<std::uint64_t>(copied);
    const auto region = std::find_if(
        regions_.begin(), regions_.end(),
        [current](const MemoryRegion& candidate) {
          if (static_cast<std::uint64_t>(candidate.size) >
              std::numeric_limits<std::uint64_t>::max() - candidate.base) {
            return false;
          }
          const std::uint64_t end =
              candidate.base + static_cast<std::uint64_t>(candidate.size);
          return current >= candidate.base && current < end;
        });
    if (region == regions_.end()) {
      return false;
    }
    const std::uint64_t offset = current - region->base;
    const std::uint64_t remaining =
        static_cast<std::uint64_t>(region->size) - offset;
    const std::uint64_t needed =
        static_cast<std::uint64_t>(length - copied);
    const std::uint64_t chunk = std::min(remaining, needed);
    std::memcpy(output + copied, region->data + static_cast<std::size_t>(offset),
                static_cast<std::size_t>(chunk));
    copied += static_cast<std::size_t>(chunk);
  }
  return true;
}

const std::vector<MemoryRegion>& MemoryMap::regions() const noexcept {
  return regions_;
}

std::uint64_t encode_stream_table_base_cfg(StreamTableFormat format,
                                           std::uint8_t split,
                                           std::uint8_t log2size,
                                           std::uint64_t reserved_bits) {
  std::uint64_t cfg = static_cast<std::uint64_t>(log2size) & 0x3FULL;
  cfg |= (static_cast<std::uint64_t>(split) & 0x1FULL) << 6U;
  cfg |= (static_cast<std::uint64_t>(format) & 0x3ULL) << 16U;
  cfg |= reserved_bits;
  return cfg;
}

PhysicalAddress extract_stream_table_base(std::uint64_t strtab_base_register) {
  return strtab_base_register & kBits6To51;
}

TranslationGranule granule_from_field(std::uint8_t tg) {
  switch (tg) {
    case 0U:
      return TranslationGranule::FourKilobyte;
    case 1U:
      return TranslationGranule::SixtyFourKilobyte;
    case 2U:
      return TranslationGranule::SixteenKilobyte;
    default:
      return TranslationGranule::Reserved;
  }
}

SteConfig ste_config_from_field(std::uint8_t config) {
  switch (config & 0x7U) {
    case 0U:
      return SteConfig::Abort;
    case 1U:
      return SteConfig::S1BypassS2Abort;
    case 2U:
      return SteConfig::S1BypassS2Translate;
    case 3U:
      return SteConfig::S1TranslateS2Abort;
    case 4U:
      return SteConfig::Bypass;
    case 5U:
      return SteConfig::Stage1Only;
    case 6U:
      return SteConfig::Stage2Only;
    default:
      return SteConfig::Nested;
  }
}

Result<StreamTableLayout> decode_stream_table(
    PhysicalAddress base, std::uint64_t base_cfg,
    const ValidationPolicy& policy) {
  ValidationResult diagnostics;

  const std::uint8_t log2size =
      static_cast<std::uint8_t>(base_cfg & 0x3FULL);
  const std::uint8_t split =
      static_cast<std::uint8_t>((base_cfg >> 6U) & 0x1FULL);
  const std::uint8_t format_field =
      static_cast<std::uint8_t>((base_cfg >> 16U) & 0x3ULL);

  const std::uint64_t allowed_cfg_bits = 0x00000000000307FFULL;
  if (policy.reject_reserved_bits && (base_cfg & ~allowed_cfg_bits) != 0U) {
    diagnostics.add(ErrorCode::ReservedBitsSet,
                    "SMMU_STRTAB_BASE_CFG has non-zero reserved bits",
                    0U, 0U, base_cfg);
  }

  if ((base & 0x3FULL) != 0U) {
    diagnostics.add(ErrorCode::MisalignedPointer,
                    "stream table base is not 64-byte aligned", 0U, 0U, base);
  }

  StreamTableFormat format = StreamTableFormat::Linear;
  if (format_field == 0U) {
    format = StreamTableFormat::Linear;
  } else if (format_field == 1U) {
    format = StreamTableFormat::TwoLevel;
  } else {
    diagnostics.add(ErrorCode::InvalidStreamTableFormat,
                    "STRTAB_BASE_CFG.FMT must be linear or 2-level", 0U, 0U,
                    base_cfg);
  }

  if (format == StreamTableFormat::TwoLevel &&
      split != 6U && split != 8U && split != 10U) {
    diagnostics.add(ErrorCode::InvalidSplit,
                    "SPLIT must be 6, 8, or 10", 0U, 0U,
                    static_cast<std::uint64_t>(split));
  }

  if (policy.platform.stream_id_bits > 32U) {
    diagnostics.add(ErrorCode::InvalidArgument,
                    "StreamID width must not exceed 32 bits");
  }

  const std::uint8_t max_sid_bits =
      std::min<std::uint8_t>(policy.platform.stream_id_bits, 32U);
  if (log2size < 6U || log2size > max_sid_bits) {
    diagnostics.add(ErrorCode::InvalidLog2Size,
                    "LOG2SIZE must be between 6 and the platform StreamID width",
                    0U, 0U, static_cast<std::uint64_t>(log2size));
  }

  if (format == StreamTableFormat::TwoLevel && log2size < split) {
    diagnostics.add(ErrorCode::InvalidLog2Size,
                    "2-level LOG2SIZE must be at least SPLIT", 0U, 0U,
                    static_cast<std::uint64_t>(log2size));
  }

  if (!diagnostics.ok()) {
    return Result<StreamTableLayout>::failure(std::move(diagnostics));
  }

  StreamTableLayout layout;
  layout.base = base;
  layout.format = format;
  layout.split = split & 0x1FU;
  layout.log2size = log2size & 0x3FU;
  layout.oas_bits = policy.platform.oas_bits;
  layout.stream_id_bits = max_sid_bits;

  if (format == StreamTableFormat::Linear) {
    layout.capacity_stream_ids = 1ULL << layout.log2size;
    layout.l1_entries = 0U;
    layout.leaf_entries = 0U;
    layout.table_bytes = layout.capacity_stream_ids * 64ULL;
  } else {
    const std::uint8_t l1_bits = static_cast<std::uint8_t>(
        static_cast<unsigned>(layout.log2size) -
        static_cast<unsigned>(layout.split));
    layout.capacity_stream_ids = 1ULL << layout.log2size;
    layout.l1_entries = 1ULL << l1_bits;
    layout.leaf_entries = 1ULL << layout.split;
    layout.table_bytes = layout.l1_entries * 8ULL;
  }

  if (!range_in_oas(layout.base, layout.table_bytes,
                    policy.platform.oas_bits)) {
    diagnostics.add(ErrorCode::AddressOutOfRange,
                    "stream table does not fit inside the OAS", 0U, 0U,
                    layout.base);
  }

  if (!diagnostics.ok()) {
    return Result<StreamTableLayout>::failure(std::move(diagnostics));
  }
  return Result<StreamTableLayout>::success(layout);
}

StreamTableEntry::StreamTableEntry(std::array<std::uint64_t, 8> words)
    : words_(words) {}

StreamTableEntry StreamTableEntry::from_bytes(const std::uint8_t* bytes) {
  std::array<std::uint64_t, 8> words{};
  for (std::size_t index = 0; index < words.size(); ++index) {
    words[index] = load_le64(bytes + (index * 8U));
  }
  return StreamTableEntry(words);
}

std::array<std::uint8_t, 64> StreamTableEntry::to_bytes() const {
  std::array<std::uint8_t, 64> bytes{};
  for (std::size_t index = 0; index < words_.size(); ++index) {
    store_le64(bytes.data() + (index * 8U), words_[index]);
  }
  return bytes;
}

const std::array<std::uint64_t, 8>& StreamTableEntry::words() const noexcept {
  return words_;
}

std::uint64_t StreamTableEntry::word(std::size_t index) const {
  return words_.at(index);
}

bool StreamTableEntry::valid() const noexcept {
  return (words_[0] & kSteValidMask) != 0U;
}

std::uint8_t StreamTableEntry::config_field() const noexcept {
  return static_cast<std::uint8_t>(field_bits(words_[0], 1U, 0x7ULL));
}

SteConfig StreamTableEntry::config() const noexcept {
  return ste_config_from_field(config_field());
}

bool StreamTableEntry::has_stage1() const noexcept {
  return config() == SteConfig::Stage1Only || config() == SteConfig::Nested;
}

bool StreamTableEntry::has_stage2() const noexcept {
  return config() == SteConfig::Stage2Only || config() == SteConfig::Nested;
}

std::uint8_t StreamTableEntry::s1_format() const noexcept {
  return static_cast<std::uint8_t>(field_bits(words_[0], 4U, 0x3ULL));
}

std::uint8_t StreamTableEntry::s1_cd_max() const noexcept {
  return static_cast<std::uint8_t>(field_bits(words_[0], 59U, 0x1FULL));
}

PhysicalAddress StreamTableEntry::s1_context_pointer() const noexcept {
  return words_[0] & kSteContextPointerMask;
}

Vmid StreamTableEntry::s2_vmid() const noexcept {
  return static_cast<Vmid>(words_[2] & kSteS2VmidMask);
}

std::uint8_t StreamTableEntry::s2_t0sz() const noexcept {
  return static_cast<std::uint8_t>(field_bits(words_[2], 32U, 0x3FULL));
}

std::uint8_t StreamTableEntry::s2_sl0() const noexcept {
  return static_cast<std::uint8_t>(field_bits(words_[2], 38U, 0x3ULL));
}

std::uint8_t StreamTableEntry::s2_tg() const noexcept {
  return static_cast<std::uint8_t>(field_bits(words_[2], 46U, 0x3ULL));
}

bool StreamTableEntry::s2_aa64() const noexcept {
  return (words_[2] & kSteS2Aa64Mask) != 0U;
}

PhysicalAddress StreamTableEntry::s2_ttb() const noexcept {
  return words_[3] & kSteS2TtbMask;
}

std::uint64_t StreamTableEntry::reserved_bits() const noexcept {
  const std::uint64_t q0_reserved = words_[0] & kBits56To58;
  const std::uint64_t q1_reserved = words_[1] & kBits32To63;
  const std::uint64_t q2_reserved = words_[2] & kSteQ2ReservedMask;
  const std::uint64_t q3_reserved = words_[3] & kSteQ3ReservedMask;
  return q0_reserved | q1_reserved | q2_reserved | q3_reserved | words_[4] |
         words_[5] | words_[6] | words_[7];
}

StreamTableEntryBuilder& StreamTableEntryBuilder::valid(bool value) {
  if (value) {
    words_[0] |= kSteValidMask;
  } else {
    words_[0] &= ~kSteValidMask;
  }
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::config(
    std::uint8_t value) {
  words_[0] = (words_[0] & ~kSteConfigMask) |
              ((static_cast<std::uint64_t>(value) << 1U) & kSteConfigMask);
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::config(SteConfig value) {
  return config(static_cast<std::uint8_t>(value));
}

StreamTableEntryBuilder& StreamTableEntryBuilder::s1_format(
    std::uint8_t value) {
  words_[0] = (words_[0] & ~kSteS1FmtMask) |
              ((static_cast<std::uint64_t>(value) << 4U) & kSteS1FmtMask);
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::s1_cd_max(
    std::uint8_t value) {
  words_[0] = (words_[0] & ~kSteS1CdMaxMask) |
              ((static_cast<std::uint64_t>(value) << 59U) & kSteS1CdMaxMask);
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::s1_context_pointer(
    PhysicalAddress value) {
  words_[0] = (words_[0] & ~kSteContextPointerMask) |
              (value & kSteContextPointerMask);
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::s2_vmid(Vmid value) {
  words_[2] = (words_[2] & ~kSteS2VmidMask) |
              (static_cast<std::uint64_t>(value) & kSteS2VmidMask);
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::s2_t0sz(
    std::uint8_t value) {
  words_[2] = (words_[2] & ~kSteS2T0SzMask) |
              ((static_cast<std::uint64_t>(value) << 32U) & kSteS2T0SzMask);
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::s2_sl0(
    std::uint8_t value) {
  words_[2] = (words_[2] & ~kSteS2Sl0Mask) |
              ((static_cast<std::uint64_t>(value) << 38U) & kSteS2Sl0Mask);
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::s2_tg(
    std::uint8_t value) {
  words_[2] = (words_[2] & ~kSteS2TgMask) |
              ((static_cast<std::uint64_t>(value) << 46U) & kSteS2TgMask);
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::s2_aa64(bool value) {
  if (value) {
    words_[2] |= kSteS2Aa64Mask;
  } else {
    words_[2] &= ~kSteS2Aa64Mask;
  }
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::s2_ttb(
    PhysicalAddress value) {
  words_[3] = (words_[3] & ~kSteS2TtbMask) | (value & kSteS2TtbMask);
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::clear() {
  words_.fill(0U);
  return *this;
}

StreamTableEntryBuilder& StreamTableEntryBuilder::raw_word(
    std::size_t index, std::uint64_t value) {
  if (index < words_.size()) {
    words_[index] = value;
  }
  return *this;
}

StreamTableEntry StreamTableEntryBuilder::build() const {
  return StreamTableEntry(words_);
}

L1StreamTableDescriptor::L1StreamTableDescriptor(std::uint64_t raw)
    : raw_(raw) {}

L1StreamTableDescriptor L1StreamTableDescriptor::from_raw(
    std::uint64_t raw) {
  return L1StreamTableDescriptor(raw);
}

std::uint64_t L1StreamTableDescriptor::encode(std::uint32_t span,
                                              PhysicalAddress l2_table,
                                              std::uint64_t reserved_bits) {
  return (static_cast<std::uint64_t>(span) & kL1SpanMask) |
         (l2_table & kBits6To51) | reserved_bits;
}

std::uint64_t L1StreamTableDescriptor::raw() const noexcept { return raw_; }

std::uint32_t L1StreamTableDescriptor::span() const noexcept {
  return static_cast<std::uint32_t>(raw_ & kL1SpanMask);
}

PhysicalAddress L1StreamTableDescriptor::l2_table() const noexcept {
  return raw_ & kBits6To51;
}

std::uint64_t L1StreamTableDescriptor::reserved_bits() const noexcept {
  return raw_ & kL1ReservedMask;
}

CdL1Descriptor::CdL1Descriptor(std::uint64_t raw) : raw_(raw) {}

CdL1Descriptor CdL1Descriptor::from_raw(std::uint64_t raw) {
  return CdL1Descriptor(raw);
}

std::uint64_t CdL1Descriptor::encode(bool valid, PhysicalAddress l2_table,
                                     std::uint64_t reserved_bits) {
  std::uint64_t raw = l2_table & kBits12To51;
  if (valid) {
    raw |= 1ULL;
  }
  return raw | reserved_bits;
}

std::uint64_t CdL1Descriptor::raw() const noexcept { return raw_; }

bool CdL1Descriptor::valid() const noexcept { return (raw_ & 1ULL) != 0U; }

PhysicalAddress CdL1Descriptor::l2_table() const noexcept {
  return raw_ & kBits12To51;
}

std::uint64_t CdL1Descriptor::reserved_bits() const noexcept {
  return raw_ & kCdL1ReservedMask;
}

ContextDescriptor::ContextDescriptor(std::array<std::uint64_t, 8> words)
    : words_(words) {}

ContextDescriptor ContextDescriptor::from_bytes(const std::uint8_t* bytes) {
  std::array<std::uint64_t, 8> words{};
  for (std::size_t index = 0; index < words.size(); ++index) {
    words[index] = load_le64(bytes + (index * 8U));
  }
  return ContextDescriptor(words);
}

std::array<std::uint8_t, 64> ContextDescriptor::to_bytes() const {
  std::array<std::uint8_t, 64> bytes{};
  for (std::size_t index = 0; index < words_.size(); ++index) {
    store_le64(bytes.data() + (index * 8U), words_[index]);
  }
  return bytes;
}

const std::array<std::uint64_t, 8>& ContextDescriptor::words() const noexcept {
  return words_;
}

std::uint64_t ContextDescriptor::word(std::size_t index) const {
  return words_.at(index);
}

bool ContextDescriptor::valid() const noexcept {
  return (words_[0] & kCdValidMask) != 0U;
}

std::uint8_t ContextDescriptor::t0sz() const noexcept {
  return static_cast<std::uint8_t>(field_bits(words_[0], 0U, 0x3FULL));
}

std::uint8_t ContextDescriptor::tg0() const noexcept {
  return static_cast<std::uint8_t>(field_bits(words_[0], 6U, 0x3ULL));
}

bool ContextDescriptor::epd0() const noexcept {
  return (words_[0] & kCdEpd0Mask) != 0U;
}

std::uint8_t ContextDescriptor::t1sz() const noexcept {
  return static_cast<std::uint8_t>(field_bits(words_[0], 16U, 0x3FULL));
}

std::uint8_t ContextDescriptor::tg1() const noexcept {
  return static_cast<std::uint8_t>(field_bits(words_[0], 22U, 0x3ULL));
}

bool ContextDescriptor::epd1() const noexcept {
  return (words_[0] & kCdEpd1Mask) != 0U;
}

bool ContextDescriptor::aa64() const noexcept {
  return (words_[0] & kCdAa64Mask) != 0U;
}

Asid ContextDescriptor::asid() const noexcept {
  return static_cast<Asid>(field_bits(words_[0], 48U, 0xFFFFULL));
}

PhysicalAddress ContextDescriptor::ttb0() const noexcept {
  return words_[1] & kBits4To51;
}

PhysicalAddress ContextDescriptor::ttb1() const noexcept {
  return words_[2] & kBits4To51;
}

std::uint64_t ContextDescriptor::mair() const noexcept { return words_[3]; }

std::uint64_t ContextDescriptor::reserved_bits() const noexcept {
  return (words_[1] & kCdTtbReservedMask) |
         (words_[2] & kCdTtbReservedMask) | words_[4] | words_[5] |
         words_[6] | words_[7];
}

ContextDescriptorBuilder& ContextDescriptorBuilder::valid(bool value) {
  if (value) {
    words_[0] |= kCdValidMask;
  } else {
    words_[0] &= ~kCdValidMask;
  }
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::t0sz(std::uint8_t value) {
  words_[0] = (words_[0] & ~0x3FULL) |
              (static_cast<std::uint64_t>(value) & 0x3FULL);
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::tg0(std::uint8_t value) {
  words_[0] = (words_[0] & ~(0x3ULL << 6U)) |
              ((static_cast<std::uint64_t>(value) & 0x3ULL) << 6U);
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::epd0(bool value) {
  if (value) {
    words_[0] |= kCdEpd0Mask;
  } else {
    words_[0] &= ~kCdEpd0Mask;
  }
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::t1sz(std::uint8_t value) {
  words_[0] = (words_[0] & ~(0x3FULL << 16U)) |
              ((static_cast<std::uint64_t>(value) & 0x3FULL) << 16U);
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::tg1(std::uint8_t value) {
  words_[0] = (words_[0] & ~(0x3ULL << 22U)) |
              ((static_cast<std::uint64_t>(value) & 0x3ULL) << 22U);
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::epd1(bool value) {
  if (value) {
    words_[0] |= kCdEpd1Mask;
  } else {
    words_[0] &= ~kCdEpd1Mask;
  }
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::aa64(bool value) {
  if (value) {
    words_[0] |= kCdAa64Mask;
  } else {
    words_[0] &= ~kCdAa64Mask;
  }
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::asid(Asid value) {
  words_[0] = (words_[0] & ~kBits48To63) |
              ((static_cast<std::uint64_t>(value) & 0xFFFFULL) << 48U);
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::ttb0(
    PhysicalAddress value) {
  words_[1] = (words_[1] & ~kBits4To51) | (value & kBits4To51);
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::ttb1(
    PhysicalAddress value) {
  words_[2] = (words_[2] & ~kBits4To51) | (value & kBits4To51);
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::mair(std::uint64_t value) {
  words_[3] = value;
  return *this;
}

ContextDescriptorBuilder& ContextDescriptorBuilder::raw_word(
    std::size_t index, std::uint64_t value) {
  if (index < words_.size()) {
    words_[index] = value;
  }
  return *this;
}

ContextDescriptor ContextDescriptorBuilder::build() const {
  return ContextDescriptor(words_);
}

ValidationResult validate_stream_table_entry(
    const StreamTableEntry& ste, StreamId stream_id,
    const ValidationPolicy& policy) {
  ValidationResult diagnostics;

  if (policy.reject_reserved_bits && ste.reserved_bits() != 0U) {
    diagnostics.add(ErrorCode::ReservedBitsSet,
                    "STE contains non-zero reserved bits", stream_id, 0U,
                    ste.reserved_bits());
  }

  if (!ste.valid()) {
    diagnostics.add(ErrorCode::InactiveStreamTableEntry,
                    "active StreamID selects an STE with V == 0", stream_id);
    return diagnostics;
  }

  const SteConfig config = ste.config();
  switch (config) {
    case SteConfig::Abort:
      return diagnostics;
    case SteConfig::Bypass:
      diagnostics.add(ErrorCode::BypassForbidden,
                      "STE.Config == 0b100 enables full bypass", stream_id);
      return diagnostics;
    case SteConfig::Stage1Only:
    case SteConfig::Stage2Only:
    case SteConfig::Nested:
      break;
    case SteConfig::S1BypassS2Abort:
    case SteConfig::S1BypassS2Translate:
    case SteConfig::S1TranslateS2Abort:
    default:
      diagnostics.add(ErrorCode::InvalidSteConfig,
                      "STE.Config is not one of Abort, S1-only, S2-only, "
                      "or nested",
                      stream_id);
      return diagnostics;
  }

  const std::uint64_t oas_limit = address_limit(policy.platform.oas_bits);
  const std::uint64_t pointer_alignment =
      policy.minimum_pointer_alignment == 0U
          ? 64ULL
          : policy.minimum_pointer_alignment;

  if (ste.has_stage1()) {
    const std::uint8_t format = ste.s1_format();
    if (format != 0U && format != 1U) {
      diagnostics.add(ErrorCode::InvalidS1Format,
                      "STE.S1Fmt must select a linear or 2-level CD table",
                      stream_id);
    }

    const std::uint8_t cdmax = ste.s1_cd_max();
    const std::uint8_t max_cdmax = std::min<std::uint8_t>(
        policy.max_s1cdmax, policy.platform.substream_id_bits);
    if (cdmax > max_cdmax) {
      diagnostics.add(ErrorCode::InvalidS1CdMax,
                      "S1CDMax exceeds the platform SSID width",
                      stream_id, 0U, static_cast<std::uint64_t>(cdmax));
    }

    const PhysicalAddress context_table = ste.s1_context_pointer();
    if (pointer_alignment != 0U &&
        (context_table % pointer_alignment) != 0U) {
      diagnostics.add(ErrorCode::MisalignedPointer,
                      "S1ContextPtr is not 64-byte aligned", stream_id, 0U,
                      context_table);
    }
    if (context_table > oas_limit) {
      diagnostics.add(ErrorCode::AddressOutOfRange,
                      "S1ContextPtr is outside the OAS", stream_id, 0U,
                      context_table);
    }

    if (format == 0U) {
      const std::uint64_t capacity = 1ULL << (cdmax & 0x1FU);
      const std::uint64_t table_bytes = capacity * 64ULL;
      if (!range_in_oas(context_table, table_bytes,
                        policy.platform.oas_bits)) {
        diagnostics.add(ErrorCode::AddressOutOfRange,
                        "linear CD table extends beyond the OAS", stream_id,
                        0U, context_table);
      }
    } else if (format == 1U) {
      const std::uint8_t l1_bits =
          cdmax > 10U ? static_cast<std::uint8_t>(cdmax - 10U) : 0U;
      const std::uint64_t table_bytes = (1ULL << l1_bits) * 8ULL;
      if (!range_in_oas(context_table, table_bytes,
                        policy.platform.oas_bits)) {
        diagnostics.add(ErrorCode::AddressOutOfRange,
                        "2-level CD L1 table extends beyond the OAS",
                        stream_id, 0U, context_table);
      }
    }
  }

  if (ste.has_stage2()) {
    const Vmid vmid = ste.s2_vmid();
    const std::uint8_t vmid_bits = policy.platform.vmid_bits;
    if (vmid_bits < 16U) {
      const std::uint64_t max_vmid = (1ULL << vmid_bits) - 1ULL;
      if (static_cast<std::uint64_t>(vmid) > max_vmid) {
        diagnostics.add(ErrorCode::InvalidVmid,
                        "S2VMID exceeds the platform VMID width", stream_id);
      }
    }

    const TranslationGranule granule = granule_from_field(ste.s2_tg());
    if (granule == TranslationGranule::Reserved) {
      diagnostics.add(ErrorCode::InvalidTranslationGranule,
                      "S2TG selects a reserved translation granule",
                      stream_id);
    }

    const std::uint8_t t0sz = ste.s2_t0sz();
    const unsigned input_bits =
        64U - static_cast<unsigned>(t0sz);
    if (input_bits < static_cast<unsigned>(
                         policy.platform.min_input_address_bits) ||
        input_bits > static_cast<unsigned>(
                         policy.platform.max_input_address_bits)) {
      diagnostics.add(ErrorCode::InvalidT0Sz,
                      "S2T0SZ produces an unsupported input address size",
                      stream_id, 0U, static_cast<std::uint64_t>(t0sz));
    }

    if (ste.s2_sl0() > 2U) {
      diagnostics.add(ErrorCode::InvalidSl0,
                      "S2SL0 value is reserved", stream_id);
    }

    if (!ste.s2_aa64()) {
      diagnostics.add(ErrorCode::Aarch64Required,
                      "STE.S2AA64 must be 1", stream_id);
    }

    const PhysicalAddress s2ttb = ste.s2_ttb();
    if (s2ttb == 0U) {
      diagnostics.add(ErrorCode::InvalidStage2Root,
                      "S2TTB must not be zero for Stage-2 translation",
                      stream_id);
    }
    if ((s2ttb % pointer_alignment) != 0U) {
      diagnostics.add(ErrorCode::MisalignedPointer,
                      "S2TTB is not 64-byte aligned", stream_id, 0U, s2ttb);
    }
    if (s2ttb > oas_limit) {
      diagnostics.add(ErrorCode::AddressOutOfRange,
                      "S2TTB is outside the OAS", stream_id, 0U, s2ttb);
    }
  }

  return diagnostics;
}

Result<StreamTableEntry> read_stream_table_entry(
    const StreamTableLayout& layout, const MemoryReader& memory,
    StreamId stream_id, const ValidationPolicy& policy) {
  ValidationResult diagnostics;
  const std::uint64_t oas_limit = address_limit(layout.oas_bits);

  if (static_cast<std::uint64_t>(stream_id) >=
      layout.capacity_stream_ids) {
    diagnostics.add(ErrorCode::StreamIdOutOfRange,
                    "StreamID is outside the configured stream table",
                    stream_id);
    return Result<StreamTableEntry>::failure(std::move(diagnostics));
  }

  PhysicalAddress ste_address = 0;
  if (layout.format == StreamTableFormat::Linear) {
    const std::uint64_t offset =
        static_cast<std::uint64_t>(stream_id) * 64ULL;
    if (!add_checked(layout.base, offset, &ste_address)) {
      diagnostics.add(ErrorCode::AddressOutOfRange,
                      "linear STE address overflows", stream_id);
      return Result<StreamTableEntry>::failure(std::move(diagnostics));
    }
  } else {
    const std::uint64_t split_mask =
        (1ULL << layout.split) - 1ULL;
    const std::uint64_t l1_index =
        static_cast<std::uint64_t>(stream_id) >> layout.split;
    const std::uint64_t leaf_index =
        static_cast<std::uint64_t>(stream_id) & split_mask;

    PhysicalAddress l1_address = 0;
    if (!add_checked(layout.base, l1_index * 8ULL, &l1_address) ||
        l1_address > oas_limit) {
      diagnostics.add(ErrorCode::AddressOutOfRange,
                      "L1STD address is outside the OAS", stream_id, 0U,
                      l1_address);
      return Result<StreamTableEntry>::failure(std::move(diagnostics));
    }

    std::array<std::uint8_t, 8> l1_bytes{};
    if (!memory.read(l1_address, l1_bytes.data(), l1_bytes.size())) {
      diagnostics.add(ErrorCode::MemoryReadFailed,
                      "cannot read L1STD from physical memory", stream_id, 0U,
                      l1_address);
      return Result<StreamTableEntry>::failure(std::move(diagnostics));
    }

    const L1StreamTableDescriptor l1std =
        L1StreamTableDescriptor::from_raw(load_le64(l1_bytes.data()));
    if (policy.reject_reserved_bits && l1std.reserved_bits() != 0U) {
      diagnostics.add(ErrorCode::InvalidL1Descriptor,
                      "L1STD has non-zero reserved bits", stream_id, 0U,
                      l1std.raw());
    }

    const std::uint32_t span = l1std.span();
    if (span == 0U) {
      diagnostics.add(ErrorCode::SpanOutOfRange,
                      "L1STD.Span == 0 does not describe a leaf table",
                      stream_id, 0U, l1std.raw());
    } else if (span > (static_cast<std::uint32_t>(layout.split) + 1U)) {
      diagnostics.add(ErrorCode::SpanOutOfRange,
                      "L1STD.Span exceeds STRTAB_BASE_CFG.SPLIT", stream_id,
                      0U, static_cast<std::uint64_t>(span));
    } else if (leaf_index >= (1ULL << (span - 1U))) {
      diagnostics.add(ErrorCode::SpanOutOfRange,
                      "StreamID leaf index is outside L1STD.Span", stream_id,
                      0U, leaf_index);
    }

    const PhysicalAddress l2_address = l1std.l2_table();
    if (l2_address > oas_limit) {
      diagnostics.add(ErrorCode::AddressOutOfRange,
                      "L2 stream table is outside the OAS", stream_id, 0U,
                      l2_address);
    } else if (span != 0U &&
               span <= (static_cast<std::uint32_t>(layout.split) + 1U)) {
      const std::uint64_t leaf_bytes = 1ULL << (span + 5U);
      const std::uint64_t required_alignment =
          std::max<std::uint64_t>(64ULL, leaf_bytes);
      if (required_alignment != 0U &&
          (l2_address % required_alignment) != 0U) {
        diagnostics.add(ErrorCode::MisalignedPointer,
                        "L2 stream table pointer does not satisfy Span "
                        "alignment",
                        stream_id, 0U, l2_address);
      }
      if (!range_in_oas(l2_address, leaf_bytes, layout.oas_bits)) {
        diagnostics.add(ErrorCode::AddressOutOfRange,
                        "L2 stream table extends beyond the OAS", stream_id,
                        0U, l2_address);
      }
    }

    if (!diagnostics.ok()) {
      return Result<StreamTableEntry>::failure(std::move(diagnostics));
    }
    const std::uint64_t ste_offset = leaf_index * 64ULL;
    if (!add_checked(l2_address, ste_offset, &ste_address)) {
      diagnostics.add(ErrorCode::AddressOutOfRange,
                      "STE address overflows", stream_id);
      return Result<StreamTableEntry>::failure(std::move(diagnostics));
    }
  }

  if (!range_in_oas(ste_address, 64ULL, layout.oas_bits)) {
    diagnostics.add(ErrorCode::AddressOutOfRange,
                    "STE address is outside the OAS", stream_id, 0U,
                    ste_address);
    return Result<StreamTableEntry>::failure(std::move(diagnostics));
  }

  std::array<std::uint8_t, 64> ste_bytes{};
  if (!memory.read(ste_address, ste_bytes.data(), ste_bytes.size())) {
    diagnostics.add(ErrorCode::MemoryReadFailed,
                    "cannot read STE from physical memory", stream_id, 0U,
                    ste_address);
    return Result<StreamTableEntry>::failure(std::move(diagnostics));
  }

  const StreamTableEntry ste = StreamTableEntry::from_bytes(ste_bytes.data());
  diagnostics.merge(validate_stream_table_entry(ste, stream_id, policy));
  if (!diagnostics.ok()) {
    return Result<StreamTableEntry>::failure(std::move(diagnostics));
  }
  return Result<StreamTableEntry>::success(ste);
}

ValidationResult validate_context_descriptor(
    const ContextDescriptor& cd, const ValidationPolicy& policy) {
  ValidationResult diagnostics;
  const std::uint64_t oas_limit = address_limit(policy.platform.oas_bits);
  const std::uint64_t pointer_alignment =
      policy.minimum_pointer_alignment == 0U
          ? 64ULL
          : policy.minimum_pointer_alignment;

  if (!cd.valid()) {
    diagnostics.add(ErrorCode::ContextDescriptorInvalid,
                    "CD.V must be 1 for an active context");
  }
  if (policy.reject_reserved_bits && cd.reserved_bits() != 0U) {
    diagnostics.add(ErrorCode::ReservedBitsSet,
                    "CD contains non-zero reserved bits", 0U, 0U,
                    cd.reserved_bits());
  }
  if (!cd.aa64()) {
    diagnostics.add(ErrorCode::Aarch64Required, "CD.AA64 must be 1");
  }

  const Asid asid = cd.asid();
  if (policy.platform.asid_bits < 16U) {
    const std::uint64_t max_asid = (1ULL << policy.platform.asid_bits) - 1ULL;
    if (static_cast<std::uint64_t>(asid) > max_asid) {
      diagnostics.add(ErrorCode::InvalidAsid,
                      "CD.ASID exceeds the platform ASID width");
    }
  }

  if (cd.epd0() && cd.epd1() && policy.forbid_both_epd) {
    diagnostics.add(ErrorCode::EpdMisconfiguration,
                    "EPD0 and EPD1 both disable Stage-1 translation");
  }

  const auto validate_regime = [&](bool epd, std::uint8_t tg,
                                   std::uint8_t tsz, PhysicalAddress ttb,
                                   const char* name) {
    if (epd) {
      if (ttb != 0U) {
        diagnostics.add(ErrorCode::EpdMisconfiguration,
                        std::string(name) + " is disabled but its TTB is set",
                        0U, 0U, ttb);
      }
      return;
    }
    const TranslationGranule granule = granule_from_field(tg);
    if (granule == TranslationGranule::Reserved) {
      diagnostics.add(ErrorCode::InvalidTranslationGranule,
                      std::string(name) + " selects a reserved granule");
    }
    const unsigned input_bits = 64U - static_cast<unsigned>(tsz);
    if (input_bits < static_cast<unsigned>(
                         policy.platform.min_input_address_bits) ||
        input_bits > static_cast<unsigned>(
                         policy.platform.max_input_address_bits)) {
      diagnostics.add(ErrorCode::InvalidT0Sz,
                      std::string(name) + " has an unsupported T0SZ", 0U, 0U,
                      static_cast<std::uint64_t>(tsz));
    }
    if (ttb == 0U) {
      diagnostics.add(ErrorCode::InvalidContextDescriptor,
                      std::string(name) + " TTB must not be zero");
    }
    if ((ttb % pointer_alignment) != 0U) {
      diagnostics.add(ErrorCode::MisalignedPointer,
                      std::string(name) + " TTB is not 64-byte aligned", 0U,
                      0U, ttb);
    }
    if (ttb > oas_limit) {
      diagnostics.add(ErrorCode::AddressOutOfRange,
                      std::string(name) + " TTB is outside the OAS", 0U, 0U,
                      ttb);
    }
  };

  validate_regime(cd.epd0(), cd.tg0(), cd.t0sz(), cd.ttb0(), "TTBR0");
  validate_regime(cd.epd1(), cd.tg1(), cd.t1sz(), cd.ttb1(), "TTBR1");

  return diagnostics;
}

Result<ContextDescriptor> read_context_descriptor(
    const StreamTableEntry& ste, const MemoryReader& memory,
    SubstreamId substream_id, const ValidationPolicy& policy) {
  ValidationResult diagnostics;
  if (!ste.has_stage1()) {
    diagnostics.add(ErrorCode::InvalidSteConfig,
                    "STE does not enable Stage-1 translation", 0U,
                    substream_id);
    return Result<ContextDescriptor>::failure(std::move(diagnostics));
  }

  const std::uint8_t format = ste.s1_format();
  const std::uint8_t cdmax = ste.s1_cd_max();
  const std::uint64_t cd_capacity = 1ULL << (cdmax & 0x1FU);
  if (static_cast<std::uint64_t>(substream_id) >= cd_capacity) {
    diagnostics.add(ErrorCode::ContextTableOutOfBounds,
                    "SSID is outside S1CDMax", 0U, substream_id);
    return Result<ContextDescriptor>::failure(std::move(diagnostics));
  }

  const PhysicalAddress l1_base = ste.s1_context_pointer();
  PhysicalAddress cd_address = 0;

  if (format == 0U) {
    const std::uint64_t offset =
        static_cast<std::uint64_t>(substream_id) * 64ULL;
    if (!add_checked(l1_base, offset, &cd_address)) {
      diagnostics.add(ErrorCode::AddressOutOfRange,
                      "CD address overflows", 0U, substream_id);
      return Result<ContextDescriptor>::failure(std::move(diagnostics));
    }
  } else if (format == 1U) {
    const std::uint64_t l1_count = (cd_capacity + 1023ULL) / 1024ULL;
    const std::uint64_t l1_index =
        static_cast<std::uint64_t>(substream_id) >> 10U;
    const std::uint64_t l2_index =
        static_cast<std::uint64_t>(substream_id) & 1023ULL;
    if (l1_index >= l1_count) {
      diagnostics.add(ErrorCode::ContextTableOutOfBounds,
                      "SSID L1 index is outside the CD table", 0U,
                      substream_id);
      return Result<ContextDescriptor>::failure(std::move(diagnostics));
    }
    PhysicalAddress l1_address = 0;
    if (!add_checked(l1_base, l1_index * 8ULL, &l1_address) ||
        !range_in_oas(l1_address, 8ULL, policy.platform.oas_bits)) {
      diagnostics.add(ErrorCode::AddressOutOfRange,
                      "CD L1 descriptor is outside the OAS", 0U,
                      substream_id, l1_address);
      return Result<ContextDescriptor>::failure(std::move(diagnostics));
    }
    std::array<std::uint8_t, 8> l1_bytes{};
    if (!memory.read(l1_address, l1_bytes.data(), l1_bytes.size())) {
      diagnostics.add(ErrorCode::MemoryReadFailed,
                      "cannot read CD L1 descriptor", 0U, substream_id,
                      l1_address);
      return Result<ContextDescriptor>::failure(std::move(diagnostics));
    }
    const CdL1Descriptor descriptor =
        CdL1Descriptor::from_raw(load_le64(l1_bytes.data()));
    if (policy.reject_reserved_bits && descriptor.reserved_bits() != 0U) {
      diagnostics.add(ErrorCode::ReservedBitsSet,
                      "CD L1 descriptor has non-zero reserved bits", 0U,
                      substream_id, descriptor.raw());
    }
    if (!descriptor.valid()) {
      diagnostics.add(ErrorCode::InvalidContextDescriptor,
                      "CD L1 descriptor V bit is zero", 0U, substream_id,
                      descriptor.raw());
    }
    const PhysicalAddress l2_base = descriptor.l2_table();
    if (l2_base == 0U) {
      diagnostics.add(ErrorCode::InvalidContextPointer,
                      "CD L2 table pointer is zero", 0U, substream_id);
    }
    if ((l2_base & 0xFFFULL) != 0U) {
      diagnostics.add(ErrorCode::MisalignedPointer,
                      "CD L2 table pointer is not 4KB aligned", 0U,
                      substream_id, l2_base);
    }
    const std::uint64_t l2_bytes = 1024ULL * 64ULL;
    if (!range_in_oas(l2_base, l2_bytes, policy.platform.oas_bits)) {
      diagnostics.add(ErrorCode::AddressOutOfRange,
                      "CD L2 table extends beyond the OAS", 0U, substream_id,
                      l2_base);
    }
    if (!diagnostics.ok()) {
      return Result<ContextDescriptor>::failure(std::move(diagnostics));
    }
    const std::uint64_t l2_offset = l2_index * 64ULL;
    if (!add_checked(l2_base, l2_offset, &cd_address)) {
      diagnostics.add(ErrorCode::AddressOutOfRange,
                      "CD address overflows", 0U, substream_id);
      return Result<ContextDescriptor>::failure(std::move(diagnostics));
    }
  } else {
    diagnostics.add(ErrorCode::InvalidS1Format,
                    "STE.S1Fmt does not select a CD table format", 0U,
                    substream_id);
    return Result<ContextDescriptor>::failure(std::move(diagnostics));
  }

  if (!range_in_oas(cd_address, 64ULL, policy.platform.oas_bits)) {
    diagnostics.add(ErrorCode::AddressOutOfRange,
                    "CD address is outside the OAS", 0U, substream_id,
                    cd_address);
    return Result<ContextDescriptor>::failure(std::move(diagnostics));
  }

  std::array<std::uint8_t, 64> cd_bytes{};
  if (!memory.read(cd_address, cd_bytes.data(), cd_bytes.size())) {
    diagnostics.add(ErrorCode::MemoryReadFailed,
                    "cannot read CD from physical memory", 0U, substream_id,
                    cd_address);
    return Result<ContextDescriptor>::failure(std::move(diagnostics));
  }
  const ContextDescriptor cd = ContextDescriptor::from_bytes(cd_bytes.data());
  diagnostics.merge(validate_context_descriptor(cd, policy));
  if (!diagnostics.ok()) {
    return Result<ContextDescriptor>::failure(std::move(diagnostics));
  }
  return Result<ContextDescriptor>::success(cd);
}

std::string to_string(CmdOpcode opcode) {
  switch (opcode) {
    case CmdOpcode::CfgiSte:
      return "CMD_CFGI_STE";
    case CmdOpcode::CfgiAll:
      return "CMD_CFGI_ALL";
    case CmdOpcode::CfgiCd:
      return "CMD_CFGI_CD";
    case CmdOpcode::CfgiCdAll:
      return "CMD_CFGI_CD_ALL";
    case CmdOpcode::TlbiNhAll:
      return "CMD_TLBI_NH_ALL";
    case CmdOpcode::TlbiNhAsid:
      return "CMD_TLBI_NH_ASID";
    case CmdOpcode::TlbiNhVa:
      return "CMD_TLBI_NH_VA";
    case CmdOpcode::TlbiEl2All:
      return "CMD_TLBI_EL2_ALL";
    case CmdOpcode::TlbiEl2Asid:
      return "CMD_TLBI_EL2_ASID";
    case CmdOpcode::TlbiS12Vmall:
      return "CMD_TLBI_S12_VMALL";
    case CmdOpcode::TlbiS2Ipa:
      return "CMD_TLBI_S2_IPA";
    case CmdOpcode::TlbiNsNhAll:
      return "CMD_TLBI_NSNH_ALL";
    case CmdOpcode::Sync:
      return "CMD_SYNC";
  }
  return "unknown command";
}

CommandEntry::CommandEntry(std::array<std::uint64_t, 2> words)
    : words_(words) {}

Result<CommandEntry> CommandEntry::from_bytes(
    const std::uint8_t* bytes, const ValidationPolicy& policy) {
  if (bytes == nullptr) {
    ValidationResult diagnostics;
    diagnostics.add(ErrorCode::InvalidArgument,
                    "command byte pointer must not be null");
    return Result<CommandEntry>::failure(std::move(diagnostics));
  }
  std::array<std::uint64_t, 2> words{};
  words[0] = load_le64(bytes);
  words[1] = load_le64(bytes + 8U);
  CommandEntry command(words);
  const ValidationResult diagnostics = validate_command_entry(command, policy);
  if (!diagnostics.ok()) {
    return Result<CommandEntry>::failure(diagnostics);
  }
  return Result<CommandEntry>::success(command);
}

std::array<std::uint8_t, 16> CommandEntry::to_bytes() const {
  std::array<std::uint8_t, 16> bytes{};
  store_le64(bytes.data(), words_[0]);
  store_le64(bytes.data() + 8U, words_[1]);
  return bytes;
}

std::uint64_t CommandEntry::word0() const noexcept { return words_[0]; }
std::uint64_t CommandEntry::word1() const noexcept { return words_[1]; }

std::uint8_t CommandEntry::opcode_field() const noexcept {
  return static_cast<std::uint8_t>(words_[0] & 0xFFULL);
}

CmdOpcode CommandEntry::opcode() const noexcept {
  return static_cast<CmdOpcode>(opcode_field());
}

std::uint32_t CommandEntry::sid_field() const noexcept {
  return static_cast<std::uint32_t>((words_[0] >> 32U) & 0xFFFFFFFFULL);
}

SubstreamId CommandEntry::ssid_field() const noexcept {
  return static_cast<SubstreamId>((words_[0] >> 12U) & 0xFFFFFULL);
}

bool CommandEntry::ssv() const noexcept {
  return (words_[0] & (1ULL << 11U)) != 0U;
}

Vmid CommandEntry::vmid_field() const noexcept {
  return static_cast<Vmid>((words_[0] >> 32U) & 0xFFFFULL);
}

Asid CommandEntry::asid_field() const noexcept {
  return static_cast<Asid>((words_[0] >> 48U) & 0xFFFFULL);
}

PhysicalAddress CommandEntry::ipa_field() const noexcept {
  return words_[1] & 0xFFFFFFFFFFFFF000ULL;
}

bool CommandEntry::leaf() const noexcept { return (words_[1] & 1ULL) != 0U; }

std::uint32_t CommandEntry::range_field() const noexcept {
  return static_cast<std::uint32_t>(words_[1] & 0x1FULL);
}

std::uint64_t CommandEntry::reserved_bits() const noexcept {
  switch (opcode_field()) {
    case 0x03U:
    case 0x05U:
      return (words_[0] & ~kCommandW0AllowedCfgi) | (words_[1] & ~0x1FULL);
    case 0x04U:
      return (words_[0] & ~kCommandW0AllowedOpcodeOnly) |
             (words_[1] & ~0x1FULL);
    case 0x06U:
      return (words_[0] & ~(kBits0To7 | kBits32To63)) |
             (words_[1] & ~0x1FULL);
    case 0x11U:
      return (words_[0] & ~kCommandW0AllowedTlbiAsid) | words_[1];
    case 0x20U:
    case 0x30U:
    case 0x10U:
      return words_[0] & ~kCommandW0AllowedOpcodeOnly;
    case 0x28U:
      return (words_[0] & ~kCommandW0AllowedTlbiS2) | words_[1];
    case 0x2aU:
      return words_[0] & ~kCommandW0AllowedTlbiS2;
    case 0x46U:
      return words_[0] & ~kCommandW0AllowedOpcodeOnly;
    default:
      return 0U;
  }
}

CommandEntry CommandBuilder::sync(std::uint64_t msi_address) {
  return CommandEntry({static_cast<std::uint64_t>(CmdOpcode::Sync),
                       msi_address});
}

CommandEntry CommandBuilder::cfgi_ste(StreamId stream_id, bool leaf) {
  std::uint64_t word0 = static_cast<std::uint64_t>(CmdOpcode::CfgiSte);
  word0 |= static_cast<std::uint64_t>(stream_id) << 32U;
  std::uint64_t word1 = leaf ? 1ULL : 0ULL;
  return CommandEntry({word0, word1});
}

CommandEntry CommandBuilder::cfgi_all() {
  return CommandEntry({static_cast<std::uint64_t>(CmdOpcode::CfgiAll),
                       0x1FULL});
}

CommandEntry CommandBuilder::cfgi_cd(StreamId stream_id,
                                     SubstreamId substream_id) {
  std::uint64_t word0 = static_cast<std::uint64_t>(CmdOpcode::CfgiCd);
  word0 |= 1ULL << 11U;
  word0 |= (static_cast<std::uint64_t>(substream_id) & 0xFFFFFULL) << 12U;
  word0 |= static_cast<std::uint64_t>(stream_id) << 32U;
  return CommandEntry({word0, 0ULL});
}

CommandEntry CommandBuilder::cfgi_cd_all(StreamId stream_id) {
  std::uint64_t word0 = static_cast<std::uint64_t>(CmdOpcode::CfgiCdAll);
  word0 |= static_cast<std::uint64_t>(stream_id) << 32U;
  return CommandEntry({word0, 0ULL});
}

CommandEntry CommandBuilder::tlbi_nh_all() {
  return CommandEntry({static_cast<std::uint64_t>(CmdOpcode::TlbiNhAll),
                       0ULL});
}

CommandEntry CommandBuilder::tlbi_nh_asid(Vmid vmid, Asid asid) {
  std::uint64_t word0 = static_cast<std::uint64_t>(CmdOpcode::TlbiNhAsid);
  word0 |= static_cast<std::uint64_t>(vmid) << 32U;
  word0 |= static_cast<std::uint64_t>(asid) << 48U;
  return CommandEntry({word0, 0ULL});
}

CommandEntry CommandBuilder::tlbi_el2_all() {
  return CommandEntry({static_cast<std::uint64_t>(CmdOpcode::TlbiEl2All),
                       0ULL});
}

CommandEntry CommandBuilder::tlbi_s12_vmall(Vmid vmid) {
  std::uint64_t word0 =
      static_cast<std::uint64_t>(CmdOpcode::TlbiS12Vmall);
  word0 |= static_cast<std::uint64_t>(vmid) << 32U;
  return CommandEntry({word0, 0ULL});
}

CommandEntry CommandBuilder::tlbi_s2_ipa(Vmid vmid, PhysicalAddress ipa,
                                         bool leaf) {
  std::uint64_t word0 = static_cast<std::uint64_t>(CmdOpcode::TlbiS2Ipa);
  word0 |= static_cast<std::uint64_t>(vmid) << 32U;
  std::uint64_t word1 = ipa & 0xFFFFFFFFFFFFF000ULL;
  if (leaf) {
    word1 |= 1ULL;
  }
  return CommandEntry({word0, word1});
}

CommandEntry CommandBuilder::tlbi_nsnh_all() {
  return CommandEntry({static_cast<std::uint64_t>(CmdOpcode::TlbiNsNhAll),
                       0ULL});
}

ValidationResult validate_command_entry(const CommandEntry& command,
                                        const ValidationPolicy& policy) {
  ValidationResult diagnostics;
  const std::uint8_t opcode = command.opcode_field();
  const std::uint64_t sid_limit =
      1ULL << std::min<std::uint8_t>(policy.platform.stream_id_bits, 32U);
  const std::uint64_t ssid_limit =
      1ULL << std::min<std::uint8_t>(policy.platform.substream_id_bits, 20U);
  const std::uint64_t vmid_limit =
      1ULL << std::min<std::uint8_t>(policy.platform.vmid_bits, 16U);
  const std::uint64_t asid_limit =
      1ULL << std::min<std::uint8_t>(policy.platform.asid_bits, 16U);

  switch (opcode) {
    case 0x03U:
    case 0x04U:
    case 0x05U:
    case 0x06U:
    case 0x10U:
    case 0x11U:
    case 0x20U:
    case 0x28U:
    case 0x2aU:
    case 0x30U:
    case 0x46U:
      break;
    default:
      diagnostics.add(ErrorCode::UnknownCommand,
                      "unrecognised SMMUv3 command opcode", 0U, 0U,
                      static_cast<std::uint64_t>(opcode));
      return diagnostics;
  }

  if (policy.reject_reserved_bits && command.reserved_bits() != 0U) {
    diagnostics.add(ErrorCode::ReservedBitsSet,
                    "command entry contains non-zero reserved bits", 0U, 0U,
                    command.reserved_bits());
  }

  switch (opcode) {
    case 0x03U:
      if (static_cast<std::uint64_t>(command.sid_field()) >= sid_limit) {
        diagnostics.add(ErrorCode::CommandFieldOutOfRange,
                        "CMD_CFGI_STE SID is out of range");
      }
      if (command.ssv() &&
          static_cast<std::uint64_t>(command.ssid_field()) >= ssid_limit) {
        diagnostics.add(ErrorCode::CommandFieldOutOfRange,
                        "CMD_CFGI_STE SSID is out of range");
      }
      break;
    case 0x05U:
      if (!command.ssv()) {
        diagnostics.add(ErrorCode::InvalidCommand,
                        "CMD_CFGI_CD requires SSV == 1");
      }
      if (static_cast<std::uint64_t>(command.sid_field()) >= sid_limit) {
        diagnostics.add(ErrorCode::CommandFieldOutOfRange,
                        "CMD_CFGI_CD SID is out of range");
      }
      if (static_cast<std::uint64_t>(command.ssid_field()) >= ssid_limit) {
        diagnostics.add(ErrorCode::CommandFieldOutOfRange,
                        "CMD_CFGI_CD SSID is out of range");
      }
      break;
    case 0x04U:
    case 0x06U:
      if (static_cast<std::uint64_t>(command.sid_field()) >= sid_limit &&
          command.sid_field() != 0U) {
        diagnostics.add(ErrorCode::CommandFieldOutOfRange,
                        "CFGI command SID is out of range");
      }
      break;
    case 0x11U:
      if (static_cast<std::uint64_t>(command.vmid_field()) >= vmid_limit) {
        diagnostics.add(ErrorCode::CommandFieldOutOfRange,
                        "TLBI VMID is out of range");
      }
      if (static_cast<std::uint64_t>(command.asid_field()) >= asid_limit) {
        diagnostics.add(ErrorCode::CommandFieldOutOfRange,
                        "TLBI ASID is out of range");
      }
      break;
    case 0x28U:
    case 0x2aU:
      if (static_cast<std::uint64_t>(command.vmid_field()) >= vmid_limit) {
        diagnostics.add(ErrorCode::CommandFieldOutOfRange,
                        "TLBI VMID is out of range");
      }
      if (opcode == 0x2aU &&
          command.ipa_field() > address_limit(policy.platform.oas_bits)) {
        diagnostics.add(ErrorCode::CommandFieldOutOfRange,
                        "CMD_TLBI_S2_IPA address is outside the OAS", 0U, 0U,
                        command.ipa_field());
      }
      break;
    default:
      break;
  }
  return diagnostics;
}

CommandSequenceValidator::CommandSequenceValidator(ValidationPolicy policy)
    : policy_(policy) {}

void CommandSequenceValidator::require_ste_invalidation(StreamId stream_id) {
  pending_ste_.push_back(PendingSte{stream_id});
}

void CommandSequenceValidator::require_cd_invalidation(
    StreamId stream_id, SubstreamId substream_id) {
  pending_cd_.push_back(PendingCd{stream_id, substream_id});
}

void CommandSequenceValidator::require_stage1_invalidation(Vmid vmid,
                                                           Asid asid) {
  pending_stage1_.push_back(PendingStage1{vmid, asid});
}

void CommandSequenceValidator::require_stage2_invalidation(
    Vmid vmid, PhysicalAddress ipa) {
  pending_stage2_.push_back(PendingStage2{vmid, ipa, false});
}

void CommandSequenceValidator::require_tenant_reclaim(Vmid vmid) {
  pending_tenant_.push_back(PendingTenant{vmid});
}

void CommandSequenceValidator::require_page_reuse(Vmid vmid,
                                                  PhysicalAddress ipa,
                                                  std::uint64_t bytes) {
  pending_page_.push_back(
      PendingPage{vmid, ipa, bytes == 0U ? kPageSize : bytes});
}

void CommandSequenceValidator::note_ste_write(StreamId stream_id) {
  require_ste_invalidation(stream_id);
}

void CommandSequenceValidator::note_substream_ste_write(
    StreamId stream_id, SubstreamId substream_id) {
  require_ste_invalidation(stream_id);
  require_cd_invalidation(stream_id, substream_id);
}

void CommandSequenceValidator::note_cd_write(StreamId stream_id,
                                              SubstreamId substream_id) {
  require_cd_invalidation(stream_id, substream_id);
}

void CommandSequenceValidator::note_ste_write(StreamId stream_id, Vmid vmid,
                                              Asid asid,
                                              bool invalidate_stage2) {
  require_ste_invalidation(stream_id);
  require_stage1_invalidation(vmid, asid);
  if (invalidate_stage2) {
    require_stage2_invalidation(vmid, 0U);
  }
}

void CommandSequenceValidator::note_cd_write(StreamId stream_id,
                                              SubstreamId substream_id,
                                              Vmid vmid, Asid asid) {
  require_cd_invalidation(stream_id, substream_id);
  require_stage1_invalidation(vmid, asid);
}

ValidationResult CommandSequenceValidator::feed(
    const CommandEntry& command) {
  ValidationResult current = validate_command_entry(command, policy_);
  if (!current.ok()) {
    errors_.merge(current);
    return current;
  }

  ++command_count_;
  const std::uint8_t opcode = command.opcode_field();

  switch (opcode) {
    case 0x03U: {
      const StreamId sid = command.sid_field();
      erase_if(pending_ste_, [sid](const PendingSte& pending) {
        return pending.stream_id == sid;
      });
      break;
    }
    case 0x04U:
      pending_ste_.clear();
      pending_cd_.clear();
      break;
    case 0x05U: {
      const StreamId sid = command.sid_field();
      const SubstreamId ssid = command.ssid_field();
      erase_if(pending_cd_,
               [sid, ssid](const PendingCd& pending) {
                 return pending.stream_id == sid &&
                        pending.substream_id == ssid;
               });
      break;
    }
    case 0x06U: {
      const StreamId sid = command.sid_field();
      erase_if(pending_cd_, [sid](const PendingCd& pending) {
        return pending.stream_id == sid;
      });
      break;
    }
    case 0x10U:
      pending_stage1_.clear();
      break;
    case 0x11U: {
      const Vmid vmid = command.vmid_field();
      const Asid asid = command.asid_field();
      erase_if(pending_stage1_,
               [vmid, asid](const PendingStage1& pending) {
                 return pending.vmid == vmid && pending.asid == asid;
               });
      break;
    }
    case 0x20U:
    case 0x30U:
      pending_stage2_.clear();
      pending_tenant_.clear();
      pending_page_.clear();
      break;
    case 0x28U: {
      const Vmid vmid = command.vmid_field();
      erase_if(pending_stage1_,
               [vmid](const PendingStage1& pending) {
                 return pending.vmid == vmid;
               });
      erase_if(pending_stage2_,
               [vmid](const PendingStage2& pending) {
                 return pending.vmid == vmid;
               });
      erase_if(pending_tenant_,
               [vmid](const PendingTenant& pending) {
                 return pending.vmid == vmid;
               });
      erase_if(pending_page_,
               [vmid](const PendingPage& pending) {
                 return pending.vmid == vmid;
               });
      break;
    }
    case 0x2aU: {
      const Vmid vmid = command.vmid_field();
      const PhysicalAddress ipa = command.ipa_field();
      erase_if(pending_stage2_,
               [vmid, ipa](const PendingStage2& pending) {
                 return pending.vmid == vmid &&
                        (pending.whole_vmid || pending.ipa == ipa);
               });
      erase_if(pending_page_,
               [vmid, ipa](const PendingPage& pending) {
                 if (pending.vmid != vmid) {
                   return false;
                 }
                 if (pending.bytes > kPageSize) {
                   return false;
                 }
                 const PhysicalAddress end = pending.ipa + pending.bytes;
                 return ipa >= pending.ipa && ipa < end;
               });
      break;
    }
    case 0x46U: {
      const bool pending =
          !pending_ste_.empty() || !pending_cd_.empty() ||
          !pending_stage1_.empty() || !pending_stage2_.empty() ||
          !pending_tenant_.empty() || !pending_page_.empty();
      if (pending) {
        current.add(ErrorCode::MissingInvalidation,
                    "CMD_SYNC was issued while invalidation requirements "
                    "were still outstanding");
      }
      last_was_sync_ = true;
      errors_.merge(current);
      return current;
    }
    default:
      break;
  }

  last_was_sync_ = false;
  errors_.merge(current);
  return current;
}

ValidationResult CommandSequenceValidator::finish() {
  ValidationResult current;
  const bool pending =
      !pending_ste_.empty() || !pending_cd_.empty() ||
      !pending_stage1_.empty() || !pending_stage2_.empty() ||
      !pending_tenant_.empty() || !pending_page_.empty();

  for (const PendingSte& pending_ste : pending_ste_) {
    current.add(ErrorCode::MissingInvalidation,
                "no CMD_CFGI_STE covering the modified STE", pending_ste.stream_id);
  }
  for (const PendingCd& pending_cd : pending_cd_) {
    current.add(ErrorCode::MissingInvalidation,
                "no CMD_CFGI_CD covering the modified CD",
                pending_cd.stream_id, pending_cd.substream_id);
  }
  for (const PendingStage1& pending_stage1 : pending_stage1_) {
    current.add(ErrorCode::MissingInvalidation,
                "no Stage-1 ASID invalidation for the modified context",
                0U, 0U, static_cast<std::uint64_t>(pending_stage1.asid));
  }
  for (const PendingStage2& pending_stage2 : pending_stage2_) {
    current.add(ErrorCode::MissingInvalidation,
                "no Stage-2 invalidation for the modified IPA", 0U, 0U,
                pending_stage2.ipa);
  }
  for (const PendingTenant& pending_tenant : pending_tenant_) {
    current.add(ErrorCode::MissingInvalidation,
                "tenant reclaim has no VMID-wide invalidation", 0U, 0U,
                static_cast<std::uint64_t>(pending_tenant.vmid));
  }
  for (const PendingPage& pending_page : pending_page_) {
    current.add(ErrorCode::MissingInvalidation,
                "physical page reuse has no covering Stage-2 invalidation",
                0U, 0U, pending_page.ipa);
  }

  if (policy_.require_sync_terminator &&
      (command_count_ != 0U || pending) && !last_was_sync_) {
    current.add(ErrorCode::MissingSync,
                "command sequence does not end with CMD_SYNC");
  }

  errors_.merge(current);
  return errors_;
}

void CommandSequenceValidator::reset() {
  pending_ste_.clear();
  pending_cd_.clear();
  pending_stage1_.clear();
  pending_stage2_.clear();
  pending_tenant_.clear();
  pending_page_.clear();
  errors_ = ValidationResult{};
  command_count_ = 0U;
  last_was_sync_ = false;
}

IsolationAuditor::IsolationAuditor(ValidationPolicy policy)
    : policy_(policy) {}

Result<VerifiedStream> IsolationAuditor::verify(
    const StreamTableLayout& layout, const MemoryReader& memory,
    StreamId stream_id, TenantId tenant, SubstreamId substream_id) {
  ValidationResult diagnostics;

  const Result<StreamTableEntry> ste_result =
      read_stream_table_entry(layout, memory, stream_id, policy_);
  if (!ste_result.ok()) {
    return Result<VerifiedStream>::failure(ste_result.diagnostics());
  }
  const StreamTableEntry ste = ste_result.value();

  VerifiedStream verified;
  verified.stream_id = stream_id;
  verified.substream_id = substream_id;
  verified.tenant = tenant;
  verified.ste = ste;

  if (ste.has_stage1()) {
    const Result<ContextDescriptor> cd_result =
        read_context_descriptor(ste, memory, substream_id, policy_);
    if (!cd_result.ok()) {
      return Result<VerifiedStream>::failure(cd_result.diagnostics());
    }
    verified.cd = cd_result.value();
    verified.asid = verified.cd->asid();
  }

  std::optional<Vmid> vmid;
  if (ste.has_stage2()) {
    vmid = ste.s2_vmid();
    verified.vmid = vmid;
  }

  if (vmid.has_value() && policy_.require_unique_vmid) {
    const auto existing = vmid_bindings_.find(vmid.value());
    if (existing != vmid_bindings_.end()) {
      if (existing->second.tenant != tenant) {
        diagnostics.add(ErrorCode::VmidConflict,
                        "S2VMID is already owned by another tenant", stream_id,
                        substream_id,
                        static_cast<std::uint64_t>(vmid.value()));
      } else if (existing->second.s2_ttb != ste.s2_ttb() ||
                 existing->second.s2_t0sz != ste.s2_t0sz() ||
                 existing->second.s2_sl0 != ste.s2_sl0() ||
                 existing->second.s2_tg != ste.s2_tg()) {
        diagnostics.add(ErrorCode::VmidConflict,
                        "S2VMID is reused with a different Stage-2 "
                        "configuration",
                        stream_id, substream_id,
                        static_cast<std::uint64_t>(vmid.value()));
      }
    }
  }

  if (vmid.has_value() && policy_.require_unique_vmid_per_tenant) {
    const auto tenant_entry = tenant_vmids_.find(tenant);
    if (tenant_entry != tenant_vmids_.end() &&
        tenant_entry->second != vmid.value()) {
      diagnostics.add(ErrorCode::VmidConflict,
                      "tenant is already bound to a different S2VMID",
                      stream_id, substream_id,
                      static_cast<std::uint64_t>(vmid.value()));
    }
  }

  std::optional<std::uint64_t> asid_key;
  std::uint64_t identity = 0U;
  if (verified.cd.has_value()) {
    const Vmid effective_vmid =
        vmid.has_value() ? vmid.value() : static_cast<Vmid>(0U);
    asid_key = (static_cast<std::uint64_t>(effective_vmid) << 16U) |
               static_cast<std::uint64_t>(verified.asid.value());
    identity = cd_identity(verified.cd.value());

    const auto existing = asid_bindings_.find(asid_key.value());
    if (existing != asid_bindings_.end()) {
      if (existing->second.tenant != tenant) {
        diagnostics.add(ErrorCode::AsidConflict,
                        "ASID is used by a different tenant in the same VMID "
                        "namespace",
                        stream_id, substream_id,
                        static_cast<std::uint64_t>(verified.asid.value()));
      } else if (existing->second.identity != identity) {
        diagnostics.add(ErrorCode::AsidConflict,
                        "ASID aliases a different Stage-1 context", stream_id,
                        substream_id,
                        static_cast<std::uint64_t>(verified.asid.value()));
      }
    }
  }

  if (!diagnostics.ok()) {
    return Result<VerifiedStream>::failure(std::move(diagnostics));
  }

  if (vmid.has_value() && policy_.require_unique_vmid) {
    VmidBinding binding;
    binding.tenant = tenant;
    binding.s2_ttb = ste.s2_ttb();
    binding.s2_t0sz = ste.s2_t0sz();
    binding.s2_sl0 = ste.s2_sl0();
    binding.s2_tg = ste.s2_tg();
    vmid_bindings_[vmid.value()] = binding;
    if (policy_.require_unique_vmid_per_tenant) {
      tenant_vmids_[tenant] = vmid.value();
    }
  }

  if (asid_key.has_value()) {
    AsidBinding binding;
    binding.tenant = tenant;
    binding.stream_id = stream_id;
    binding.substream_id = substream_id;
    binding.identity = identity;
    asid_bindings_[asid_key.value()] = binding;
  }

  return Result<VerifiedStream>::success(verified);
}

ValidationResult IsolationAuditor::verify_active_range(
    const StreamTableLayout& layout, const MemoryReader& memory,
    StreamId first_stream_id, std::uint32_t count, TenantId tenant,
    SubstreamId substream_id) {
  ValidationResult diagnostics;
  if (count == 0U) {
    diagnostics.add(ErrorCode::InvalidArgument,
                    "active StreamID range must not be empty", first_stream_id);
    return diagnostics;
  }
  const std::uint64_t last =
      static_cast<std::uint64_t>(first_stream_id) +
      static_cast<std::uint64_t>(count) - 1ULL;
  if (last > std::numeric_limits<StreamId>::max()) {
    diagnostics.add(ErrorCode::InvalidArgument,
                    "active StreamID range overflows", first_stream_id);
    return diagnostics;
  }

  for (std::uint32_t offset = 0U; offset < count; ++offset) {
    const StreamId current = first_stream_id + offset;
    const Result<VerifiedStream> result =
        verify(layout, memory, current, tenant, substream_id);
    if (!result.ok()) {
      diagnostics.merge(result.diagnostics());
    }
  }
  return diagnostics;
}

void IsolationAuditor::reset() {
  vmid_bindings_.clear();
  tenant_vmids_.clear();
  asid_bindings_.clear();
}

}  // namespace smmu
