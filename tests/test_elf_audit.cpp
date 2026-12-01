// Unit tests for gsb::elfaudit. Fixtures are synthesized ELF64 images by
// tests/elf_builder.hpp, so the suite needs no Linux toolchain or fixtures.

#include "gsb/elf_audit.hpp"
#include "elf_builder.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

using gsb::elfaudit::AuditOptions;
using gsb::elfaudit::AuditReport;
using gsb::elfaudit::Finding;
using gsb::elfaudit::Rule;
using gsb::elfaudit::SectionInfo;
using gsb::elfaudit::Severity;
using gsb::elfaudit::Verdict;
using gsb::elfaudit::auditBytes;
using gsb::elfaudit::auditFile;
using gsb::elfaudit::toJson;
using gsb::elfaudit::test::FixtureConfig;
using gsb::elfaudit::test::buildElf64Fixture;

namespace {

int g_checks = 0;
int g_failures = 0;

void checkTrue(bool condition, const char* expression, const char* file,
               int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL %s:%d: %s\n", file, line, expression);
  }
}

#define GSB_CHECK(condition) \
  checkTrue((condition), #condition, __FILE__, __LINE__)

void runTest(const char* name, void (*testFunction)()) {
  const int before = g_failures;
  std::printf("[RUN ] %s\n", name);
  testFunction();
  if (g_failures == before) {
    std::printf("[PASS] %s\n", name);
  } else {
    std::printf("[FAIL] %s (%d new failing check(s))\n", name,
                g_failures - before);
  }
}

std::vector<std::uint8_t> imageOf(const FixtureConfig& config) {
  return buildElf64Fixture(config);
}

AuditReport auditImage(const std::vector<std::uint8_t>& image,
                      const AuditOptions& options = AuditOptions{}) {
  return auditBytes(image.data(), image.size(), options);
}

// Required scenario 1: compliant Full RELRO + PIE binary is admitted.
void test_compliant_full_relro_pie_allows() {
  FixtureConfig config;
  config.runpath = {"$ORIGIN/lib"};  // controlled origin, no traversal
  const std::vector<std::uint8_t> image = imageOf(config);
  GSB_CHECK(!image.empty());

  const AuditReport report = auditImage(image);
  if (!report.parseOk) {
    std::printf("  parseError: %s\n", report.parseError.c_str());
  }
  GSB_CHECK(report.parseOk);
  GSB_CHECK(report.allowed());
  GSB_CHECK(report.verdict == Verdict::Allow);
  GSB_CHECK(report.findings.empty());

  GSB_CHECK(report.elf.isPie);
  GSB_CHECK(report.elf.type == 3);  // ET_DYN
  GSB_CHECK(report.elf.hasGnuRelro);
  GSB_CHECK(report.elf.hasBindNowTag);
  GSB_CHECK(report.elf.fullRelro);
  GSB_CHECK(report.elf.interpreter == "/lib64/ld-linux-x86-64.so.2");
  GSB_CHECK(report.elf.needed.size() == 1);
  GSB_CHECK(report.elf.needed[0] == "libc.so.6");
  GSB_CHECK(report.elf.rpath.empty());
  GSB_CHECK(report.elf.runpath.size() == 1);

  GSB_CHECK(report.elf.criticalBindings.size() == 3);
  for (const auto& binding : report.elf.criticalBindings) {
    GSB_CHECK(binding.bound);
    GSB_CHECK(binding.versionIndex == 2);
    GSB_CHECK(binding.versionName == "GLIBC_2.34");
  }

  const std::string json = toJson(report);
  GSB_CHECK(json.find("\"verdict\": \"ALLOW\"") != std::string::npos);
  GSB_CHECK(json.find("EVP_DigestVerify") != std::string::npos);
}

// Required scenario 2: DT_RPATH=/tmp:. hijack is blocked, plus variants.
void test_rpath_hijack_blocked() {
  FixtureConfig config;
  config.rpath = {"/tmp:."};
  const std::vector<std::uint8_t> image = imageOf(config);
  const AuditReport report = auditImage(image);

  GSB_CHECK(report.parseOk);
  GSB_CHECK(report.denied());
  GSB_CHECK(report.has(Rule::RpathWorldWritableDirectory));
  GSB_CHECK(report.has(Rule::RpathRelativePath));
  const Finding* writable = report.find(Rule::RpathWorldWritableDirectory);
  GSB_CHECK(writable != nullptr);
  if (writable != nullptr) {
    GSB_CHECK(writable->target == "/tmp");
    GSB_CHECK(writable->severity == Severity::Critical);
    GSB_CHECK(writable->blocking);
  }

  FixtureConfig emptySegment;
  emptySegment.rpath = {":"};
  const AuditReport emptyReport = auditImage(imageOf(emptySegment));
  GSB_CHECK(emptyReport.denied());
  GSB_CHECK(emptyReport.has(Rule::RpathEmptySegment));

  FixtureConfig originTraversal;
  originTraversal.runpath = {"$ORIGIN/.."};
  const AuditReport traversalReport = auditImage(imageOf(originTraversal));
  GSB_CHECK(traversalReport.denied());
  GSB_CHECK(traversalReport.has(Rule::RpathParentTraversal));

  FixtureConfig otherWritable;
  otherWritable.rpath = {"/var/tmp/lib:/dev/shm"};
  const AuditReport writableReport = auditImage(imageOf(otherWritable));
  GSB_CHECK(writableReport.denied());
  GSB_CHECK(writableReport.has(Rule::RpathWorldWritableDirectory));

  AuditOptions privileged;
  privileged.privileged = true;
  const AuditReport privilegedReport = auditImage(image, privileged);
  GSB_CHECK(privilegedReport.denied());
}

// Required scenario 3: Partial RELRO (RELRO segment but no BIND_NOW) alerts.
void test_partial_relro_warns() {
  FixtureConfig config;
  config.bindNowTag = false;  // PT_GNU_RELRO present, no NOW marker
  const std::vector<std::uint8_t> image = imageOf(config);
  const AuditReport report = auditImage(image);

  GSB_CHECK(report.parseOk);
  GSB_CHECK(report.elf.hasGnuRelro);
  GSB_CHECK(!report.elf.fullRelro);
  GSB_CHECK(report.has(Rule::BindNowMissing));
  const Finding* bindNow = report.find(Rule::BindNowMissing);
  GSB_CHECK(bindNow != nullptr);
  if (bindNow != nullptr) {
    GSB_CHECK(bindNow->severity == Severity::High);  // 报高危
    GSB_CHECK(!bindNow->blocking);                   // default = 告警
  }
  GSB_CHECK(report.warned());
  GSB_CHECK(!report.denied());

  AuditOptions strict;
  strict.denyOnHardeningGap = true;
  const AuditReport strictReport = auditImage(image, strict);
  GSB_CHECK(strictReport.denied());
  GSB_CHECK(strictReport.find(Rule::BindNowMissing) != nullptr);
  GSB_CHECK(strictReport.find(Rule::BindNowMissing)->blocking);

  AuditOptions privileged;
  privileged.privileged = true;
  GSB_CHECK(auditImage(image, privileged).denied());

  // No RELRO segment at all is also High and warns by default.
  FixtureConfig noRelro;
  noRelro.withRelro = false;
  const AuditReport noRelroReport = auditImage(imageOf(noRelro));
  GSB_CHECK(noRelroReport.has(Rule::RelroSegmentMissing));
  GSB_CHECK(noRelroReport.find(Rule::RelroSegmentMissing)->severity ==
            Severity::High);
  GSB_CHECK(noRelroReport.warned());
  GSB_CHECK(auditImage(imageOf(noRelro), privileged).denied());
}

// Any of the three NOW markers is sufficient for Full RELRO.
void test_full_relro_now_marker_variants() {
  FixtureConfig flagsNow;
  flagsNow.bindNowTag = false;
  flagsNow.flagsBindNow = true;  // DT_FLAGS / DF_BIND_NOW
  const AuditReport flagsReport = auditImage(imageOf(flagsNow));
  GSB_CHECK(flagsReport.elf.fullRelro);
  GSB_CHECK(flagsReport.allowed());

  FixtureConfig flags1Now;
  flags1Now.bindNowTag = false;
  flags1Now.flags1Now = true;  // DT_FLAGS_1 / DF_1_NOW
  const AuditReport flags1Report = auditImage(imageOf(flags1Now));
  GSB_CHECK(flags1Report.elf.fullRelro);
  GSB_CHECK(flags1Report.allowed());
}

// Required scenario 4: malicious / tampered PT_INTERP is blocked.
void test_malicious_interpreter_blocked() {
  FixtureConfig tmpInterp;
  tmpInterp.interpPath = "/tmp/evil-ld-linux.so";
  const AuditReport tmpReport = auditImage(imageOf(tmpInterp));
  GSB_CHECK(tmpReport.parseOk);
  GSB_CHECK(tmpReport.denied());
  GSB_CHECK(tmpReport.has(Rule::InterpreterUnsafePath));
  GSB_CHECK(tmpReport.elf.interpreter == "/tmp/evil-ld-linux.so");

  FixtureConfig optInterp;
  optInterp.interpPath = "/opt/attacker/ld-linux-x86-64.so.2";
  const AuditReport optReport = auditImage(imageOf(optInterp));
  GSB_CHECK(optReport.denied());
  GSB_CHECK(optReport.has(Rule::InterpreterNotAllowed));

  FixtureConfig relativeInterp;
  relativeInterp.interpPath = "./ld.so";
  const AuditReport relativeReport = auditImage(imageOf(relativeInterp));
  GSB_CHECK(relativeReport.denied());
  GSB_CHECK(relativeReport.has(Rule::InterpreterUnsafePath));

  FixtureConfig aarch64Interp;
  aarch64Interp.interpPath = "/lib/ld-linux-aarch64.so.1";
  GSB_CHECK(auditImage(imageOf(aarch64Interp)).allowed());
}

// Required scenario 5: .gnu.version index out of range / corruption rejected.
void test_versym_index_oob_rejected() {
  FixtureConfig oob;
  oob.criticalSymbols[0].versym = 9;  // EVP_DigestVerify -> index 9,
                                      // Verneed only declares index 2
  const AuditReport oobReport = auditImage(imageOf(oob));
  GSB_CHECK(oobReport.parseOk);
  GSB_CHECK(oobReport.denied());
  GSB_CHECK(oobReport.has(Rule::VersionIndexOutOfRange));
  const Finding* oobFinding = oobReport.find(Rule::VersionIndexOutOfRange);
  GSB_CHECK(oobFinding != nullptr);
  if (oobFinding != nullptr) {
    GSB_CHECK(oobFinding->target == "EVP_DigestVerify");
    GSB_CHECK(oobFinding->severity == Severity::Critical);
  }

  FixtureConfig truncated;
  truncated.truncateVersym = true;
  const AuditReport truncatedReport = auditImage(imageOf(truncated));
  GSB_CHECK(truncatedReport.denied());
  GSB_CHECK(truncatedReport.has(Rule::VersymTableOutOfBounds));

  FixtureConfig badChain;
  badChain.badVerneedChain = true;
  const AuditReport chainReport = auditImage(imageOf(badChain));
  GSB_CHECK(chainReport.denied());
  GSB_CHECK(chainReport.has(Rule::VerneedChainCorrupt));

  FixtureConfig globalBinding;
  globalBinding.criticalSymbols[1].versym = 1;  // getpwnam -> VER_NDX_GLOBAL
  const AuditReport globalReport = auditImage(imageOf(globalBinding));
  GSB_CHECK(globalReport.denied());
  GSB_CHECK(globalReport.has(Rule::KeySymbolUnversioned));

  FixtureConfig noVersionTable;
  noVersionTable.noVersym = true;
  const AuditReport noTableReport = auditImage(imageOf(noVersionTable));
  GSB_CHECK(noTableReport.denied());
  GSB_CHECK(noTableReport.has(Rule::KeySymbolUnversioned));
}

// DT_AUDIT / DT_DEPAUDIT zero-trust enforcement and allow-list.
void test_audit_modules_policy() {
  FixtureConfig unauthorized;
  unauthorized.audit = {"/opt/evil/audit.so"};
  const AuditReport report = auditImage(imageOf(unauthorized));
  GSB_CHECK(report.denied());
  GSB_CHECK(report.has(Rule::AuditModuleUnauthorized));
  GSB_CHECK(report.elf.audit.size() == 1);

  FixtureConfig tmpAudit;
  tmpAudit.audit = {"/tmp/audit.so"};
  const AuditReport tmpReport = auditImage(imageOf(tmpAudit));
  GSB_CHECK(tmpReport.denied());
  GSB_CHECK(tmpReport.has(Rule::AuditModuleUnsafePath));
  GSB_CHECK(tmpReport.has(Rule::AuditModuleUnauthorized));

  FixtureConfig depAudit;
  depAudit.deaudit = {"evil-dep-audit.so"};
  const AuditReport depReport = auditImage(imageOf(depAudit));
  GSB_CHECK(depReport.denied());
  GSB_CHECK(depReport.has(Rule::AuditModuleUnsafePath));
  GSB_CHECK(depReport.has(Rule::AuditModuleUnauthorized));

  AuditOptions allowlisted;
  allowlisted.allowedAuditModules = {"/opt/authorized/audit.so"};
  FixtureConfig allowed;
  allowed.audit = {"/opt/authorized/audit.so"};
  const AuditReport allowedReport = auditImage(imageOf(allowed), allowlisted);
  GSB_CHECK(allowedReport.allowed());
}

// RELRO coverage of .got/.got.plt/.dynamic/.init_array and PIE flag.
void test_relro_coverage_and_pie() {
  FixtureConfig coverageGap;
  coverageGap.relroCoversAll = false;
  const AuditReport gapReport = auditImage(imageOf(coverageGap));
  GSB_CHECK(gapReport.has(Rule::RelroCoverageGap));
  GSB_CHECK(gapReport.warned());
  GSB_CHECK(gapReport.count(Severity::High) >= 1);

  FixtureConfig nonPie;
  nonPie.eType = 2;  // ET_EXEC
  const AuditReport nonPieReport = auditImage(imageOf(nonPie));
  GSB_CHECK(nonPieReport.has(Rule::PieNotEnabled));
  GSB_CHECK(nonPieReport.warned());

  AuditOptions strict;
  strict.denyOnHardeningGap = true;
  GSB_CHECK(auditImage(imageOf(nonPie), strict).denied());
}

// Extraction of NEEDED / SONAME / machine / program headers.
void test_dynamic_metadata_extraction() {
  FixtureConfig config;
  config.soname = "libgsb_audit.so.1";
  config.needed = {"libc.so.6", "libssl.so.3"};
  config.machine = 183;  // EM_AARCH64
  const AuditReport report = auditImage(imageOf(config));

  GSB_CHECK(report.parseOk);
  GSB_CHECK(report.allowed());
  GSB_CHECK(report.elf.soname == "libgsb_audit.so.1");
  GSB_CHECK(report.elf.needed.size() == 2);
  GSB_CHECK(report.elf.needed[1] == "libssl.so.3");
  GSB_CHECK(report.elf.machine == 183);
  GSB_CHECK(report.elf.programHeaders.size() == 4);
  GSB_CHECK(report.elf.sections.size() == 11);
  GSB_CHECK(report.elf.dynamic.size() > 0);
}

// Malformed and adversarial inputs must be rejected, never crash.
void test_malformed_images_rejected() {
  const AuditReport empty = auditBytes(nullptr, 0);
  GSB_CHECK(!empty.parseOk);
  GSB_CHECK(empty.denied());
  GSB_CHECK(empty.has(Rule::IdentTruncated));

  std::vector<std::uint8_t> garbage(256, 0xaa);
  const AuditReport garbageReport = auditImage(garbage);
  GSB_CHECK(!garbageReport.parseOk);
  GSB_CHECK(garbageReport.denied());
  GSB_CHECK(garbageReport.has(Rule::MagicMismatch));

  const std::vector<std::uint8_t> good = imageOf(FixtureConfig{});
  const std::vector<std::uint8_t> truncated(good.begin(), good.begin() + 20);
  const AuditReport truncatedReport =
      auditBytes(truncated.data(), truncated.size());
  GSB_CHECK(!truncatedReport.parseOk);
  GSB_CHECK(truncatedReport.denied());

  std::vector<std::uint8_t> class32 = good;
  class32[4] = 1;  // EI_CLASS = ELFCLASS32
  const AuditReport class32Report = auditImage(class32);
  GSB_CHECK(class32Report.denied());
  GSB_CHECK(class32Report.has(Rule::NotElf64));

  std::vector<std::uint8_t> badPhoff = good;
  // Corrupt e_phoff (offset 32, little-endian) to 0xFFFFFFFFFFFFFFFF.
  for (std::size_t i = 0; i < 8; ++i) {
    badPhoff[32 + i] = 0xff;
  }
  const AuditReport phoffReport = auditImage(badPhoff);
  GSB_CHECK(phoffReport.denied());

  // Sweep every prefix length: the bounded reader must never escape the buffer.
  for (std::size_t length = 0; length <= good.size(); ++length) {
    std::vector<std::uint8_t> prefix(
        good.begin(),
        good.begin() + static_cast<std::ptrdiff_t>(length));
    const AuditReport report = auditBytes(prefix.data(), prefix.size());
    GSB_CHECK(report.verdict == Verdict::Allow ||
              report.verdict == Verdict::Warn ||
              report.verdict == Verdict::Deny);
  }
}

// Corrupt a pointer-valued DT tag (DT_STRTAB) so it no longer maps into any
// PT_LOAD: the dynamic-table offset validation must reject the image.
void test_dynamic_pointer_corruption_rejected() {
  const std::vector<std::uint8_t> image = imageOf(FixtureConfig{});
  const AuditReport baseline = auditImage(image);
  GSB_CHECK(baseline.allowed());

  const SectionInfo* dynamicSection = nullptr;
  for (const SectionInfo& section : baseline.elf.sections) {
    if (section.name == ".dynamic") {
      dynamicSection = &section;
    }
  }
  GSB_CHECK(dynamicSection != nullptr);

  std::size_t entryIndex = 0;
  bool foundStrtab = false;
  for (const auto& entry : baseline.elf.dynamic) {
    if (entry.tag == 5 /* DT_STRTAB */) {
      foundStrtab = true;
      break;
    }
    ++entryIndex;
  }
  GSB_CHECK(foundStrtab);
  if (dynamicSection == nullptr || !foundStrtab) {
    return;
  }

  const std::uint64_t valueOffset =
      dynamicSection->offset +
      static_cast<std::uint64_t>(entryIndex) * 16 + 8;
  GSB_CHECK(valueOffset + 8 <= image.size());
  std::vector<std::uint8_t> corrupted = image;
  for (std::size_t i = 0; i < 8; ++i) {
    corrupted[static_cast<std::size_t>(valueOffset + i)] = 0xff;
  }

  const AuditReport report = auditImage(corrupted);
  GSB_CHECK(report.denied());
  GSB_CHECK(report.has(Rule::DynamicPointerOutOfBounds));
}

// auditFile() round-trip through the filesystem API.
void test_audit_file_roundtrip() {
  const char* tmpDir = std::getenv("TMPDIR");
  std::string directory = (tmpDir != nullptr && *tmpDir != '\0')
                             ? std::string(tmpDir)
                             : std::string(".");
  const std::string path = directory + "/gsb_elf_audit_test_fixture.elf";
  const std::vector<std::uint8_t> image = imageOf(FixtureConfig{});
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    GSB_CHECK(output.is_open());
    output.write(reinterpret_cast<const char*>(image.data()),
                static_cast<std::streamsize>(image.size()));
  }
  const AuditReport report = auditFile(path);
  GSB_CHECK(report.parseOk);
  GSB_CHECK(report.allowed());

  const AuditReport missing = auditFile(directory + "/does-not-exist.elf");
  GSB_CHECK(!missing.parseOk);
  GSB_CHECK(missing.denied());
  GSB_CHECK(missing.has(Rule::FileReadError));
}

// Deterministic mutation fuzz: arbitrary byte flips and truncations of a
// valid image must always return a report instead of crashing or escaping
// the buffer (the bounded Reader is the safety boundary).
void test_random_mutation_fuzz() {
  const std::vector<std::uint8_t> base = imageOf(FixtureConfig{});
  std::uint64_t state = 0x123456789abcdef0ULL;
  auto nextRandom = [&state]() -> std::uint32_t {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<std::uint32_t>(state >> 32);
  };

  for (int iteration = 0; iteration < 4000; ++iteration) {
    std::vector<std::uint8_t> mutated = base;
    const std::size_t mutationCount =
        1U + static_cast<std::size_t>(nextRandom() % 4U);
    for (std::size_t mutation = 0; mutation < mutationCount; ++mutation) {
      const std::size_t position =
          static_cast<std::size_t>(nextRandom()) % mutated.size();
      mutated[position] =
          static_cast<std::uint8_t>(nextRandom() & 0xffU);
    }
    if (nextRandom() % 16U == 0U) {
      const std::size_t cut =
          static_cast<std::size_t>(nextRandom()) % mutated.size();
      mutated.resize(cut);
    }
    const AuditReport report = auditBytes(mutated.data(), mutated.size());
    GSB_CHECK(report.verdict == Verdict::Allow ||
              report.verdict == Verdict::Warn ||
              report.verdict == Verdict::Deny);
  }
}

// Builder/parser layout edge cases: optional structures absent together must
// remain well-defined and never crash.
void test_optional_structures_absent() {
  FixtureConfig minimal;
  minimal.withInterp = false;
  minimal.withRelro = false;
  minimal.noVersym = true;
  minimal.noVerneed = true;
  const AuditReport report = auditImage(imageOf(minimal));
  GSB_CHECK(report.parseOk);
  GSB_CHECK(report.elf.programHeaders.size() == 2);  // PT_LOAD + PT_DYNAMIC
  GSB_CHECK(!report.elf.interpreterPresent);
  GSB_CHECK(!report.elf.hasGnuRelro);
  GSB_CHECK(!report.elf.fullRelro);
  GSB_CHECK(report.denied());  // critical imports lack version bindings
  GSB_CHECK(report.has(Rule::KeySymbolUnversioned));
  GSB_CHECK(report.has(Rule::RelroSegmentMissing));

  FixtureConfig sharedObject;
  sharedObject.withInterp = false;  // ET_DYN shared objects have no PT_INTERP
  sharedObject.soname = "libexample.so.1";
  const AuditReport soReport = auditImage(imageOf(sharedObject));
  GSB_CHECK(soReport.parseOk);
  GSB_CHECK(soReport.elf.isPie);
  GSB_CHECK(soReport.elf.soname == "libexample.so.1");
  GSB_CHECK(soReport.allowed());
}

}  // namespace

int main() {
  std::printf("gsb-elf-audit unit tests (library %s)\n",
              gsb::elfaudit::kLibraryVersion);
  runTest("compliant_full_relro_pie_allows",
          test_compliant_full_relro_pie_allows);
  runTest("rpath_tmp_dot_hijack_blocked", test_rpath_hijack_blocked);
  runTest("partial_relro_missing_bindnow_warns", test_partial_relro_warns);
  runTest("full_relro_now_marker_variants",
          test_full_relro_now_marker_variants);
  runTest("malicious_pt_interp_blocked", test_malicious_interpreter_blocked);
  runTest("gnu_version_index_oob_rejected", test_versym_index_oob_rejected);
  runTest("audit_modules_policy", test_audit_modules_policy);
  runTest("relro_coverage_and_pie", test_relro_coverage_and_pie);
  runTest("dynamic_metadata_extraction", test_dynamic_metadata_extraction);
  runTest("malformed_images_rejected", test_malformed_images_rejected);
  runTest("dynamic_pointer_corruption_rejected",
          test_dynamic_pointer_corruption_rejected);
  runTest("audit_file_roundtrip", test_audit_file_roundtrip);
  runTest("random_mutation_fuzz", test_random_mutation_fuzz);
  runTest("optional_structures_absent", test_optional_structures_absent);

  std::printf("\n==== %d check(s), %d failure(s) ====\n", g_checks,
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
