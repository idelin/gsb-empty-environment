#include "test_framework.hpp"

#include "cgv2/fixed_point.hpp"
#include "cgv2/psi.hpp"
#include "cgv2/types.hpp"

#include <cstdint>
#include <stdexcept>

using namespace cgv2;

TEST(fixed_point_ratio_and_apply) {
  const FixedQ32 quarter = FixedQ32::fromFraction(1U, 4U);
  CHECK_EQ(quarter.raw(), FixedQ32::kOne / 4U);
  CHECK_EQ(quarter.apply(1000U), 250U);
  CHECK_EQ(quarter.apply(3U), 0U);

  const FixedQ32 percent = FixedQ32::fromPercentHundredths(1234U);
  CHECK_EQ(percent.percentHundredths(), 1234U);
  // apply() deliberately floors, so the Q32.32 representation may lose one
  // unit when a ratio is round-tripped.
  CHECK_EQ(percent.apply(10000U), 1233U);

  CHECK_EQ(FixedQ32::fromInteger(3U).apply(10U), 30U);
  CHECK_EQ(FixedQ32::fromFraction(1U, 0U).raw(), 0U);
}

TEST(fixed_point_saturating_muldiv) {
  CHECK_EQ(saturatingMulDiv(kU64Max, 2U, 1U), kU64Max);
  CHECK_EQ(saturatingMulDiv(kU64Max, kU64Max, kU64Max), kU64Max);
  const std::uint64_t wide = std::uint64_t{1} << 40U;
  CHECK_EQ(saturatingMulDiv(wide, wide, wide), wide);
  CHECK_EQ(saturatingMulDiv(100U, 0U, 7U), 0U);
  CHECK_EQ(saturatingMulDiv(100U, 7U, 0U), 0U);
}

TEST(fixed_point_saturated_arithmetic) {
  CHECK_EQ(FixedQ32::add(FixedQ32::fromRaw(kU64Max), FixedQ32::fromInteger(1U))
               .raw(),
           kU64Max);
  CHECK_EQ(FixedQ32::sub(FixedQ32::fromInteger(1U),
                         FixedQ32::fromInteger(2U))
               .raw(),
           0U);
  CHECK_EQ(FixedQ32::min(FixedQ32::fromInteger(1U),
                         FixedQ32::fromInteger(2U))
               .raw(),
           FixedQ32::kOne);
}

TEST(parse_avg10_values) {
  CHECK_EQ(parseAvg10("0.00").raw(), 0U);
  CHECK_EQ(parseAvg10("12.34").percentHundredths(), 1234U);
  CHECK_EQ(parseAvg10("100.00").raw(), FixedQ32::kOne);
  CHECK_EQ(parseAvg10("avg10=5.5").percentHundredths(), 550U);
  CHECK_EQ(parseAvg10(" 7 ").percentHundredths(), 700U);
  CHECK_THROWS_AS(parseAvg10(""), std::invalid_argument);
  CHECK_THROWS_AS(parseAvg10("abc"), std::invalid_argument);
  CHECK_THROWS_AS(parseAvg10("101.00"), std::invalid_argument);
  CHECK_THROWS_AS(
      parseAvg10(std::string_view("999999999999999999999999.00")),
      std::invalid_argument);
  CHECK_THROWS_AS(parseAvg10("1.2.3"), std::invalid_argument);
}

TEST(parse_psi_block) {
  const PsiAverages averages = parsePsiBlock(
      "some avg10=12.34 avg60=1.00 avg300=0.10 total=100\n"
      "full avg10=3.21 avg60=0.50 avg300=0.05 total=50\n");
  CHECK_EQ(averages.someAvg10.percentHundredths(), 1234U);
  CHECK_EQ(averages.fullAvg10.percentHundredths(), 321U);

  CHECK_THROWS_AS(
      parsePsiBlock("some avg10=1.00 avg60=0.00 avg300=0.00 total=1\n"),
      std::invalid_argument);
  CHECK_THROWS_AS(parsePsiBlock("full avg10=1.00\nsome avg60=0.00\n"),
                  std::invalid_argument);
}
