#pragma once

#include "cgv2/fixed_point.hpp"

#include <string>
#include <string_view>

namespace cgv2 {

struct PsiAverages {
  FixedQ32 someAvg10;
  FixedQ32 fullAvg10;
};

struct PressureSnapshot {
  PsiAverages cpu;
  PsiAverages memory;
  PsiAverages io;
};

// Parses one PSI block, e.g.
//   some avg10=1.23 avg60=0.50 avg300=0.10 total=123456
//   full avg10=0.40 avg60=0.20 avg300=0.05 total=45678
// Unknown fields are ignored; both some and full must be present.
PsiAverages parsePsiBlock(std::string_view block);

}  // namespace cgv2
