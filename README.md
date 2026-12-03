HTAP 混合负载数据库为同时支撑高并发事务写入与高速列式分析扫描，常在每个分区内部维持可快速行式插改的写缓冲区（Delta Store）与不可变高度压缩列式主区（Main Store），两者通过独立的插入序号、删除位图（Delete Bitvector）与版本号水位线衔接，一旦在后台 Delta-to-Main 合并（Delta Merge）期间发生并发读取与新事务写入，极易产生同一主键双份可见、已删行短暂复活或分析扫描看到未提交部分合并状态的错误。请为混合存储层实现可导入的 Go Delta-Main 双存储协同与无中断合并包（仅用标准库）。包需实现：维护 `Main` + `Delta1`（只读待合并冻结层）+ `Delta2`（活跃新写入层）三明治平滑切换模型、基于多版本逻辑事务时间戳与每层独立 Delete Bitmap 的统一可见性判断函数（精确覆盖同事务先删后插与不同快照隔离视图）、在后台把 `Main + Delta1` 合并生成新只读列段并剔除死墓碑期间绝不阻塞 `Delta2` 并发写入，以及合并完成后原子切换全局视图指针与安全回收旧快照。通过合并中高频随机更新删除、跨快照并发读与多轮连续 Merge 测试验证事务一致性。

## deltamain 包

实现位于 `deltamain/`，仅依赖标准库，导入路径
`prescreen.local/ps-b91499fd62/deltamain`。

### 架构

- `Main`：不可变字典压缩列段（`ColumnSegment`，键列/时间戳列/字典编码值列）。
- `Delta1`：冻结的行式待合并层；行数据只读，独立删除位图仍可写入墓碑。
- `Delta2`：活跃行式写缓冲，提交即追加新版本。
- `View`：不可变的 `Main + Delta1 + Delta2` 拓扑；Merge 发布全新视图并原子
  替换全局指针，旧视图由快照引用计数钉住，最后一个读者关闭后才回收。
- 可见性：每行带插入提交时间戳，每层独立 `DeleteBitmap` 同时记录删除时间戳。
  行对读水位线 `readTS` 可见当且仅当 `insertTS <= readTS` 且不存在
  `deleteTS <= readTS` 的墓碑；删除墓碑遮蔽同键整链（杜绝复活），未来版本
  被跳过以支持时间旅行快照。
- 无中断 Merge 三阶段：
  1. 冻结（`commitMu` 短临界区）：`Delta2` 冻结为 `Delta1`，立即发布新空
     `Delta2`，新事务写入不被阻塞；
  2. 后台构建（不持写阻塞锁）：基于位图快照把 `Main + Delta1` 物化为新列段并
     剔除死墓碑；
  3. 静止切换（短临界区）：排空在途提交、重拍位图，把构建期间到达的“晚到删除”
     经来源映射回放到新列段，再原子切换视图。

### 用法

```go
db := deltamain.New()
defer db.Close()

txn := db.Begin()
txn.Put("k1", []byte("v1"))
txn.Delete("k2")
if _, err := txn.Commit(); err != nil { // ErrConflict 时可重试
    log.Fatal(err)
}

snap := db.Snapshot() // 钉住当前视图的一致性只读快照
defer snap.Close()
v, ok := snap.Get("k1")
rows := snap.Scan()

stats, err := db.Merge(nil) // 在线 Delta-to-Main 合并，不阻塞并发写
```

### 测试

`go test ./... -race` 覆盖：同事务先删后插/插后删、跨快照隔离、写写冲突、
合并三明治切换、构建期并发写不阻塞、晚到删除回放、无复活/无双份、多轮连续
Merge 收敛、旧快照钉住与回收，以及高并发随机增改删 + 跨快照读 + 连续 Merge
对照 MVCC 影子模型的一致性压力测试。
