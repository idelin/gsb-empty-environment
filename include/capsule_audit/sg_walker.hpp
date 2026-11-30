#pragma once

#include <vector>

#include "capsule_audit/physical_memory.hpp"
#include "capsule_audit/types.hpp"

namespace capsule_audit {

// Sequentially walks a physical EFI_CAPSULE_BLOCK_DESCRIPTOR chain.
//
// Each 16-byte little-endian descriptor contains a uint64 Length followed by
// an 8-byte union:
//   * Length > 0                         -> data block [DataBlock, +Length)
//   * Length == 0 && union != 0          -> continuation descriptor array
//   * Length == 0 && union == 0          -> end-of-list terminator
//
// The walker rejects 64-bit wrap-around, continuation cycles, descriptor
// array overlap, data block overlap, descriptor/data aliasing and resource
// exhaustion defined by the policy.
SgWalkResult walk_sg_list(const IPhysicalMemory& memory,
                          PhysAddr root_sg_address,
                          const AuditPolicy& policy);

}  // namespace capsule_audit
