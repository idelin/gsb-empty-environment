#include "mte/mte_engine.hpp"

#include <algorithm>
#include <limits>
#include <string>
#include <utility>

namespace mte {
namespace {

Diagnostic make_diagnostic(DiagnosticCode code, Severity severity, AccessType access, Address address,
                           std::size_t size, std::string detail = {}) {
  Diagnostic diagnostic;
  diagnostic.code = code;
  diagnostic.severity = severity;
  diagnostic.access = access;
  diagnostic.address = address;
  diagnostic.size = size;
  diagnostic.detail = std::move(detail);
  return diagnostic;
}

bool tag_in_history(const std::vector<Tag>& history, Tag tag) {
  return std::find(history.begin(), history.end(), tag) != history.end();
}

bool is_selected_mode(TagCheckMode mode, AccessType type) noexcept {
  if (mode == TagCheckMode::Synchronous) {
    return true;
  }
  if (mode == TagCheckMode::Asymmetric) {
    return type == AccessType::Read;
  }
  return false;
}

}  // namespace

bool AccessResult::has_error() const noexcept {
  return std::any_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& diagnostic) {
    return diagnostic.severity == Severity::Error;
  });
}

const char* to_string(TagCheckMode mode) noexcept {
  switch (mode) {
    case TagCheckMode::Disabled:
      return "Disabled";
    case TagCheckMode::Synchronous:
      return "Synchronous";
    case TagCheckMode::Asynchronous:
      return "Asynchronous";
    case TagCheckMode::Asymmetric:
      return "Asymmetric";
  }
  return "Unknown";
}

const char* to_string(AccessType type) noexcept {
  switch (type) {
    case AccessType::Read:
      return "Read";
    case AccessType::Write:
      return "Write";
  }
  return "Unknown";
}

const char* to_string(Severity severity) noexcept {
  switch (severity) {
    case Severity::Info:
      return "Info";
    case Severity::Warning:
      return "Warning";
    case Severity::Error:
      return "Error";
  }
  return "Unknown";
}

const char* to_string(CheckOutcome outcome) noexcept {
  switch (outcome) {
    case CheckOutcome::Passed:
      return "Passed";
    case CheckOutcome::SynchronousFault:
      return "SynchronousFault";
    case CheckOutcome::AsynchronousFault:
      return "AsynchronousFault";
    case CheckOutcome::Bypassed:
      return "Bypassed";
    case CheckOutcome::Disabled:
      return "Disabled";
  }
  return "Unknown";
}

const char* to_string(DiagnosticCode code) noexcept {
  switch (code) {
    case DiagnosticCode::None:
      return "None";
    case DiagnosticCode::UnmappedMemory:
      return "UnmappedMemory";
    case DiagnosticCode::TagMismatch:
      return "TagMismatch";
    case DiagnosticCode::HeapOverflow:
      return "HeapOverflow";
    case DiagnosticCode::HeapUnderflow:
      return "HeapUnderflow";
    case DiagnosticCode::UseAfterFree:
      return "UseAfterFree";
    case DiagnosticCode::SilentUseAfterFreeWindow:
      return "SilentUseAfterFreeWindow";
    case DiagnosticCode::StaleTagAfterReuse:
      return "StaleTagAfterReuse";
    case DiagnosticCode::TagNotRotatedOnFree:
      return "TagNotRotatedOnFree";
    case DiagnosticCode::TagNotRotatedOnReuse:
      return "TagNotRotatedOnReuse";
    case DiagnosticCode::TagNotRotatedOnRetag:
      return "TagNotRotatedOnRetag";
    case DiagnosticCode::StackOutOfBounds:
      return "StackOutOfBounds";
    case DiagnosticCode::StackSlotTagNotCleared:
      return "StackSlotTagNotCleared";
    case DiagnosticCode::StackFrameTagCollision:
      return "StackFrameTagCollision";
    case DiagnosticCode::MatchAllTagAssigned:
      return "MatchAllTagAssigned";
    case DiagnosticCode::MatchAllMisuse:
      return "MatchAllMisuse";
    case DiagnosticCode::ExcludedTagSelected:
      return "ExcludedTagSelected";
    case DiagnosticCode::AllTagsExcluded:
      return "AllTagsExcluded";
    case DiagnosticCode::InvalidAddgOffset:
      return "InvalidAddgOffset";
    case DiagnosticCode::InvalidAddressRange:
      return "InvalidAddressRange";
    case DiagnosticCode::InvalidHeapObject:
      return "InvalidHeapObject";
    case DiagnosticCode::OverlappingHeapObject:
      return "OverlappingHeapObject";
    case DiagnosticCode::InvalidTagUpdate:
      return "InvalidTagUpdate";
    case DiagnosticCode::TcoEnabled:
      return "TcoEnabled";
    case DiagnosticCode::TcoTagCheckBypassed:
      return "TcoTagCheckBypassed";
    case DiagnosticCode::TagChecksDisabled:
      return "TagChecksDisabled";
  }
  return "Unknown";
}

MteEngine::MteEngine(const EngineConfig& config) : config_(config), random_state_(config.random_seed) {
  audit_configuration();
}

const EngineConfig& MteEngine::config() const noexcept {
  return config_;
}

void MteEngine::set_config(const EngineConfig& config) {
  if (config.random_seed != config_.random_seed) {
    random_state_ = config.random_seed;
  }
  config_ = config;
  audit_configuration();
}

void MteEngine::set_tco_enabled(bool enabled) {
  EngineConfig config = config_;
  config.tco_enabled = enabled;
  set_config(config);
}

void MteEngine::set_gcr_exclude(std::uint16_t exclude) {
  EngineConfig config = config_;
  config.gcr_exclude = exclude;
  set_config(config);
}

Tag MteEngine::logical_tag(Address address) noexcept {
  return static_cast<Tag>((address >> kLogicalTagShift) & static_cast<Address>(kTagMask));
}

Address MteEngine::clear_logical_tag(Address address) noexcept {
  return address & kAddressMask;
}

Address MteEngine::untag(Address address) const noexcept {
  return config_.tbi_enabled ? clear_logical_tag(address) : address;
}

Address MteEngine::make_tagged(Address address, Tag tag) const noexcept {
  const Address clean = clear_logical_tag(address);
  return clean | (static_cast<Address>(tag & kTagMask) << kLogicalTagShift);
}

Tag MteEngine::allowed_tag_mask() const noexcept {
  const auto exclude = static_cast<unsigned>(config_.gcr_exclude);
  return static_cast<Tag>((~exclude) & 0x000FU);
}

bool MteEngine::tag_is_excluded(Tag tag) const noexcept {
  const unsigned bit = static_cast<unsigned>(tag & kTagMask);
  return (static_cast<unsigned>(config_.gcr_exclude) & (1U << bit)) != 0U;
}

std::uint64_t MteEngine::next_random_u64() noexcept {
  random_state_ += 0x9E3779B97F4A7C15ULL;
  std::uint64_t value = random_state_;
  value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
  value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
  return value ^ (value >> 31U);
}

TagGenerationResult MteEngine::generate_random_tag() {
  TagGenerationResult result;
  const Tag allowed = allowed_tag_mask();
  if (allowed == 0) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::AllTagsExcluded, Severity::Error, AccessType::Read, 0, 0,
                        "GCR_EL1.Exclude removes every tag from IRG selection");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  Tag choices[16] = {};
  unsigned count = 0;
  for (unsigned index = 0; index < 16U; ++index) {
    if ((static_cast<unsigned>(allowed) & (1U << index)) != 0U) {
      choices[count] = static_cast<Tag>(index);
      ++count;
    }
  }

  const std::uint64_t selected = next_random_u64() % static_cast<std::uint64_t>(count);
  result.tag = choices[static_cast<std::size_t>(selected)];
  result.ok = true;
  return result;
}

TaggedAddressResult MteEngine::irg(Address base) {
  TaggedAddressResult result;
  TagGenerationResult generated = generate_random_tag();
  result.diagnostics = std::move(generated.diagnostics);
  result.ok = generated.ok;
  result.tag = generated.tag;
  result.address = make_tagged(base, generated.tag);
  return result;
}

TaggedAddressResult MteEngine::addg(Address base, std::int64_t offset, Tag tag) {
  TaggedAddressResult result;
  result.tag = static_cast<Tag>(tag & kTagMask);

  if (tag > kMatchAllTag) {
    Diagnostic diagnostic = make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error,
                                            AccessType::Read, base, 0, "ADDG tag is outside 0x0-0xF");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  if ((offset % 16) != 0) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidAddgOffset, Severity::Error, AccessType::Read, base,
                        0, "ADDG immediate offset must be a multiple of the 16-byte granule");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  bool address_ok = false;
  const Address target = signed_address_add(untag(base), offset, &address_ok);
  if (!address_ok) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, AccessType::Read, base,
                        0, "ADDG address arithmetic overflowed the 64-bit address space");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  if (tag_is_excluded(tag)) {
    result.excluded = true;
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::ExcludedTagSelected, Severity::Warning, AccessType::Read,
                        base, 0, "ADDG selected a tag present in GCR_EL1.Exclude");
    emit(diagnostic, &result.diagnostics);
  }

  result.ok = true;
  result.address = make_tagged(target, tag);
  return result;
}

bool MteEngine::is_mapped(Address address) const noexcept {
  const Address granule = align_down(untag(address));
  return granules_.find(granule) != granules_.end();
}

std::optional<Tag> MteEngine::try_allocation_tag(Address address) const noexcept {
  const Address granule = align_down(untag(address));
  const auto iterator = granules_.find(granule);
  if (iterator == granules_.end()) {
    return std::nullopt;
  }
  return iterator->second.tag;
}

Tag MteEngine::allocation_tag_at(Address address) const noexcept {
  const std::optional<Tag> tag = try_allocation_tag(address);
  return tag.value_or(0);
}

HeapAllocationResult MteEngine::allocate_heap(std::size_t size, Tag tag, std::string label) {
  Address base = align_down(next_heap_address_);
  Address end = 0;
  if (!checked_range(base, size, &end)) {
    HeapAllocationResult result;
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, AccessType::Write,
                        base, size, "automatic heap allocation range overflow");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  Address cursor = end;
  const Address remainder = cursor & static_cast<Address>(kGranuleSize - 1U);
  if (remainder != 0) {
    cursor += static_cast<Address>(kGranuleSize) - remainder;
  }
  next_heap_address_ = cursor;
  return allocate_heap_at(base, size, tag, std::move(label));
}

HeapAllocationResult MteEngine::allocate_heap_at(Address base, std::size_t size, Tag tag,
                                                 std::string label) {
  HeapAllocationResult result;

  if (tag > kMatchAllTag) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, AccessType::Write, base,
                        size, "allocation tag is outside 0x0-0xF");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  base = untag(base);
  Address end = 0;
  if (size == 0 || !checked_range(base, size, &end)) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, AccessType::Write,
                        base, size, "heap allocation requires a non-empty, non-overflowing range");
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  if ((base & static_cast<Address>(kGranuleSize - 1U)) != 0) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, AccessType::Write,
                        base, size, "heap allocation base must be 16-byte aligned");
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  if (region_has_live_heap_overlap(base, size, 0)) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::OverlappingHeapObject, Severity::Error, AccessType::Write,
                        base, size, "heap allocation overlaps a live object");
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  if (region_has_foreign_mapping(base, size)) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::OverlappingHeapObject, Severity::Error, AccessType::Write,
                        base, size, "heap allocation overlaps a live stack or raw mapping");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  const HeapRecord* previous = nullptr;
  for (auto iterator = heaps_.rbegin(); iterator != heaps_.rend(); ++iterator) {
    if (iterator->info.base == base) {
      previous = &(*iterator);
      break;
    }
  }

  std::vector<Tag> history;
  bool reuse_without_rotation = false;
  if (previous != nullptr) {
    history = previous->tag_history;
    reuse_without_rotation = previous->info.tag == tag;
    if (reuse_without_rotation) {
      Diagnostic diagnostic =
          make_diagnostic(DiagnosticCode::TagNotRotatedOnReuse, Severity::Warning,
                          AccessType::Write, base, size,
                          "reused heap address kept the previous allocation tag");
      diagnostic.object = previous->info.id;
      diagnostic.object_base = previous->info.base;
      diagnostic.allocation_tag = tag;
      emit(diagnostic, &result.diagnostics);
    }
  }
  if (!tag_in_history(history, tag)) {
    history.push_back(tag);
  }

  audit_tag_assignment(tag, make_tagged(base, tag), "heap allocation", &result.diagnostics);

  const ObjectId id = next_object_id_++;
  write_tags(base, size, tag, RegionKind::Heap, id, 0);

  HeapRecord record;
  record.info.id = id;
  record.info.base = base;
  record.info.tagged_base = make_tagged(base, tag);
  record.info.size = size;
  record.info.tag = tag;
  record.info.generation = id;
  record.info.live = true;
  record.info.label = std::move(label);
  record.reuse_without_rotation = reuse_without_rotation;
  record.tag_history = std::move(history);
  heaps_.push_back(std::move(record));

  result.ok = true;
  result.id = id;
  result.base = base;
  result.tagged_base = make_tagged(base, tag);
  result.size = size;
  result.tag = tag;
  return result;
}

HeapAllocationResult MteEngine::reallocate_heap(ObjectId id, std::size_t new_size, Tag new_tag,
                                                std::string label) {
  HeapAllocationResult result;
  const HeapRecord* record = find_heap(id);
  if (record == nullptr || !record->info.live) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidHeapObject, Severity::Error, AccessType::Write, 0, 0,
                        "reallocation requires a live heap object");
    diagnostic.object = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  if (new_tag > kMatchAllTag) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, AccessType::Write,
                        record->info.base, new_size, "reallocation tag is outside 0x0-0xF");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  const Address base = record->info.base;
  Address new_end = 0;
  if (new_size == 0 || !checked_range(base, new_size, &new_end) || new_end <= base ||
      region_has_live_heap_overlap(base, new_size, id)) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::OverlappingHeapObject, Severity::Error, AccessType::Write,
                        base, new_size,
                        "reallocation range is empty, overflows, or overlaps another live object");
    diagnostic.object = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  FreeOptions options;
  options.rotate_tag = true;
  options.rotation_tag = new_tag;
  FreeResult freed = free_heap(id, options);
  if (!freed.ok) {
    result.diagnostics = std::move(freed.diagnostics);
    return result;
  }

  result = allocate_heap_at(base, new_size, new_tag, std::move(label));
  result.diagnostics.insert(result.diagnostics.begin(), freed.diagnostics.begin(),
                            freed.diagnostics.end());
  return result;
}

TagUpdateResult MteEngine::retag_heap(ObjectId id, Tag new_tag) {
  TagUpdateResult result;
  HeapRecord* record = find_heap(id);
  if (record == nullptr || !record->info.live) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidHeapObject, Severity::Error, AccessType::Write, 0, 0,
                        "retag requires a live heap object");
    diagnostic.object = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  if (new_tag > kMatchAllTag) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, AccessType::Write,
                        record->info.base, record->info.size, "new tag is outside 0x0-0xF");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  if (record->info.tag == new_tag) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::TagNotRotatedOnRetag, Severity::Warning, AccessType::Write,
                        record->info.base, record->info.size,
                        "retag left the allocation tag unchanged");
    diagnostic.object = id;
    emit(diagnostic, &result.diagnostics);
  }

  audit_tag_assignment(new_tag, make_tagged(record->info.base, new_tag), "heap retag",
                       &result.diagnostics);
  write_tags(record->info.base, record->info.size, new_tag, RegionKind::Heap, id, 0);
  record->info.tag = new_tag;
  record->info.tagged_base = make_tagged(record->info.base, new_tag);
  if (!tag_in_history(record->tag_history, new_tag)) {
    record->tag_history.push_back(new_tag);
  }

  result.ok = true;
  return result;
}

FreeResult MteEngine::free_heap(ObjectId id, const FreeOptions& options) {
  FreeResult result;
  HeapRecord* record = find_heap(id);
  if (record == nullptr || !record->info.live) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidHeapObject, Severity::Error, AccessType::Write, 0, 0,
                        "free requires a live heap object");
    diagnostic.object = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  if (options.rotate_tag && options.rotation_tag > kMatchAllTag) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, AccessType::Write,
                        record->info.base, record->info.size, "free rotation tag is outside 0x0-0xF");
    diagnostic.object = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  bool all_tags_preserved = true;
  Address cursor = align_down(record->info.base);
  const Address last = align_down(record->info.base + record->info.size - 1U);
  for (;;) {
    const auto iterator = granules_.find(cursor);
    if (iterator == granules_.end() || iterator->second.tag != record->info.tag) {
      all_tags_preserved = false;
    }
    if (cursor >= last) {
      break;
    }
    cursor += static_cast<Address>(kGranuleSize);
  }

  if (!options.rotate_tag) {
    if (all_tags_preserved) {
      result.silent_uaf_window = true;
      Diagnostic diagnostic =
          make_diagnostic(DiagnosticCode::SilentUseAfterFreeWindow, Severity::Warning,
                          AccessType::Write, record->info.base, record->info.size,
                          "free preserved the allocation tag; a stale pointer can pass MTE checks");
      diagnostic.object = id;
      diagnostic.object_base = record->info.base;
      diagnostic.allocation_tag = record->info.tag;
      emit(diagnostic, &result.diagnostics);
    }
  } else if (options.rotation_tag == record->info.tag) {
    result.silent_uaf_window = true;
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::TagNotRotatedOnFree, Severity::Warning, AccessType::Write,
                        record->info.base, record->info.size,
                        "free rotation selected the same tag as the live allocation");
    diagnostic.object = id;
    diagnostic.object_base = record->info.base;
    diagnostic.allocation_tag = record->info.tag;
    emit(diagnostic, &result.diagnostics);
  } else {
    write_tags(record->info.base, record->info.size, options.rotation_tag, RegionKind::Heap, id, 0);
    result.tag_rotated = true;
  }

  record->info.live = false;
  record->silent_uaf_window = result.silent_uaf_window;
  result.ok = true;
  return result;
}

std::optional<HeapObject> MteEngine::heap_object(ObjectId id) const {
  const HeapRecord* record = find_heap(id);
  if (record == nullptr) {
    return std::nullopt;
  }
  return record->info;
}

std::vector<HeapObject> MteEngine::heap_objects() const {
  std::vector<HeapObject> objects;
  objects.reserve(heaps_.size());
  for (const HeapRecord& record : heaps_) {
    objects.push_back(record.info);
  }
  return objects;
}

StackFrameResult MteEngine::push_stack_frame(Address base, std::size_t size, Tag tag,
                                             std::string label) {
  StackFrameResult result;
  if (tag > kMatchAllTag) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, AccessType::Write, base,
                        size, "stack tag is outside 0x0-0xF");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  base = untag(base);
  Address end = 0;
  if (size == 0 || !checked_range(base, size, &end)) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, AccessType::Write,
                        base, size, "stack frame requires a non-empty, non-overflowing range");
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  if ((base & static_cast<Address>(kGranuleSize - 1U)) != 0) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, AccessType::Write,
                        base, size, "stack frame base must be 16-byte aligned");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  for (const FrameRecord& frame : frames_) {
    if (!frame.info.live) {
      continue;
    }
    Address frame_end = 0;
    if (checked_range(frame.info.base, frame.info.size, &frame_end) &&
        ranges_overlap(base, end, frame.info.base, frame_end)) {
      Diagnostic diagnostic =
          make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, AccessType::Write,
                          base, size, "stack frame overlaps a live frame");
      diagnostic.frame = frame.info.id;
      emit(diagnostic, &result.diagnostics);
      return result;
    }
  }

  if (region_has_live_heap_overlap(base, size, 0)) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, AccessType::Write,
                        base, size, "stack frame overlaps a live heap object");
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  bool collision = false;
  bool residual = false;
  Address first_residual = 0;
  Address first_collision = 0;
  Address cursor = align_down(base);
  const Address last = align_down(end - 1U);
  for (;;) {
    const auto iterator = granules_.find(cursor);
    if (iterator != granules_.end() && iterator->second.tag != 0) {
      residual = true;
      if (first_residual == 0) {
        first_residual = cursor;
      }
      if (iterator->second.tag == tag) {
        collision = true;
        if (first_collision == 0) {
          first_collision = cursor;
        }
      }
    }
    if (cursor >= last) {
      break;
    }
    cursor += static_cast<Address>(kGranuleSize);
  }

  if (collision) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::StackFrameTagCollision, Severity::Warning,
                        AccessType::Write, first_collision, kGranuleSize,
                        "new stack frame tag collides with a prior frame's uncleared slot tag");
    diagnostic.allocation_tag = tag;
    emit(diagnostic, &result.diagnostics);
  } else if (residual) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::StackSlotTagNotCleared, Severity::Warning,
                        AccessType::Write, first_residual, kGranuleSize,
                        "new stack frame overwrote a non-zero tag left by a returned frame");
    diagnostic.allocation_tag = tag;
    emit(diagnostic, &result.diagnostics);
  }

  audit_tag_assignment(tag, make_tagged(base, tag), "stack frame", &result.diagnostics);
  const FrameId id = next_frame_id_++;
  write_tags(base, size, tag, RegionKind::Stack, 0, id);

  FrameRecord record;
  record.info.id = id;
  record.info.base = base;
  record.info.tagged_base = make_tagged(base, tag);
  record.info.size = size;
  record.info.tag = tag;
  record.info.live = true;
  record.info.label = std::move(label);
  record.collision_risk = collision;
  frames_.push_back(std::move(record));

  result.ok = true;
  result.id = id;
  result.base = base;
  result.tagged_base = make_tagged(base, tag);
  result.size = size;
  result.tag = tag;
  result.collision_risk = collision;
  return result;
}

TagUpdateResult MteEngine::stg(FrameId id, std::size_t offset, Tag tag) {
  TagUpdateResult result;
  FrameRecord* frame = find_frame(id);
  if (frame == nullptr || !frame->info.live) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, AccessType::Write, 0, 0,
                        "STG requires a live stack frame");
    diagnostic.frame = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  if (tag > kMatchAllTag) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, AccessType::Write,
                        frame->info.base, 0, "STG tag is outside 0x0-0xF");
    diagnostic.frame = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  if (offset >= frame->info.size) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::StackOutOfBounds, Severity::Error, AccessType::Write,
                        frame->info.base, offset, "STG offset is outside the stack frame");
    diagnostic.frame = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  const Address address = frame->info.base + offset;
  const Address granule = align_down(address);
  audit_tag_assignment(tag, address, "STG", &result.diagnostics);
  GranuleState& state = granules_[granule];
  state.tag = tag;
  state.kind = RegionKind::Stack;
  state.object = 0;
  state.frame = id;
  result.ok = true;
  return result;
}

TagUpdateResult MteEngine::st2g(FrameId id, std::size_t offset, Tag tag) {
  TagUpdateResult result;
  FrameRecord* frame = find_frame(id);
  if (frame == nullptr || !frame->info.live) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, AccessType::Write, 0, 0,
                        "ST2G requires a live stack frame");
    diagnostic.frame = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  if (tag > kMatchAllTag) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, AccessType::Write,
                        frame->info.base, 0, "ST2G tag is outside 0x0-0xF");
    diagnostic.frame = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  if (offset >= frame->info.size) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::StackOutOfBounds, Severity::Error, AccessType::Write,
                        frame->info.base, offset, "ST2G range exceeds the stack frame");
    diagnostic.frame = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  const Address address = frame->info.base + offset;
  const Address first = align_down(address);
  Address frame_end = 0;
  if (!checked_range(frame->info.base, frame->info.size, &frame_end) ||
      frame_end - first < 2U * kGranuleSize) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::StackOutOfBounds, Severity::Error, AccessType::Write,
                        frame->info.base, offset, "ST2G range exceeds the stack frame");
    diagnostic.frame = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }
  audit_tag_assignment(tag, address, "ST2G", &result.diagnostics);
  for (unsigned index = 0; index < 2U; ++index) {
    GranuleState& state =
        granules_[first + (static_cast<Address>(index) * static_cast<Address>(kGranuleSize))];
    state.tag = tag;
    state.kind = RegionKind::Stack;
    state.object = 0;
    state.frame = id;
  }
  result.ok = true;
  return result;
}

TagUpdateResult MteEngine::clear_stack_tags(FrameId id) {
  TagUpdateResult result;
  FrameRecord* frame = find_frame(id);
  if (frame == nullptr) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, AccessType::Write, 0, 0,
                        "clearing tags requires a known stack frame");
    diagnostic.frame = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  Address end = 0;
  if (!checked_range(frame->info.base, frame->info.size, &end)) {
    result.diagnostics.push_back(
        make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, AccessType::Write,
                        frame->info.base, frame->info.size, "stack frame range overflow"));
    return result;
  }
  Address cursor = align_down(frame->info.base);
  const Address last = align_down(end - 1U);
  for (;;) {
    const auto iterator = granules_.find(cursor);
    if (iterator != granules_.end() && iterator->second.kind == RegionKind::Stack &&
        iterator->second.frame == id) {
      iterator->second.tag = 0;
    }
    if (cursor >= last) {
      break;
    }
    cursor += static_cast<Address>(kGranuleSize);
  }
  result.ok = true;
  return result;
}

StackReturnResult MteEngine::pop_stack_frame(FrameId id, bool clear_tags) {
  StackReturnResult result;
  FrameRecord* frame = find_frame(id);
  if (frame == nullptr || !frame->info.live) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, AccessType::Write, 0, 0,
                        "pop requires a live stack frame");
    diagnostic.frame = id;
    emit(diagnostic, &result.diagnostics);
    return result;
  }

  Address end = 0;
  if (!checked_range(frame->info.base, frame->info.size, &end)) {
    result.diagnostics.push_back(
        make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, AccessType::Write,
                        frame->info.base, frame->info.size, "stack frame range overflow"));
    return result;
  }

  bool clean = true;
  Address first_dirty = 0;
  Address cursor = align_down(frame->info.base);
  const Address last = align_down(end - 1U);
  for (;;) {
    const auto iterator = granules_.find(cursor);
    if (iterator != granules_.end() && iterator->second.kind == RegionKind::Stack &&
        iterator->second.frame == id && iterator->second.tag != 0) {
      clean = false;
      if (first_dirty == 0) {
        first_dirty = cursor;
      }
    }
    if (cursor >= last) {
      break;
    }
    cursor += static_cast<Address>(kGranuleSize);
  }

  if (!clean) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::StackSlotTagNotCleared, Severity::Warning,
                        AccessType::Write, first_dirty, kGranuleSize,
                        "function returned with non-zero allocation tags in its frame");
    diagnostic.frame = id;
    emit(diagnostic, &result.diagnostics);
  }

  if (clear_tags) {
    TagUpdateResult cleared = clear_stack_tags(id);
    result.diagnostics.insert(result.diagnostics.end(), cleared.diagnostics.begin(),
                              cleared.diagnostics.end());
  }

  frame->info.live = false;
  frame->clean_on_return = clean;
  frame->collision_risk = !clean;
  result.ok = true;
  result.clean = clean;
  result.collision_risk = !clean;
  return result;
}

std::optional<StackFrame> MteEngine::stack_frame(FrameId id) const {
  const FrameRecord* frame = find_frame(id);
  if (frame == nullptr) {
    return std::nullopt;
  }
  return frame->info;
}

std::vector<StackFrame> MteEngine::stack_frames() const {
  std::vector<StackFrame> frames;
  frames.reserve(frames_.size());
  for (const FrameRecord& frame : frames_) {
    frames.push_back(frame.info);
  }
  return frames;
}

AccessResult MteEngine::access(Address tagged_address, std::size_t size, AccessType type) {
  return access_impl(tagged_address, size, type, nullptr);
}

AccessResult MteEngine::read(Address tagged_address, std::size_t size) {
  return access(tagged_address, size, AccessType::Read);
}

AccessResult MteEngine::write(Address tagged_address, std::size_t size) {
  return access(tagged_address, size, AccessType::Write);
}

AccessResult MteEngine::copy(Address destination, Address source, std::size_t size) {
  AccessResult source_result = access_impl(source, size, AccessType::Read, nullptr);
  AccessResult destination_result = access_impl(destination, size, AccessType::Write, nullptr);

  AccessResult result;
  result.tag_checked = source_result.tag_checked || destination_result.tag_checked;
  result.tag_violation = source_result.tag_violation || destination_result.tag_violation;
  result.bypassed = source_result.bypassed || destination_result.bypassed;
  result.match_all = source_result.match_all || destination_result.match_all;
  result.diagnostics = std::move(source_result.diagnostics);
  result.diagnostics.insert(result.diagnostics.end(), destination_result.diagnostics.begin(),
                            destination_result.diagnostics.end());

  const bool synchronous =
      source_result.outcome == CheckOutcome::SynchronousFault ||
      destination_result.outcome == CheckOutcome::SynchronousFault;
  const bool asynchronous =
      source_result.outcome == CheckOutcome::AsynchronousFault ||
      destination_result.outcome == CheckOutcome::AsynchronousFault;
  const bool bypassed =
      source_result.outcome == CheckOutcome::Bypassed ||
      destination_result.outcome == CheckOutcome::Bypassed;
  const bool disabled =
      source_result.outcome == CheckOutcome::Disabled ||
      destination_result.outcome == CheckOutcome::Disabled;

  if (synchronous) {
    result.outcome = CheckOutcome::SynchronousFault;
    result.accessed = false;
  } else if (asynchronous) {
    result.outcome = CheckOutcome::AsynchronousFault;
    result.accessed = true;
    result.deferred = true;
  } else if (bypassed) {
    result.outcome = CheckOutcome::Bypassed;
    result.accessed = true;
  } else if (disabled) {
    result.outcome = CheckOutcome::Disabled;
    result.accessed = true;
  } else {
    result.outcome = CheckOutcome::Passed;
    result.accessed = true;
  }
  return result;
}

AccessResult MteEngine::access_heap(ObjectId id, std::int64_t offset, std::size_t size,
                                    AccessType type, std::optional<Tag> pointer_tag) {
  AccessResult result;
  const HeapRecord* record = find_heap(id);
  if (record == nullptr) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidHeapObject, Severity::Error, type, 0, size,
                        "access references an unknown heap object");
    diagnostic.object = id;
    emit(diagnostic, &result.diagnostics);
    result.outcome = CheckOutcome::SynchronousFault;
    result.accessed = false;
    return result;
  }

  const Tag tag = pointer_tag.value_or(record->info.tag);
  if (tag > kMatchAllTag) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidTagUpdate, Severity::Error, type,
                        record->info.base, size, "pointer tag is outside 0x0-0xF");
    diagnostic.object = id;
    emit(diagnostic, &result.diagnostics);
    result.outcome = CheckOutcome::SynchronousFault;
    result.accessed = false;
    return result;
  }

  bool address_ok = false;
  const Address address = signed_address_add(record->info.base, offset, &address_ok);
  if (!address_ok) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, type,
                        record->info.base, size, "heap offset arithmetic overflowed");
    diagnostic.object = id;
    emit(diagnostic, &result.diagnostics);
    result.outcome = CheckOutcome::SynchronousFault;
    result.accessed = false;
    return result;
  }

  return access_impl(make_tagged(address, tag), size, type, record);
}

AccessResult MteEngine::read_heap(ObjectId id, std::int64_t offset, std::size_t size,
                                  std::optional<Tag> pointer_tag) {
  return access_heap(id, offset, size, AccessType::Read, pointer_tag);
}

AccessResult MteEngine::write_heap(ObjectId id, std::int64_t offset, std::size_t size,
                                   std::optional<Tag> pointer_tag) {
  return access_heap(id, offset, size, AccessType::Write, pointer_tag);
}

const std::vector<Diagnostic>& MteEngine::diagnostics() const noexcept {
  return diagnostics_;
}

void MteEngine::clear_diagnostics() {
  diagnostics_.clear();
}

bool MteEngine::checked_range(Address base, std::size_t size, Address* end) noexcept {
  if (end == nullptr || size == 0) {
    return false;
  }
  const Address length = static_cast<Address>(size);
  if (base > std::numeric_limits<Address>::max() - length) {
    return false;
  }
  *end = base + length;
  return true;
}

Address MteEngine::align_down(Address address) noexcept {
  return address & ~static_cast<Address>(kGranuleSize - 1U);
}

bool MteEngine::ranges_overlap(Address a_begin, Address a_end, Address b_begin,
                               Address b_end) noexcept {
  return a_begin < b_end && b_begin < a_end;
}

MteEngine::HeapRecord* MteEngine::find_heap(ObjectId id) {
  for (HeapRecord& record : heaps_) {
    if (record.info.id == id) {
      return &record;
    }
  }
  return nullptr;
}

const MteEngine::HeapRecord* MteEngine::find_heap(ObjectId id) const {
  for (const HeapRecord& record : heaps_) {
    if (record.info.id == id) {
      return &record;
    }
  }
  return nullptr;
}

MteEngine::FrameRecord* MteEngine::find_frame(FrameId id) {
  for (FrameRecord& record : frames_) {
    if (record.info.id == id) {
      return &record;
    }
  }
  return nullptr;
}

const MteEngine::FrameRecord* MteEngine::find_frame(FrameId id) const {
  for (const FrameRecord& record : frames_) {
    if (record.info.id == id) {
      return &record;
    }
  }
  return nullptr;
}

const MteEngine::HeapRecord* MteEngine::find_heap_context(Address begin, Address end) const {
  for (const HeapRecord& record : heaps_) {
    Address object_end = 0;
    if (!record.info.live || !checked_range(record.info.base, record.info.size, &object_end)) {
      continue;
    }
    if (record.info.base <= begin && begin < object_end) {
      return &record;
    }
  }

  for (const HeapRecord& record : heaps_) {
    Address object_end = 0;
    if (!checked_range(record.info.base, record.info.size, &object_end)) {
      continue;
    }
    if (record.info.base <= begin && begin < object_end) {
      return &record;
    }
  }

  for (const HeapRecord& record : heaps_) {
    Address object_end = 0;
    if (!record.info.live || !checked_range(record.info.base, record.info.size, &object_end)) {
      continue;
    }
    if (ranges_overlap(begin, end, record.info.base, object_end)) {
      return &record;
    }
  }

  for (const HeapRecord& record : heaps_) {
    Address object_end = 0;
    if (!checked_range(record.info.base, record.info.size, &object_end)) {
      continue;
    }
    if (ranges_overlap(begin, end, record.info.base, object_end)) {
      return &record;
    }
  }

  for (const HeapRecord& record : heaps_) {
    Address object_end = 0;
    if (!record.info.live || !checked_range(record.info.base, record.info.size, &object_end)) {
      continue;
    }
    const Address rounded_begin = align_down(record.info.base);
    const Address rounded_end = align_down(object_end - 1U) + static_cast<Address>(kGranuleSize);
    if (rounded_begin <= begin && begin <= rounded_end) {
      return &record;
    }
  }

  for (const HeapRecord& record : heaps_) {
    Address object_end = 0;
    if (!checked_range(record.info.base, record.info.size, &object_end)) {
      continue;
    }
    const Address rounded_begin = align_down(record.info.base);
    const Address rounded_end = align_down(object_end - 1U) + static_cast<Address>(kGranuleSize);
    if (rounded_begin <= begin && begin <= rounded_end) {
      return &record;
    }
  }
  return nullptr;
}

void MteEngine::write_tags(Address base, std::size_t size, Tag tag, RegionKind kind, ObjectId object,
                           FrameId frame) {
  Address end = 0;
  if (!checked_range(base, size, &end)) {
    return;
  }
  Address cursor = align_down(base);
  const Address last = align_down(end - 1U);
  for (;;) {
    GranuleState& state = granules_[cursor];
    state.tag = tag;
    state.kind = kind;
    state.object = object;
    state.frame = frame;
    if (cursor >= last) {
      break;
    }
    cursor += static_cast<Address>(kGranuleSize);
  }
}

bool MteEngine::region_has_live_heap_overlap(Address base, std::size_t size,
                                             ObjectId ignore_id) const {
  Address end = 0;
  if (!checked_range(base, size, &end)) {
    return true;
  }
  for (const HeapRecord& record : heaps_) {
    if (!record.info.live || record.info.id == ignore_id) {
      continue;
    }
    Address object_end = 0;
    if (checked_range(record.info.base, record.info.size, &object_end) &&
        ranges_overlap(base, end, record.info.base, object_end)) {
      return true;
    }
  }
  return false;
}

bool MteEngine::region_has_foreign_mapping(Address base, std::size_t size) const {
  Address end = 0;
  if (!checked_range(base, size, &end)) {
    return true;
  }
  Address cursor = align_down(base);
  const Address last = align_down(end - 1U);
  for (;;) {
    const auto iterator = granules_.find(cursor);
    if (iterator != granules_.end()) {
      if (iterator->second.kind == RegionKind::Raw) {
        return true;
      }
      if (iterator->second.kind == RegionKind::Stack) {
        const FrameRecord* frame = find_frame(iterator->second.frame);
        if (frame != nullptr && frame->info.live) {
          return true;
        }
      }
    }
    if (cursor >= last) {
      break;
    }
    cursor += static_cast<Address>(kGranuleSize);
  }
  return false;
}

bool MteEngine::has_match_all_tag(Tag tag) const noexcept {
  return tag == kMatchAllTag && !config_.allow_match_all;
}

void MteEngine::emit(Diagnostic diagnostic, std::vector<Diagnostic>* destination) {
  diagnostics_.push_back(diagnostic);
  if (destination != nullptr) {
    destination->push_back(std::move(diagnostic));
  }
}

void MteEngine::audit_tag_assignment(Tag tag, Address address, const std::string& source,
                                     std::vector<Diagnostic>* destination) {
  if (!has_match_all_tag(tag)) {
    return;
  }
  Diagnostic diagnostic = make_diagnostic(
      DiagnosticCode::MatchAllTagAssigned, Severity::Warning, AccessType::Write, address, 0,
      source + " used match-all tag 0xF without explicit authorization");
  diagnostic.allocation_tag = tag;
  emit(diagnostic, destination);
}

void MteEngine::audit_configuration() {
  if (!config_.audit_configuration) {
    return;
  }
  if (config_.tco_enabled) {
    emit(make_diagnostic(DiagnosticCode::TcoEnabled, Severity::Warning, AccessType::Read, 0, 0,
                         "TCO is enabled: tag-check faults will be bypassed and audited"),
         nullptr);
  }
  if (config_.tcf0 == TagCheckMode::Disabled) {
    emit(make_diagnostic(DiagnosticCode::TagChecksDisabled, Severity::Info, AccessType::Read, 0, 0,
                         "TCF0 is disabled: allocation tags are not enforced"),
         nullptr);
  }
  if (allowed_tag_mask() == 0) {
    emit(make_diagnostic(DiagnosticCode::AllTagsExcluded, Severity::Warning, AccessType::Read, 0,
                         0, "GCR_EL1.Exclude currently leaves no tag available to IRG"),
         nullptr);
  }
}

bool MteEngine::synchronous_for(AccessType type) const noexcept {
  return is_selected_mode(config_.tcf0, type);
}

AccessResult MteEngine::access_impl(Address tagged_address, std::size_t size, AccessType type,
                                    const HeapRecord* forced_heap) {
  AccessResult result;

  Address begin = untag(tagged_address);
  Address end = 0;
  if (size == 0 || !checked_range(begin, size, &end)) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::InvalidAddressRange, Severity::Error, type, begin, size,
                        "memory access requires a non-empty, non-overflowing range");
    emit(diagnostic, &result.diagnostics);
    result.outcome = CheckOutcome::SynchronousFault;
    result.accessed = false;
    result.tag_violation = true;
    return result;
  }

  const Tag logical = logical_tag(tagged_address);
  const bool match_all_override = config_.allow_match_all && logical == kMatchAllTag;
  result.match_all = match_all_override;
  result.tag_checked =
      config_.tcf0 != TagCheckMode::Disabled && !config_.tco_enabled && !match_all_override;
  result.bypassed = config_.tco_enabled || match_all_override;

  if (logical == kMatchAllTag && !config_.allow_match_all) {
    Diagnostic diagnostic =
        make_diagnostic(DiagnosticCode::MatchAllMisuse, Severity::Warning, type, begin, size,
                        "logical match-all tag 0xF was used without explicit authorization");
    diagnostic.granule = align_down(begin);
    diagnostic.logical_tag = logical;
    diagnostic.allocation_tag = allocation_tag_at(begin);
    emit(diagnostic, &result.diagnostics);
  }

  const HeapRecord* heap = forced_heap != nullptr ? forced_heap : find_heap_context(begin, end);
  bool synchronous_fault = false;
  bool asynchronous_fault = false;
  bool uaf_reported = false;

  if (heap != nullptr) {
    if (!heap->info.live) {
      Diagnostic diagnostic =
          make_diagnostic(DiagnosticCode::UseAfterFree, Severity::Error, type, begin, size,
                          "access targets a freed heap object");
      diagnostic.object = heap->info.id;
      diagnostic.object_base = heap->info.base;
      diagnostic.logical_tag = logical;
      emit(diagnostic, &result.diagnostics);
      result.tag_violation = true;
      synchronous_fault = true;
      uaf_reported = true;

      if (heap->silent_uaf_window) {
        Diagnostic silent =
            make_diagnostic(DiagnosticCode::SilentUseAfterFreeWindow, Severity::Warning, type,
                            begin, size, "freed object still carries its live allocation tag");
        silent.object = heap->info.id;
        silent.object_base = heap->info.base;
        silent.allocation_tag = heap->info.tag;
        emit(silent, &result.diagnostics);
      }
    } else {
      if (logical != heap->info.tag && tag_in_history(heap->tag_history, logical)) {
        Diagnostic diagnostic =
            make_diagnostic(DiagnosticCode::StaleTagAfterReuse, Severity::Error, type, begin, size,
                            "pointer carries a historical tag for a reused heap object");
        diagnostic.object = heap->info.id;
        diagnostic.object_base = heap->info.base;
        diagnostic.logical_tag = logical;
        diagnostic.allocation_tag = heap->info.tag;
        emit(diagnostic, &result.diagnostics);
        result.tag_violation = true;
        synchronous_fault = true;
      } else if (logical == heap->info.tag && heap->reuse_without_rotation) {
        Diagnostic diagnostic = make_diagnostic(
            DiagnosticCode::StaleTagAfterReuse, Severity::Warning, type, begin, size,
            "reused object kept its old tag; stale and fresh pointers are indistinguishable");
        diagnostic.object = heap->info.id;
        diagnostic.object_base = heap->info.base;
        diagnostic.logical_tag = logical;
        diagnostic.allocation_tag = heap->info.tag;
        emit(diagnostic, &result.diagnostics);
        result.tag_violation = true;
      }

      if (config_.enforce_object_bounds) {
        Address object_end = 0;
        if (checked_range(heap->info.base, heap->info.size, &object_end)) {
          if (begin < heap->info.base) {
            Diagnostic diagnostic =
                make_diagnostic(DiagnosticCode::HeapUnderflow, Severity::Error, type, begin, size,
                                "access starts before the heap allocation (negative offset)");
            diagnostic.object = heap->info.id;
            diagnostic.object_base = heap->info.base;
            diagnostic.logical_tag = logical;
            emit(diagnostic, &result.diagnostics);
            result.tag_violation = true;
            synchronous_fault = true;
          }
          if (end > object_end) {
            Diagnostic diagnostic =
                make_diagnostic(DiagnosticCode::HeapOverflow, Severity::Error, type, begin, size,
                                "access extends past the heap allocation boundary");
            diagnostic.object = heap->info.id;
            diagnostic.object_base = heap->info.base;
            diagnostic.logical_tag = logical;
            emit(diagnostic, &result.diagnostics);
            result.tag_violation = true;
            synchronous_fault = true;
          }
        }
      }
    }
  }

  Address cursor = align_down(begin);
  const Address last = align_down(end - 1U);
  for (;;) {
    const auto iterator = granules_.find(cursor);
    if (iterator == granules_.end()) {
      Diagnostic diagnostic =
          make_diagnostic(DiagnosticCode::UnmappedMemory, Severity::Error, type, begin, size,
                          "access touches an address without an allocation tag mapping");
      diagnostic.granule = cursor;
      diagnostic.logical_tag = logical;
      emit(diagnostic, &result.diagnostics);
      result.tag_violation = true;
      synchronous_fault = true;
    } else {
      const GranuleState& state = iterator->second;
      if (!uaf_reported && state.kind == RegionKind::Heap && state.object != 0) {
        const HeapRecord* owner = find_heap(state.object);
        if (owner != nullptr && !owner->info.live) {
          Diagnostic diagnostic =
              make_diagnostic(DiagnosticCode::UseAfterFree, Severity::Error, type, begin, size,
                              "cross-granule access reaches a freed heap object");
          diagnostic.granule = cursor;
          diagnostic.object = owner->info.id;
          diagnostic.object_base = owner->info.base;
          diagnostic.logical_tag = logical;
          diagnostic.allocation_tag = state.tag;
          emit(diagnostic, &result.diagnostics);
          result.tag_violation = true;
          synchronous_fault = true;
          uaf_reported = true;
        }
      }

      if (state.kind == RegionKind::Stack && state.frame != 0 && logical == state.tag) {
        const FrameRecord* frame = find_frame(state.frame);
        if (frame != nullptr && frame->collision_risk) {
          Diagnostic diagnostic = make_diagnostic(
              DiagnosticCode::StackFrameTagCollision, Severity::Warning, type, begin, size,
              "stack access matches a tag inherited from an uncleared prior frame");
          diagnostic.granule = cursor;
          diagnostic.frame = state.frame;
          diagnostic.logical_tag = logical;
          diagnostic.allocation_tag = state.tag;
          emit(diagnostic, &result.diagnostics);
          result.tag_violation = true;
        }
      }

      if (logical != state.tag && !match_all_override && config_.tco_enabled) {
        Diagnostic diagnostic =
            make_diagnostic(DiagnosticCode::TcoTagCheckBypassed, Severity::Warning, type, begin,
                            size, "TCO suppressed a logical/allocation tag mismatch");
        diagnostic.granule = cursor;
        diagnostic.logical_tag = logical;
        diagnostic.allocation_tag = state.tag;
        emit(diagnostic, &result.diagnostics);
        result.tag_violation = true;
      } else if (logical != state.tag && !match_all_override &&
                 config_.tcf0 != TagCheckMode::Disabled) {
        Diagnostic diagnostic =
            make_diagnostic(DiagnosticCode::TagMismatch, Severity::Error, type, begin, size,
                            "logical tag does not match the granule allocation tag");
        diagnostic.granule = cursor;
        diagnostic.logical_tag = logical;
        diagnostic.allocation_tag = state.tag;
        if (state.kind == RegionKind::Heap && state.object != 0) {
          const HeapRecord* owner = find_heap(state.object);
          if (owner != nullptr) {
            diagnostic.object = owner->info.id;
            diagnostic.object_base = owner->info.base;
          }
        } else if (state.kind == RegionKind::Stack && state.frame != 0) {
          diagnostic.frame = state.frame;
        }
        emit(diagnostic, &result.diagnostics);
        result.tag_violation = true;
        if (synchronous_for(type)) {
          synchronous_fault = true;
        } else {
          asynchronous_fault = true;
        }
      }
    }

    if (cursor >= last) {
      break;
    }
    cursor += static_cast<Address>(kGranuleSize);
  }

  if (synchronous_fault) {
    result.outcome = CheckOutcome::SynchronousFault;
    result.accessed = false;
  } else if (asynchronous_fault) {
    result.outcome = CheckOutcome::AsynchronousFault;
    result.accessed = true;
    result.deferred = true;
  } else if (config_.tco_enabled || match_all_override) {
    result.outcome = CheckOutcome::Bypassed;
    result.accessed = true;
  } else if (config_.tcf0 == TagCheckMode::Disabled) {
    result.outcome = CheckOutcome::Disabled;
    result.accessed = true;
  } else {
    result.outcome = CheckOutcome::Passed;
    result.accessed = true;
  }
  return result;
}

Address MteEngine::signed_address_add(Address base, std::int64_t offset, bool* ok) const noexcept {
  if (ok == nullptr) {
    return base;
  }
  *ok = true;
  if (offset >= 0) {
    const Address increment = static_cast<Address>(offset);
    if (base > std::numeric_limits<Address>::max() - increment) {
      *ok = false;
      return base;
    }
    return base + increment;
  }

  const std::uint64_t magnitude = static_cast<std::uint64_t>(-(offset + 1)) + 1U;
  if (base < magnitude) {
    *ok = false;
    return base;
  }
  return base - magnitude;
}

}  // namespace mte
