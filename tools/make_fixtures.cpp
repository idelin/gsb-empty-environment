// Generates hermetic PDF test vectors (compliant and attacked) into a
// directory. Useful for manual CLI inspection and gateway integration tests.
#include "pdf_fixture.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using namespace pdfsec_test;

namespace {

bool write_file(const std::string& path,
                const std::vector<std::uint8_t>& bytes) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    std::fprintf(stderr, "cannot write %s\n", path.c_str());
    return false;
  }
  output.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  return static_cast<bool>(output);
}

void save(const std::string& directory, const std::string& name,
          const std::vector<std::uint8_t>& bytes) {
  const std::string path = directory + "/" + name;
  if (write_file(path, bytes)) {
    std::printf("wrote %s (%zu bytes)\n", path.c_str(), bytes.size());
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::string directory = argc > 1 ? argv[1] : "pdfsec-fixtures";
  std::error_code error;
  std::filesystem::create_directories(directory, error);

  const FixtureInfo single = build_fixture(Scenario::Single);
  const FixtureInfo doubled = build_fixture(Scenario::Double);
  const FixtureInfo dss = build_fixture(Scenario::DoubleDss);
  const FixtureInfo xref_stream = build_fixture(Scenario::SingleXrefStream);
  const FixtureInfo dup_br =
      build_fixture(Scenario::SingleDuplicateByteRange);
  const FixtureInfo timestamp =
      build_fixture(Scenario::SinglePlusTimestamp);

  save(directory, "single.pdf", single.bytes);
  save(directory, "double.pdf", doubled.bytes);
  save(directory, "double_dss.pdf", dss.bytes);
  save(directory, "xref_stream.pdf", xref_stream.bytes);
  save(directory, "duplicate_byte_range.pdf", dup_br.bytes);
  save(directory, "timestamp.pdf", timestamp.bytes);

  save(directory, "attack_br_start_not_zero.pdf",
       attack_br_first_offset_nonzero(single));
  save(directory, "attack_br_gap.pdf", attack_br_gap_before_contents(single));
  save(directory, "attack_br_truncated.pdf",
       attack_br_truncated_before_eof(single));
  save(directory, "attack_contents_smuggle.pdf",
       attack_contents_smuggled_char(single));
  save(directory, "attack_prev_cycle.pdf", attack_prev_cycle(doubled));
  save(directory, "attack_startxref_oob.pdf",
       attack_startxref_out_of_bounds(single));

  save(directory, "shadow_pages.pdf", append_pages_overwrite(single));
  save(directory, "shadow_root.pdf", append_root_overwrite(single));
  save(directory, "shadow_contents.pdf", append_contents_overwrite(single));
  save(directory, "shadow_xobject.pdf", append_xobject_overwrite(single));
  save(directory, "shadow_amount_field.pdf",
       append_amount_field_tamper(single));
  save(directory, "shadow_hide_annot.pdf", append_hide_annotation(single));

  return 0;
}
