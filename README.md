# Iceberg v2 元数据事务与扫描规划包

零外部依赖的 Go 包，实现 Apache Iceberg v2 表在对象存储场景下的：

- 不可变快照链与单调递增 `sequence_number`
- 基于稳定 `field_id` 的 Schema 演化（重命名、新增、删除列）
- 多版本 `PartitionSpec` 注册表与分区演化（如 `day(ts) -> hour(ts)`）
- 乐观并发的 `Append`、`RowDelta`、`Overwrite`、`RewriteFiles`
- 跨历史/新分区规范的 Manifest 与数据文件裁剪
- 行级合并读：`POSITION_DELETE` 与 `EQUALITY_DELETE`
- 引用安全的 `ExpireSnapshots` 垃圾回收计划

模块路径：`prescreen.local/ps-728fcea39b`，包名：`iceberg`。

## 关键可见性规则

扫描器始终按数据文件的 `sequence_number` 绑定删除文件：

```text
POSITION_DELETE: data.sequence_number <= delete.sequence_number
EQUALITY_DELETE: data.sequence_number <  delete.sequence_number
```

`EQUALITY_DELETE` 的严格小于至关重要。同一事务里的 upsert 会同时写入新数据行
和主键 equality delete；两者序号相同，因此删除绝不会命中刚写入的新行。

## 快速开始

```go
ctx := context.Background()

schema := iceberg.Schema{Fields: []iceberg.Field{
    iceberg.NewField(1, "id", iceberg.LongType(), true),
    iceberg.NewField(2, "value", iceberg.StringType(), false),
}}

cat := iceberg.NewCatalog()
tbl, err := cat.CreateTable(ctx, iceberg.TableConfig{
    Name:     "events",
    Location: "s3://warehouse/events",
    Schema:   schema,
})

store := iceberg.NewMemoryFileStore()
store.Put("data-1.parquet", []iceberg.Record{
    {1: int64(1), 2: "old"},
})

err = tbl.Append(ctx, iceberg.NewDataFile("data-1.parquet", 1))

// 同一事务 upsert：新行保护自己不被同序号 equality delete 删除。
store.Put("data-2.parquet", []iceberg.Record{
    {1: int64(1), 2: "new"},
})
err = tbl.RowDelta(ctx, iceberg.RowDeltaOperation{
    DataFiles: []iceberg.DataFile{
        iceberg.NewDataFile("data-2.parquet", 1),
    },
    EqualityDeleteFiles: []iceberg.DataFile{
        iceberg.NewEqualityDeleteFile(
            "eq-1.parquet",
            []iceberg.FieldID{1},
            iceberg.Record{1: int64(1)},
        ),
    },
})

plan, err := tbl.PlanScan(iceberg.ScanOptions{
    Filter:     iceberg.Equal(1, int64(1)),
    Projection: []iceberg.FieldID{1, 2},
})
rows, err := plan.Read(ctx, store)
// rows == [ {1: 1, 2: "new"} ]
```

记录 `Record` 以 `FieldID` 为键。数据文件可以用调用方自己的 Schema 写入；读取时
按 `field_id` 投影，不依赖列名。

## 分区演化

```go
daySpec := iceberg.PartitionSpec{Fields: []iceberg.PartitionField{{
    SourceID: 1, FieldID: 1000, Name: "ts_day", Transform: iceberg.Day(),
}}}
tbl, _ = cat.CreateTable(ctx, iceberg.TableConfig{
    Name: "events", Location: "s3://warehouse/events",
    Schema: schema, PartitionSpec: &daySpec,
})

// 历史 day 文件保持不变；之后注册 hour 规范并写新文件。
hourSpecID, _ := tbl.AddPartitionSpec(ctx, iceberg.PartitionSpec{
    Fields: []iceberg.PartitionField{{
        SourceID: 1, FieldID: 1001, Name: "ts_hour", Transform: iceberg.Hour(),
    }},
})
```

扫描时每个文件按自己的 `SpecID` 解释分区值。`day` 文件会展开成整天的源值区间，
`hour` 文件展开成小时区间；统一谓词可在两代规范上分别裁剪。无法确定时一律保留
文件（保守裁剪，绝不漏行）。

## 乐观并发

`Catalog` 提供 CAS 边界；多个 `*Table` 句柄可指向同一张表。

| 操作 | 冲突边界 | 冲突结果 |
| --- | --- | --- |
| `Append` | 追加与并发追加可交换 | 自动 rebase 合并 |
| `RowDelta` equality | 并发新数据文件可能命中删除键 | `ErrValidationConflict` |
| `RowDelta` position | 目标文件被并发删除/重写 | `ErrValidationConflict` |
| `Overwrite` | 并发新数据/删除文件落入过滤谓词（Serializable） | `ErrValidationConflict` |
| `RewriteFiles` | 被重写文件被并发删除，或并发删除文件作用于被重写文件 | `ErrValidationConflict` |

```go
err := tbl.Overwrite(ctx, iceberg.OverwriteOperation{
    Filter:              iceberg.Equal(1, int64(42)),
    DeleteDataFilePaths: []string{"matched-file.parquet"},
    AddDataFiles:        []iceberg.DataFile{replacement},
})
if errors.Is(err, iceberg.ErrValidationConflict) {
    // 调用方可重新规划整个覆盖操作后重试。
}
```

文件级统计（`LowerBounds`、`UpperBounds`、`Partition`）越完整，冲突检测越精确：
边界不重叠的并发 equality delete 会自动合并；无法证明不重叠时保守冲突。

## 快照过期与安全 GC

```go
res, err := tbl.ExpireSnapshots(ctx, iceberg.ExpireOptions{
    MaxAge:             24 * time.Hour,
    MinSnapshotsToKeep: 3,
})
// res.RemovedManifestListPaths / RemovedManifestPaths / RemovedFilePaths
// 是元数据提交成功后可由对象存储执行删除的路径集合。
```

任何活跃分支或 Tag 指向的快照都会保留。GC 路径通过“过期前全部已知路径 -
所有保留快照活跃路径”计算，因此被分支、Tag 或当前快照共享的 Manifest 与
数据/删除文件不会被回收。

## 主要 API

- `NewCatalog`, `Catalog.CreateTable`, `Catalog.LoadTable`
- `Table.Append`, `Table.RowDelta`, `Table.Overwrite`, `Table.RewriteFiles`
- `Table.AddColumn`, `Table.RenameColumn`, `Table.DropColumn`
- `Table.AddPartitionSpec`, `Table.SetDefaultSpec`
- `Table.CreateBranch`, `Table.CreateTag`, `Table.AppendTo`
- `Table.PlanScan`, `PlanScan`, `ScanPlan.Read`
- `Table.ExpireSnapshots`, `ExpireSnapshots`
- `MarshalMetadata`, `UnmarshalMetadata`
- `MemoryFileStore`（测试/嵌入用 `FileLoader` 实现）

`ExpireSnapshots` 返回的是 GC 计划，不直接删除对象存储文件；调用方应在元数据
提交成功后删除返回路径。

## 验证

```bash
go test ./...
go test -race ./...
go vet ./...
```

验收测试覆盖：

- 同事务 upsert 的 equality delete 严格 `<` 保护
- position delete 的 `<=` 可见性
- `day` -> `hour` 分区演化后的跨规范统一裁剪
- 列重命名/新增/删除后按 `field_id` 读取历史文件
- stale 句柄自动合并与 `ErrValidationConflict`
- 分支/Tag 共享文件的过期安全 GC
