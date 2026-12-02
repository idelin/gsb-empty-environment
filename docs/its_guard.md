# its_guard — GICv3/GICv4 ITS 配置核验库

`its_guard` 是零外部依赖的纯 C++17 静态库，面向 ARM64 VMM 中断控制面，在 ITS 寄存器、设备表、ITT、Collection Table、命令队列和 GICv4 虚拟 LPI 表提交前执行安全核验。

## 构建与测试

```sh
cmake -S . -B build-cmake \
  -DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++
cmake --build build-cmake --parallel
ctest --test-dir build-cmake --output-on-failure
```

库和测试目标均启用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic
```

也可以直接编译：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic \
  -Iinclude -c src/its_guard.cpp -o its_guard.o
```

## 嵌入示例

```cpp
#include "its_guard/its_guard.hpp"

its_guard::ItsGuard guard;
guard.set_memory_map(memory_map);
guard.add_tenant(tenant_policy);
guard.assign_device(tenant_id, device_id);
guard.assign_collection(tenant_id, collection_id, redistributor_id);
guard.assign_vpe(tenant_id, vpe_id);

const its_guard::Report report = guard.audit_commands(commands);
if (!report.accepted()) {
    // 阻断配置提交，并记录 report.to_string()
}
```

常用入口：

- `decode_baser` / `ItsGuard::audit_baser`：解析并校验 `GITS_BASERn`。
- `decode_device_entry` / `audit_device_table` / `audit_device_table_image`：DTE 与 Device Table 镜像。
- `decode_collection_entry` / `audit_collection_table` / `audit_collection_table_image`：CTE 与 Collection Table 镜像。
- `decode_vpe_entry` / `audit_vpe_table` / `audit_vpe_table_image`：GICv4 VPE Table。
- `audit_vpropbaser`：校验 `GITS_VPROPBASER`。
- `decode_command_block` / `decode_command_bytes` / `encode_command_block` / `audit_commands` / `audit_command_queue`：32 字节 ITS 命令块。
- `audit_pending_table`：LPI Pending Table 容量与编号边界检查。

## 核验规则

- `GITS_BASERn` 检查 `Valid`、表类型、EntrySize、PageSize、物理地址编码、页对齐和租户可写内存交集；支持 4K/16K/64K 页的 52 位地址解码。
- Device Table 检查 DTE `Valid`、`Size <= 31` 且 `Size + 1 <= max_event_bits`；EventID 上界为 `1ULL << (Size + 1)`。
- `ITT_addr` 必须 256 字节对齐；按 `2^(Size+1)` 个 12 字节 ITE 计算范围，并按物理页区间检测不同 DeviceID 的 ITT 重叠。
- ITT/BASER/VPROP 区域若与 `MemoryKind::TenantWritable` 区间相交，返回 Error，阻止 Guest 篡改宿主 ITS 表。
- Collection Table 检查 `Valid`、Redistributor/PE 目标、租户归属和已批准 RD 列表；同一 CollectionID 不能绑定不同租户或冲突目标。
- 命令审计覆盖 `MAPD`、`MAPC`、`MAPTI`、`MAPI`、`MOVI`、`INV`、`INVALL`、`DISCARD`、`SYNC`、`VMAPP`、`VMAPTI` 及 `VMAPI`/`VSYNC`/`VINV` 等 GICv4 操作码。
- LPI 映射检查 `pINTID >= 8192`、不超过架构上限、位于租户配额区间，并拦截同一 `pINTID` 被不同 DeviceID、EventID、CollectionID 或租户复用。
- GICv4 检查每个 `vPEID` 仅绑定唯一租户、VPT 按 64KB 对齐且物理区间互不重叠、`VPROPBASER` 有效；映射修改后若命令流末尾没有 `SYNC`/`VSYNC`，产生 `MissingSyncBarrier` 告警。
- `Report::accepted()` 仅在没有 Error 时为真；Warning 表示需要控制面策略处理的竞态或健壮性问题。默认缺失屏障为 Warning，可通过 `GuardOptions::barrier_violation_is_error` 升级为 Error。

## 测试

`tests/test_its_guard.cpp` 使用内置断言，不依赖第三方框架。`ctest` 运行 `its_guard_tests`，覆盖：

- 合规 `MAPD/MAPC/MAPTI/SYNC`、原始命令编解码和三类表镜像；
- 跨租户及同租户跨 DeviceID 的 `pINTID` 冲突；
- EventID 越界、LPI 低于 8192 和配额越界；
- `ITT_addr` 落在租户可写内存、256 字节对齐失败和 ITT 页重叠；
- 缺失 `SYNC` 屏障告警及补充 `SYNC` 后通过；
- GICv4 VPE 租户冲突、VPT 重叠/未对齐、`VPROPBASER` 和 `VSYNC`；
- LPI Pending Table 越界与对齐。

测试还可使用 AddressSanitizer/UBSan 构建运行；当前常规测试为 10 个用例、79 项断言全部通过。
