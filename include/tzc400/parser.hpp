#pragma once

#include "tzc400/model.hpp"
#include "tzc400/registers.hpp"

namespace tzc400 {

// Decodes a raw register snapshot and performs every static structural
// constraint check (alignment, sizing, subregions, region 0 coverage,
// 64-bit wrap detection and filter/NSAID matrix decoding).
//
// Structural problems are recorded in the returned report. The model is
// always populated with the decoded values so callers can keep auditing;
// Report::has_error() indicates whether the snapshot is valid.
TzcModel parse_snapshot(const RegisterSnapshot &snapshot, Report &report);

} // namespace tzc400
