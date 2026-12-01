#ifndef TDX_AUDIT_TDX_MEMORY_AUDIT_HPP
#define TDX_AUDIT_TDX_MEMORY_AUDIT_HPP

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace tdx_audit {

constexpr std::uint64_t kPageSize4K = 4096ULL;
constexpr std::uint64_t kPageSize2M = 2ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kPageSize1G = 1024ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kSharedGpaBit = 1ULL << 47;
constexpr std::uint32_t kPromoteChildPages = 512U;

enum class PageGranularity : std::uint8_t {
  Page4K = 0,
  Page2M = 1,
  Page1G = 2,
};

enum class PamtType : std::uint8_t {
  Nda = 0,
  Reg = 1,
  Tdr = 2,
  Tdcx = 3,
  Tdvpr = 4,
  Ept = 5,
};

enum class SeptState : std::uint8_t {
  Free = 0,
  Mapped = 1,
  Pending = 2,
  Blocked = 3,
  PendingBlocked = 4,
};

enum class PagePrivacy : std::uint8_t {
  Private = 0,
  Shared = 1,
};

enum class AuditCode : std::uint32_t {
  Ok = 0,
  InvalidAlignment,
  InvalidAddress,
  InvalidEpoch,
  InvalidLevel,
  UnknownTd,
  TdAlreadyRegistered,
  UnknownVcpu,
  DuplicateEntry,
  PamtAlias,
  PamtGranularityConflict,
  PamtOwnerMissing,
  PamtTypeConflict,
  PamtEntryMissing,
  SeptEntryMissing,
  SeptStateConflict,
  SeptSharedBitMismatch,
  SeptPrivacyMismatch,
  SeptAliasConflict,
  SeptRangeConflict,
  MissingBlock,
  MissingTrack,
  VcpuEpochNotDrained,
  PromoteAlignment,
  PromoteChildState,
  PromoteRangeMismatch,
  DemoteState,
  OperationSequence,
  InternalError,
};

const char *toString(PageGranularity granularity);
const char *toString(PamtType type);
const char *toString(SeptState state);
const char *toString(PagePrivacy privacy);
const char *toString(AuditCode code);

std::uint64_t pageSize(PageGranularity granularity);
bool isAligned(std::uint64_t address, std::uint64_t alignment);
std::uint64_t alignDown(std::uint64_t address, std::uint64_t alignment);
bool rangesOverlapAddresses(std::uint64_t start_a, std::uint64_t size_a,
                           std::uint64_t start_b, std::uint64_t size_b);
bool isValidSeptTransition(SeptState from, SeptState to);

struct AuditViolation {
  AuditCode code = AuditCode::Ok;
  std::string message;
  std::uint64_t tdr_pa = 0;
  std::uint64_t pa = 0;
  std::uint64_t gpa = 0;
};

class AuditResult {
public:
  bool ok() const noexcept { return violations_.empty(); }
  explicit operator bool() const noexcept { return ok(); }

  const std::vector<AuditViolation> &violations() const noexcept {
    return violations_;
  }

  void add(AuditCode code, std::string message, std::uint64_t tdr_pa = 0,
           std::uint64_t pa = 0, std::uint64_t gpa = 0);
  void merge(const AuditResult &other);
  bool has(AuditCode code) const;

private:
  std::vector<AuditViolation> violations_;
};

struct PamtEntry {
  std::uint64_t base_pa = 0;
  PageGranularity granularity = PageGranularity::Page4K;
  PamtType type = PamtType::Nda;
  std::uint64_t owner_tdr_pa = 0;
  PagePrivacy privacy = PagePrivacy::Private;
};

struct PamtKey {
  std::uint64_t base_pa;
  PageGranularity granularity;

  bool operator<(const PamtKey &other) const;
  bool operator==(const PamtKey &other) const;
};

class PamtTree {
public:
  AuditResult add(const PamtEntry &entry);
  AuditResult remove(std::uint64_t base_pa, PageGranularity granularity);
  const PamtEntry *find(std::uint64_t base_pa,
                        PageGranularity granularity) const;
  const PamtEntry *findOverlapping(std::uint64_t pa) const;
  std::vector<PamtEntry> entries() const;
  std::vector<PamtEntry> entries(PageGranularity granularity) const;
  AuditResult audit() const;
  void clear();

private:
  std::map<PamtKey, PamtEntry> entries_;
  AuditResult validateCandidate(const PamtEntry &entry,
                                 bool is_stored) const;
};

struct SeptEntry {
  std::uint64_t owner_tdr_pa = 0;
  std::uint64_t gpa = 0;
  std::uint64_t hpa = 0;
  PageGranularity granularity = PageGranularity::Page4K;
  SeptState state = SeptState::Free;
  PagePrivacy privacy = PagePrivacy::Private;
  unsigned int root_levels = 4U;
};

struct SeptKey {
  std::uint64_t gpa;
  unsigned int root_levels;

  bool operator<(const SeptKey &other) const;
  bool operator==(const SeptKey &other) const;
};

class SeptTree {
public:
  explicit SeptTree(std::uint64_t owner_tdr_pa);

  AuditResult add(const SeptEntry &entry);
  AuditResult transition(std::uint64_t gpa, unsigned int root_levels,
                         SeptState target);
  AuditResult remove(std::uint64_t gpa, unsigned int root_levels);
  const SeptEntry *find(std::uint64_t gpa, unsigned int root_levels) const;
  std::vector<SeptEntry> entries() const;
  AuditResult audit() const;
  std::uint64_t owner_tdr_pa() const;
  void clear();

private:
  std::uint64_t owner_tdr_pa_;
  std::map<SeptKey, SeptEntry> entries_;
  AuditResult validateEntry(const SeptEntry &entry, bool is_stored) const;
};

struct BlockTicket {
  SeptKey target{0, 4U};
  std::uint64_t tdr_pa = 0;
  std::uint64_t epoch = 0;
  std::uint64_t hpa = 0;
  PageGranularity granularity = PageGranularity::Page4K;
  SeptState previous_state = SeptState::Free;
  SeptState blocked_state = SeptState::Free;
};

struct RegisterTdRequest {
  std::uint64_t tdr_pa = 0;
};

struct VcpuRequest {
  std::uint64_t tdr_pa = 0;
  std::uint32_t vcpu_id = 0;
};

struct VcpuExitRequest {
  std::uint64_t tdr_pa = 0;
  std::uint32_t vcpu_id = 0;
  std::uint64_t epoch = 0;
};

struct TrackRequest {
  std::uint64_t tdr_pa = 0;
  std::uint64_t epoch = 0;
};

struct AugmentRequest {
  std::uint64_t tdr_pa = 0;
  std::uint64_t gpa = 0;
  std::uint64_t hpa = 0;
  PageGranularity granularity = PageGranularity::Page4K;
  unsigned int root_levels = 4U;
  bool accepted = false;
  PagePrivacy privacy = PagePrivacy::Private;
};

struct BlockRequest {
  std::uint64_t tdr_pa = 0;
  std::uint64_t gpa = 0;
  std::uint64_t hpa = 0;
  std::uint64_t epoch = 1;
  PageGranularity granularity = PageGranularity::Page4K;
  unsigned int root_levels = 4U;
};

struct RemoveRequest {
  std::uint64_t tdr_pa = 0;
  std::uint64_t gpa = 0;
  std::uint64_t hpa = 0;
  PageGranularity granularity = PageGranularity::Page4K;
  unsigned int root_levels = 4U;
};

struct PromoteRequest {
  std::uint64_t tdr_pa = 0;
  std::uint64_t gpa_base = 0;
  std::uint64_t hpa_base = 0;
  unsigned int root_levels = 4U;
};

struct DemoteRequest {
  std::uint64_t tdr_pa = 0;
  std::uint64_t gpa_base = 0;
  std::uint64_t hpa_base = 0;
  unsigned int root_levels = 4U;
};

struct SeptMappingRequest {
  std::uint64_t tdr_pa = 0;
  std::uint64_t gpa = 0;
  std::uint64_t hpa = 0;
  PageGranularity granularity = PageGranularity::Page4K;
  SeptState state = SeptState::Mapped;
  PagePrivacy privacy = PagePrivacy::Private;
  unsigned int root_levels = 4U;
};

class TdxMemoryAuditor {
public:
  AuditResult registerTd(std::uint64_t tdr_pa);
  AuditResult addPamtEntry(const PamtEntry &entry);
  AuditResult registerVcpu(std::uint64_t tdr_pa, std::uint32_t vcpu_id);
  AuditResult recordVcpuExit(const VcpuExitRequest &request);
  AuditResult trackMemory(const TrackRequest &request);

  AuditResult augmentPage(const AugmentRequest &request);
  AuditResult acceptPage(std::uint64_t tdr_pa, std::uint64_t gpa,
                         unsigned int root_levels = 4U);
  AuditResult blockPage(const BlockRequest &request);
  AuditResult removePage(const RemoveRequest &request);
  AuditResult promotePages(const PromoteRequest &request);
  AuditResult demotePage(const DemoteRequest &request);
  AuditResult mapSept(const SeptMappingRequest &request);

  bool hasTd(std::uint64_t tdr_pa) const;
  const PamtTree &pamt() const;
  const SeptTree *sept(std::uint64_t tdr_pa) const;
  AuditResult audit() const;

private:
  struct TdState {
    explicit TdState(std::uint64_t tdr_pa_value)
        : tdr_pa(tdr_pa_value), sept(tdr_pa_value) {}

    std::uint64_t tdr_pa;
    SeptTree sept;
    std::set<std::uint32_t> active_vcpus;
    std::map<std::uint32_t, std::set<std::uint64_t>> vcpu_exits;
    std::set<std::uint64_t> tracked_epochs;
    std::map<SeptKey, BlockTicket> blocks;
  };

  PamtTree pamt_;
  std::map<std::uint64_t, TdState> tds_;

  TdState *findTd(std::uint64_t tdr_pa);
  const TdState *findTd(std::uint64_t tdr_pa) const;
  AuditResult checkEpochBarrier(const TdState &td,
                                std::uint64_t epoch) const;
  AuditResult validateMappingBacking(const TdState &td,
                                     const SeptEntry &entry) const;
};

} // namespace tdx_audit

#endif
