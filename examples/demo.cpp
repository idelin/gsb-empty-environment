// End-to-end walkthrough of the B6700 tag-word isolation arbiter.
// It builds a small but realistic lexical stack, then exercises the four
// protected channels and prints every arbitration decision. Exits nonzero if
// any expected security invariant fails.

#include <b6700.hpp>

#include <cstdio>
#include <vector>

using namespace b6700;

namespace {
int failures = 0;

void expectAllow(const char* label, const Decision& decision) {
  std::printf("  [ALLOW] %-46s %s\n", label,
              decision.allowed ? "" : decision.detail.c_str());
  if (!decision) {
    ++failures;
    std::printf("          expected ALLOW but got %s: %s\n",
                denyReasonName(decision.reason), decision.detail.c_str());
  }
}

void expectDeny(const char* label, const Decision& decision,
                DenyReason expected) {
  const bool ok = !decision && decision.reason == expected;
  std::printf("  [DENY ] %-46s -> %s%s\n", label,
              denyReasonName(decision.reason),
              ok ? "" : "  (UNEXPECTED RESULT)");
  if (!ok) {
    ++failures;
    std::printf("          expected %s, detail: %s\n",
                denyReasonName(expected), decision.detail.c_str());
  }
}
} // namespace

int main() {
  std::printf("=== B6700/B7700 tag-word isolation arbiter demo ===\n");

  ArbiterConfig config;
  config.memoryWords = 0x10000;
  config.stackBase = 0x1000;
  config.stackWords = 0x2000;
  config.codeBase = 0x8000;
  config.codeWords = 0x1000;
  config.stackId = 7;
  TagArbiter arbiter(config);

  std::printf("\n-- kernel/hardware plane: build tagged world --\n");
  expectAllow("persistent D[1] dictionary frame",
              arbiter.kernelPushFrame(1, 0x100, true));
  expectAllow("global PCW @0x1040 -> code 0x8000 (level 2)",
              arbiter.kernelDefinePcw(0x1040, true, 2, 0x8000));
  expectAllow("tag-3 code entry @0x8000",
              arbiter.kernelDefineCode(0x8000));
  expectAllow("SIRW @0x1080 stack 7 -> PCW 0x1040",
              arbiter.kernelDefineSirw(0x1080, 7, 0x1040));
  expectAllow("outer procedure frame D[2] @0x1100",
              arbiter.kernelPushFrame(2, 0x80, false));
  expectAllow("operand 0x1110 = 0x1111",
              arbiter.kernelInstallData(0x1110, 0x1111));
  expectAllow("IRW @0x1120 couple (2,0x10) -> 0x1110",
              arbiter.kernelDefineIrw(0x1120, 2, 0x10));
  expectAllow("current frame D[3] @0x1180",
              arbiter.kernelPushFrame(3, 0x80, false));

  expectAllow("writable DD @0x4000 base 0x4100 len 16",
              arbiter.kernelDefineDd(0x4000, true, true, 0x4100, 16));
  for (uint32_t i = 0; i < 16; ++i) {
    arbiter.kernelInstallData(0x4100 + i, 0x100 + i);
  }
  expectAllow("read-only DD @0x4020 base 0x4200 len 8",
              arbiter.kernelDefineDd(0x4020, true, false, 0x4200, 8));
  for (uint32_t i = 0; i < 8; ++i) {
    arbiter.kernelInstallData(0x4200 + i, 0x200 + i);
  }

  std::printf("\n-- 1. hardware tag unforgeability --\n");
  expectDeny("user writes tag=7 onto data word 0x6000",
             arbiter.taggedWrite(0x6000, makePcw(true, 0, 0x8000),
                                Privilege::User),
             DenyReason::TagForgeDenied);
  expectDeny("user data store over MSCW @0x1000",
             arbiter.dataStore(0x1000, 0xdead, Privilege::User),
             DenyReason::ControlWordProtected);
  expectDeny("user data store over DD @0x4000",
             arbiter.dataStore(0x4000, 0xdead, Privilege::User),
             DenyReason::ControlWordProtected);
  expectAllow("user store into ordinary operand @0x4100",
              arbiter.dataStore(0x4100, 0x4242, Privilege::User));

  std::printf("\n-- 2. DD base/length bounds --\n");
  std::vector<uint64_t> words;
  expectAllow("DD read index 15 (last word)",
              arbiter.descriptorRead({0x4000, 15, 1, AccessMode::Read,
                                      Privilege::User},
                                     &words));
  expectDeny("DD read index 16 (one past length)",
             arbiter.descriptorRead({0x4000, 16, 1, AccessMode::Read,
                                     Privilege::User},
                                    &words),
             DenyReason::DescriptorBounds);
  expectDeny("DD write index 13 count 4 (crosses end)",
             arbiter.descriptorWrite({0x4000, 13, 4, AccessMode::Write,
                                      Privilege::User},
                                     {1, 2, 3, 4}),
             DenyReason::DescriptorBounds);
  expectDeny("write through read-only DD @0x4020",
             arbiter.descriptorWrite({0x4020, 0, 1, AccessMode::Write,
                                      Privilege::User},
                                     {0xBABE}),
             DenyReason::DescriptorReadOnly);
  expectAllow("in-bounds DD write index 3",
              arbiter.descriptorWrite({0x4000, 3, 1, AccessMode::Write,
                                       Privilege::User},
                                      {0xCAFE}));

  std::printf("\n-- 3. SIRW / IRW cross-lexical-layer constraints --\n");
  ReferenceResult ref;
  expectAllow("IRW (2,0x10) resolves via D[2]",
              arbiter.resolveReference(0x1120, &ref));
  std::printf("          -> target 0x%04x class %s\n", ref.targetAddress,
              wordClassName(ref.refClass));
  expectAllow("SIRW crosses to persistent D[1] PCW",
              arbiter.resolveReference(0x1080, &ref));
  std::printf("          -> target 0x%04x class %s, target kind %s\n",
              ref.targetAddress, wordClassName(ref.refClass),
              wordClassName(classifyWord(ref.targetWord)));
  arbiter.kernelDefineSirw(0x5410, 31, 0x1110);
  expectDeny("SIRW with foreign stack id 31",
             arbiter.resolveReference(0x5410, &ref),
             DenyReason::StackMismatch);
  arbiter.kernelInstallData(0x5100, makeMscw(3, 0x1180, 64).data);
  arbiter.kernelDefineSirw(0x5420, 7, 0x5100);
  expectDeny("SIRW into attacker data with fake marker",
             arbiter.resolveReference(0x5420, &ref),
             DenyReason::FrameNotVisible);

  std::printf("\n-- 4. PCW controlled entry / escape attempts --\n");
  EntryResult entry;
  expectAllow("controlled entry via global PCW @0x1040",
              arbiter.enterViaPcw({0x1040, Privilege::User, 64}, &entry));
  std::printf("          -> entry 0x%04x, new MSCW 0x%04x at level %u, "
              "caller 0x%04x\n",
              entry.entryAddress, entry.frameMscwAddress,
              static_cast<unsigned>(entry.lexicalLevel),
              entry.callerMscwAddress);
  expectAllow("return from entered frame restores D[2]",
              arbiter.frameReturn());

  arbiter.kernelInstallData(0x5200, 0x0F00'0000'0000ULL);
  expectDeny("enter tag-0 forged PCW @0x5200",
             arbiter.enterViaPcw({0x5200, Privilege::User, 64}),
             DenyReason::TagMismatch);
  arbiter.kernelInstall(0x5300, makePcw(true, 3, 0x8000));
  expectDeny("enter well-formed PCW outside visible stack domain @0x5300",
             arbiter.enterViaPcw({0x5300, Privilege::User, 64}),
             DenyReason::PcwEnvironmentNotVisible);
  expectDeny("enter via DD address @0x4000",
             arbiter.enterViaPcw({0x4000, Privilege::User, 64}),
             DenyReason::TagMismatch);

  std::printf("\n-- invariants --\n");
  const bool chainIntact = arbiter.stack().isOnChain(0x1000)
                           && arbiter.stack().isOnChain(0x1100)
                           && arbiter.stack().isOnChain(0x1180);
  std::printf("  MSCW chain intact (0x1000<-0x1100<-0x1180): %s\n",
              chainIntact ? "yes" : "NO");
  std::printf("  D[1]=0x%04x D[2]=0x%04x D[3]=0x%04x\n",
              arbiter.display().at(1), arbiter.display().at(2),
              arbiter.display().at(3));
  std::printf("  arbiter fingerprint: 0x%016llx\n",
              static_cast<unsigned long long>(arbiter.fingerprint()));
  if (!chainIntact) ++failures;

  std::printf("\n%s (demo failures: %d)\n",
              failures == 0 ? "ALL SECURITY CHECKS PASSED" : "DEMO FAILED",
              failures);
  return failures == 0 ? 0 : 1;
}
