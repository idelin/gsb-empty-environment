#pragma once

// Embeddable, dependency-free static verifier for the ARM CoreLink TZC-400
// TrustZone Address Space Controller. Include this single header and link
// the tzc400 static library.

#include "tzc400/audit.hpp"
#include "tzc400/model.hpp"
#include "tzc400/parser.hpp"
#include "tzc400/permission.hpp"
#include "tzc400/registers.hpp"
