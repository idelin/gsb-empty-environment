#pragma once

// Tree-based speculative decoding: tree-causal masking plus unbiased
// multi-branch rejection sampling. C++17, header-only, zero dependencies.

#include "tspec/numerics.hpp"
#include "tspec/rejection.hpp"
#include "tspec/rng.hpp"
#include "tspec/tree.hpp"
