# SuRF: Succinct Range Filter (C++17)

An embeddable, zero-dependency SuRF implementation for LSM-Tree SSTables.
It supports point filtering and range-existence filtering with **zero false
negatives**, using a truncated Fast Succinct Trie (FST).

## Layout

- `include/surf/bit_vector.hpp` - compact bit vector with `O(1)` rank and
  `O(log n)` select.
- `include/surf/surf.hpp` - public `SuRF` / `RangeFilter` API.
- `src/surf.cpp` - builder, LOUDS-Dense/LOUDS-Sparse encoder, queries.
- `tests/test_surf.cpp` - zero-FN and false-positive-rate tests.

## Encoding

Keys are truncated to their shortest unique prefix.  The upper levels are
encoded by LOUDS-Dense:

- `D-Labels`: 256-bit branch-label bitmap per dense node.
- `D-HasChild`: 256-bit internal-child bitmap per dense node.
- `D-IsPrefixKey`: one bit per dense node, marking an exact key at the node.
- Dense child ids use `rank1(D-HasChild, edge_pos)`; dense-to-sparse
  transitions use `rank1(D-HasChild, edge_pos) - dense_node_count`.

Lower levels use LOUDS-Sparse:

- `S-Labels`: byte array of labels in level order.
- `S-HasChild`: one bit per label.
- `S-LOUDS`: one bit per label, set at each sparse-node start.
- `S-IsPrefixKey`: one bit per sparse node, used for rank arithmetic.
- A node that is also an exact key starts with the special byte `0xFF`;
  a lone real `0xFF` child remains distinguishable.

The cut-off level is the largest `l` satisfying
`DenseSize(l) * sparse_dense_ratio <= SparseSize(l)` (default ratio `64`).

## Modes

- `SuffixMode::kNone` (`SuRF-Base`): no suffix bits; leaf reach is accepted.
- `SuffixMode::kHash` (`SuRF-Hash`): stores `hash_suffix_bits` bits of the
  full-key hash at each leaf.
- `SuffixMode::kReal` (`SuRF-Real`): stores up to `real_suffix_len` real
  bytes following the truncated prefix; improves point and narrow-range FPRs.

## API

```cpp
#include "surf/surf.hpp"

std::vector<std::string> sorted_unique_keys = ...;  // arbitrary binary bytes
surf::Options options;
options.mode = surf::SuffixMode::kReal;
options.real_suffix_len = 2;
options.sparse_dense_ratio = 32;

surf::SuRF filter(std::move(sorted_unique_keys), options);

bool maybe_present = filter.LookupKey(key);  // false => definitely absent
bool maybe_in_range =
    filter.LookupRange(lo, /*lo_inc=*/true, hi, /*hi_inc=*/false);

std::optional<std::string> next = filter.MoveToKeyGreaterThan(key, true);
std::uint64_t approx_count = filter.ApproximateCount(lo, hi);
```

Input keys must be strictly sorted and duplicate-free.  Ordering is bytewise
unsigned lexicographic order.  Returned keys from `MoveToKeyGreaterThan` may be
truncated prefixes; in `SuRF-Real` mode the known suffix bytes are appended.
For range filtering, a `true` result may be a false positive, while `false`
is exact.

## Build and Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cd build && ctest --output-on-failure
```

All code compiles with
`-std=c++17 -Wall -Wextra -Wconversion -Werror`.

The test suite covers prefix keys, empty keys, `0x00`/`0xFF` keys, all
open/closed range boundaries, multi-level LOUDS-Dense, randomized
zero-false-negative checks, and Base/Hash/Real FPR comparisons.
