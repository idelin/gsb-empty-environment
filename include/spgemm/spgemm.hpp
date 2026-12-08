#pragma once

// Umbrella header for the pure-standard-library C++20 sparse matrix library.
//
// Quick start:
//   #include <spgemm/spgemm.hpp>
//   using namespace spgemm;
//   auto a = csr_from_triplets<double>(R, K, triplets_a);
//   auto b = csr_from_triplets<double>(K, S, triplets_b);
//   auto result = spgemm_csr(a, b);
//   const CsrMatrix<double>& c = result.matrix;
//
// No third-party dependencies; only the C++ standard library is used.

#include "spgemm/config.hpp"
#include "spgemm/error.hpp"
#include "spgemm/generate.hpp"
#include "spgemm/heap_audit.hpp"
#include "spgemm/matrix.hpp"
#include "spgemm/reference.hpp"
#include "spgemm/kernel.hpp"
#include "spgemm/stats.hpp"
#include "spgemm/transpose.hpp"
