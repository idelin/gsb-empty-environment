# FastTrack 数据竞争检测

`fasttrack` 是一个仅依赖 Go 标准库的、可导入的并发轨迹数据竞争检测包。它实现 Flanagan & Freund 的 FastTrack 算法，并同时提供经典全量向量时钟 Djit+ 实现作为逐访问对拍基准。

导入路径：

```go
import "prescreen.local/ps-b7fb0c242c/fasttrack"
```

## 快速使用

```go
package main

import (
	"fmt"

	"prescreen.local/ps-b7fb0c242c/fasttrack"
)

func main() {
	// 逻辑线程编号为 [0, 4)。
	detector := fasttrack.New(4)

	_ = detector.Acquire(0, 1)
	detector.Write(0, 42)       // 受锁 1 保护
	_ = detector.Release(0, 1)

	_ = detector.Acquire(1, 1)  // 与线程 0 的 Release 同步
	if race := detector.Read(1, 42); race != nil {
		fmt.Println(race)
	}
}
```

常用事件：

- `Read(thread, variable)` / `Write(thread, variable)` / `Access(thread, variable, kind)`
- `Acquire(thread, lock)` / `Release(thread, lock)`
- `Fork(parent, child)` / `Join(parent, child)` / `Finish(thread)`
- `Barrier(thread, barrier, participants)`
- `Send(thread, channel)` / `Receive(thread, channel)`

内存访问返回 `*Race`，无竞争返回 `nil`。一次写可能同时与多个并发读冲突，因此 `Race.Conflicts` 会保留全部冲突证据。`Races()` 返回累计报告，`Stats()` 返回快速/慢速路径计数。

## 算法状态

| 状态 | 表示 | 说明 |
| --- | --- | --- |
| `C_t` | 全量 `VectorClock` | 线程逻辑时钟，每次事件递增本线程分量 |
| `L_m` | 全量 `VectorClock` | 最近一次 `Release` 发布的锁时钟 |
| `W_x` | `Epoch` | 最近一次写的事件 `(thread, clock)` |
| `R_x` | 空 / `Epoch` / `VectorClock` | 读集合；第二个不同读者出现时精确膨胀为 VC |

读路径：

- Read-Same-Epoch：`W_x` 属于当前线程，直接判定顺序。
- Read-Exclusive：位置尚无读/写元数据，建立单读者 Epoch。
- Read-From-Write：与已有 `W_x` 比较，写事件不在当前线程因果历史中则报告。
- Read-Shared：已有读 Epoch 来自另一线程，膨胀为仅含两个读者的向量。
- Read-Vector：读向量已存在，只更新当前线程分量，单次访问 O(1)。

写路径：

- Write-Same-Epoch：`W_x` 属于当前线程，写写天然有序。
- Write-Exclusive：无先前读，快速写入 `W_x`。
- Write-Shared-Epoch：检查另一个线程的读 Epoch。
- Write-Shared-Vector：扫描读向量，报告所有未被 happens-before 覆盖的并发读。
- 写完成后 `R_x` 回收为空；后续首个读重新建立 Epoch，避免长期保留 VC。

线程 `Fork` 复制父线程时钟并赋予子线程独立本分量；`Join` 将子线程时钟并入父线程。互斥锁通过 `L_m` 传递释放前的全部因果历史；Barrier 在代际完成时合并所有参与者时钟；Channel 按 FIFO 将匹配发送的时钟传递给接收者。因此跨锁链、Fork/Join、Barrier 和 Channel 的间接 happens-before 都会被精确传播，同时受同一互斥锁保护的访问不会误报。

## 正确性验证

测试同时运行 FastTrack 与 Djit+，对**每一个内存访问**比较竞争结果、冲突线程和冲突事件时钟：

- 12,000 条随机轨迹、12,035,965 个事件、465,858 条竞争报告，逐访问结果完全一致。
- 轨迹混合随机读写、热共享变量、Mutex `Acquire`/`Release`、`Fork`/`Join`、Barrier 和 FIFO Channel。
- 另有独立 happens-before 边图 oracle：用可达性检查每个报告的冲突确实并发，并验证真实竞争变量零漏报。
- 定向用例覆盖锁互斥、跨两把锁的传递同步、Fork/Join、Barrier、Channel FIFO、`R_x` 膨胀与写回收缩。

运行：

```sh
go test ./...
go test -race ./...
go test ./fasttrack -bench=. -benchmem
```

## 复杂度

- 独占写/读位置：O(1) 时间、O(1) 元数据，`W_x` 与 `R_x` 均为 Epoch。
- 共享读位置：首次膨胀 O(T)，之后每次读/写检查 O(T)，这是检测所有并发读所必需的。
- 同步事件（锁、Fork/Join、Barrier、Channel）需要 O(T) 向量合并；Djit+ 在所有内存访问上均为 O(T)。

包内文件：

- `fasttrack/vector.go`：Epoch、VectorClock。
- `fasttrack/sync.go`：线程、锁、Fork/Join、Barrier、Channel 同步语义。
- `fasttrack/fasttrack.go`：FastTrack 自适应状态机。
- `fasttrack/djit.go`：Djit+ 全向量参考实现。
- `fasttrack/differential_test.go`：海量随机轨迹逐访问对拍。
- `fasttrack/hb_oracle_test.go`：独立 HB 图零误报/零漏报验证。
