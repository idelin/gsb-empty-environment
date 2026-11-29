# 单 Range 可串行化隔离：Timestamp Cache 与 Intent 死锁仲裁

零外部依赖（仅 Go 标准库 + 模块内包）的可导入 Go 包，复刻 CockroachDB
在单个 Range 复制组内维护可串行化快照隔离的两套核心机制：

- `tscache` —— 字节序区间读时间戳缓存（Timestamp Cache）
- `locktable` —— 多键 Intent 锁表、PushTxn 冲突推挤与等待图死锁仲裁

## 包结构

```
tscache/
  timestamp.go   # HLC 时间戳：Wall/Logical、Less/Equal/Next
  cache.go       # 区间段切片、区间叠加、自撞豁免、淘汰与 lowWater
  cache_test.go  # 暴力对照、淘汰保底、并发 -race
locktable/
  locktable.go   # Txn、Intent、读写/写写冲突分类、FIFO 等待队列
  detector.go    # 单 goroutine 等待图、DFS 找环、确定性破环
  locktable_test.go
```

## 1. Timestamp Cache（`tscache`）

### 数据模型

缓存内部是一组**有序、互不重叠的半开字节区间段** `[start, end)`，每段记录
所有读过该区间的事务及其各自的最大读时间戳；段级时间戳取其中最大值。
相邻且读集合完全相同的段会自动合并，控制区间叠加后的膨胀。

### 写太老（Write Too Old）抬升

`Add(start, end, readTs, txnID)` 登记一次区间读；`ShouldBump(k, selfTxnID,
writeTs)` 实现写入前判定：

- 覆盖键 `k` 的最大**他人**读时间戳 `rts >= writeTs` 时，必须把提交时间戳
  抬升到 `rts.Next()`（HLC 逻辑计数 +1）。
- 若覆盖 `k` 的水印只属于写事务自身（同 `txnID`），不抬升——同事务读后写
  不会自撞。
- 同一键被多个事务在相同时间戳读取时，每个事务都能豁免自己，但任何一方
  写入仍会因其他读者的存在而抬升。

### 淘汰与 `lowWater` 保底

段数超过 `maxEntries` 时，淘汰时间戳最老的整组段，并把全局 `lowWater`
推进到该时间戳。被淘汰键的精确条目丢失后，`GetMax` 回退到 `lowWater`
这一**保守地板**：宁可多抬升，也绝不丢弃高水印，因此可串行化不会因淘汰而
破缺。`lowWater` 单调不减。点读通过 `keyNext` 转成 `[k, k 后继)` 半开区间，
全 `0xFF` 键映射为开区间（无穷右端）。

```go
cache := tscache.New(256)
cache.Add([]byte("a"), []byte("d"), tscache.Timestamp{Wall: 10}, []byte("reader-1"))
if bumpTo, must := cache.ShouldBump([]byte("b"), []byte("writer"), tscache.Timestamp{Wall: 10}); must {
    _ = bumpTo // reader-1 在 ts10 读过，writer 必须抬到 10 的 Next()
}
```

## 2. Lock Table 与死锁仲裁（`locktable`）

### Intent 与冲突分类

- `AcquireWrite` 在键上放置独占写意向（Intent），一个键至多一个持有者，
  一个事务可持有多键。
- `AcquireRead` 遇到他人 Intent 时按 `PushTxn` 规则分类处理：
  - 读-写冲突且读者优先级更高：把持有者时间戳推到 `readerTs + 1`，读者
    立即继续，不阻塞。
  - 写-写冲突且写者优先级更高：直接中止持有者（`ErrAborted`）并接管该键。
  - 优先级相等或更低：进入该键的 FIFO 等待队列，同时向死锁检测器异步
    注册一条 `waiter -> holder` 等待边。

### 等待图与确定性破环

检测器在独立 goroutine 中独占等待图（无锁、无数据竞争），对每条入边排空后
做确定性 DFS（节点与邻接均按字典序）找环。一旦发现
`A -> B -> ... -> A`：

- 选择环中**优先级最低**的事务作为牺牲者；优先级相同则选 `txnID`
  字典序**较大**者（`victimLess`）。
- 在锁表互斥下中止牺牲者，关闭其 `Done` 通道、释放其全部 Intent，并沿
  阻塞链唤醒等待者，然后从图中删除该节点，保证环不会被重复检测、不活锁。

等待支持超时（`ErrTimeout`）、外部 `Abort`/`Commit` 唤醒以及等待者主动
放弃后的出边清理。

```go
lt := locktable.New()
defer lt.Close()
a := lt.NewTxn([]byte("A"), 10, tscache.Timestamp{Wall: 1})
b := lt.NewTxn([]byte("B"), 5, tscache.Timestamp{Wall: 1})
_ = lt.AcquireWrite(a, []byte("k"), 0)
// b 优先级更低，阻塞并入队；若构成等待环，检测器会确定性中止 b。
go func() { _ = lt.AcquireWrite(b, []byte("k"), 0) }()
```

## 测试

```bash
go test ./... -race -count=1
```

关键验证项：

- 同事务读后写不误抬时间戳；多事务同时间戳读的部分豁免语义。
- 2000 步随机区间叠加与逐键暴力参考模型逐键对账（无淘汰前提下精确一致）。
- 超限淘汰后高水印保留、`lowWater` 单调保底、未读键也受保守地板保护。
- 高优先级读推高持有者时间戳、高优先级写中止低优先级持有者。
- 三方死锁环在“最低优先级”与“同优先级最大 ID”两种规则下确定性破环，
  阻塞链级联唤醒、无活锁。
- 24 worker × 200 轮高并发争用的 `-race` 测试。
