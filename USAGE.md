# `gcplan` 去重 GC 规划包使用说明

模块根目录即是 Go 包 `gcplan`（导入路径 `prescreen.local/ps-894697aae3`），仅依赖标准库，`go.mod` 无第三方 require，Go 1.22+ 可构建。

## 快速上手

```go
import gcplan "prescreen.local/ps-894697aae3"

plan, err := gcplan.Solve(gcplan.Input{
    Capacity:   100, // C：每个物理容器的固定容量（字节）
    Budget:     99,  // B：单次 GC 最大新写入字节
    Containers: []gcplan.Container{
        {Blocks: []gcplan.Block{{Fingerprint: "fp-a", Size: 50}}},
    }, // 切片下标即旧容器编号（0 基），数量 <= 10
    Live: gcplan.LiveSet("fp-a", "fp-b"), // 全量快照引用并集
})
if err != nil {
    panic(err)
}

plan.Selected          // 选中待回收的旧容器编号，严格升序
plan.NewContainers     // 最少新容器的精确装箱（每箱 Blocks / Used）
plan.WriteBytes        // 去重后实际新写入字节总和，<= Budget
plan.NetReleased       // len(Selected) - len(NewContainers)
```

空计划（无正净释放）时 `plan.Selected` 与 `plan.NewContainers` 都是非 nil 空切片，JSON 编码为 `[]`。

## 求解语义

- 枚举全部 `2^n` 个子集（`n <= MaxContainers = 10`）。
- 每个子集的写出集合 = 选中容器中出现的存活指纹，再剔除：
  - 选中子集内的重复副本（同一指纹只写一次，尺寸只计一次）；
  - 已出现在任一未选保留容器中的指纹（无需写出，不占预算与新箱空间）。
- `WriteBytes` 为写出集合的指纹尺寸之和；`WriteBytes > Budget` 的子集不可行。
- 对写出集合做精确一维装箱（块按尺寸降序、等载箱对称剪枝、失败状态记忆化、求和/计数下界与 FFD 快路径），返回最少新容器数及具体分配。
- 选优键（依次）：净释放容器数 `len(Selected)-len(NewContainers)` 最大 → `WriteBytes` 最小 → 选中编号向量字典序最小（标准字典序，严格前缀更小）。
- 空子集始终可行（净释放 0、零写出）；若所有可行子集净释放都不超过 0，空子集按并列规则胜出，即返回空计划。

## 辅助 API

- `gcplan.ExactPack(items []Item, capacity int64) ([]PackedContainer, error)`：独立导出的精确装箱，每个 `Item` 视为一个待装箱块（去重后的指纹应只传一次）。
- `gcplan.CheckPlan(in Input, plan *Plan) error`：校验选中下标合法且升序、必需去重指纹恰好各装箱一次、无新箱超容、`Used/WriteBytes/计数/NetReleased` 全部一致且写出不超预算。
- `gcplan.LiveSet(fingerprints ...string) map[string]struct{}`：构造存活集合。
- `Input.Validate()`：容量/预算/块尺寸/容器和/容器数量/同指纹尺寸一致性校验。

## JSON CLI

`cmd/gcplan` 是同一规划包的命令行包装：

```sh
go run ./cmd/gcplan -input plan.json
cat plan.json | go run ./cmd/gcplan
```

输入格式：

```json
{
  "capacity": 100,
  "budget": 99,
  "live": ["h1", "h2", "x", "a", "b"],
  "containers": [
    {"blocks": [{"fingerprint": "h1", "size_bytes": 5}]}
  ]
}
```

输出为 `Plan` 的缩进 JSON（字段名见 `types.go` 的 json tag）。

## 验收测试

```sh
go test ./... -count=1 -v
go vet ./...
gofmt -l .
go test -race ./... -count=1
```

题目要求的四类场景均有精确断言，并由独立暴力参考交叉验证：

- `TestScenario1_ZeroWriteReleaseViaRetainedContainer`：存活指纹全部被未选保留容器持有 → 零写出、零新箱、整箱直接释放（`Selected=[0]`，`NetReleased=1`）； generous 预算下最小写出 tie-break 仍选 `[0]`。
- `TestScenario2_DuplicateFingerprintMergedIntoOneContainer`：两旧容器共有重复指纹 `x`，去重后 `{x:40,a:30,b:20}` 装入单个新箱（`WriteBytes=90`，`NetReleased=1`）；测试同时用穷举装箱证明不去重时四份块需 2 箱、净释放 0，量化重复消除红利。
- `TestScenario3_BudgetCliffForcesSuboptimalCombo`：高碎片容器 0（6 个 5 字节小块）与容器 1/2（共享 `x`）组成的三容器组合去重后共 9 个指纹、写出 60、单箱，净释放 2；`Budget=59` 刚好卡死该组合，最优可行退为 `[1,2]`（写出 30、单箱、净释放 1）；`Budget=60` 时 `[0,1,2]` 恢复最优。
- `TestScenario4_NoPositiveNetReturnsEmptyPlan`：两个恰好装满 C 的容器，`Budget=100` 只允许等量换箱（净 0），`Budget=40` 连单箱都不可搬迁；两种情况下都返回空计划。
- `TestTieBreak_LexicographicZeroWritePairs`：三个同构容器任选一对都能靠第三个保留容器零写出释放 2 箱，字典序最小向量 `[0,1]` 胜出。
- `TestExactPack_RandomAgainstBrute`（500 组）、`TestSolve_ExhaustiveCrossCheck`（400 组随机实例）、`TestSolve_TenContainersExhaustiveCrossCheck`（25 组 n=10）：生产实现与独立的全子集枚举 + 无对称穷举指派装箱参考逐字段比对 `Selected/WriteBytes/NewContainerCount/NetReleased`，并通过 `CheckPlan`。

## 复杂度说明

子集枚举为 `O(2^n)`，`n <= 10`（最多 1024 个子集）。每个子集的精确装箱是 NP-hard 一维装箱，采用降序 DFS + 对称剪枝 + 记忆化，在验收规模（每子集数十个去重块以内）为毫秒级；包内另提供 FFD 与下界快路径，常见宽松实例直接判定最优。
