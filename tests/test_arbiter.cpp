// Comprehensive C++17 test suite for the B6700 tag-word isolation arbiter.
// Uses only the standard library and a tiny built-in assertion harness.

#include <b6700.hpp>

#include <cstdio>
#include <string>
#include <vector>

using namespace b6700;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                              \
  do {                                                                                           \
    ++g_checks;                                                                                  \
    if (!(cond)) {                                                                               \
      ++g_failures;                                                                              \
      std::printf("  FAIL %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond);                     \
    }                                                                                            \
  } while (0)

#define CHECK_OK(decision)                                                                       \
  do {                                                                                           \
    Decision _d = (decision);                                                                   \
    ++g_checks;                                                                                  \
    if (!_d) {                                                                                   \
      ++g_failures;                                                                              \
      std::printf("  FAIL %s:%d: expected ALLOW, got %s: %s\n", __FILE__, __LINE__,            \
                  denyReasonName(_d.reason), _d.detail.c_str());                                \
    }                                                                                            \
  } while (0)

#define CHECK_DENY(decision, expectedReason)                                                    \
  do {                                                                                           \
    Decision _d = (decision);                                                                   \
    ++g_checks;                                                                                  \
    if (_d || _d.reason != (expectedReason)) {                                                   \
      ++g_failures;                                                                              \
      std::printf("  FAIL %s:%d: expected DENY %s, got %s (%s): %s\n", __FILE__, __LINE__,    \
                  denyReasonName((expectedReason)), _d ? "ALLOW" : "DENY",                      \
                  denyReasonName(_d.reason), _d.detail.c_str());                                \
    }                                                                                            \
  } while (0)

constexpr uint32_t kMemoryWords = 0x10000;

// Stack layout [0x1000, 0x3000).
constexpr uint32_t kGlobalFrame = 0x1000; // D[1] persistent dictionary env
constexpr uint32_t kOuterFrame = 0x1100;  // level 2
constexpr uint32_t kCurrentFrame = 0x1180; // level 3
constexpr uint32_t kPcwGlobal = 0x1040;
constexpr uint32_t kSirwGlobal = 0x1080;
constexpr uint32_t kOuterData = 0x1110;
constexpr uint32_t kIrwOuter = 0x1120;
constexpr uint32_t kIrwToPcw = 0x11C0;

// Code region [0x8000, 0x9000).
constexpr uint32_t kCodeEntry = 0x8000;

// Descriptor / data region.
constexpr uint32_t kDdA = 0x4000;
constexpr uint32_t kDdDataBase = 0x4100;
constexpr uint32_t kDdRo = 0x4020;
constexpr uint32_t kDdRoDataBase = 0x4200;
constexpr uint32_t kDdBadTag = 0x4030;
constexpr uint32_t kDdMalformed = 0x4040;
constexpr uint32_t kDdRange = 0x4050;
constexpr uint32_t kDdAbsent = 0x4060;

// Attacker-controlled data area.
constexpr uint32_t kForgedMarker = 0x5100;
constexpr uint32_t kForgedPcw = 0x5200;
constexpr uint32_t kEvilPcwDomain = 0x5300;
constexpr uint32_t kSirwStale = 0x5400;
constexpr uint32_t kSirwWrongStack = 0x5410;
constexpr uint32_t kSirwForged = 0x5420;
constexpr uint32_t kIrwBadLevel = 0x5430;
constexpr uint32_t kIrwWild = 0x5440;
constexpr uint32_t kSirwOuter = 0x5450;

ArbiterConfig testConfig() {
  ArbiterConfig config;
  config.memoryWords = kMemoryWords;
  config.stackBase = 0x1000;
  config.stackWords = 0x2000;
  config.codeBase = 0x8000;
  config.codeWords = 0x1000;
  config.stackId = 7;
  return config;
}

// Builds the canonical scenario: persistent D[1] dictionary holding a global
// PCW and an SIRW to it, an outer level-2 frame and a current level-3 frame,
// plus well-formed and malformed descriptors and attacker words.
void setupFixture(TagArbiter& arbiter) {
  CHECK_OK(arbiter.kernelPushFrame(1, 0x100, true));
  CHECK_OK(arbiter.kernelDefinePcw(kPcwGlobal, true, 2, kCodeEntry));
  CHECK_OK(arbiter.kernelDefineCode(kCodeEntry, 0x8000'0000'0000'0000ULL));
  CHECK_OK(arbiter.kernelDefineSirw(kSirwGlobal, 7, kPcwGlobal));

  CHECK_OK(arbiter.kernelPushFrame(2, 0x80, false));
  CHECK_OK(arbiter.kernelInstallData(kOuterData, 0x1111));
  CHECK_OK(arbiter.kernelDefineIrw(kIrwOuter, 2, 0x10));

  CHECK_OK(arbiter.kernelPushFrame(3, 0x80, false));
  CHECK_OK(arbiter.kernelDefineIrw(kIrwToPcw, 1, 0x40));

  for (uint32_t i = 0; i < 16; ++i) {
    CHECK_OK(arbiter.kernelInstallData(kDdDataBase + i, 0x100u + i));
  }
  CHECK_OK(arbiter.kernelDefineDd(kDdA, true, true, kDdDataBase, 16));

  for (uint32_t i = 0; i < 8; ++i) {
    CHECK_OK(arbiter.kernelInstallData(kDdRoDataBase + i, 0x200u + i));
  }
  CHECK_OK(arbiter.kernelDefineDd(kDdRo, true, false, kDdRoDataBase, 8));

  CHECK_OK(arbiter.kernelInstallData(kDdBadTag, 0));
  TaggedWord malformedDd = makeDataDescriptor(true, true, 0x4300, 8);
  malformedDd.setField(40, 1, 1); // reserved bit 40
  CHECK_OK(arbiter.kernelInstall(kDdMalformed, malformedDd));
  CHECK_OK(arbiter.kernelDefineDd(kDdRange, true, true, 0xFFF0, 32));
  CHECK_OK(arbiter.kernelDefineDd(kDdAbsent, false, true, 0x4400, 4));

  CHECK_OK(arbiter.kernelInstallData(kForgedMarker,
                                    makeMscw(3, kCurrentFrame, 64).data));
  CHECK_OK(arbiter.kernelInstallData(kForgedPcw, 0x0F00'0000'0000ULL));
  CHECK_OK(arbiter.kernelInstall(kEvilPcwDomain, makePcw(true, 3, kCodeEntry)));
  CHECK_OK(arbiter.kernelInstallData(0x6000, 0x1234));
}

struct Fixture {
  TagArbiter arbiter;
  Fixture() : arbiter(testConfig()) { setupFixture(arbiter); }
};

void testTagPlaneUnforgeability() {
  std::printf("[test] tag plane unforgeability\n");
  Fixture f;
  TagArbiter& a = f.arbiter;

  CHECK(a.memory()[0x6000].tag == static_cast<uint8_t>(TagCode::Data));

  // Non-privileged full-tag write is rejected and leaves the word intact.
  const TaggedWord forged(0xBEEFULL,
                          static_cast<uint8_t>(TagCode::ProgramControl));
  CHECK_DENY(a.taggedWrite(0x6000, forged, Privilege::User),
             DenyReason::TagForgeDenied);
  CHECK(a.memory()[0x6000] ==
        TaggedWord(0x1234, static_cast<uint8_t>(TagCode::Data)));

  // Tagging a fresh data address as DD from user mode is also impossible.
  CHECK_DENY(a.taggedWrite(0x6001, makeDataDescriptor(true, true, 0x100, 4),
                           Privilege::User),
             DenyReason::TagForgeDenied);
  CHECK(a.memory()[0x6001].tag == static_cast<uint8_t>(TagCode::Data));

  // Ordinary data stores cannot overwrite odd-tag control words.
  CHECK_DENY(a.dataStore(kGlobalFrame, 0x1234, Privilege::User),
             DenyReason::ControlWordProtected);
  CHECK(a.memory()[kGlobalFrame] == makeMscw(1, kNoLink, 0x100));

  CHECK_DENY(a.dataStore(kDdA, 0xDEAD, Privilege::User),
             DenyReason::ControlWordProtected);
  CHECK(a.memory()[kDdA] ==
        makeDataDescriptor(true, true, kDdDataBase, 16));

  CHECK_DENY(a.dataStore(kPcwGlobal, 0xCAFE, Privilege::User),
             DenyReason::ControlWordProtected);
  CHECK(a.memory()[kPcwGlobal] == makePcw(true, 2, kCodeEntry));

  // A normal store to an even-tagged operand word works and preserves tag.
  CHECK_OK(a.dataStore(kDdDataBase, 0x4242, Privilege::User));
  CHECK(a.memory()[kDdDataBase].data == 0x4242);
  CHECK(a.memory()[kDdDataBase].tag == static_cast<uint8_t>(TagCode::Data));

  // The trusted kernel plane is the only tag-write channel.
  CHECK_OK(a.taggedWrite(0x6002, makePcw(true, 0, 0x8000),
                         Privilege::Kernel));
  CHECK(a.memory()[0x6002].tag == static_cast<uint8_t>(TagCode::ProgramControl));

  // Classification matches the modeled hardware tag family.
  CHECK(classifyWord(a.memory()[kGlobalFrame]) == WordClass::Mscw);
  CHECK(classifyWord(a.memory()[kPcwGlobal]) == WordClass::Pcw);
  CHECK(classifyWord(a.memory()[kSirwGlobal]) == WordClass::Sirw);
  CHECK(classifyWord(a.memory()[kIrwOuter]) == WordClass::Irw);
  CHECK(classifyWord(a.memory()[kDdA]) == WordClass::DataDescriptor);
  CHECK(classifyWord(a.memory()[kCodeEntry]) == WordClass::Code);
  CHECK(classifyWord(a.memory()[kForgedPcw]) == WordClass::Data);

  CHECK(static_cast<uint8_t>(TagCode::Data) == 0);
  CHECK(static_cast<uint8_t>(TagCode::Irw) == 1);
  CHECK(static_cast<uint8_t>(TagCode::Control) == 3);
  CHECK(static_cast<uint8_t>(TagCode::Descriptor) == 5);
  CHECK(static_cast<uint8_t>(TagCode::ProgramControl) == 7);
}

void testDescriptorBounds() {
  std::printf("[test] DD base/length bounds\n");
  Fixture f;
  TagArbiter& a = f.arbiter;

  std::vector<uint64_t> values;
  DescriptorRequest readReq{kDdA, 0, 1, AccessMode::Read, Privilege::User};
  CHECK_OK(a.descriptorRead(readReq, &values));
  CHECK(values.size() == 1 && values[0] == 0x100);

  DescriptorRequest lastReq{kDdA, 15, 1, AccessMode::Read, Privilege::User};
  CHECK_OK(a.descriptorRead(lastReq, &values));
  CHECK(values[0] == 0x10F);

  DescriptorRequest edgeReq{kDdA, 14, 2, AccessMode::Read, Privilege::User};
  CHECK_OK(a.descriptorRead(edgeReq, &values)); // indices 14..15 exactly fit
  CHECK(values[0] == 0x10E && values[1] == 0x10F);

  CHECK_DENY(a.descriptorRead({kDdA, 16, 1, AccessMode::Read, Privilege::User},
                              &values),
             DenyReason::DescriptorBounds);
  CHECK_DENY(a.descriptorRead({kDdA, 15, 2, AccessMode::Read, Privilege::User},
                              &values),
             DenyReason::DescriptorBounds);
  CHECK_DENY(a.descriptorRead({kDdA, 0, 17, AccessMode::Read, Privilege::User},
                              &values),
             DenyReason::DescriptorBounds);

  // In-bounds write commits through the writable DD.
  CHECK_OK(a.descriptorWrite({kDdA, 3, 1, AccessMode::Write, Privilege::User},
                             {0xCAFE}));
  CHECK(a.memory()[kDdDataBase + 3].data == 0xCAFE);
  CHECK(a.memory()[kDdDataBase + 3].tag == static_cast<uint8_t>(TagCode::Data));

  // Crossing multi-word write is rejected wholesale: no word changes.
  const ArbiterSnapshot beforeCross = a.snapshot();
  const std::vector<uint64_t> crossing{0x1111, 0x2222, 0x3333, 0x4444};
  CHECK_DENY(a.descriptorWrite(
                 {kDdA, 13, 4, AccessMode::Write, Privilege::User}, crossing),
             DenyReason::DescriptorBounds);
  CHECK(a.snapshot() == beforeCross);
  CHECK(a.memory()[kDdDataBase + 13].data == 0x10D);
  CHECK(a.memory()[kDdDataBase + 14].data == 0x10E);
  CHECK(a.memory()[kDdDataBase + 15].data == 0x10F);
  CHECK(a.memory()[kDdDataBase + 16].data == 0);

  // Read-only DD rejects writes without mutating the target.
  const ArbiterSnapshot beforeRo = a.snapshot();
  CHECK_DENY(a.descriptorWrite(
                 {kDdRo, 0, 1, AccessMode::Write, Privilege::User}, {0xBABE}),
             DenyReason::DescriptorReadOnly);
  CHECK(a.snapshot() == beforeRo);
  CHECK(a.memory()[kDdRoDataBase].data == 0x200);
  CHECK_OK(a.descriptorRead({kDdRo, 7, 1, AccessMode::Read, Privilege::User},
                            &values));
  CHECK(values[0] == 0x207);

  // Descriptor misuse / malformation / range / residency.
  CHECK_DENY(a.checkDescriptor(
                 {kDdBadTag, 0, 1, AccessMode::Read, Privilege::User}),
             DenyReason::TagMismatch);
  CHECK_DENY(a.checkDescriptor(
                 {kDdMalformed, 0, 1, AccessMode::Read, Privilege::User}),
             DenyReason::MalformedControlWord);
  CHECK_DENY(a.checkDescriptor(
                 {kDdRange, 0, 1, AccessMode::Read, Privilege::User}),
             DenyReason::DescriptorRangeInvalid);
  CHECK_DENY(a.checkDescriptor(
                 {kDdAbsent, 0, 1, AccessMode::Read, Privilege::User}),
             DenyReason::DescriptorNotPresent);
  CHECK_DENY(a.checkDescriptor(
                 {kDdA, 0, 0, AccessMode::Read, Privilege::User}),
             DenyReason::InvalidRequest);
  CHECK_DENY(a.descriptorWrite(
                 {kDdA, 0, 2, AccessMode::Write, Privilege::User}, {1}),
             DenyReason::InvalidRequest);

  // DD state itself is untouched by all the failed accesses.
  CHECK(a.memory()[kDdA] == makeDataDescriptor(true, true, kDdDataBase, 16));
  CHECK(a.memory()[kDdRo] == makeDataDescriptor(true, false, kDdRoDataBase, 8));
}

void testSirwCrossLevelConstraints() {
  std::printf("[test] IRW/SIRW cross-lexical-layer constraints\n");
  Fixture f;
  TagArbiter& a = f.arbiter;
  ReferenceResult ref;

  // Un-stuffed IRW couple resolves through D[2] to the outer frame data.
  CHECK_OK(a.resolveReference(kIrwOuter, &ref));
  CHECK(ref.refClass == WordClass::Irw);
  CHECK(ref.targetAddress == kOuterData);
  CHECK(ref.targetWord.data == 0x1111);

  // IRW at current level 3 reaching into the persistent D[1] dictionary PCW.
  CHECK_OK(a.resolveReference(kIrwToPcw, &ref));
  CHECK(ref.targetAddress == kPcwGlobal);
  CHECK(ref.targetWord.tag == static_cast<uint8_t>(TagCode::ProgramControl));
  CHECK(classifyWord(ref.targetWord) == WordClass::Pcw);

  // SIRW crossing from the current chain into the persistent global frame.
  CHECK_OK(a.resolveReference(kSirwGlobal, &ref));
  CHECK(ref.refClass == WordClass::Sirw);
  CHECK(ref.targetAddress == kPcwGlobal);

  // SIRW into an active outer (level-2) frame is allowed.
  CHECK_OK(a.kernelDefineSirw(kSirwOuter, 7, kOuterData));
  CHECK_OK(a.resolveReference(kSirwOuter, &ref));
  CHECK(ref.targetAddress == kOuterData);

  // Build a transient level-4 frame, point an SIRW at its data, then return
  // from it: the frame is extracted and the SIRW must dangle-reject.
  uint32_t staleMscw = 0;
  CHECK_OK(a.kernelPushFrame(4, 0x40, false, &staleMscw));
  CHECK(staleMscw == 0x1200);
  CHECK_OK(a.kernelInstallData(0x1210, 0xCAFE));
  CHECK_OK(a.kernelDefineSirw(kSirwStale, 7, 0x1210));
  CHECK_OK(a.resolveReference(kSirwStale, &ref));
  CHECK(ref.targetAddress == 0x1210);
  CHECK_OK(a.frameReturn());
  CHECK(!a.display().valid(4));
  CHECK_DENY(a.resolveReference(kSirwStale, &ref),
             DenyReason::FrameNotVisible);

  // SIRW naming another stack id is rejected.
  CHECK_OK(a.kernelDefineSirw(kSirwWrongStack, 31, kOuterData));
  CHECK_DENY(a.resolveReference(kSirwWrongStack, &ref),
             DenyReason::StackMismatch);

  // SIRW aimed at attacker-controlled data holding a fake marker is rejected:
  // no active frame interval contains it.
  CHECK_OK(a.kernelDefineSirw(kSirwForged, 7, kForgedMarker));
  CHECK_DENY(a.resolveReference(kSirwForged, &ref),
             DenyReason::FrameNotVisible);

  // IRW naming an unloaded display slot and a wild couple are rejected.
  CHECK_OK(a.kernelDefineIrw(kIrwBadLevel, 30, 0));
  CHECK_DENY(a.resolveReference(kIrwBadLevel, &ref),
             DenyReason::DisplaySlotInvalid);
  CHECK_OK(a.kernelDefineIrw(kIrwWild, 2, 0xFFFFF));
  CHECK_DENY(a.resolveReference(kIrwWild, &ref), DenyReason::InvalidAddress);

  // A tag-0 word presented as a reference is a tag mismatch.
  CHECK_DENY(a.resolveReference(kForgedPcw, &ref), DenyReason::TagMismatch);

  // All rejected resolutions left the reference words and chain intact.
  CHECK(a.display().at(3) == kCurrentFrame);
  CHECK(a.stack().head() == kCurrentFrame);
  CHECK(a.stack().isOnChain(kGlobalFrame));
  CHECK(a.stack().isOnChain(kOuterFrame));
  CHECK(a.memory()[kSirwStale] == makeSirw(7, 0x1210));
}

void testPcwControlledEntry() {
  std::printf("[test] PCW controlled entry and atomic rejection\n");
  Fixture f;
  TagArbiter& a = f.arbiter;

  // Happy path: SIRW/IRW-reachable global PCW enters a new level-2 frame.
  EntryResult entry;
  const EnterRequest call{kPcwGlobal, Privilege::User, 64};
  CHECK_OK(a.enterViaPcw(call, &entry));
  CHECK(entry.pcwAddress == kPcwGlobal);
  CHECK(entry.entryAddress == kCodeEntry);
  CHECK(entry.lexicalLevel == 2);
  CHECK(entry.frameMscwAddress == 0x1200);
  CHECK(entry.callerMscwAddress == kCurrentFrame);
  CHECK(a.memory()[0x1200] == makeMscw(2, kCurrentFrame, 64));
  CHECK(a.display().at(2) == 0x1200);
  CHECK(a.stack().head() == 0x1200);
  CHECK(a.stack().top() == 0x1240);
  CHECK(a.stack().isOnChain(0x1200));
  CHECK(a.stack().isOnChain(kCurrentFrame));
  CHECK(a.stack().isOnChain(kOuterFrame));
  CHECK(a.stack().isOnChain(kGlobalFrame));

  // Return restores the previous D[2] (outer frame) and contracts the stack.
  EntryResult ret;
  CHECK_OK(a.frameReturn(&ret));
  CHECK(ret.frameMscwAddress == 0x1200);
  CHECK(ret.callerMscwAddress == kCurrentFrame);
  CHECK(a.display().at(2) == kOuterFrame);
  CHECK(a.stack().head() == kCurrentFrame);
  CHECK(a.stack().top() == 0x1200);

  // Re-entry reuses the contracted address and registers a fresh marker.
  CHECK_OK(a.enterViaPcw(call, &entry));
  CHECK(entry.frameMscwAddress == 0x1200);
  CHECK(a.stack().markerAt(0x1200) != nullptr);
  CHECK(a.stack().markerAt(0x1200)->active);
  CHECK_OK(a.frameReturn());
  CHECK(a.display().at(2) == kOuterFrame);

  // Recursive same-level entry saves/restores D[3] across two activations.
  CHECK_OK(a.kernelDefinePcw(0x10C0, true, 3, kCodeEntry));
  const EnterRequest recurse{0x10C0, Privilege::User, 32};
  CHECK_OK(a.enterViaPcw(recurse));
  CHECK(a.display().at(3) == 0x1200);
  CHECK(a.stack().head() == 0x1200);
  CHECK_OK(a.enterViaPcw(recurse));
  CHECK(a.display().at(3) == 0x1220);
  CHECK(a.stack().head() == 0x1220);
  CHECK_OK(a.frameReturn());
  CHECK(a.display().at(3) == 0x1200);
  CHECK(a.stack().head() == 0x1200);
  CHECK_OK(a.frameReturn());
  CHECK(a.display().at(3) == kCurrentFrame);
  CHECK(a.stack().head() == kCurrentFrame);
  CHECK(a.stack().top() == 0x1200);

  // ---- Malformed / escaped PCW attempts: each is atomically rejected ----
  Fixture g;
  TagArbiter& bad = g.arbiter;

  CHECK_OK(bad.kernelDefinePcw(0x1090, false, 2, kCodeEntry));
  TaggedWord malformedPcw = makePcw(true, 2, kCodeEntry);
  malformedPcw.setField(30, 1, 1);
  CHECK_OK(bad.kernelInstall(0x1098, malformedPcw));
  CHECK_OK(bad.kernelDefinePcw(0x10A0, true, 2, 0x9000)); // just past code end
  CHECK_OK(bad.kernelInstallData(0x8100, 0));             // tag-0 entry word
  CHECK_OK(bad.kernelDefinePcw(0x10B0, true, 2, 0x8100));

  struct BadCase {
    const char* name;
    EnterRequest request;
    DenyReason reason;
  };
  const BadCase cases[] = {
      {"tag-0 forged PCW in user data", {kForgedPcw, Privilege::User, 64},
       DenyReason::TagMismatch},
      {"well-formed PCW outside visible domain",
       {kEvilPcwDomain, Privilege::User, 64},
       DenyReason::PcwEnvironmentNotVisible},
      {"PCW targeting a DD word", {kDdA, Privilege::User, 64},
       DenyReason::TagMismatch},
      {"PCW with P=0 inside domain", {0x1090, Privilege::User, 64},
       DenyReason::PcwNotPresent},
      {"PCW with reserved bits set", {0x1098, Privilege::User, 64},
       DenyReason::PcwMalformed},
      {"PCW entry past code region", {0x10A0, Privilege::User, 64},
       DenyReason::PcwEntryOutOfRange},
      {"PCW entry points at non-code word", {0x10B0, Privilege::User, 64},
       DenyReason::PcwEntryNotCode},
      {"activation too large for stack",
       {kPcwGlobal, Privilege::User, 0x4000}, DenyReason::StackOverflow},
      {"zero frame size", {kPcwGlobal, Privilege::User, 0},
       DenyReason::InvalidRequest},
      {"PCW address out of memory", {0xFFFFF, Privilege::User, 64},
       DenyReason::InvalidAddress},
  };
  for (const BadCase& tc : cases) {
    const ArbiterSnapshot before = bad.snapshot();
    Decision decision = bad.enterViaPcw(tc.request);
    CHECK_DENY(decision, tc.reason);
    CHECK(bad.snapshot() == before);
    std::printf("    rejected %-42s -> %s\n", tc.name,
                 denyReasonName(tc.reason));
  }

  // The good PCW path still works on the same arbiter after the attack batch.
  CHECK_OK(bad.enterViaPcw({kPcwGlobal, Privilege::User, 64}));
  CHECK(bad.stack().head() == 0x1200);
}

void testAtomicRejectionBatchAndCheckpoint() {
  std::printf("[test] atomic rejection batch + snapshot restore\n");
  Fixture f;
  TagArbiter& a = f.arbiter;

  const ArbiterSnapshot before = a.snapshot();
  ReferenceResult ref;
  std::vector<uint64_t> values;

  // A broad mix of every attack class; every call must deny and the complete
  // state (tag plane, data, D0..D31, MSCW chain/top) must remain identical.
  CHECK_DENY(a.taggedWrite(0x6000, makePcw(true, 7, 0x8000), Privilege::User),
             DenyReason::TagForgeDenied);
  CHECK_DENY(a.dataStore(kGlobalFrame, 1, Privilege::User),
             DenyReason::ControlWordProtected);
  CHECK_DENY(a.dataStore(kDdA, 1, Privilege::User),
             DenyReason::ControlWordProtected);
  CHECK_DENY(a.descriptorWrite({kDdA, 15, 2, AccessMode::Write, Privilege::User},
                               {1, 2}),
             DenyReason::DescriptorBounds);
  CHECK_DENY(a.descriptorWrite({kDdRo, 0, 1, AccessMode::Write, Privilege::User},
                               {1}),
             DenyReason::DescriptorReadOnly);
  CHECK_DENY(a.resolveReference(kSirwStale, &ref), DenyReason::TagMismatch);
  CHECK_DENY(a.resolveReference(kForgedPcw, &ref), DenyReason::TagMismatch);
  CHECK_DENY(a.enterViaPcw({kForgedPcw, Privilege::User, 64}),
             DenyReason::TagMismatch);
  CHECK_DENY(a.enterViaPcw({kEvilPcwDomain, Privilege::User, 64}),
             DenyReason::PcwEnvironmentNotVisible);

  CHECK(a.snapshot() == before);

  // Return on a freshly initialized stack with no frame is rejected.
  TagArbiter emptyStack(testConfig());
  CHECK_DENY(emptyStack.frameReturn(), DenyReason::NoActiveFrame);

  CHECK(a.snapshot() == before);

  // Snapshot/restore rollback boundary works for a successful mutation too.
  const uint64_t fpBefore = a.fingerprint();
  CHECK_OK(a.enterViaPcw({kPcwGlobal, Privilege::User, 64}));
  CHECK(a.fingerprint() != fpBefore);
  a.restore(before);
  CHECK(a.snapshot() == before);
  CHECK(a.fingerprint() == fpBefore);
}

} // namespace

int main() {
  std::printf("B6700 tag-word isolation arbiter test suite\n");
  testTagPlaneUnforgeability();
  testDescriptorBounds();
  testSirwCrossLevelConstraints();
  testPcwControlledEntry();
  testAtomicRejectionBatchAndCheckpoint();
  std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
