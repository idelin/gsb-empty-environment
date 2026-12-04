#include "fastpfor/fastpfor.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check_failed(const char* expression, const char* file, int line) {
  ++g_failures;
  std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", expression, file,
               line);
}

#define CHECK(expression)                                \
  do {                                                    \
    ++g_checks;                                           \
    if (!(expression)) {                                  \
      check_failed(#expression, __FILE__, __LINE__);      \
    }                                                     \
  } while (false)

#define CHECK_THROWS(expression, exception_type)          \
  do {                                                    \
    ++g_checks;                                           \
    bool caught = false;                                  \
    try {                                                 \
      expression;                                         \
    } catch (const exception_type&) {                     \
      caught = true;                                      \
    } catch (...) {                                       \
      check_failed("wrong exception type: " #expression,  \
                   __FILE__, __LINE__);                   \
    }                                                     \
    if (!caught) {                                        \
      check_failed("no exception: " #expression,          \
                   __FILE__, __LINE__);                   \
    }                                                     \
  } while (false)

std::vector<std::uint8_t> roundtrip(
    const std::vector<std::uint32_t>& input,
    fastpfor::DeltaMode mode) {
  const std::vector<std::uint8_t> encoded =
      fastpfor::encode(input, mode);
  const std::vector<std::uint32_t> decoded =
      fastpfor::decode(encoded.data(), encoded.size());
  CHECK(decoded == input);
  return encoded;
}

}  // namespace

namespace {

void test_planner_motivating_example() {
  std::array<std::uint32_t, fastpfor::kBlockSize> values{};
  for (std::uint32_t i = 0; i < fastpfor::kBlockSize; ++i) {
    values[i] = i % 16U;
  }
  values[64] = (1U << 27) | 9U;

  const fastpfor::BlockPlan plan =
      fastpfor::plan_block(values.data(), values.size());
  CHECK(plan.main_width == 4U);
  CHECK(plan.exception_count == 1U);
  CHECK(plan.max_width == 28U);
  CHECK(plan.patch_width == 24U);
}

void test_planner_boundaries() {
  std::array<std::uint32_t, fastpfor::kBlockSize> zeros{};
  fastpfor::BlockPlan plan =
      fastpfor::plan_block(zeros.data(), zeros.size());
  CHECK(plan.main_width == 0U);
  CHECK(plan.exception_count == 0U);
  CHECK(plan.patch_width == 0U);

  std::array<std::uint32_t, fastpfor::kBlockSize> max_values{};
  for (std::uint32_t& value : max_values) {
    value = UINT32_MAX;
  }
  plan = fastpfor::plan_block(max_values.data(), max_values.size());
  CHECK(plan.main_width == 32U);
  CHECK(plan.exception_count == 0U);
  CHECK(plan.patch_width == 0U);

  std::array<std::uint32_t, fastpfor::kBlockSize> mixed{};
  for (std::uint32_t i = 0; i < fastpfor::kBlockSize; ++i) {
    mixed[i] = i < 64U ? 1U : UINT32_MAX;
  }
  plan = fastpfor::plan_block(mixed.data(), mixed.size());
  CHECK(plan.max_width == 32U);
  CHECK(plan.exception_count == 64U);
  CHECK(plan.main_width + plan.patch_width == 32U);
}

std::vector<std::uint32_t> make_outlier_deltas(
    std::size_t count, unsigned outlier_percent,
    std::mt19937& rng) {
  std::uniform_int_distribution<std::uint32_t> small(1U, 15U);
  std::uniform_int_distribution<std::uint32_t> jump(1U << 12, 1U << 14);
  std::uniform_int_distribution<unsigned> coin(0U, 99U);
  std::vector<std::uint32_t> deltas(count);
  for (std::size_t i = 0; i < count; ++i) {
    deltas[i] = coin(rng) < outlier_percent ? jump(rng) : small(rng);
  }
  return deltas;
}

std::vector<std::uint32_t> prefix_sums(
    const std::vector<std::uint32_t>& deltas) {
  std::vector<std::uint32_t> values(deltas.size());
  std::uint64_t sum = 0;
  bool saturated = false;
  for (std::size_t i = 0; i < deltas.size(); ++i) {
    if (saturated) {
      values[i] = UINT32_MAX;
      continue;
    }
    sum += deltas[i];
    if (sum >= UINT32_MAX) {
      sum = UINT32_MAX;
      saturated = true;
    }
    values[i] = static_cast<std::uint32_t>(sum);
  }
  return values;
}

}  // namespace

namespace {

void test_outlier_distributions() {
  std::mt19937 rng(0x5151u);
  const std::size_t count = fastpfor::kBlockSize * 4U;
  for (unsigned percent : {1U, 5U, 10U, 20U}) {
    const std::vector<std::uint32_t> deltas =
        make_outlier_deltas(count, percent, rng);
    const std::vector<std::uint8_t> raw =
        fastpfor::encode(deltas, fastpfor::DeltaMode::kRaw);
    CHECK(fastpfor::decode(raw.data(), raw.size()) == deltas);
    CHECK(raw.size() < count * sizeof(std::uint32_t));

    const std::vector<std::uint32_t> values = prefix_sums(deltas);
    const std::vector<std::uint8_t> raw_values =
        fastpfor::encode(values, fastpfor::DeltaMode::kRaw);
    const std::vector<std::uint8_t> delta_stream = fastpfor::encode(
        values, fastpfor::DeltaMode::kDelta1);
    CHECK(fastpfor::decode(delta_stream.data(),
                           delta_stream.size()) == values);
    CHECK(delta_stream.size() < raw_values.size());
  }
}

void test_boundary_blocks() {
  const std::array<fastpfor::DeltaMode, 2> modes = {
      fastpfor::DeltaMode::kRaw, fastpfor::DeltaMode::kDelta1};
  for (fastpfor::DeltaMode mode : modes) {
    std::vector<std::uint32_t> zeros(fastpfor::kBlockSize * 3U, 0U);
    std::vector<std::uint8_t> stream =
        fastpfor::encode(zeros, mode);
    CHECK(fastpfor::decode(stream.data(), stream.size()) == zeros);

    std::vector<std::uint32_t> max_block(fastpfor::kBlockSize,
                                         UINT32_MAX);
    stream = fastpfor::encode(max_block, mode);
    CHECK(fastpfor::decode(stream.data(), stream.size()) == max_block);
  }

  std::vector<std::uint32_t> max_deltas(fastpfor::kBlockSize,
                                        UINT32_MAX);
  std::vector<std::uint32_t> max_values = prefix_sums(max_deltas);
  const std::vector<std::uint8_t> stream = fastpfor::encode(
      max_values, fastpfor::DeltaMode::kDelta1);
  CHECK(fastpfor::decode(stream.data(), stream.size()) == max_values);
}

void test_tail_vbyte_lengths() {
  std::mt19937 rng(0x9001u);
  std::uniform_int_distribution<std::uint32_t> any_value(0U, UINT32_MAX);
  const std::size_t lengths[] = {1U, 2U, 7U, 127U, 128U, 129U,
                                 255U, 256U, 257U, 500U};
  for (std::size_t total : lengths) {
    std::vector<std::uint32_t> values(total);
    for (std::uint32_t& value : values) {
      value = any_value(rng);
    }
    roundtrip(values, fastpfor::DeltaMode::kRaw);

    std::vector<std::uint32_t> sorted(total);
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < total; ++i) {
      sum += 1U + i % 97U;
      sorted[i] = static_cast<std::uint32_t>(sum);
    }
    roundtrip(sorted, fastpfor::DeltaMode::kDelta1);
  }

  std::vector<std::uint32_t> empty;
  roundtrip(empty, fastpfor::DeltaMode::kRaw);
  roundtrip(empty, fastpfor::DeltaMode::kDelta1);
}

}  // namespace

namespace {

void test_advance_to() {
  std::mt19937 rng(0x4242u);
  std::uniform_int_distribution<std::uint32_t> step(0U, 25U);
  std::vector<std::uint32_t> values(fastpfor::kBlockSize * 12U + 37U);
  std::uint64_t sum = 0;
  for (std::uint32_t& value : values) {
    sum += step(rng);
    value = static_cast<std::uint32_t>(sum);
  }
  values.back() = UINT32_MAX;

  const std::vector<std::uint8_t> stream = fastpfor::encode(
      values, fastpfor::DeltaMode::kDelta1);
  const fastpfor::Reader reader(stream.data(), stream.size());
  CHECK(reader.size() == values.size());
  CHECK(reader.delta1());

  const std::uint32_t targets[] = {
      0U, 1U, values.front(), values[127U], values[128U],
      values[300U], values[values.size() - 2U], UINT32_MAX,
      UINT32_MAX - 1U};
  for (std::uint32_t target : targets) {
    const std::size_t expected = static_cast<std::size_t>(
        std::lower_bound(values.begin(), values.end(), target) -
        values.begin());
    const std::size_t actual = reader.advance_to(target);
    CHECK(actual == expected);
    if (expected < values.size()) {
      CHECK(reader.at(actual) >= target);
      if (expected > 0U) {
        CHECK(reader.at(expected - 1U) < target);
      }
    }
  }

  std::vector<std::uint32_t> all;
  reader.decode_all(all);
  CHECK(all == values);
}

void test_advance_to_raw() {
  std::vector<std::uint32_t> values(fastpfor::kBlockSize * 3U + 5U);
  for (std::size_t i = 0; i < values.size(); ++i) {
    values[i] = static_cast<std::uint32_t>(i * 1000U);
  }
  const std::vector<std::uint8_t> stream =
      fastpfor::encode(values, fastpfor::DeltaMode::kRaw);
  const fastpfor::Reader reader(stream.data(), stream.size());
  CHECK(!reader.delta1());
  CHECK(reader.advance_to(2500U) == 3U);
  CHECK(reader.advance_to(0U) == 0U);
  CHECK(reader.advance_to(UINT32_MAX) == reader.size());
}

void test_advance_to_tail_only_and_zeros() {
  std::vector<std::uint32_t> tail_only = {3U, 7U, 11U, 19U, 42U};
  std::vector<std::uint8_t> stream = fastpfor::encode(
      tail_only, fastpfor::DeltaMode::kDelta1);
  fastpfor::Reader reader(stream.data(), stream.size());
  CHECK(reader.size() == tail_only.size());
  CHECK(reader.advance_to(1U) == 0U);
  CHECK(reader.advance_to(11U) == 2U);
  CHECK(reader.advance_to(43U) == reader.size());

  std::vector<std::uint32_t> zeros(fastpfor::kBlockSize * 2U + 3U, 0U);
  stream = fastpfor::encode(zeros, fastpfor::DeltaMode::kDelta1);
  const fastpfor::Reader zero_reader(stream.data(), stream.size());
  CHECK(zero_reader.advance_to(0U) == 0U);
  CHECK(zero_reader.advance_to(1U) == zero_reader.size());

  std::vector<std::uint32_t> empty;
  const std::vector<std::uint8_t> empty_stream =
      fastpfor::encode(empty, fastpfor::DeltaMode::kDelta1);
  const fastpfor::Reader empty_reader(empty_stream.data(),
                                      empty_stream.size());
  CHECK(empty_reader.size() == 0U);
  CHECK(empty_reader.advance_to(0U) == 0U);
  std::vector<std::uint32_t> decoded;
  empty_reader.decode_all(decoded);
  CHECK(decoded.empty());
}

}  // namespace

namespace {

void test_corruption_defense() {
  std::vector<std::uint32_t> values;
  for (std::uint32_t i = 0; i < fastpfor::kBlockSize * 4U + 17U;
       ++i) {
    values.push_back(i * 31U);
  }
  const std::vector<std::uint8_t> good = fastpfor::encode(
      values, fastpfor::DeltaMode::kDelta1);

  CHECK_THROWS(fastpfor::decode(nullptr, 0U),
               fastpfor::CorruptStreamException);
  for (std::size_t length = 1; length < good.size(); length += 17U) {
    CHECK_THROWS(fastpfor::decode(good.data(), length),
                 fastpfor::CorruptStreamException);
  }

  const std::size_t damaged_offsets[] = {
      0U, 4U, 8U, 16U, 17U, 20U, good.size() - 1U,
      good.size() - 2U, good.size() - 12U};
  for (std::size_t byte_index : damaged_offsets) {
    std::vector<std::uint8_t> damaged = good;
    damaged[byte_index] =
        static_cast<std::uint8_t>(damaged[byte_index] ^ 0xA5U);
    bool failed = false;
    try {
      auto decoded = fastpfor::decode(damaged.data(), damaged.size());
      failed = decoded != values;
    } catch (const fastpfor::CorruptStreamException&) {
    }
    CHECK(!failed);
  }

  std::vector<std::uint8_t> bad_magic = good;
  bad_magic[0] = static_cast<std::uint8_t>(bad_magic[0] ^ 0xFFU);
  CHECK_THROWS(fastpfor::decode(bad_magic.data(), bad_magic.size()),
               fastpfor::CorruptStreamException);

  constexpr std::size_t kFirstBlockHeader = 20U;
  const std::uint8_t block_corruptions[][3] = {
      {33U, 0U, 0U},   // main width above 32
      {20U, 20U, 0U},  // main + patch exceeds 32
      {0U, 0U, 129U},  // exception count above block size
      {0U, 0U, 1U},    // exception without high bits
  };
  for (const auto& corruption : block_corruptions) {
    std::vector<std::uint8_t> damaged = good;
    for (std::size_t field = 0; field < 3U; ++field) {
      damaged[kFirstBlockHeader + field] = corruption[field];
    }
    CHECK_THROWS(fastpfor::decode(damaged.data(), damaged.size()),
                 fastpfor::CorruptStreamException);
  }
}

void test_capacity_invalid_input_and_determinism() {
  std::vector<std::uint32_t> values(fastpfor::kBlockSize * 2U + 11U);
  for (std::size_t i = 0; i < values.size(); ++i) {
    values[i] = static_cast<std::uint32_t>(i * 7U);
  }
  const std::vector<std::uint8_t> expected =
      fastpfor::encode(values, fastpfor::DeltaMode::kRaw);
  CHECK(expected.size() <=
        fastpfor::max_compressed_size(
            values.size(), fastpfor::DeltaMode::kRaw));

  std::vector<std::uint8_t> small(expected.size() - 1U);
  CHECK_THROWS(fastpfor::encode(values.data(), values.size(),
                                fastpfor::DeltaMode::kRaw,
                                small.data(), small.size()),
               fastpfor::OutputTooSmallError);

  std::vector<std::uint8_t> exact(expected.size());
  const std::size_t written = fastpfor::encode(
      values.data(), values.size(), fastpfor::DeltaMode::kRaw,
      exact.data(), exact.size());
  CHECK(written == expected.size());
  CHECK(exact == expected);

  const std::vector<std::uint8_t> second =
      fastpfor::encode(values, fastpfor::DeltaMode::kRaw);
  CHECK(second == expected);

  std::vector<std::uint32_t> unsorted = {1U, 3U, 2U};
  CHECK_THROWS(fastpfor::encode(unsorted, fastpfor::DeltaMode::kDelta1),
               fastpfor::InvalidInputError);
}

void test_randomized_roundtrips() {
  std::mt19937 rng(0x7777u);
  std::uniform_int_distribution<std::uint32_t> width_coin(0U, 5U);
  std::uniform_int_distribution<std::uint32_t> low_value(0U, 63U);
  std::uniform_int_distribution<std::uint32_t> high_value(1U << 24,
                                                          UINT32_MAX);
  const std::array<fastpfor::DeltaMode, 2> modes = {
      fastpfor::DeltaMode::kRaw, fastpfor::DeltaMode::kDelta1};

  for (int iteration = 0; iteration < 200; ++iteration) {
    const std::size_t count =
        static_cast<std::size_t>(rng() % 600U);
    std::vector<std::uint32_t> deltas(count);
    for (std::uint32_t& delta : deltas) {
      delta = width_coin(rng) == 0U ? high_value(rng)
                                    : low_value(rng);
    }

    for (fastpfor::DeltaMode mode : modes) {
      if (mode == fastpfor::DeltaMode::kRaw) {
        roundtrip(deltas, mode);
      } else {
        const std::vector<std::uint32_t> sorted = prefix_sums(deltas);
        roundtrip(sorted, mode);
      }
    }
  }
}

}  // namespace

int main() {
  test_planner_motivating_example();
  test_planner_boundaries();
  test_outlier_distributions();
  test_boundary_blocks();
  test_tail_vbyte_lengths();
  test_advance_to();
  test_advance_to_raw();
  test_advance_to_tail_only_and_zeros();
  test_corruption_defense();
  test_capacity_invalid_input_and_determinism();
  test_randomized_roundtrips();

  std::printf("checks=%d failures=%d\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
