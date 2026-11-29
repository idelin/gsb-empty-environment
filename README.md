# MIG Control Plane

Zero-dependency, header-only C++17 library for NVIDIA A100-80GB / H100
Multi-Instance GPU control planes:

- exact 7-slice hardware placement model (`7g/4g/3g/2g/1g/1g+me`);
- per-GI Compute Instance (CI) SM-slice capacity enforcement;
- cluster-level fragmentation-aware packing;
- strict dynamic reconfiguration with minimum destroy/rebuild steps.

All public headers are under `include/mig/` and build with:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## Hardware Model

A standard 7-slice GPU uses slice bits `0..6`. The legal GI homes are:

| Profile | Slices | Legal start offsets | Slice mask at start |
|---|---:|---|---|
| `7g.80gb` | 7 | `0` | `[0..6]` = `0x7F` |
| `4g.40gb` | 4 | `0` | `[0..3]` = `0x0F` |
| `3g.40gb` | 3 | `0`, `4` | `[0..2]` / `[4..6]` |
| `2g.20gb` | 2 | `0`, `2`, `4` | `[0..1]` / `[2..3]` / `[4..5]` |
| `1g.10gb` | 1 | `0..6` | one bit |
| `1g.10gb+me` | 1 | media-engine slot, default `0` | one bit |

The implementation rejects, for example, `3g` at offsets `1/2/3/5/6`,
`4g` at any offset except `0`, and invalid split widths that leave `0..6`.

`HardwareConfig` provides two board-specific knobs:

- `media_engine_start_mask`: where the single media engine physically lives
  (default bit `0`); at most one `+me` GI can exist per GPU.
- `strict_slice3_crossbar`: when true, a 1g GI on bridge slice `3` is mutually
  exclusive with `4g`/`3g` even if their memory-slice masks do not overlap.

## Quick Start

```cpp
#include <mig/mig.hpp>

mig::Cluster cluster = mig::Cluster::uniform(2);  // two 7-slice GPUs

// Fragmentation-aware: chooses offset 6 first on an empty GPU.
mig::ClusterPlacementResult one =
    cluster.place(mig::ProfileId::G1_10GB, /*migratable=*/true,
                  /*active=*/false);

// Offset 0 remains available for 4g and 1g+me.
mig::ClusterPlacementResult big =
    cluster.place(mig::ProfileId::G4_40GB, /*migratable=*/false,
                  /*active=*/true);

mig::ReconfigurationRequest request;
request.profile = mig::ProfileId::G3_40GB;

mig::ReconfigurationPlan plan =
    mig::plan_reconfiguration(cluster, request);
if (plan.feasible) {
  mig::Status applied = mig::apply_reconfiguration_plan(cluster, plan);
}
```

`Gpu` can also be populated directly:

```cpp
mig::Gpu gpu(0);
mig::AllocationResult gi =
    gpu.allocate(mig::ProfileId::G2_20GB, 2,
                 /*migratable=*/true, /*active=*/false);
gpu.add_compute_instance(gi.id, /*ci_id=*/7, /*compute_slices=*/1);
```

CI capacity is the GI's physical slice count. CI count is also capped by the
profile (`1g` -> 1, `2g` -> 2, ..., `7g` -> 7); the sum of CI SM slices may
never exceed the GI capacity.

## Fragmentation-Aware Packing

Every candidate placement is scored by the loss in remaining large-profile
capability:

| Capability | Default weight |
|---|---:|
| future `4g` | 10000 |
| future `3g` | 1000 per legal home |
| future `2g` | 100 per legal home |
| future `1g+me` | 5000 |

`choose_placement()` picks the minimum-damage legal slot across the cluster,
then maximizes remaining capability. Ties prefer higher offsets, so on an empty
GPU the first `1g` lands at `6`, the second at `5`, and the third at `4`; offset
`0` stays free for `4g` / `1g+me` and offset `4` stays free for `3g` whenever
the hardware constraints permit it. When a lower half is already fragmented,
the damage function naturally selects that half instead.

`FragmentationPolicy` lets callers override the four weights.

## Reconfiguration Planner

`plan_reconfiguration()` returns a legal destroy/rebuild plan for a new GI:

- only GIs with `migratable && !active` are ever destroyed;
- active GIs and non-migratable GIs are hard obstacles and are never touched;
- the planner iterates relocation counts from smallest to largest, so the first
  feasible level is the minimum number of relocated GIs;
- relocated GIs may be rebuilt on any GPU with legal capacity.

Search strategy:

1. **Target-GPU exact search**: move zero or more movable GIs off the GPU that
   will host the request, then pack them into the rest of the cluster.
2. **Cascading destination defragmentation**: when step 1 is infeasible and the
   cluster has at most 14 movable GIs, movable GIs on destination GPUs may also
   be rebuilt. This handles cases where a relocated large GI is blocked by
   movable neighbours on every destination.

Step accounting:

- each relocated GI costs `destroy + recreate = 2` steps;
- `total_steps = 2 * relocated_count + 1`, where `+1` creates the new request;
- `relocation_steps = 2 * relocated_count`.

`apply_reconfiguration_plan()` validates all destroy preconditions on a copy,
rebuilds the layout, validates the result, and commits atomically. Idle GIs'
CI layouts are preserved when they are recreated.

## Build And Test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/mig_demo
```

The test binary covers:

- every profile's legal and illegal start offsets (including `3g` at `1`);
- slice-mask width/range validation;
- `1g+me` media-engine uniqueness and alternate hardware slot;
- optional strict slice-3 crossbar exclusion;
- `1g` choosing offset `6` and preserving `4g` / `1g+me` capacity;
- `3g` / `2g` protecting offset `0`;
- CI count and SM-slice overflow rejection;
- zero-relocation, one-relocation, two-relocation, and cross-GPU plans;
- minimum-step assertions and stale/immovable plan rejection;
- cascading destination defragmentation across three GPUs;
- CI preservation through GI relocation.

## Notes

- `GiId` is local to a `Gpu`; a cluster-wide identity is
  `(gpu_index, gi_id)`. Cross-GPU rebuilding allocates a fresh collision-free id
  when the original id is already used on the destination.
- The planner's cascading fallback is intentionally bounded to 14 movable GIs to
  keep worst-case subset search predictable. Target-GPU relocation remains exact
  for larger clusters.
