# RAID-Z Go 包使用说明

包路径：`prescreen.local/ps-675f0b3e62`，包名：`raidz`。仅依赖 Go 标准库。

## 映射规则

- `W` 为物理磁盘数，`P ∈ {1,2,3}`，且 `W > P`。
- 每排数据容量为 `W-P` 个扇区；逻辑块长度为 `L` 时，排数为 `ceil(L/(W-P))`。
- 每排包含 `d` 个数据扇区、`P` 个 GF(256) Vandermonde 校验扇区；最后一排的 `d` 可以小于 `W-P`。
- 第 `r` 排首校验盘为 `(start + r) mod W`；P 个校验盘从该盘开始环形连续排列，数据列按逻辑顺序占据后续常规盘。
- 单排块使用题目中的余数表达式：`remainder = (L + P) mod (P + 1)`，实际 Skip 数为 `(P + 1 - remainder) mod (P + 1)`。多排块按整段常规扇区数 `L + RowCount*P` 对齐到 `P+1` 的倍数。
- Skip 列只用于对齐和映射展示；编码与重建都不会读取或计算 Skip 字节。

## 基本流程

```go
cfg, err := raidz.NewConfig(8, 2, 512)
if err != nil {
    log.Fatal(err)
}

layout, err := cfg.Plan(0, 12)
if err != nil {
    log.Fatal(err)
}

for _, column := range layout.Columns {
    fmt.Printf("%s row=%d disk=%d sector=%d\n",
        column.Kind, column.Row, column.DiskIdx, column.DiskSector)
}

data := make([]byte, 12*cfg.SectorSize)
distribution, err := raidz.EncodeBlock(cfg, 0, 12, data)
if err != nil {
    log.Fatal(err)
}

recovered, err := distribution.Rebuild(2, 7)
if err != nil {
    log.Fatal(err)
}
if !bytes.Equal(recovered, data) {
    log.Fatal("reconstruction mismatch")
}
```

需要接入真实块层磁盘时，可使用 `raidz.Device`：

```go
device, err := raidz.NewDevice(cfg)
layout, err := device.WriteBlock(startSector, L, data)
recovered, err := device.RebuildBlock(layout, failedDisks...)
```

## 错误语义

- 配置不合法、`L <= 0`、起始偏移为负或数据长度不匹配时返回 `ErrInvalidConfig` / `ErrInvalidBlock` 包装错误。
- 不同离线盘数量超过 `P` 时返回包装 `ErrTooManyFailures` 的错误。
- 不超过 `P` 块盘离线但必需扇区缺失或 GF 子矩阵异常时，返回 `ErrMissingPhysicalSector` 或 `ErrUnrecoverable` 包装错误。

## 验证

```sh
go test ./... -count=1
go vet ./...
gofmt -w .
```

`raidz_test.go` 包含 P=1/2/3、最小 W=P+1、1 扇区窄块、`L=W-P` 整排块、跨多排宽块、512/4096 字节扇区、多个起始偏移、所有至多 P 盘失效组合、Skip 污染和 P+1 失效报错。
