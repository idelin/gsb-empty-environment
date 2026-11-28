# `dra`：零外部依赖的 Kubernetes DRA 结构化分配器

`dra` 是一个可导入的 Go 包，实现 Kubernetes 1.32+ Dynamic Resource
Allocation（Structured Parameters）风格的设备分配与确定性回溯求解。
包只依赖 Go 标准库。

导入路径：

```go
import dra "prescreen.local/ps-6c8322d357/dra"
```

## 能力

- 完整建模 `ResourceSlice`：设备清单、`string`/`int`/`bool`/`semver`
  属性、设备级 `Capacity`、Slice 级 `SharedCounters` 池。
- 完整建模 `ResourceClaim`：多个有序 `Request`，支持 `ExactCount`、`All`、
  有序 `FirstAvailable` 子请求，以及每个请求中的多个布尔选择器。
- 跨请求约束：`MatchAttribute`（同一 NVLink 域/PCIe Root Complex）与
  `DistinctAttribute`（不同物理卡/拓扑域），支持同一请求内多设备。
- 精确共享计数器：分配时校验并扣减，回溯时逐项归还；已有分配先扣减。
- `AdminAccess`：可穿透访问已分配给其他 Claim 的设备，且不占用设备、
  不扣减共享计数器、不阻塞后续普通请求。
- 确定性回溯搜索：候选过滤、容量剪枝、跨请求约束增量剪枝；跨节点选择
  最少碎片方案，最后按设备名字典序稳定输出。

## 快速开始

```go
node := dra.Node{
    Name: "node-a",
    Slices: []dra.ResourceSlice{{
        Name:           "gpu-slice",
        Pool:           "gpu-pool",
        SharedCounters: map[string]int64{"compute": 7},
        Devices: []dra.Device{
            {
                Name: "gpu0",
                Attributes: map[string]dra.Attribute{
                    "model":         dra.StringAttr("H100"),
                    "driver":        dra.SemverAttr("550.54.14"),
                    "nvlink.domain": dra.StringAttr("nvl0"),
                    "card":          dra.StringAttr("card0"),
                },
                ConsumesCounters: map[string]int64{"compute": 1},
            },
            {
                Name: "gpu1",
                Attributes: map[string]dra.Attribute{
                    "model":         dra.StringAttr("H100"),
                    "driver":        dra.SemverAttr("550.54.14"),
                    "nvlink.domain": dra.StringAttr("nvl0"),
                    "card":          dra.StringAttr("card1"),
                },
                ConsumesCounters: map[string]int64{"compute": 1},
            },
        },
    }},
}

claim := &dra.ResourceClaim{
    Name: "trainer",
    Requests: []dra.Request{
        {
            Name:      "gpu-a",
            Count:     1,
            Selectors: []string{`model in ["A100", "H100"] && driver >= semver("550.0.0")`},
        },
        {
            Name: "gpu-b",
            FirstAvailable: []dra.SubRequest{
                {Name: "same-pool", Count: 1, Selectors: []string{`model == "H100"`}},
                {Name: "fallback", Count: 1},
            },
        },
    },
    Constraints: []dra.Constraint{
        {Requests: []string{"gpu-a", "gpu-b"}, MatchAttribute: "nvlink.domain"},
        {Requests: []string{"gpu-a", "gpu-b"}, DistinctAttribute: "card"},
    },
}

result, err := dra.SolveNode(node, claim, nil)
if err != nil {
    // errors.Is(err, dra.ErrUnsatisfiable) 可判断无可行解。
    panic(err)
}

for _, req := range result.Requests {
    for _, dev := range req.Devices {
        // dev.Pool, dev.Device, dev.Counters
    }
}
```

直接传入多个节点的 Slice 清单时，可使用 `dra.SolveSlices(slices, claim,
existing)`；它按 `ResourceSlice.Node` 分组后调用 `dra.Solve`。

## 选择器语法

选择器是布尔表达式。一个设备必须让请求中的全部选择器都为 `true` 才可选。

```text
model == "H100"
memory >= 80 && memory < 160
driver >= semver("550.50.0") && driver < semver("560.0.0")
model in ["A100", "H100"]
has("nvlink.domain")
attributes["vendor.example.com/model"] == "acme"
capacity["bandwidth"] >= 100
```

支持的运算与特性：

- 属性访问：裸标识符、`attributes["..."]`、`attr["..."]`、
  `capacity.xxx`、`capacity["xxx"]`、`device.attributes["..."]`。
- 类型：`string`、`int`、`bool`、`semver`。
- 算术：`+ - * / %`；`+` 也支持字符串拼接。
- 比较：`== != < <= > >=`；任一侧为 `semver` 时按语义版本优先级比较
  （忽略 build metadata）。
- 逻辑：`&& || !`，短路求值。
- 集合：`in`、`not in`，右侧必须是列表字面量。
- 函数：`semver("1.2.3")`、`has("attr")`、`int(...)`、`string(...)`。

裸标识符可包含字母、数字、下划线和点。包含 `/`、`-` 或其他字符的属性名
请使用 `attributes["..."]` 形式。

## 分配语义

### 请求模式

- `ExactCount`：恰好选择 `Count` 个满足选择器且当前可用的设备。
- `All`：选择全部满足选择器且当前可用的设备；若一个都没有则不可满足。
- `FirstAvailable`：按声明顺序尝试子请求。前面的子请求若存在完整可行解则
  优先使用；只有前面子请求无法与后续请求/约束共同求解时才回退。

### 设备互斥

同一节点内，所有非 `AdminAccess` 请求共享一个已用设备集合：

- 同一 Claim 的不同请求不能复用同一设备。
- `ExistingAllocation` 中普通分配的设备不可再用。
- `AdminAccess` 请求可以访问上述任意已用设备；它既不把设备加入已用集合，
  也不扣减共享计数器，因此不会阻塞后续普通请求。
- `ExistingAllocation.AdminAccess == true` 表示该已有分配不占设备、不占计数器。

### 共享计数器

`ResourceSlice.SharedCounters` 定义该 Slice 的计数器容量；
`Device.ConsumesCounters` 声明分配该设备需要从同 Slice 的计数器池扣减多少。
设备级 `Capacity` 是选择属性（例如显存大小），不会被自动扣减。

- 一次设备分配会原子校验并扣减其全部计数器需求。
- 任一计数器不足时，该候选被剪枝。
- 回溯时按设备声明的全部计数器精确归还。
- 已有的普通分配会先从初始余额中扣减；已有管理访问分配不扣减。
- 结果中的 `CounterUsage` 同时给出容量、已有消耗、本 Claim 消耗和剩余量。

### 跨请求约束

- `MatchAttribute`：约束涉及的所有设备必须具有相同属性值。
- `DistinctAttribute`：约束涉及的所有设备必须具有两两不同的属性值。
- `Constraint.Requests` 为空表示 Claim 内全部请求；同一请求选的多个设备
  也参与约束。
- 属性缺失会导致该候选不满足约束。

## 结果与确定性

`AllocationResult` 包含：

- 选中的节点；
- 每个请求的 `pool`、`slice`、`device`，以及 `FirstAvailable` 实际选中的
  子请求名；
- 每个设备扣减的共享计数器明细；
- 每个请求及整个 Claim 的 `CounterUsage` 汇总；
- 碎片度 `Fragmentation` 和被部分占用的计数器列表。

跨节点/跨方案的排序优先级：

1. `FirstAvailable` 备选顺序（越靠前越优先）；
2. 部分占用的共享计数器池数量最少（碎片最少）；
3. 按请求顺序比较 `(device, pool, slice)` 字典序；
4. 节点名字典序。

## 错误

- `ErrInvalidInput`：Claim 或资源清单非法。
- `ErrExpression`：选择器语法或求值错误。
- `ErrUnsatisfiable`：没有完整可行分配。
- `ErrInvalidSemver`：语义版本字符串非法。

可使用 `errors.Is` 判断。

## 验证

```bash
go test ./...
go test ./dra -race -cover
go vet ./...
```

测试覆盖 `FirstAvailable` 回退、NVLink `MatchAttribute` 与异卡
`DistinctAttribute` 联合回溯、共享计数器精确扣减/归还、`AdminAccess`
穿透隔离、`All`、多节点碎片选择及确定性输出。
