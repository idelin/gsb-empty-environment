# Linux Mount Propagation Simulator

`mount_propagation` is a small, embeddable C++17 library for simulating Linux
mount-namespace propagation. It models mount trees, peer groups, master/slave
links, shared-and-slave composite mounts, namespace clones, bind mounts, and
propagated unmounts. It has no third-party dependencies and no platform-specific
headers or syscalls.

The implementation follows the rules in `mount_namespaces(7)` and the Linux
shared-subtree documentation:

- `MS_SHARED`, `MS_SLAVE`, `MS_PRIVATE`, and `MS_UNBINDABLE` transitions,
  including `MS_REC`.
- Shared-and-slave mounts and master-to-slave cascades.
- Peer-group IDs shared by every mount in the same peer group.
- A master peer-group pointer for every slave relation.
- Namespace cloning that preserves peer groups, converts shared mounts to
  slaves, or makes the clone private.
- Recursive bind-mount pruning of unbindable subtrees and rejection of direct
  binds from unbindable mounts.
- Mount and unmount events at arbitrary nodes, including stacked mounts.
- Propagation-cycle detection and structural validation.

## Build

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The library target is `mount_propagation` (also exported in-tree as
`mountprop::mount_propagation` and `ps_b2e8a9676c`).

After installation:

```cmake
find_package(mountprop CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE mountprop::mount_propagation)
```

## Public Header

```cpp
#include "mount_propagation.hpp"
```

Equivalent umbrella headers are provided at
`mount_propagation/mount_propagation.hpp`, `mount_tree.hpp`,
`mount_namespace.hpp`, and `linux_mount_propagation.hpp`.

## Quick Start

```cpp
#include "mount_propagation.hpp"

using namespace mountprop;

MountPropagationModel model;
MountNamespace& host = model.createNamespace("host");

Mount& data = model.mount(host.root(), "data", "/dev/sdb1");
model.makeShared(data);

MountNamespace& peer = model.cloneNamespace(host);
MountNamespace& container =
    model.cloneNamespace(host, CloneMode::MakeSlave);

Mount& volume = model.mount(data, "volume", "/dev/sdc1");
// volume exists under /data/volume in host, peer, and container.
// In the slave-only container it is a slave of volume's new peer group.

assert(host.findByPath("/data/volume") != nullptr);
assert(peer.findByPath("/data/volume") != nullptr);
assert(container.findByPath("/data/volume") != nullptr);
```

## Semantics

### Mount nodes

Each `Mount` has:

- A unique mount ID.
- Parent and namespace links.
- A mount-point key beneath its parent, plus a computed absolute path.
- Ordered mount stacks when several mounts share one mount point.
- A peer-group ID (`groupId()`, zero means private/unshared).
- A master peer-group ID (`masterGroupId()`, zero means not a slave).
- `Mount* master()`, which returns a representative mount of the master peer
  group when one is visible.

`PropagationType` is derived from those relations:

| Peer group | Master | Unbindable | Type |
|---|---|---|---|
| no | no | no | `Private` |
| yes | no | no | `Shared` |
| no | yes | no | `Slave` |
| yes | yes | no | `SharedAndSlave` |
| no | no | yes | `Unbindable` |

### Propagation transitions

The transition table matches `mount_namespaces(7)`:

| Existing \ New | `makeShared` | `makeSlave` | `makePrivate` | `makeUnbindable` |
|---|---|---|---|---|
| `shared` | shared | slave, or private if the sole peer | private | unbindable |
| `slave` | shared+slave | slave | private | unbindable |
| `shared+slave` | shared+slave | slave | private | unbindable |
| `private` | shared | private | private | unbindable |
| `unbindable` | shared | unbindable | private | unbindable |

When a shared mount is made a slave and other peers remain, its former peer
group becomes its master. If it was the only peer but already had a master, that
master is retained. A sole peer with no master becomes private.

All four operations accept `recursive = true`; convenience aliases
`makeRShared`, `makeRSlave`, `makeRPrivate`, and `makeRUnbindable` are provided.

### New mounts and bind mounts

Creating a child below a shared parent creates a new shared peer group containing
the child copies under every peer and every downstream slave. Copies under a
shared-and-slave parent form their own child peer group whose master is the
upstream child group, producing the canonical multi-level cascade.

Bind mounts follow the source/destination propagation matrix:

- Unbindable source: rejected with `ErrorCode::UnbindableSource`.
- Shared source: the new mount joins the source peer group.
- Slave source: the new mount is a slave of the same master group.
- Shared destination plus nonshared source: the new mount is shared in a new
  group.
- Shared destination plus slave source: shared-and-slave.

Recursive binds copy the source subtree and automatically prune unbindable
mounts and their descendants.

### Namespace cloning

`cloneNamespace(source)` preserves each mount's propagation type. Copies of
shared mounts join the same peer group, so mount and unmount events flow in both
directions.

`cloneNamespace(source, CloneMode::MakeSlave)` models a less-privileged clone:
each shared mount copy becomes a slave of its former peer group. Events flow
from the parent namespace into the clone, but not back.

`CloneMode::MakePrivate` makes all copied mounts private.

`cloneNamespaceRejectingUnbindable` (or
`CloneOptions{reject_unbindable=true}`) rejects a clone containing any
unbindable mount with `ErrorCode::CloneRejected`. The default clone preserves
unbindable mounts, as Linux does.

### Unmount

Unmounting a mount propagates the event to the peers of its parent mount and
down the slave tree. The corresponding most-recently-mounted children are
removed. A non-recursive unmount fails with `ErrorCode::Busy` if the target or
any propagated target has submounts. Only the topmost mount in a stack can be
unmounted.

### Cycle safety

Operations reject propagation cycles with `ErrorCode::PropagationCycle`.
`validate()` checks tree links, namespace indices, group membership, master
links, unbindable invariants, and group-master cycles. `validationErrors()`
returns a detailed list and `hasPropagationCycle()` performs the group-cycle
check directly.

## Error handling

Operations throw `mountprop::MountError`, which exposes `code()`:

`InvalidArgument`, `MountNotFound`, `NamespaceNotFound`, `NotTopmost`, `Busy`,
`UnbindableSource`, `UnbindableTarget`, `PropagationCycle`, `CloneRejected`,
`AlreadyRemoved`, and `InternalInvariant`.

## Notes

- The model is deliberately deterministic and in-memory; it never invokes
  `mount(2)`, `unmount(2)`, `unshare(2)`, or `clone(2)`.
- It is not internally synchronized. Use one model per thread or add external
  locking.
- Mount paths are logical mount-point keys. Multiple path components are
  supported and matched by absolute path.
