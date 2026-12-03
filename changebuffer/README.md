# changebuffer

仅依赖 Go 标准库的 InnoDB 风格 Change Buffer（写缓冲树）懒合并一致性包。

```go
import "prescreen.local/ps-b24b8745c3/changebuffer"
```

## 能力

- `Bitmap` / `Filter`：`IBUF_BITMAP` 四档空闲水位（Critical/Low/Medium/High，
  阈值为容量的 1/8、1/4、1/2）页级空闲估算位图与准入筛选器；唯一索引与
  Critical 空间临界页严格拦截，估算空闲（位图值减去同页已缓冲代价）不足时
  拒绝缓冲并降级为同步读物理页。
- `ChangeBuffer` / `opTree`：按 `(SpaceID, PageID, SeqNo)` 全序组织的 AVL
  合并抵消树，承载 `Insert` / `DeleteMark` / `DeletePurge`；`CoalesceOps`
  按记录身份折叠 `Insert→Mark→Purge` 等抵消链。
- `Engine`：冷页增量先入缓冲；页换入（`Get`/`Scan`）或显式 `MergePage`/
  `MergeAll` 时在锁内按严格 SeqNo 顺序阻塞融合（Apply & Truncate）后才暴露
  页面；空间不足走与参考树相同的 B+ 树分裂路径。
- `CleanOnce` / `Background`：缓冲超过 HighWater 后按“最低水位优先、最大
  待合并代价次之”扫描，合并到 LowWater 以下；后台 goroutine 可启停。
- `Reference`：全同步无缓冲 B+ 树 oracle，与 Engine 共用同一套页/分裂代码。

## 快速使用

```go
eng, _ := changebuffer.NewEngine(changebuffer.EngineConfig{
    SpaceID:      1,
    PageSize:     4096,
    PoolCapacity: 16,
    HighWater:    256,
    LowWater:     64,
})
defer eng.Close()

_ = eng.Insert(changebuffer.RID{Key: 42, PK: 1}, []byte("v"))
_ = eng.DeleteMark(changebuffer.RID{Key: 42, PK: 1})
rec, ok, _ := eng.Get(changebuffer.RID{Key: 42, PK: 1}) // 触发阻塞融合
_ = rec
_, _ = eng.MergeAll()
recs, _ := eng.ScanAll()
```

唯一索引（`EngineConfig.Unique: true`）的所有写都走同步路径并执行唯一键
冲突检查，重复键返回 `ErrDuplicateKey`，且 `Stats().Buffered == 0`。

## 测试

```bash
go test ./...
go test -race ./changebuffer/
go test -run 'TestDifferential|TestSpaceOverflow' -v ./changebuffer/
```

测试包含：位图四档边界与筛选器规则、AVL 保序与平衡性、抵消折叠等价性、
懒合并可见性不变量、后台低水位清理、8 goroutine 并发 + `-race`、24 组
随机冷热交叉插删改对拍（小页强制分裂、小池强制换入换出）、12 组唯一索引
对拍，以及空间水位溢出精确边界与 20 组溢出 fuzz。
