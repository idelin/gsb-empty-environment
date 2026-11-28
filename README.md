# Landlock Sandbox Simulator

`landlock_sim` is a dependency-free C++17 static library for offline
composition and audit of Linux Landlock filesystem policies. It models ABI
v1-v4, all 15 filesystem access rights, stacked domains, hierarchical path
backtracking, symlink and mount traversal, and the `REFER` invariants that
protect rename/link operations from reparenting privilege escalation.

The library performs no syscalls and never touches the host filesystem. It is
designed for sandbox orchestrators that need to validate policy layers before
enforcing them.

## Build

```sh
cmake -S . -B build \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Every library and test target is compiled with:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

The static archive is `liblandlock_sim.a`. The public headers are under
`include/landlock_sim/`; `landlock_sim/landlock_sim.hpp` includes the complete
API.

## ABI Coverage

The access values match the Linux UAPI:

| ABI | Added filesystem rights |
| --- | --- |
| v1 | `EXECUTE`, `WRITE_FILE`, `READ_FILE`, `READ_DIR`, `REMOVE_DIR`, `REMOVE_FILE`, `MAKE_CHAR`, `MAKE_DIR`, `MAKE_REG`, `MAKE_SOCK`, `MAKE_FIFO`, `MAKE_BLOCK`, `MAKE_SYM` |
| v2 | `REFER` |
| v3 | `TRUNCATE` |
| v4 | No additional filesystem rights; network rules are outside this library's scope |

`Layer::create()` rejects:

- handled or allowed rights unsupported by the declared ABI;
- `allowed_access` bits outside the layer's `handled_access_fs`;
- directory-only rights (`READ_DIR`, `REMOVE_DIR`, `REMOVE_FILE`, all `MAKE_*`
  variants, and `REFER`) attached to a non-directory inode.

## Policy Composition

A layer grants a right on a path when at least one rule on the path's ancestor
chain grants that right, matching the kernel's same-layer rule union behavior.
An unhandled right is permitted by that layer. A handled right is allowed only
when every stacked layer that handles it permits the path.

`REFER` is special: any layer that handles at least one filesystem right denies
reparenting unless `REFER` is explicitly handled and granted on the relevant
parent directories. ABI v1 always denies cross-directory reparenting. This
matches the kernel's documented backward-compatibility behavior.

```cpp
#include <iostream>
#include <landlock_sim/landlock_sim.hpp>

using namespace landlock_sim;

FsTree tree;
auto work = tree.ensure_directory("/tmp/work");
tree.add_regular_file("/tmp/work/output");

LayerSpec layer{
    AbiVersion::kV4,
    access_mask({FsAccess::kWriteFile, FsAccess::kReadFile,
                 FsAccess::kTruncate}),
    {PathRule{work.value(), access_mask({FsAccess::kWriteFile})}}};

auto domain = Domain::create_root(tree, layer);
if (!domain) {
  // domain.error().code / domain.error().message
}

OperationRequest write;
write.operation = Operation::kWriteFile;
write.source = "/tmp/work/output";

auto decision = domain.value().check(tree, write);
// decision.value().allowed
// decision.value().layers[i].sites / .escalation_gain
```

Use `Domain::nest(tree, spec)` to construct Layer 0 through Layer N. Child
layers can handle new rights, but a child grant never overrides an ancestor
denial. The kernel's limit of 16 stacked layers is enforced.

## Rename and Link Safety

For a cross-directory rename or link, a layer must grant `REFER` on both the
source and destination parent directories. Rename also requires the matching
`REMOVE_*` and `MAKE_*` rights; link requires the matching `MAKE_*` right.

In addition, the destination permission set must not be wider than the source
permission set on every moved inode. For a directory move, this comparison is
performed recursively over the whole subtree. Any layer that would grant a new
right after reparenting causes the operation to fail with
`LayerDecision::escalation_gain` populated. This blocks reparenting privilege
escalation even when both parent directories have `REFER`.

## Path Resolution

`FsTree::resolve()` implements:

- inode-parent backtracking for rule lookup;
- relative and absolute symlink targets, with loop detection;
- `..` across mount boundaries using namespace-view frames;
- mount aliases whose in-memory inodes remain attached to the mounted tree.

Rule checks use the final inode's ancestor chain. Therefore, a rule anchored on
the outer side of a mount point does not automatically grant access to the
mounted inode, and a symlink path grants access according to its resolved target
inode. `ResolvedPath::canonical_path`, `crossed_mount`, and `followed_symlink`
expose this behavior to audit code.

Paths passed to the API are absolute names in the simulated tree. Relative input
paths are interpreted from the simulated root.

## Static Audit

`audit()` searches in-memory paths and aliases and reports allowed operations that
violate declarations. The report includes the weak policy layers (0-based), the
requested alias, and the resolved target.

```cpp
std::vector<IsolationAssertion> assertions = {
    {"shadow-readonly", IsolationKind::kDenyPathAccess, "/etc/shadow", "",
     access_mask({FsAccess::kWriteFile, FsAccess::kTruncate})},
    {"work-escape", IsolationKind::kDenyEscape, "/tmp/work", "",
     access_mask({FsAccess::kWriteFile, FsAccess::kTruncate})},
    {"no-config-reparent", IsolationKind::kDenyRenameGain,
     "/etc/app-config", "/tmp/work", all_fs_access()},
    {"no-tool-link", IsolationKind::kDenyLinkGain,
     "/usr/bin", "/tmp/work", all_fs_access()},
};

AuditReport report = audit(tree, domain.value(), assertions);
if (!report.clean()) {
  std::cerr << report.to_string();
}
```

Audit search includes symlink aliases, mount aliases, descendants reachable
through directory symlinks/mounts, and cross-directory rename/link candidates
between the declared source and destination roots.

## Model Boundaries

- Filesystem access rights only; ABI v4 network rules are intentionally omitted.
- The tree is an offline policy fixture, not a real filesystem or VFS emulator.
- Device nodes and sockets are inode kinds for rights validation; they are not
  opened or created.
- Hard links are validated as operations but are not materialized as multiple
  names in `FsTree`.
- Pre-existing mount topology is represented explicitly with `add_mount()`;
  mount namespace changes are not simulated.

## Tests

`tests/test_landlock_sim.cpp` covers ABI/right validation, same-layer unions,
multi-layer intersections and unhandled-right defaults, child amplification
attempts, file/directory rights misuse, `TRUNCATE` omission bypasses, `REFER`
default denial, cross-directory rename/link gain blocking, symlink and mount
escapes, layer attribution, and the static audit assertions above.
