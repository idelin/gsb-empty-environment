// Generates the synthetic ELF64 fixture set used by the CTest end-to-end CLI
// checks. Usage: gen_elf_fixtures <output-directory>

#include "elf_builder.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using gsb::elfaudit::test::FixtureConfig;
using gsb::elfaudit::test::buildElf64Fixture;

namespace {

bool writeFixture(const std::string& directory, const std::string& fileName,
                 const FixtureConfig& config) {
  const std::vector<std::uint8_t> image = buildElf64Fixture(config);
  if (image.empty()) {
    std::fprintf(stderr, "failed to build fixture %s\n", fileName.c_str());
    return false;
  }
  const std::string path = directory + "/" + fileName;
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output.is_open()) {
    std::fprintf(stderr, "cannot write %s\n", path.c_str());
    return false;
  }
  output.write(reinterpret_cast<const char*>(image.data()),
              static_cast<std::streamsize>(image.size()));
  if (!output.good()) {
    std::fprintf(stderr, "write failed for %s\n", path.c_str());
    return false;
  }
  std::printf("wrote %s (%zu bytes)\n", path.c_str(), image.size());
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s <output-directory>\n", argv[0]);
    return 3;
  }
  const std::string directory = argv[1];
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error) {
    std::fprintf(stderr, "cannot create directory %s: %s\n", directory.c_str(),
                 error.message().c_str());
    return 3;
  }

  bool ok = true;

  FixtureConfig compliant;
  compliant.runpath = {"$ORIGIN/lib"};
  ok &= writeFixture(directory, "compliant_full_relro_pie.elf", compliant);

  FixtureConfig rpathHijack;
  rpathHijack.rpath = {"/tmp:."};
  ok &= writeFixture(directory, "rpath_hijack.elf", rpathHijack);

  FixtureConfig partialRelro;
  partialRelro.bindNowTag = false;
  ok &= writeFixture(directory, "partial_relro.elf", partialRelro);

  FixtureConfig badInterp;
  badInterp.interpPath = "/tmp/evil-ld-linux.so";
  ok &= writeFixture(directory, "bad_interp.elf", badInterp);

  FixtureConfig versymOob;
  versymOob.criticalSymbols[0].versym = 9;
  ok &= writeFixture(directory, "versym_oob.elf", versymOob);

  FixtureConfig auditHijack;
  auditHijack.audit = {"/tmp/audit-evil.so"};
  ok &= writeFixture(directory, "audit_hijack.elf", auditHijack);

  FixtureConfig relroGap;
  relroGap.relroCoversAll = false;
  ok &= writeFixture(directory, "relro_coverage_gap.elf", relroGap);

  return ok ? 0 : 1;
}
