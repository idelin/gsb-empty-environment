#pragma once

// rdma_guard: zero-dependency C++17 RoCEv2 memory-access security verifier.
//
// Include this single header for the public API; the implementation is linked
// from the rdma_guard static library (or compiled directly from src/).

#include "rdma_guard/byte_order.hpp"
#include "rdma_guard/memory_registry.hpp"
#include "rdma_guard/psn_window.hpp"
#include "rdma_guard/qp_table.hpp"
#include "rdma_guard/types.hpp"
#include "rdma_guard/verifier.hpp"
#include "rdma_guard/wire.hpp"
