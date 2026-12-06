#ifndef B6700_ARBITER_HPP
#define B6700_ARBITER_HPP

#include "memory.hpp"
#include "stack.hpp"

#include <vector>

namespace b6700 {

// Request for a PCW-controlled procedure entry. The call subsystem supplies
// the PCW address it reached (via value call / ENTR / IRW-SIRW indirection)
// and the activation size in words known from the procedure's code.
struct EnterRequest {
  uint32_t pcwAddress = 0;
  Privilege privilege = Privilege::User;
  uint32_t frameWords = 64;
};

struct EntryResult {
  uint32_t pcwAddress = 0;
  PcwImage pcw;
  uint32_t entryAddress = 0;
  uint8_t lexicalLevel = 0;
  uint32_t frameMscwAddress = 0;
  uint32_t callerMscwAddress = kNoLink;
};

struct ReferenceResult {
  uint32_t refAddress = 0;
  WordClass refClass = WordClass::Unknown;
  uint32_t targetAddress = 0;
  TaggedWord targetWord;
};

struct DescriptorRequest {
  uint32_t ddAddress = 0;
  uint32_t index = 0;   // element index relative to DD base
  uint32_t count = 1;   // number of 48-bit words touched
  AccessMode mode = AccessMode::Read;
  Privilege privilege = Privilege::User;
};

// Full engine state checkpoint. Used by the embedding kernel for rollback
// boundaries and by the test suite to prove atomic rejection.
struct ArbiterSnapshot {
  ArbiterConfig config;
  TaggedMemory::Snapshot memory;
  DisplayFile::Snapshot display;
  MarkStack::Snapshot stack;

  bool operator==(const ArbiterSnapshot& other) const noexcept {
    return config.memoryWords == other.config.memoryWords
           && config.stackBase == other.config.stackBase
           && config.stackWords == other.config.stackWords
           && config.codeBase == other.config.codeBase
           && config.codeWords == other.config.codeWords
           && config.stackId == other.config.stackId
           && config.enforceCodeTagOnEntry == other.config.enforceCodeTagOnEntry
           && memory == other.memory && display == other.display
           && stack == other.stack;
  }
};

// TagArbiter is the single trusted arbitration core embedded in the B6700
// simulation kernel. The memory-execution subsystem routes every tagged
// access through it; the procedure-call subsystem routes PCW entry/return
// through it. All public mutating operations validate the complete request
// against current tag/descriptor/display/chain state before touching state,
// so a denial is atomic: memory tags/data, descriptors, D registers and the
// MSCW chain are all left exactly as they were.
class TagArbiter {
public:
  explicit TagArbiter(ArbiterConfig config = {})
      : config_(config),
        memory_(config.memoryWords),
        stack_(config.stackBase, config.stackWords) {}

  const ArbiterConfig& config() const noexcept { return config_; }
  TaggedMemory& memory() noexcept { return memory_; }
  const TaggedMemory& memory() const noexcept { return memory_; }
  DisplayFile& display() noexcept { return display_; }
  const DisplayFile& display() const noexcept { return display_; }
  MarkStack& stack() noexcept { return stack_; }
  const MarkStack& stack() const noexcept { return stack_; }

  ArbiterSnapshot snapshot() const {
    return ArbiterSnapshot{config_, memory_.snapshot(), display_.snapshot(),
                           stack_.snapshot()};
  }

  void restore(const ArbiterSnapshot& snapshot) {
    config_ = snapshot.config;
    memory_.restore(snapshot.memory);
    display_.restore(snapshot.display);
    stack_.restore(snapshot.stack);
  }

  uint64_t fingerprint() const noexcept {
    return memory_.fingerprint()
           ^ (display_.fingerprint() + 0x9e3779b97f4a7c15ULL)
           ^ (stack_.fingerprint() + 0xbf58476d1ce4e5b9ULL);
  }

  // =========================================================================
  // Trusted kernel / hardware-microcode plane
  //
  // These model hardware tag placement and OS/loader construction of
  // descriptors, control words and frames. They are the ONLY channel that may
  // write the 3-bit tag plane.
  // =========================================================================
  Decision kernelInstall(uint32_t address, const TaggedWord& word) {
    if (!memory_.inBounds(address)) {
      return Decision::deny(DenyReason::InvalidAddress,
                             "kernel install address outside memory");
    }
    memory_.install(address, word);
    return Decision::allow();
  }

  Decision kernelInstallData(uint32_t address, uint64_t data48) {
    if (!memory_.inBounds(address)) {
      return Decision::deny(DenyReason::InvalidAddress,
                             "kernel data install address outside memory");
    }
    memory_.install(address, TaggedWord(data48,
                                        static_cast<uint8_t>(TagCode::Data)));
    return Decision::allow();
  }

  Decision kernelDefineDd(uint32_t address, bool present, bool writable,
                          uint32_t base, uint32_t length,
                          unsigned elemCode = 0) {
    return kernelInstall(address,
                         makeDataDescriptor(present, writable, base, length,
                                            elemCode));
  }

  Decision kernelDefinePcw(uint32_t address, bool present, uint8_t level,
                           uint32_t entry) {
    return kernelInstall(address, makePcw(present, level, entry));
  }

  Decision kernelDefineIrw(uint32_t address, uint8_t level,
                           uint32_t displacement) {
    return kernelInstall(address, makeIrw(level, displacement));
  }

  Decision kernelDefineSirw(uint32_t address, uint8_t stackId,
                            uint32_t absoluteAddress) {
    return kernelInstall(address, makeSirw(stackId, absoluteAddress));
  }

  Decision kernelDefineCode(uint32_t address, uint64_t syllableBits = 0) {
    return kernelInstall(address, makeCodeWord(syllableBits));
  }

  // Hardware MSCW insertion for bootstrap / pre-existing frames (the normal
  // procedure-entry path is enterViaPcw). Links to the current chain head,
  // saves the previous D[level] value and loads D[level] with the new marker.
  Decision kernelPushFrame(uint8_t level, uint32_t extent, bool persistent,
                           uint32_t* mscwAddressOut = nullptr) {
    if (level >= kDisplayCount) {
      return Decision::deny(DenyReason::LexicalLevelInvalid,
                             "frame lexical level outside D0..D31");
    }
    if (extent == 0) {
      return Decision::deny(DenyReason::InvalidRequest,
                             "frame extent must include the MSCW word");
    }
    if (!stack_.hasRoom(extent)) {
      return Decision::deny(DenyReason::StackOverflow,
                             "frame does not fit the mark-stack region");
    }
    const uint32_t link = stack_.head();
    const bool savedValid = display_.valid(level);
    const uint32_t savedDisplay = display_.at(level);
    const uint32_t mscwAddress = stack_.allocate(
        level, link, extent, savedDisplay, savedValid, persistent);
    memory_.install(mscwAddress, makeMscw(level, link, extent));
    display_.set(level, mscwAddress);
    if (mscwAddressOut != nullptr) *mscwAddressOut = mscwAddress;
    return Decision::allow();
  }

  // Procedure-return / stack cut-back: verifies the head MSCW against the
  // registry and memory tag, restores D[level] and contracts the stack.
  Decision frameReturn(EntryResult* returnedFrame = nullptr) {
    const uint32_t head = stack_.head();
    if (head == kNoLink) {
      return Decision::deny(DenyReason::NoActiveFrame,
                             "return with empty mark stack");
    }
    const FrameMarker* marker = stack_.markerAt(head);
    if (marker == nullptr || !marker->active) {
      return Decision::deny(DenyReason::ChainCorrupt,
                             "head MSCW has no active registry record");
    }
    const TaggedWord mscwWord = memory_[head];
    if (mscwWord.tag != static_cast<uint8_t>(TagCode::Control)) {
      return Decision::deny(DenyReason::MalformedControlWord,
                             "head marker word lost its tag-3 MSCW tag");
    }
    const MscwImage image = parseMscw(mscwWord);
    if (!image.canonical || image.ctype != kCtlTypeMscw) {
      return Decision::deny(DenyReason::MalformedControlWord,
                             "head marker is not a canonical MSCW");
    }
    if (image.level != marker->level || image.link != marker->link
        || image.delta != marker->extent) {
      return Decision::deny(DenyReason::ChainCorrupt,
                             "MSCW fields disagree with the frame registry");
    }
    const uint8_t level = marker->level;
    const uint32_t newHead = marker->link;
    if (marker->savedDisplayValid) {
      display_.set(level, marker->savedDisplay);
    } else {
      display_.clear(level);
    }
    stack_.releaseHead();
    stack_.setHead(newHead);
    if (returnedFrame != nullptr) {
      returnedFrame->frameMscwAddress = head;
      returnedFrame->lexicalLevel = level;
      returnedFrame->callerMscwAddress = newHead;
    }
    return Decision::allow();
  }

  // =========================================================================
  // Tag-plane / word-write arbitration (memory execution subsystem)
  // =========================================================================

  // Full tagged-word write channel. In the real hardware the 3 tag bits are
  // not part of the programmer-visible 48-bit store data and odd control tags
  // are read-only to user code. A User request that carries a tag is therefore
  // always rejected before any state change.
  Decision taggedWrite(uint32_t address, const TaggedWord& proposed,
                       Privilege privilege) {
    if (!memory_.inBounds(address)) {
      return Decision::deny(DenyReason::InvalidAddress,
                             "tagged write address outside memory");
    }
    if (privilege == Privilege::User) {
      return Decision::deny(
          DenyReason::TagForgeDenied,
          "non-privileged instruction may not write the 3-bit tag plane "
          "(proposed tag=" + std::to_string(proposed.tag) + ")");
    }
    memory_.install(address, proposed);
    return Decision::allow();
  }

  // Ordinary 48-bit operand store. The tag plane is preserved. A user store
  // targeting an odd-tagged control/descriptor word is rejected, so a program
  // cannot overwrite a DD/PCW/MSCW/IRW through the data path.
  Decision dataStore(uint32_t address, uint64_t data48, Privilege privilege) {
    if (!memory_.inBounds(address)) {
      return Decision::deny(DenyReason::InvalidAddress,
                             "data store address outside memory");
    }
    if (privilege == Privilege::User &&
        isHardwareControlTag(memory_[address].tag)) {
      return Decision::deny(
          DenyReason::ControlWordProtected,
          "user data store targets hardware control word tag="
              + std::to_string(memory_[address].tag) + " at 0x"
              + toHex(address));
    }
    memory_.writeDataBits(address, data48);
    return Decision::allow();
  }

  // Bounds-checked word read used by the execution subsystem.
  Decision readWord(uint32_t address, TaggedWord* out,
                    Privilege /*privilege*/ = Privilege::User) const {
    if (!memory_.inBounds(address)) {
      return Decision::deny(DenyReason::InvalidAddress,
                             "read address outside memory");
    }
    if (out != nullptr) *out = memory_[address];
    return Decision::allow();
  }

  // =========================================================================
  // DD base/length bound arbitration
  // =========================================================================
  Decision checkDescriptor(const DescriptorRequest& request,
                          DdImage* ddOut = nullptr,
                          uint32_t* startOut = nullptr,
                          uint32_t* endOut = nullptr) const {
    if (!memory_.inBounds(request.ddAddress)) {
      return Decision::deny(DenyReason::InvalidAddress,
                             "DD address outside memory");
    }
    if (request.count == 0) {
      return Decision::deny(DenyReason::InvalidRequest,
                             "descriptor access count must be nonzero");
    }
    const TaggedWord descriptorWord = memory_[request.ddAddress];
    if (descriptorWord.tag != static_cast<uint8_t>(TagCode::Descriptor)) {
      return Decision::deny(
          DenyReason::TagMismatch,
          "address 0x" + toHex(request.ddAddress)
              + " does not carry DD tag 5 (actual tag="
              + std::to_string(descriptorWord.tag) + ")");
    }
    const DdImage dd = parseDataDescriptor(descriptorWord);
    if (!dd.canonical) {
      return Decision::deny(DenyReason::MalformedControlWord,
                             "DD has nonzero reserved field bits");
    }
    if (!dd.present) {
      return Decision::deny(DenyReason::DescriptorNotPresent,
                             "DD presence bit P is clear (offline/non-resident)");
    }
    const uint64_t regionEnd = static_cast<uint64_t>(dd.base) + dd.length;
    if (dd.base >= memory_.size() || regionEnd > memory_.size()) {
      return Decision::deny(DenyReason::DescriptorRangeInvalid,
                             "DD base+length exceeds modeled memory");
    }
    const uint64_t start = static_cast<uint64_t>(dd.base) + request.index;
    const uint64_t end = start + request.count;
    if (start > memory_.size() || end > regionEnd) {
      return Decision::deny(
          DenyReason::DescriptorBounds,
          "access [" + std::to_string(request.index) + ",+"
              + std::to_string(request.count) + ") outside DD length "
              + std::to_string(dd.length) + " (base=0x" + toHex(dd.base)
              + ")");
    }
    if (request.mode == AccessMode::Write && !dd.writable) {
      return Decision::deny(DenyReason::DescriptorReadOnly,
                             "DD W bit clear: write access denied");
    }
    if (ddOut != nullptr) *ddOut = dd;
    if (startOut != nullptr) *startOut = static_cast<uint32_t>(start);
    if (endOut != nullptr) *endOut = static_cast<uint32_t>(end);
    return Decision::allow();
  }

  Decision descriptorRead(const DescriptorRequest& request,
                          std::vector<uint64_t>* values) const {
    uint32_t start = 0;
    const Decision check = checkDescriptor(request, nullptr, &start, nullptr);
    if (!check) return check;
    if (values != nullptr) {
      values->resize(request.count);
      for (uint32_t i = 0; i < request.count; ++i) {
        (*values)[i] = memory_[start + i].data;
      }
    }
    return Decision::allow();
  }

  // Whole-range validation happens before any word is written, so a crossing
  // or read-only write is atomic: no element of the target range changes.
  Decision descriptorWrite(const DescriptorRequest& request,
                           const std::vector<uint64_t>& values) {
    if (values.size() != request.count) {
      return Decision::deny(DenyReason::InvalidRequest,
                             "value count does not match descriptor request");
    }
    uint32_t start = 0;
    const Decision check = checkDescriptor(request, nullptr, &start, nullptr);
    if (!check) return check;
    for (uint32_t i = 0; i < request.count; ++i) {
      memory_.writeDataBits(start + i, values[i]);
    }
    return Decision::allow();
  }

  // =========================================================================
  // IRW / SIRW cross-lexical-layer reference arbitration
  // =========================================================================
  Decision resolveReference(uint32_t refAddress, ReferenceResult* result,
                            Privilege /*privilege*/ = Privilege::User) const {
    if (!memory_.inBounds(refAddress)) {
      return Decision::deny(DenyReason::InvalidAddress,
                             "reference word address outside memory");
    }
    const TaggedWord referenceWord = memory_[refAddress];
    if (referenceWord.tag != static_cast<uint8_t>(TagCode::Irw)) {
      return Decision::deny(
          DenyReason::TagMismatch,
          "reference address 0x" + toHex(refAddress)
              + " does not carry IRW/SIRW tag 1 (actual tag="
              + std::to_string(referenceWord.tag) + ")");
    }
    const IrwImage irw = parseIrw(referenceWord);
    if (!irw.canonical) {
      return Decision::deny(DenyReason::MalformedControlWord,
                             "IRW/SIRW has nonzero reserved field bits");
    }

    uint32_t targetAddress = 0;
    const WordClass refClass =
        irw.stuffed ? WordClass::Sirw : WordClass::Irw;

    if (!irw.stuffed) {
      // Un-stuffed IRW: (level, displacement) couple resolved through D[level].
      const uint8_t level = irw.levelOrStack;
      if (level >= kDisplayCount) {
        return Decision::deny(DenyReason::LexicalLevelInvalid,
                               "IRW lexical level outside D0..D31");
      }
      if (!display_.valid(level)) {
        return Decision::deny(DenyReason::DisplaySlotInvalid,
                               "D[" + std::to_string(level)
                                   + "] has no active frame");
      }
      const uint32_t mscwAddress = display_.at(level);
      const FrameMarker* marker = stack_.markerAt(mscwAddress);
      if (marker == nullptr || !marker->active || marker->level != level) {
        return Decision::deny(DenyReason::FrameNotVisible,
                               "D[" + std::to_string(level)
                                   + "] names an inactive/foreign MSCW");
      }
      if (!stack_.isOnChain(mscwAddress)) {
        return Decision::deny(DenyReason::FrameNotVisible,
                               "display frame is off the active MSCW chain");
      }
      const uint64_t target =
          static_cast<uint64_t>(mscwAddress) + irw.payload;
      if (target > memory_.size() || !memory_.inBounds(static_cast<uint32_t>(target))) {
        return Decision::deny(DenyReason::InvalidAddress,
                               "IRW couple resolves outside memory");
      }
      targetAddress = static_cast<uint32_t>(target);
    } else {
      // Stuffed SIRW: explicit stack id + absolute address. The target must
      // lie inside an active frame that is reachable on the current chain;
      // stale extracted frames, foreign stacks and arbitrary data addresses
      // are all rejected.
      if (irw.levelOrStack != config_.stackId) {
        return Decision::deny(DenyReason::StackMismatch,
                               "SIRW stack id "
                                   + std::to_string(irw.levelOrStack)
                                   + " != current stack "
                                   + std::to_string(config_.stackId));
      }
      targetAddress = irw.payload;
      if (!memory_.inBounds(targetAddress)) {
        return Decision::deny(DenyReason::InvalidAddress,
                               "SIRW absolute address outside memory");
      }
      const FrameMarker* owner = stack_.activeFrameContaining(targetAddress);
      if (owner == nullptr) {
        return Decision::deny(DenyReason::FrameNotVisible,
                               "SIRW target 0x" + toHex(targetAddress)
                                   + " is not inside any active stack frame");
      }
      if (!stack_.isOnChain(owner->mscwAddress)) {
        return Decision::deny(DenyReason::FrameNotVisible,
                               "SIRW target frame is outside the current "
                               "lexical/MSCw visibility chain");
      }
    }

    if (result != nullptr) {
      result->refAddress = refAddress;
      result->refClass = refClass;
      result->targetAddress = targetAddress;
      result->targetWord = memory_[targetAddress];
    }
    return Decision::allow();
  }

  // =========================================================================
  // PCW controlled entry switching
  // =========================================================================
  Decision checkPcwEntry(const EnterRequest& request,
                         EntryResult* plan = nullptr) const {
    if (!memory_.inBounds(request.pcwAddress)) {
      return Decision::deny(DenyReason::InvalidAddress,
                             "PCW address outside memory");
    }
    if (request.frameWords == 0) {
      return Decision::deny(DenyReason::InvalidRequest,
                             "entry activation size must be nonzero");
    }
    const TaggedWord pcwWord = memory_[request.pcwAddress];
    if (pcwWord.tag != static_cast<uint8_t>(TagCode::ProgramControl)) {
      return Decision::deny(
          DenyReason::TagMismatch,
          "entry word at 0x" + toHex(request.pcwAddress)
              + " is not a PCW (tag=" + std::to_string(pcwWord.tag)
              + "); data/control words cannot be entered as procedures");
    }
    const PcwImage pcw = parsePcw(pcwWord);
    if (!pcw.canonical) {
      return Decision::deny(DenyReason::PcwMalformed,
                             "PCW reserved field bits are nonzero");
    }
    if (!pcw.present) {
      return Decision::deny(DenyReason::PcwNotPresent,
                             "PCW presence bit P is clear");
    }
    if (pcw.level >= kDisplayCount) {
      return Decision::deny(DenyReason::LexicalLevelInvalid,
                             "PCW lexical level outside D0..D31");
    }

    // The PCW itself must live in the current visibility domain: inside an
    // active frame on the MSCW chain (a procedure declaration in the current
    // environment) or the persistent global/dictionary frame. A PCW planted
    // in private user data or a dead frame is a forgery attempt.
    const FrameMarker* owner =
        stack_.activeFrameContaining(request.pcwAddress);
    if (owner == nullptr || !stack_.isOnChain(owner->mscwAddress)) {
      return Decision::deny(DenyReason::PcwEnvironmentNotVisible,
                             "PCW at 0x" + toHex(request.pcwAddress)
                                 + " lies outside the active lexical stack "
                                   "frame domain");
    }

    if (pcw.entry < config_.codeBase
        || pcw.entry >= static_cast<uint64_t>(config_.codeBase)
                               + config_.codeWords) {
      return Decision::deny(DenyReason::PcwEntryOutOfRange,
                             "PCW entry 0x" + toHex(pcw.entry)
                                 + " outside configured code region");
    }
    if (config_.enforceCodeTagOnEntry
        && memory_[pcw.entry].tag != static_cast<uint8_t>(TagCode::Control)) {
      return Decision::deny(DenyReason::PcwEntryNotCode,
                             "PCW entry word does not carry tag-3 code");
    }
    if (!stack_.hasRoom(request.frameWords)) {
      return Decision::deny(DenyReason::StackOverflow,
                             "new activation does not fit the stack region");
    }
    if (stack_.head() == kNoLink) {
      return Decision::deny(DenyReason::NoActiveFrame,
                             "PCW entry requires a current mark-stack context");
    }

    if (plan != nullptr) {
      plan->pcwAddress = request.pcwAddress;
      plan->pcw = pcw;
      plan->entryAddress = pcw.entry;
      plan->lexicalLevel = pcw.level;
      plan->frameMscwAddress = stack_.top();
      plan->callerMscwAddress = stack_.head();
    }
    return Decision::allow();
  }

  // Validates then commits the controlled entry: inserts the new MSCW at the
  // stack top, links it to the caller marker, saves/restores D[level] across
  // recursion and loads the display slot. No state is touched on denial.
  Decision enterViaPcw(const EnterRequest& request,
                      EntryResult* result = nullptr) {
    EntryResult plan;
    const Decision check = checkPcwEntry(request, &plan);
    if (!check) return check;

    const uint8_t level = plan.lexicalLevel;
    const uint32_t newMscwAddress = stack_.top();
    const uint32_t callerAddress = stack_.head();
    const bool savedDisplayValid = display_.valid(level);
    const uint32_t savedDisplay = display_.at(level);

    stack_.allocate(level, callerAddress, request.frameWords, savedDisplay,
                    savedDisplayValid, /*persistent=*/false);
    memory_.install(newMscwAddress,
                     makeMscw(level, callerAddress, request.frameWords));
    display_.set(level, newMscwAddress);

    if (result != nullptr) *result = plan;
    return Decision::allow();
  }

private:
  static std::string toHex(uint32_t value) {
    static const char digits[] = "0123456789abcdef";
    char buffer[9];
    for (int i = 7; i >= 0; --i) {
      buffer[i] = digits[value & 0xFu];
      value >>= 4;
    }
    buffer[8] = '\0';
    return std::string(buffer);
  }

  ArbiterConfig config_;
  TaggedMemory memory_;
  DisplayFile display_;
  MarkStack stack_;
};

} // namespace b6700
#endif
