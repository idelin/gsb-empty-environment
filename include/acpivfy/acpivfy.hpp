// acpivfy - header-only static verification library for ACPI security
// tables consumed by the secure-boot / IOMMU boot pre-check module.
//
// Including this single header provides the complete API; there are no
// third-party dependencies and no separate translation units to link.
#pragma once

#include "dmar.hpp"
#include "endian.hpp"
#include "ivrs.hpp"
#include "ranges.hpp"
#include "report.hpp"
#include "sdt.hpp"
#include "sdev.hpp"
#include "tpm2.hpp"
#include "types.hpp"
#include "verifier.hpp"
