// SPDX-License-Identifier: MIT

#include "internal.hpp"

#include <exception>
#include <new>

namespace tensor_reorder {

status permute(const tensor_view& src, const int* perm, void* dst) noexcept {
  return permute_ex(src, perm, dst, workspace{}, permute_config{}, nullptr);
}

status permute_ex(const tensor_view& src, const int* perm, void* dst,
                  workspace ws, const permute_config& cfg,
                  permute_stats* stats) noexcept {
  if (stats != nullptr) {
    *stats = permute_stats{};
  }

  detail::Plan plan;
  status planned = detail::build_plan(src, perm, dst, plan);
  if (!planned.ok()) {
    return planned;
  }

  // Empty result (a zero-length dimension): nothing to copy.  Validation of
  // the descriptor/permutation still ran above.
  if (plan.total_elems == 0) {
    if (stats != nullptr) {
      stats->elements = 0;
      stats->scratch_bytes = 0;
      stats->threads_used = 1;
    }
    return status{status_code::ok, status_message(status_code::ok)};
  }

  if (plan.buffers_overlap) {
    return status{status_code::overlapping_buffers,
                  status_message(status_code::overlapping_buffers)};
  }

  permute_config effective = cfg;
  if (effective.scratch_cap == 0 ||
      effective.scratch_cap > kMaxScratchBytes) {
    effective.scratch_cap = kMaxScratchBytes;
  }
  if (effective.max_threads < 0) {
    effective.max_threads = 0;
  }

  try {
    return detail::execute_plan(plan, effective, ws, stats);
  } catch (const std::bad_alloc&) {
    return status{status_code::out_of_memory,
                  status_message(status_code::out_of_memory)};
  } catch (...) {
    return status{status_code::internal_error,
                  status_message(status_code::internal_error)};
  }
}

}  // namespace tensor_reorder
