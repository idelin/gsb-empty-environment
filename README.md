分布式文件系统锁管理器在实现 POSIX `fcntl(F_SETLK/F_SETLKW)` 字节区间建议锁时，同一进程对同一文件的重叠读写锁升级/降级与局部解锁会触发复杂的区间分裂与相邻同类型合并，而多进程阻塞等待区间锁交错时还必须实时检测等待图（Wait-For Graph）中的死锁环并返回 `EDEADLK`。请为存储锁服务实现可导入的 Go POSIX 字节区间锁管理器包（仅用标准库）。包需支持 64 位闭区间 `[start, end]`（含到 EOF 的无界上界 `len=0`）的共享读锁（`F_RDLCK`）、排他写锁（`F_WRLCK`）与解锁（`F_UNLCK`）：同持有者内部支持局部升级/降级/解锁触发精确三段分裂及相邻同型区间自动合并；跨持有者支持非阻塞冲突查询（`F_GETLK` 返回首个冲突锁信息）与阻塞等待队列，在入队等待前检测等待图环路立即返回 `EDEADLK`，并在持有者释放任意区间时按序唤醒所有已不再冲突的等待者。通过复杂重叠分裂合并、三方循环等待死锁拦截与并发 -race 压测验证区间零错位与零假死锁。

## Implementation

The importable package is `posixlock` (`prescreen.local/ps-7ef2066cff/posixlock`) and uses only the Go standard library.

Intervals are inclusive: `[Start, Start+Len-1]`. `Len == 0` means `[Start, +∞)` / through EOF. `Flock.PID` is the stable process/owner identity.

```go
package main

import (
    "context"
    "errors"
    "time"

    "prescreen.local/ps-7ef2066cff/posixlock"
)

func main() {
    manager := posixlock.NewLockManager()
    file := manager.File("volume-1/inode-42")

    // Owner 1 takes an exclusive lock on inclusive bytes [0, 100].
    if err := file.SetLK(posixlock.Flock{
        Type:  posixlock.F_WRLCK,
        Start: 0,
        Len:   101,
        PID:   1,
    }); err != nil {
        panic(err)
    }

    query := posixlock.Flock{Type: posixlock.F_RDLCK, Start: 0, Len: 101, PID: 2}
    if err := file.GetLK(&query); err != nil {
        panic(err)
    }
    // query is overwritten with the first conflict: owner 1, F_WRLCK.

    if err := file.SetLK(posixlock.Flock{
        Type:  posixlock.F_RDLCK,
        Start: 0,
        Len:   101,
        PID:   2,
    }); !errors.Is(err, posixlock.EAGAIN) {
        panic("expected EAGAIN")
    }

    if err := file.Unlock(1, 0, 101); err != nil {
        panic(err)
    }

    ctx, cancel := context.WithTimeout(context.Background(), time.Second)
    defer cancel()
    // In a three-owner cycle this returns posixlock.EDEADLK before enqueue.
    if err := file.SetLKW(ctx, posixlock.Flock{
        Type:  posixlock.F_RDLCK,
        Start: 30,
        Len:   41,
        PID:   2,
    }); err != nil {
        panic(err)
    }
}
```

For cycle handling, callers should use `errors.Is(err, posixlock.EDEADLK)` (the value is the platform `syscall.EDEADLK`). The POSIX-style dispatcher is also available:

```go
lock := posixlock.Flock{Type: posixlock.F_WRLCK, Start: 0, Len: 101, PID: 1}
if err := manager.Fcntl("volume-1/inode-42", posixlock.F_SETLK, &lock); err != nil {
    panic(err)
}

query := posixlock.Flock{Type: posixlock.F_RDLCK, Start: 0, Len: 101, PID: 2}
if err := manager.Fcntl("volume-1/inode-42", posixlock.F_GETLK, &query); err != nil {
    panic(err)
}
```

`FileLocker` keeps each owner's normalized disjoint intervals, splits partial upgrades/downgrades/unlocks into exact outer/request pieces, and merges adjacent intervals with the same owner and lock type. Blocking requests use a FIFO queue; every release runs a deterministic pump that grants the earliest currently non-conflicting waiters after each state change. Cycle detection builds the owner wait-for graph from all queued requests and current conflicting holders before a new waiter is appended.

Verification:

```sh
GOCACHE="$TMPDIR/go-build" GOTMPDIR="$TMPDIR" go test ./... -count=1
GOCACHE="$TMPDIR/go-build" GOTMPDIR="$TMPDIR" go test -race ./... -count=1
GOCACHE="$TMPDIR/go-build" GOTMPDIR="$TMPDIR" go test -race ./posixlock -count=20 \
  -run 'Test(Race|ThreeParty|Acyclic|Pump|WaitQueue|RandomByteModel)'
go vet ./...
```
