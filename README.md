# MVTO 内存事务引擎

`mvto` 是一个仅依赖 Go 标准库的可导入内存事务包，实现乐观型多版本时间戳排序（MVTO）。读写不会互相阻塞：读方只对未提交版本等待，写方通过时间戳校验失败即中止。

## 快速开始

```go
package main

import (
	"fmt"

	"prescreen.local/ps-02f99089ae/mvto"
)

func main() {
	db := mvto.New()

	seed := db.Begin()
	if err := seed.Write("balance", 100); err != nil {
		panic(err)
	}
	if err := seed.Commit(); err != nil {
		panic(err)
	}

	tx := db.Begin()
	value, err := tx.Read("balance")
	if err != nil {
		panic(err)
	}
	if err := tx.Write("balance", value.(int)+10); err != nil {
		panic(err)
	}
	if err := tx.Commit(); err != nil {
		panic(err)
	}

	reader := db.BeginReadOnly()
	final, err := reader.Read("balance")
	if err != nil {
		panic(err)
	}
	fmt.Println(final)
	_ = reader.Commit()
}
```

## API

- `New()` / `NewDB()`：创建空数据库。
- `(*DB).Begin()`：开始读写事务；时间戳单调递增且不可变。
- `(*DB).BeginReadOnly()`：开始只读事务。只读事务仍按时间戳读取并等待未提交写入者，但不会因 MVTO 读写冲突被中止。
- `(*Transaction).Read(key)` / `ReadWithInfo(key)`：读取满足 `WTS <= TS(T)` 的最新版本并更新该版本 RTS。`ReadWithInfo` 额外返回来源版本、写入者和读取后的 RTS，便于审计。
- `(*Transaction).Write(key, value)`：校验 `WTS <= TS(T) < RTS`；冲突时返回 `ErrConflict` 并自动中止事务，否则按 WTS 插入版本或原地覆盖同事务版本。
- `(*Transaction).Commit()` / `Abort()`：提交会原子地发布所有版本并唤醒等待者；中止会删除事务写入、撤回该事务贡献的 RTS 并唤醒等待者，不会级联中止其他事务。
- `(*DB).CollectGarbage()` / `GC()`：按安全水位裁剪旧版本。
- `(*DB).Versions(key)`、`WaitEdges()`、`HasWaitCycle()`、`Stats()`：版本链、等待图、环检测与计数器快照。
- `(*DB).SafeWatermark()`：当前安全水位。存在活跃事务时为活跃最小时间戳；否则为下一个未分配时间戳。

错误值包括 `ErrNotFound`、`ErrAborted`、`ErrConflict`、`ErrDeadlock`、`ErrReadOnly`、`ErrTxDone`、`ErrBusy`。`ErrConflict` 与 `ErrDeadlock` 都满足 `errors.Is(err, ErrAborted)`。

## 并发语义

- 版本链按 WTS 升序存储。每个版本维护最大读时间戳 RTS，并记录读过它的活跃/已提交事务，以便读事务中止时撤回其 RTS 贡献。
- 读取未提交版本时，读者加入 T -> writer 的等待边，并在条件变量上等待。写入者提交后读者返回已提交值；写入者中止后读者从更旧版本重试，绝不返回脏值。
- 写入规则严格检查所有 `WTS <= TS(T) < RTS` 的版本，包含未提交版本。迟到写会被拒绝，因此不会破坏更晚时间戳读者已建立的语义。
- 读等待边按时间戳严格递减（读者时间戳大于写入者时间戳），正常情况下等待图天然无环。引擎仍在加入边前执行 DFS，防御性地检测并打破任何循环依赖。
- GC 对每个 key 保留：全部未提交版本、`WTS <= watermark` 的最后一个已提交版本、以及所有 `WTS > watermark` 的版本。该水位规则既保留活跃读者所需的底版本，也保留未提交写入中止后的回退版本。

事务对象不应被多个 goroutine 同时使用；不同事务可以并发运行。

实现位于 `prescreen.local/ps-02f99089ae/mvto`。模块根目录的同名包提供类型、错误与构造函数再导出，可使用 `prescreen.local/ps-02f99089ae` 导入。

## 验证

```bash
go test ./... -race
```

测试包含：

- 脏读等待、提交唤醒、写入者中止后的无级联回退；
- 迟到写冲突、未提交版本 RTS 冲突、时间戳顺序插入与同事务覆盖；
- 等待图循环检测器、只读事务、RTS 撤回；
- 活跃最小时间戳 GC 水位、未提交版本与底版本保留；
- 3 个种子、10 个并发 worker 的随机读写压测，并并发执行 GC；
- 串行化等价图检查：审计读取来源、拒绝脏读、验证读写/写写/反依赖边均沿时间戳方向，并用拓扑排序确认无环；同时检查实时顺序与时间戳顺序一致。
