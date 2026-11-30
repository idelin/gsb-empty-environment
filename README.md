# eBPF 受限字节码抽象解释与内存核验

`ebpfverify` 是纯 Go、无第三方依赖的受限 eBPF 验证包。它对 `ALU64`/`ALU32`
算术、位运算、条件跳转、`LDX`/`STX` 与 `EXIT` 执行 sound 抽象解释，并在
每个可达内存访问上证明最坏偏移仍位于对象内。

## 抽象域

每个标量寄存器同时维护：

- `TNUM{Value, Mask}` 三态位掩码；
- `U64[umin,umax]`、`S64[smin,smax]`；
- `U32[u32min,u32max]`、`S32[s32min,s32max]`。

五个视图在每次指令后双向归约：`tnum` 收紧区间，区间前缀反向收紧 `tnum`；
64 位与低 32 位视图交叉推导。`ALU32` 结果显式写零扩展，例如
`0 - 1` 得到 `0x00000000ffffffff`，而不是 64 位 `0xffffffffffffffff`。

指针寄存器为 `PTR_TO_CTX`、`PTR_TO_MAP_VALUE` 或 `PTR_TO_STACK`，包含对象
基址范围和标量偏移。`r1` 默认指向 context，`r10` 默认指向 stack 顶端。

## 控制流与 Spectre-v1

条件跳转分别生成真/假后继并同步求精无符号、有符号及 32 位视图。前向分支
直接分析；回边进入有限固定点，超过 `Config.MaxStatesPerPC` 或
`Config.MaxSteps` 时返回 `ErrNonConvergent`，不会误判为安全。

非恒定标量加到指针前必须经过 `AND` 掩码（掩码须为 `2^n-1`），否则内存
访问以 `ErrUnsafeSpeculation` 拒绝。只有编译期常量（字面量或全常量算术，
`Scalar.CompileConst`）以及显式掩码结果可豁免；分支把范围收窄成单点不算
编译期常量。

## 用法

```go
import ebpfverify "formal.local/w27-5a9e9e7aa5"

cfg := ebpfverify.DefaultConfig()
cfg.Context = ebpfverify.NewRegion(0x100000, 64)
cfg.MapValue = ebpfverify.NewRegion(0x200000, 64)
cfg.Stack = ebpfverify.NewRegion(0x300000, 512)

offset, _ := ebpfverify.ScalarRange(0, 4095)
cfg = cfg.WithRegister(2, ebpfverify.ScalarValue(offset))

program := []ebpfverify.Instruction{
    {Op: ebpfverify.AND64, Dst: 2, Imm: 7, Immediate: true},
    {Op: ebpfverify.ADD64, Dst: 1, Src: 2},
    {Op: ebpfverify.LDX, Dst: 0, Src: 1, Size: 1},
    {Op: ebpfverify.EXIT},
}

report, err := ebpfverify.Analyze(program, cfg)
if err != nil {
    // errors.Is(err, ebpfverify.ErrOutOfBounds)
    // errors.Is(err, ebpfverify.ErrUnsafeSpeculation)
    // errors.Is(err, ebpfverify.ErrNonConvergent)
    panic(err)
}
_ = report.Accesses
```

`Instruction.Off` 与 eBPF 一致：跳转目标是 `pc+1+Off`；内存访问偏移是
相对指针的字节位移。`Instruction.Immediate` 为真时使用 `Imm`，否则使用
寄存器 `Src`。

## 测试

```sh
go test ./...
go test -race ./...
```

测试包括 8 位值域全组合、4 位全部 `tnum` 组合与全部区间组合的声音性枚举，
分支真/假求精枚举，以及 32 位零扩展、32/64 位边界失步、有符号溢出、
Spectre-v1 未掩码偏移和有界回边回归。
