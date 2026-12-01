#ifndef MTE_MTE_ENGINE_HPP
#define MTE_MTE_ENGINE_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace mte {

using Address = std::uint64_t;
using ObjectId = std::uint64_t;
using FrameId = std::uint64_t;
using Tag = std::uint8_t;

inline constexpr std::size_t kGranuleSize = 16U;
inline constexpr unsigned kTagBits = 4U;
inline constexpr Tag kTagMask = 0x0FU;
inline constexpr Tag kMatchAllTag = 0x0FU;
inline constexpr unsigned kLogicalTagShift = 56U;
inline constexpr Address kAddressMask = 0x00FFFFFFFFFFFFFFULL;

enum class TagCheckMode : std::uint8_t {
  Disabled = 0,
  Synchronous = 1,
  Asynchronous = 2,
  Asymmetric = 3,
};

enum class AccessType : std::uint8_t {
  Read,
  Write,
};

enum class Severity : std::uint8_t {
  Info,
  Warning,
  Error,
};

enum class CheckOutcome : std::uint8_t {
  Passed,
  SynchronousFault,
  AsynchronousFault,
  Bypassed,
  Disabled,
};

enum class DiagnosticCode : std::uint8_t {
  None,
  UnmappedMemory,
  TagMismatch,
  HeapOverflow,
  HeapUnderflow,
  UseAfterFree,
  SilentUseAfterFreeWindow,
  StaleTagAfterReuse,
  TagNotRotatedOnFree,
  TagNotRotatedOnReuse,
  TagNotRotatedOnRetag,
  StackOutOfBounds,
  StackSlotTagNotCleared,
  StackFrameTagCollision,
  MatchAllTagAssigned,
  MatchAllMisuse,
  ExcludedTagSelected,
  AllTagsExcluded,
  InvalidAddgOffset,
  InvalidAddressRange,
  InvalidHeapObject,
  OverlappingHeapObject,
  InvalidTagUpdate,
  TcoEnabled,
  TcoTagCheckBypassed,
  TagChecksDisabled,
};

struct Diagnostic {
  DiagnosticCode code{DiagnosticCode::None};
  Severity severity{Severity::Info};
  AccessType access{AccessType::Read};
  Address address{0};
  Address granule{0};
  Address object_base{0};
  ObjectId object{0};
  FrameId frame{0};
  Tag logical_tag{0};
  Tag allocation_tag{0};
  std::size_t size{0};
  std::string detail;
};

struct AccessResult {
  CheckOutcome outcome{CheckOutcome::Passed};
  bool accessed{true};
  bool tag_checked{false};
  bool tag_violation{false};
  bool bypassed{false};
  bool deferred{false};
  bool match_all{false};
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool synchronous_fault() const noexcept {
    return outcome == CheckOutcome::SynchronousFault;
  }

  [[nodiscard]] bool has_error() const noexcept;
};

struct EngineConfig {
  TagCheckMode tcf0{TagCheckMode::Synchronous};
  bool tco_enabled{false};
  bool tbi_enabled{true};
  std::uint16_t gcr_exclude{0};
  bool allow_match_all{false};
  bool enforce_object_bounds{true};
  bool audit_configuration{true};
  std::uint64_t random_seed{0x4D54455F454E4731ULL};
};

struct TagGenerationResult {
  bool ok{false};
  bool excluded{false};
  Tag tag{0};
  std::vector<Diagnostic> diagnostics;
};

struct TaggedAddressResult {
  bool ok{false};
  bool excluded{false};
  Address address{0};
  Tag tag{0};
  std::vector<Diagnostic> diagnostics;
};

struct HeapObject {
  ObjectId id{0};
  Address base{0};
  Address tagged_base{0};
  std::size_t size{0};
  Tag tag{0};
  std::uint64_t generation{0};
  bool live{false};
  std::string label;
};

struct HeapAllocationResult {
  bool ok{false};
  ObjectId id{0};
  Address base{0};
  Address tagged_base{0};
  std::size_t size{0};
  Tag tag{0};
  std::vector<Diagnostic> diagnostics;
};

struct TagUpdateResult {
  bool ok{false};
  std::vector<Diagnostic> diagnostics;
};

struct FreeOptions {
  bool rotate_tag{false};
  Tag rotation_tag{0};
};

struct FreeResult {
  bool ok{false};
  bool tag_rotated{false};
  bool silent_uaf_window{false};
  std::vector<Diagnostic> diagnostics;
};

struct StackFrame {
  FrameId id{0};
  Address base{0};
  Address tagged_base{0};
  std::size_t size{0};
  Tag tag{0};
  bool live{false};
  std::string label;
};

struct StackFrameResult {
  bool ok{false};
  FrameId id{0};
  Address base{0};
  Address tagged_base{0};
  std::size_t size{0};
  Tag tag{0};
  bool collision_risk{false};
  std::vector<Diagnostic> diagnostics;
};

struct StackReturnResult {
  bool ok{false};
  bool clean{false};
  bool collision_risk{false};
  std::vector<Diagnostic> diagnostics;
};

[[nodiscard]] const char* to_string(TagCheckMode mode) noexcept;
[[nodiscard]] const char* to_string(AccessType type) noexcept;
[[nodiscard]] const char* to_string(Severity severity) noexcept;
[[nodiscard]] const char* to_string(CheckOutcome outcome) noexcept;
[[nodiscard]] const char* to_string(DiagnosticCode code) noexcept;

class MteEngine {
 public:
  explicit MteEngine(const EngineConfig& config = EngineConfig{});

  [[nodiscard]] const EngineConfig& config() const noexcept;
  void set_config(const EngineConfig& config);
  void set_tco_enabled(bool enabled);
  void set_gcr_exclude(std::uint16_t exclude);

  [[nodiscard]] static Tag logical_tag(Address address) noexcept;
  [[nodiscard]] static Address clear_logical_tag(Address address) noexcept;
  [[nodiscard]] Address untag(Address address) const noexcept;
  [[nodiscard]] Address make_tagged(Address address, Tag tag) const noexcept;

  [[nodiscard]] Tag allowed_tag_mask() const noexcept;
  [[nodiscard]] bool tag_is_excluded(Tag tag) const noexcept;
  [[nodiscard]] std::uint64_t next_random_u64() noexcept;
  [[nodiscard]] TagGenerationResult generate_random_tag();
  [[nodiscard]] TaggedAddressResult irg(Address base);
  [[nodiscard]] TaggedAddressResult addg(Address base, std::int64_t offset, Tag tag);

  [[nodiscard]] bool is_mapped(Address address) const noexcept;
  [[nodiscard]] std::optional<Tag> try_allocation_tag(Address address) const noexcept;
  [[nodiscard]] Tag allocation_tag_at(Address address) const noexcept;

  [[nodiscard]] HeapAllocationResult allocate_heap(std::size_t size, Tag tag,
                                                   std::string label = {});
  [[nodiscard]] HeapAllocationResult allocate_heap_at(Address base, std::size_t size, Tag tag,
                                                      std::string label = {});
  [[nodiscard]] HeapAllocationResult reallocate_heap(ObjectId id, std::size_t new_size, Tag new_tag,
                                                     std::string label = {});
  [[nodiscard]] TagUpdateResult retag_heap(ObjectId id, Tag new_tag);
  [[nodiscard]] FreeResult free_heap(ObjectId id, const FreeOptions& options = FreeOptions{});
  [[nodiscard]] std::optional<HeapObject> heap_object(ObjectId id) const;
  [[nodiscard]] std::vector<HeapObject> heap_objects() const;

  [[nodiscard]] StackFrameResult push_stack_frame(Address base, std::size_t size, Tag tag,
                                                  std::string label = {});
  [[nodiscard]] TagUpdateResult stg(FrameId id, std::size_t offset, Tag tag);
  [[nodiscard]] TagUpdateResult st2g(FrameId id, std::size_t offset, Tag tag);
  [[nodiscard]] TagUpdateResult clear_stack_tags(FrameId id);
  [[nodiscard]] StackReturnResult pop_stack_frame(FrameId id, bool clear_tags = false);
  [[nodiscard]] std::optional<StackFrame> stack_frame(FrameId id) const;
  [[nodiscard]] std::vector<StackFrame> stack_frames() const;

  [[nodiscard]] AccessResult access(Address tagged_address, std::size_t size, AccessType type);
  [[nodiscard]] AccessResult read(Address tagged_address, std::size_t size);
  [[nodiscard]] AccessResult write(Address tagged_address, std::size_t size);
  [[nodiscard]] AccessResult copy(Address destination, Address source, std::size_t size);
  [[nodiscard]] AccessResult access_heap(ObjectId id, std::int64_t offset, std::size_t size,
                                         AccessType type,
                                         std::optional<Tag> pointer_tag = std::nullopt);
  [[nodiscard]] AccessResult read_heap(ObjectId id, std::int64_t offset, std::size_t size,
                                       std::optional<Tag> pointer_tag = std::nullopt);
  [[nodiscard]] AccessResult write_heap(ObjectId id, std::int64_t offset, std::size_t size,
                                        std::optional<Tag> pointer_tag = std::nullopt);

  [[nodiscard]] const std::vector<Diagnostic>& diagnostics() const noexcept;
  void clear_diagnostics();

 private:
  enum class RegionKind : std::uint8_t {
    Raw,
    Heap,
    Stack,
  };

  struct GranuleState {
    Tag tag{0};
    RegionKind kind{RegionKind::Raw};
    ObjectId object{0};
    FrameId frame{0};
  };

  struct HeapRecord {
    HeapObject info;
    bool silent_uaf_window{false};
    bool reuse_without_rotation{false};
    std::vector<Tag> tag_history;
  };

  struct FrameRecord {
    StackFrame info;
    bool clean_on_return{false};
    bool collision_risk{false};
  };

  static bool checked_range(Address base, std::size_t size, Address* end) noexcept;
  static Address align_down(Address address) noexcept;
  static bool ranges_overlap(Address a_begin, Address a_end, Address b_begin,
                             Address b_end) noexcept;

  [[nodiscard]] HeapRecord* find_heap(ObjectId id);
  [[nodiscard]] const HeapRecord* find_heap(ObjectId id) const;
  [[nodiscard]] FrameRecord* find_frame(FrameId id);
  [[nodiscard]] const FrameRecord* find_frame(FrameId id) const;
  [[nodiscard]] const HeapRecord* find_heap_context(Address begin, Address end) const;

  void write_tags(Address base, std::size_t size, Tag tag, RegionKind kind, ObjectId object,
                  FrameId frame);
  [[nodiscard]] bool region_has_live_heap_overlap(Address base, std::size_t size,
                                                  ObjectId ignore_id) const;
  [[nodiscard]] bool region_has_foreign_mapping(Address base, std::size_t size) const;
  [[nodiscard]] bool has_match_all_tag(Tag tag) const noexcept;

  void emit(Diagnostic diagnostic, std::vector<Diagnostic>* destination);
  void audit_tag_assignment(Tag tag, Address address, const std::string& source,
                            std::vector<Diagnostic>* destination);
  void audit_configuration();
  [[nodiscard]] bool synchronous_for(AccessType type) const noexcept;
  [[nodiscard]] AccessResult access_impl(Address tagged_address, std::size_t size, AccessType type,
                                         const HeapRecord* forced_heap);
  [[nodiscard]] Address signed_address_add(Address base, std::int64_t offset, bool* ok) const
      noexcept;

  EngineConfig config_;
  std::uint64_t random_state_{0};
  ObjectId next_object_id_{1};
  FrameId next_frame_id_{1};
  Address next_heap_address_{0x0000000100000000ULL};
  std::vector<HeapRecord> heaps_;
  std::vector<FrameRecord> frames_;
  std::unordered_map<Address, GranuleState> granules_;
  std::vector<Diagnostic> diagnostics_;
};

}  // namespace mte

#endif  // MTE_MTE_ENGINE_HPP
