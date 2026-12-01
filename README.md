为内存关系型存储引擎实现可导入的 Go 包（零外部依赖），在多版本并发控制（MVCC）之上完整实现 Serializable Snapshot Isolation（SSI）并发控制与谓词锁（SIREAD Lock）。事务支持点读、范围扫描（[low, high)）、写入、删除、提交与回滚；引擎需维护每事务的 in-conflict 与 out-conflict 标记（rw-antidependency 边），当检测到连续两条 rw-反依赖边构成危险结构（dangerous structure，即 T1 --rw--> T2 --rw--> T3 且 T3 先于 T1 提交）时，必须中止相应事务以彻底阻断写偏斜（Write Skew）与只读事务异常（Read-Only Transaction Anomaly）。范围扫描的 SIREAD 谓词锁必须能捕获后续并发事务向该区间插入的新键（幻读依赖），并在事务提交后按最老活跃事务水位保留必要的 SIREAD 锁与版本链，待无活跃事务与其并发后再安全清理。通过单元测试覆盖经典写偏斜、三事务只读异常、范围插入幻读检测、安全提交的并发事务不被误杀以及并发 -race 压力测试。

## 实现说明

Go 包位于仓库根目录，包名是 `ssi`，模块路径为 `prescreen.local/ps-9d7cecd7b2`，仅使用 Go 标准库。

- MVCC：每个事务在 `Begin` 时获得提交序号快照；提交时原子分配新的提交序号，并为每个修改键写入新的版本链节点。
- SIREAD：`Get` 获取点谓词，`Scan(low, high)` 获取半开区间 `[low, high)` 谓词；谓词不阻塞读写，只记录 rw 反依赖。
- rw 图：边方向为 `reader --rw--> writer`。写路径检查所有匹配的 SIREAD 谓词；读路径还检查已存在的 pending write 与快照后提交的新版本。
- 冲突标记：源读者的 `OutConflict` 与目标写者的 `InConflict` 随图维护，并在事务回滚/中止后重算。
- 危险结构：检测 `T1 -> T2 -> T3` 且 `T3` 已先于 `T1` 提交的链，以及 `T1 -> T2 -> T1` 写偏斜环；提交点中止链上的提交事务，T3 提交后也会解析仍活跃的 T1/T2。
- 水位回收：以最老活跃事务快照为 watermark，裁剪不可见旧版本；已提交读者的谓词保留到所有活跃事务快照都到达其提交序号之后。

## 用法

```go
package main

import (
    "errors"
    "log"

    "prescreen.local/ps-9d7cecd7b2"
)

func main() {
    db := ssi.New()
    defer db.Close()

    tx, err := db.Begin()
    if err != nil {
        log.Fatal(err)
    }
    if err := tx.Put([]byte("user/1"), []byte("alice")); err != nil {
        _ = tx.Rollback()
        log.Fatal(err)
    }
    if err := tx.Commit(); err != nil {
        if errors.Is(err, ssi.ErrSerializationFailure) {
            // Application should retry the transaction.
        }
        log.Fatal(err)
    }

    reader, _ := db.Begin()
    rows, err := reader.Scan([]byte("user/"), []byte("user~"))
    if err != nil {
        log.Fatal(err)
    }
    for _, row := range rows {
        log.Printf("%s=%s", row.Key, row.Value)
    }
    _ = reader.Commit()
}
```

## 测试

```bash
GOCACHE="$TMPDIR/go-cache" go test -count=1 ./...
GOCACHE="$TMPDIR/go-cache" go test -race -count=1 ./...
```

覆盖包括：经典双事务写偏斜（两种提交顺序）、三事务只读异常、T3 先提交时危险链中止 T1、范围插入幻读边、不相交范围/分片的安全并发提交、水位保留与清理、回滚清理，以及 16 worker × 25 轮的 `-race` 混合压力测试。
