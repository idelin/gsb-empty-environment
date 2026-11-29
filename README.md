# Percolator Async Commit / 1PC Engine

一个零外部依赖、可直接导入的 Go 包，提供内存版多分片 Percolator 协调器，覆盖 Async Commit、单分片 1PC、确定性崩溃恢复与 Protected Rollback。

## 能力

- 多 `Shard` MVCC 存储：每片独立维护 `Lock`、`Write`、`Default` 三列和单调 `max_ts`。
- 所有普通快照读都推进目标分片 `max_ts`；仅显式携带 `min_commit_ts` 的约束检查跳过推进。
- Prewrite 检查 `commit_ts >= start_ts` 的更新、已有锁、以及相同 `start_ts` 的回滚保护记录。
- Async Commit 按分片计算 `min_commit_ts = max(client_min_commit_ts, start_ts+1, shard.max_ts+1)`，主锁记录完整 Secondary 列表。
- 当 `max(all_min_commit_ts) > max_commit_ts` 时显式降级普通 2PC，并清除主锁和协调器的 async 标记。
- 单分片且时间戳不越界时，1PC 在 Shard 锁内原子写入 `Write`/`Default`，完全不产生 `Lock`。
- `ResolveLock` 对 Primary Async Commit 锁并发检查全部 Secondary：
  - 全部为同事务锁或已有同 `start_ts` 提交记录：按 `max(all_min_commit_ts)` 提交。
  - 任一 Secondary 既无锁也无提交/回滚记录：回滚全部键并写入 Protected Rollback。
  - 任一 Secondary 已有同 `start_ts` 回滚记录：回滚全部键。
- 非 Async 主锁不会用 Secondary 状态推断提交；未过期时返回 `ErrLockPending`，过期后走受保护的普通 2PC 回滚。
- 回滚标记保留在 `Write` 列，相同 `start_ts` 的延迟 Prewrite 会返回 `ErrProtectedRollback`。

## 快速开始

```go
package main

import (
	"fmt"

	percolator "prescreen.local/ps-052bfcd546"
)

func main() {
	store := percolator.NewStore("region-0", "region-1")
	_ = store.PinKey("account:1", "region-0")
	_ = store.PinKey("account:2", "region-1")

	txn := store.Begin(100)
	prewrite, err := txn.Prewrite(
		[]percolator.WriteIntent{
			percolator.PutIntent("account:1", []byte("alice")),
			percolator.PutIntent("account:2", []byte("bob")),
		},
		percolator.PrewriteOptions{
			UseAsyncCommit:    true,
			ClientMinCommitTS: 100,
			MaxCommitTS:       1000,
		},
	)
	if err != nil {
		panic(err)
	}
	if !prewrite.UseAsyncCommit {
		panic(prewrite.FallbackReason)
	}

	commit, err := txn.Commit()
	if err != nil {
		panic(err)
	}
	fmt.Println(commit.CommitTS)
}
```

## 崩溃恢复

`CommitOptions.LeaveLocks` 用于模拟协调者在向客户端返回 Async Commit 成功后、写入 Primary Commit 记录前崩溃：

```go
commit, err := txn.CommitWithOptions(percolator.CommitOptions{LeaveLocks: true})
// commit.LocksRemain == true

resolved, err := store.ResolveLock(txn.StartTS())
// resolved.Outcome == percolator.ResolveCommitted
// resolved.CommitTS == max(all lock min_commit_ts)
```

普通读遇到残锁时会自动调用 `ResolveLock`。多个读者并发恢复同一事务时，以 `start_ts` 为粒度串行化，最终只有一个读者执行提交/回滚，其余调用得到 `ResolveNoop`，但都能看到同一结果。

## 关键约定

- `MaxCommitTS == 0` 表示不设上限。
- `TTL <= 0` 表示锁不因时间过期。
- 普通 2PC 主锁未提交且未过期时，恢复返回 `ErrLockPending`，不会依据 Secondary 锁猜测提交。
- Async 主锁带完整 Secondary 列表；Secondary 锁记录各自分片的 `min_commit_ts`。
- 本包为内存参考实现，Prewrite 在本进程内以有序 Shard 锁原子落锁；跨进程持久化、网络重试和 TSO 服务应由上层提供。

## 测试

```bash
go test ./...
go test -race ./...
go vet ./...
```

测试覆盖 `max_ts` 推进与外部一致性、Async 超限降级、1PC 原子无锁提交、跨分片并发恢复竞争、缺失 Secondary 回滚、Protected Rollback、非 Async/过期锁区分、Primary Commit 后续恢复与删除操作。
