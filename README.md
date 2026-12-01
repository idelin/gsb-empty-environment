# smmu_verify

面向 ARM64 虚拟化宿主机 VMM 管理面的 ARM SMMUv3 配置核验库。库为纯 C++17、无第三方依赖，
直接解析小端序的 64 字节 STE 与 64 字节 Stage-1 CD，并在 VMM 向硬件提交配置前给出可审计的
错误诊断。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库与测试均使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 解析字段

`parse_ste()` 与 `parse_cd()` 接受 `std::array<std::uint8_t, 64>`，按小端序装载 8 个
64 位字。

STE：

- `V` bit 0
- `Config[3:1]`
- `S1Fmt[5:4]`
- `S1ContextPtr[51:6]`（解析结果还原为完整地址，要求 64 字节对齐）
- `S1CDMax[63:59]`
- `EATS[29:28]`（第 1 个 64 位字）
- `S2VMID[15:0]`
- `S2T0SZ[37:32]`、`S2SL0[39:38]`、`S2TG[47:46]`、`S2PS[50:48]`
- `S2AA64` bit 51、`S2PTW` bit 54
- `S2TTB[51:4]`（第 3 个 64 位字，解析结果要求 16 字节对齐）

CD：

- `V` bit 31
- `T0SZ[5:0]`、`TG0[7:6]`、`EPD0` bit 14
- `T1SZ[21:16]`、`TG1[23:22]`、`EPD1` bit 30
- `AA64` bit 41
- `ASID[63:48]`
- `TTB0[51:4]`（第 2 个 64 位字）
- `TTB1[51:4]`（第 3 个 64 位字）

## 核验策略

`validate_ste()` 执行：

- `V=1` 时拒绝已知保留位非零，包括 STE 第 4 至第 8 个 64 位字。
- 拦截租户直通设备的 `Config=0b100`（Bypass），除非显式设置
  `StePolicy::tenant_passthrough_device=false`。
- 检查 Stage-1 context 指针、Stage-2 根表指针的非空与对齐。
- Stage-2 配置要求 `S2AA64=1`，并检查 `S2TG`、`S2SL0`、`S2PS` 编码，以及
  `S2T0SZ` 与起始层级/页表粒度是否满足最多 16 个级联表的架构约束。
- 嵌套翻译 `Config=0b111` 要求 `S2PTW=1`。
- `EATS!=0` 要求 `StePolicy::secure_ats_isolation=true`。

`validate_cd()` 检查 CD 有效位、AArch64 表格式、TG/TZ 编码、根表对齐，以及至少一个有效
Stage-1 根表。`verify_nested_translation()` 将 STE 与 CD 的检查合并，并要求 STE 确为
`Config=0b111`。

## 全局隔离审计

```cpp
std::vector<smmu::StreamBinding> bindings = /* StreamID 对应的 STE/CD */;
smmu::StePolicy policy;
policy.tenant_passthrough_device = true;
policy.secure_ats_isolation = false;

smmu::CheckResult isolation = smmu::audit_stream_bindings(bindings, policy);
if (!isolation.ok()) {
    std::cerr << isolation.summary();
}
```

审计会合并单条 STE/CD 校验结果，并额外拦截：

- 不同租户的 StreamID 共用同一 `S2VMID`。
- 不同租户的 StreamID 共用同一 `S2TTB`。
- 同一租户的同一 `ASID` 指向不同的 `TTB0`。
- 同一 StreamID 被绑定给不同租户或重复绑定。

## 失效序列审计

`audit_invalidation_sequence()` 检查一个修改/停用操作之后，命令队列中是否存在：

1. 目标 `StreamID` 对应的 `CMD_CFGI_STE`
2. `CMD_TLBI_S12_VMALL`
3. 位于以上两条命令之后的 `CMD_SYNC`

该函数只审计调用方提供的命令队列；修改前由调用方按 SMMUv3 命令寄存器语义入队和提交。
