// Self-contained unit tests for heif_guard. No external test framework: a
// minimal CHECK/TEST_CASE harness is provided in this file. All HEIF samples
// are generated in-memory by heif_sample_factory.hpp.

#include "heif_guard/heif_guard.hpp"
#include "heif_sample_factory.hpp"

#include <cstdint>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace hg = heif_guard;
namespace fx = heif_guard_fixtures;

namespace testfw {

int g_checks = 0;
int g_failures = 0;
int g_case_failures = 0;

void print_failure(const char* expression, const char* file, int line,
                   const std::string& detail) {
  ++g_failures;
  ++g_case_failures;
  std::cout << "    FAIL " << file << ":" << line << " CHECK(" << expression
            << ")" << (detail.empty() ? "" : " -- " + detail) << "\n";
}

void check_true(bool condition, const char* expression, const char* file,
                int line, const std::string& detail = "") {
  ++g_checks;
  if (!condition) {
    print_failure(expression, file, line, detail);
  }
}

template <typename A, typename B>
void check_equal(const A& actual, const B& expected, const char* expression,
                 const char* file, int line) {
  ++g_checks;
  if (!(actual == expected)) {
    std::ostringstream stream;
    stream << "[" << actual << "] != [" << expected << "]";
    print_failure(expression, file, line, stream.str());
  }
}

struct TestCase {
  const char* name;
  void (*function)();
};

std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

struct Registrar {
  Registrar(const char* name, void (*function)()) {
    registry().push_back({name, function});
  }
};

} // namespace testfw

#define CHECK(condition) \
  ::testfw::check_true(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_MSG(condition, detail) \
  ::testfw::check_true(static_cast<bool>(condition), #condition, __FILE__, __LINE__, detail)

#define CHECK_EQ(actual, expected) \
  ::testfw::check_equal((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)

#define TEST_CASE(name)                                                                          \
  static void name();                                                                           \
  static ::testfw::Registrar registrar_##name(#name, name);                                     \
  static void name()

namespace {

std::string dump_codes(const hg::Report& report) {
  std::string result;
  for (const hg::Diagnostic& diagnostic : report.diagnostics) {
    if (!result.empty()) {
      result += ", ";
    }
    result += diagnostic.code_text;
  }
  return result;
}

hg::Report inspect_bytes(const std::vector<std::uint8_t>& sample,
                         const hg::Limits& limits = hg::Limits{}) {
  return hg::inspect(sample.data(), sample.size(), limits);
}

// Asserts the sample is rejected and carries the expected diagnostic code.
void expect_code(const std::vector<std::uint8_t>& sample,
                 hg::DiagnosticCode expected, int expected_count = -1) {
  const hg::Report report = inspect_bytes(sample);
  CHECK_MSG(!report.admissible,
            "malicious sample was admitted; codes: " + dump_codes(report));
  const hg::Diagnostic* diagnostic = report.find(expected);
  CHECK_MSG(diagnostic != nullptr,
            std::string("expected code ") + hg::code_token(expected) +
                " but got: " + dump_codes(report));
  if (expected_count >= 0) {
    CHECK_EQ(report.count(expected), static_cast<std::size_t>(expected_count));
  }
}

void expect_clean(const std::vector<std::uint8_t>& sample,
                  const char* sample_name, std::size_t expected_items) {
  const hg::Report report = inspect_bytes(sample);
  CHECK_MSG(report.admissible,
            std::string(sample_name) + " should be admissible; codes: " +
                dump_codes(report));
  CHECK_MSG(report.diagnostics.empty(),
            std::string(sample_name) +
                " must produce zero diagnostics; got: " + dump_codes(report));
  CHECK_EQ(report.item_count, expected_items);
  const std::string json = hg::to_json(report);
  CHECK(json.find("\"admissible\": true") != std::string::npos);
}

} // namespace

// ---------------------------------------------------------------------------
// Valid baselines: zero false positives.
// ---------------------------------------------------------------------------

TEST_CASE(valid_single_image_is_admitted_with_zero_diagnostics) {
  const std::vector<std::uint8_t> sample = fx::valid_single();
  CHECK(sample.size() > 100);
  expect_clean(sample, "valid single HEIF", 1);
}

TEST_CASE(valid_2x2_grid_is_admitted_with_zero_diagnostics) {
  const std::vector<std::uint8_t> sample = fx::valid_grid_2x2();
  expect_clean(sample, "valid 2x2 grid HEIF", 5);
  const hg::Report report = inspect_bytes(sample);
  CHECK_EQ(report.count(hg::DiagnosticCode::kGridTileCountMismatch), 0u);
  CHECK_EQ(report.count(hg::DiagnosticCode::kGridPixelBudgetExceeded), 0u);
}

TEST_CASE(valid_idat_method1_layout_is_clean) {
  const std::vector<std::uint8_t> sample = fx::valid_single_idat_method1();
  expect_clean(sample, "valid idat method-1 HEIF", 1);
}

TEST_CASE(unknown_brand_is_warning_but_still_admissible) {
  const std::vector<std::uint8_t> sample = fx::sample_unknown_brand();
  const hg::Report report = inspect_bytes(sample);
  CHECK(report.has(hg::DiagnosticCode::kFtypBrandUnrecognized));
  CHECK(report.admissible);
  CHECK_EQ(report.diagnostics.size(), 1u);
  CHECK_EQ(static_cast<int>(report.diagnostics[0].severity),
           static_cast<int>(hg::Severity::kWarning));
}

// ---------------------------------------------------------------------------
// Invariant 1: box framing.
// ---------------------------------------------------------------------------

TEST_CASE(box_size_smaller_than_header_is_detected) {
  expect_code(fx::mal_box_size_too_small(),
              hg::DiagnosticCode::kBoxSizeTooSmall, 1);
}

TEST_CASE(box_end_beyond_file_is_detected) {
  expect_code(fx::mal_box_end_beyond_file(),
              hg::DiagnosticCode::kBoxDeclaredEndBeyondFile, 1);
}

TEST_CASE(largesize_64bit_wrap_is_detected) {
  const std::vector<std::uint8_t> sample = fx::mal_large_size_wrap();
  // Sanity: the crafted largesize really does wrap with the box start.
  const std::uint64_t start =
      static_cast<std::uint64_t>(fx::valid_single().size());
  const std::uint64_t largesize =
      std::numeric_limits<std::uint64_t>::max() - start + 1;
  CHECK_EQ((start + largesize) /* wraps in unsigned */, 0ULL);
  expect_code(sample, hg::DiagnosticCode::kLargeSizeWrap, 1);
  const hg::Report report = inspect_bytes(sample);
  const hg::Diagnostic* diag = report.find(hg::DiagnosticCode::kLargeSizeWrap);
  CHECK(diag != nullptr);
  CHECK(diag->offset == start + 8);
}

TEST_CASE(child_box_escaping_parent_is_detected) {
  expect_code(fx::mal_child_out_of_parent(),
              hg::DiagnosticCode::kChildBoxOutOfParent, 1);
}

// ---------------------------------------------------------------------------
// Invariant 2: iloc widths, arithmetic and bounds / meta overlap.
// ---------------------------------------------------------------------------

TEST_CASE(iloc_illegal_field_width_is_detected) {
  expect_code(fx::mal_iloc_bad_field_width(),
              hg::DiagnosticCode::kIlocBadFieldWidth, 1);
}

TEST_CASE(iloc_extent_arithmetic_overflow_is_detected) {
  expect_code(fx::mal_iloc_extent_overflow(),
              hg::DiagnosticCode::kExtentOverflow, 1);
}

TEST_CASE(iloc_extent_out_of_file_is_detected) {
  expect_code(fx::mal_iloc_out_of_file(),
              hg::DiagnosticCode::kExtentOutOfFile, 1);
}

TEST_CASE(iloc_extent_overlapping_meta_is_detected) {
  const std::vector<std::uint8_t> sample = fx::mal_iloc_overlaps_meta();
  expect_code(sample, hg::DiagnosticCode::kExtentOverlapsMeta, 1);
  const hg::Report report = inspect_bytes(sample);
  const hg::Diagnostic* diag =
      report.find(hg::DiagnosticCode::kExtentOverlapsMeta);
  CHECK(diag != nullptr);
  CHECK(diag->location.find("/meta") != std::string::npos);
}

TEST_CASE(iloc_idat_extent_out_of_bounds_is_detected) {
  expect_code(fx::mal_iloc_idat_out_of_bounds(),
              hg::DiagnosticCode::kExtentOutOfIdat, 1);
}

TEST_CASE(iloc_method1_without_idat_is_detected) {
  const std::vector<std::uint8_t> ftyp = fx::make_ftyp();
  fx::IlocSpec iloc;
  iloc.version = 1;
  fx::IlocItemSpec item;
  item.item_id = 1;
  item.construction_method = 1;
  item.extents.push_back({0, 4});
  iloc.items.push_back(item);
  const std::vector<std::uint8_t> children = fx::concat(
      {fx::make_hdlr(), fx::make_pitm(1), fx::make_iinf({{1, "hvc1"}}),
       fx::make_iloc(iloc), fx::make_iprp_for_item(1)});
  const std::vector<std::uint8_t> sample =
      fx::concat({ftyp, fx::make_fullbox("meta", 0, 0, children)});
  expect_code(sample, hg::DiagnosticCode::kIdatMissingForIdatMethod, 1);
}

// ---------------------------------------------------------------------------
// Invariant 3: iref targets and derivation graph.
// ---------------------------------------------------------------------------

TEST_CASE(iref_reference_to_missing_item_is_detected) {
  const std::vector<std::uint8_t> sample = fx::mal_iref_missing_target();
  const hg::Report report = inspect_bytes(sample);
  CHECK(!report.admissible);
  CHECK_EQ(report.count(hg::DiagnosticCode::kIrefTargetMissing), 2u);
  bool mentions_dimg = false;
  bool mentions_thmb = false;
  for (const hg::Diagnostic& diag : report.diagnostics) {
    if (diag.code == hg::DiagnosticCode::kIrefTargetMissing) {
      mentions_dimg |= diag.message.find("dimg") != std::string::npos &&
                       diag.message.find("99") != std::string::npos;
      mentions_thmb |= diag.message.find("thmb") != std::string::npos &&
                       diag.message.find("77") != std::string::npos;
    }
  }
  CHECK(mentions_dimg);
  CHECK(mentions_thmb);
}

TEST_CASE(iref_self_reference_is_detected) {
  expect_code(fx::mal_iref_self_reference(),
              hg::DiagnosticCode::kIrefSelfReference, 1);
}

TEST_CASE(iref_cycle_is_detected) {
  const std::vector<std::uint8_t> sample = fx::mal_iref_cycle();
  expect_code(sample, hg::DiagnosticCode::kIrefCycle, 1);
  const hg::Report report = inspect_bytes(sample);
  const hg::Diagnostic* diag = report.find(hg::DiagnosticCode::kIrefCycle);
  CHECK(diag != nullptr);
  CHECK(diag->message.find("10") != std::string::npos);
  CHECK(diag->message.find("11") != std::string::npos);
}

TEST_CASE(iref_depth_beyond_default_cap_is_detected) {
  expect_code(fx::mal_iref_depth(),
              hg::DiagnosticCode::kIrefDepthExceeded, 1);
}

TEST_CASE(iref_depth_chain_passes_when_limit_raised) {
  hg::Limits limits;
  limits.max_derivation_depth = 100;
  const hg::Report report = inspect_bytes(fx::mal_iref_depth(), limits);
  CHECK_MSG(report.admissible,
            "chain should pass with a raised depth cap; codes: " +
                dump_codes(report));
  CHECK(!report.has(hg::DiagnosticCode::kIrefDepthExceeded));
}

// ---------------------------------------------------------------------------
// Invariant 4: grid tile count and pixel budgets.
// ---------------------------------------------------------------------------

TEST_CASE(grid_tile_count_mismatch_is_detected) {
  const std::vector<std::uint8_t> sample = fx::mal_grid_tile_count_mismatch();
  const hg::Report report = inspect_bytes(sample);
  CHECK(!report.admissible);
  const hg::Diagnostic* diag =
      report.find(hg::DiagnosticCode::kGridTileCountMismatch);
  CHECK(diag != nullptr);
  CHECK_EQ(diag->item_id, 10u);
  CHECK(diag->message.find("6") != std::string::npos);
  CHECK(diag->message.find("4") != std::string::npos);
  CHECK(hg::to_json(report).find("HEIF_GRID_TILE_COUNT_MISMATCH") !=
        std::string::npos);
}

TEST_CASE(grid_pixel_allocation_bomb_is_detected) {
  expect_code(fx::mal_grid_pixel_bomb(),
              hg::DiagnosticCode::kGridPixelBudgetExceeded, 1);
}

TEST_CASE(ispe_pixel_allocation_bomb_is_detected) {
  expect_code(fx::mal_ispe_pixel_bomb(),
              hg::DiagnosticCode::kIspePixelBudgetExceeded, 1);
}

TEST_CASE(pixel_budget_is_configurable) {
  hg::Limits limits;
  limits.max_pixels_per_image = 1000; // legal 256x256 grid now exceeds it
  const hg::Report report = inspect_bytes(fx::valid_grid_2x2(), limits);
  CHECK(!report.admissible);
  CHECK(report.has(hg::DiagnosticCode::kGridPixelBudgetExceeded));
  CHECK(report.has(hg::DiagnosticCode::kIspePixelBudgetExceeded));
}

// ---------------------------------------------------------------------------
// Invariant 5: ipma indices and pitm.
// ---------------------------------------------------------------------------

TEST_CASE(ipma_property_index_out_of_range_is_detected) {
  const std::vector<std::uint8_t> sample = fx::mal_ipma_index_out_of_range(0x85);
  const hg::Report report = inspect_bytes(sample);
  CHECK(!report.admissible);
  const hg::Diagnostic* diag =
      report.find(hg::DiagnosticCode::kIpmaPropertyIndexOutOfRange);
  CHECK(diag != nullptr);
  CHECK_EQ(diag->item_id, 1u);
  CHECK(diag->message.find("index 5") != std::string::npos);
}

TEST_CASE(ipma_zero_property_index_is_detected) {
  expect_code(fx::mal_ipma_index_out_of_range(0x00),
              hg::DiagnosticCode::kIpmaPropertyIndexOutOfRange, 1);
}

TEST_CASE(pitm_missing_box_is_detected) {
  expect_code(fx::mal_pitm_missing(), hg::DiagnosticCode::kPitmMissing, 1);
}

TEST_CASE(pitm_primary_id_without_infe_is_detected) {
  expect_code(fx::mal_pitm_id_not_found(),
              hg::DiagnosticCode::kPitmItemNotFound, 1);
}

// ---------------------------------------------------------------------------
// Memory-safety / robustness: truncation prefixes and mutation fuzzing.
// ---------------------------------------------------------------------------

TEST_CASE(empty_and_null_input_are_reported) {
  hg::Report null_report = hg::inspect(nullptr, 0);
  CHECK(null_report.has(hg::DiagnosticCode::kEmptyInput));
  CHECK(!null_report.admissible);
  const std::vector<std::uint8_t> empty;
  hg::Report empty_report = hg::inspect(empty);
  CHECK(empty_report.has(hg::DiagnosticCode::kEmptyInput));
}

TEST_CASE(every_truncation_prefix_of_valid_sample_is_safe) {
  const std::vector<std::uint8_t> sample = fx::valid_grid_2x2();
  for (std::size_t length = 0; length <= sample.size(); ++length) {
    const hg::Report report = hg::inspect(sample.data(), length);
    // The call must return for every prefix; structural counts are bounded
    // by the input size. A crash/ASan error would fail the whole run.
    CHECK(report.box_count <= length);
    if (length == sample.size()) {
      CHECK(report.admissible);
    }
  }
}

TEST_CASE(random_mutations_and_garbage_never_crash) {
  std::mt19937 rng(0x48454946u); // deterministic "HEIF" seed
  const std::vector<std::vector<std::uint8_t>> bases = {fx::valid_single(),
                                                        fx::valid_grid_2x2(),
                                                        fx::valid_single_idat_method1()};
  for (int iteration = 0; iteration < 300; ++iteration) {
    std::vector<std::uint8_t> mutated =
        bases[static_cast<std::size_t>(iteration) % bases.size()];
    const int mode = iteration % 4;
    if (mode == 0 && !mutated.empty()) {
      const std::size_t cuts = 1 + rng() % 8;
      for (std::size_t i = 0; i < cuts; ++i) {
        if (mutated.size() > 1) {
          mutated.resize(1 + rng() % mutated.size());
        }
      }
    } else if (mode == 1) {
      const std::size_t flips = 1 + rng() % 16;
      for (std::size_t i = 0; i < flips && !mutated.empty(); ++i) {
        mutated[rng() % mutated.size()] =
            static_cast<std::uint8_t>(rng() & 0xFF);
      }
    } else if (mode == 2) {
      const std::size_t appended = rng() % 64;
      for (std::size_t i = 0; i < appended; ++i) {
        mutated.push_back(static_cast<std::uint8_t>(rng() & 0xFF));
      }
    } else {
      if (!mutated.empty()) {
        const std::size_t pos = rng() % mutated.size();
        const std::size_t count = rng() % 8;
        mutated.insert(mutated.begin() + static_cast<std::ptrdiff_t>(pos),
                       count, static_cast<std::uint8_t>(rng() & 0xFF));
      }
    }
    const hg::Report report = hg::inspect(mutated);
    CHECK(report.diagnostics.size() <= 100000);
  }

  std::vector<std::uint8_t> garbage;
  for (int iteration = 0; iteration < 200; ++iteration) {
    garbage.resize(rng() % 256);
    for (std::uint8_t& byte : garbage) {
      byte = static_cast<std::uint8_t>(rng() & 0xFF);
    }
    const hg::Report report = hg::inspect(garbage);
    CHECK(report.diagnostics.size() <= 100000);
  }
}

TEST_CASE(json_report_contains_structured_fields) {
  const hg::Report report = inspect_bytes(fx::mal_iloc_overlaps_meta());
  const std::string json = hg::to_json(report);
  CHECK(json.find("\"admissible\": false") != std::string::npos);
  CHECK(json.find("HEIF_EXTENT_OVERLAPS_META") != std::string::npos);
  CHECK(json.find("\"severity\": \"error\"") != std::string::npos);
  CHECK(json.find("\"location\":") != std::string::npos);
  CHECK(json.back() == '\n');

  const hg::Report clean = inspect_bytes(fx::valid_single());
  const std::string clean_json = hg::to_json(clean);
  CHECK(clean_json.find("\"diagnostics\": []") != std::string::npos);
}

int main() {
  std::cout << "heif_guard test suite: " << testfw::registry().size()
            << " test cases\n";
  int failed_cases = 0;
  for (const testfw::TestCase& test_case : testfw::registry()) {
    testfw::g_case_failures = 0;
    std::cout << "[ RUN  ] " << test_case.name << "\n";
    try {
      test_case.function();
    } catch (const std::exception& exception) {
      testfw::print_failure("no-throw", __FILE__, __LINE__,
                            std::string("uncaught exception: ") +
                                exception.what());
    } catch (...) {
      testfw::print_failure("no-throw", __FILE__, __LINE__,
                            "unknown exception");
    }
    if (testfw::g_case_failures == 0) {
      std::cout << "[ PASS ] " << test_case.name << "\n";
    } else {
      ++failed_cases;
      std::cout << "[ FAIL ] " << test_case.name << " ("
                << testfw::g_case_failures << " assertion failure(s))\n";
    }
  }
  std::cout << "\n" << testfw::g_checks << " checks, " << testfw::g_failures
            << " failures across " << testfw::registry().size()
            << " cases; failed cases: " << failed_cases << "\n";
  return failed_cases == 0 ? 0 : 1;
}
