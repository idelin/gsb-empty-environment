# UEFI Capsule 静态隔离审核库

零第三方依赖的可嵌入 C++17 静态库，在固件刷写前对 `UpdateCapsule()`
提交的物理 Scatter-Gather 描述符链、`EFI_CAPSULE_HEADER` 与嵌入式 FMP
载荷执行静态安全核验。

## 构建

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

编译目标统一使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror -pedantic`，
在该警告集合下零告警。库目标为 `uefi_capsule_audit`（静态库），测试目标
为 `capsule_audit_tests`，不链接任何第三方库。

> 说明：在本沙箱环境中系统 `/usr/bin/ar`、`/usr/bin/ranlib` 是需要
> `xcode-select` 的 shim。若静态归档阶段报 `xcode-select` 错误，可在配置时
> 显式指定 CommandLineTools 工具：
> `cmake -S . -B build -DCMAKE_AR=$(xcrun -f ar) -DCMAKE_RANLIB=$(xcrun -f ranlib)`。

## 模块划分

| 头文件 | 职责 |
| --- | --- |
| `capsule_audit/types.hpp` | 通用类型、物理区间、平台布局、GUID、策略、状态码 |
| `capsule_audit/physical_memory.hpp` | 物理内存快照抽象 `IPhysicalMemory`、小端读取、回绕安全加法 |
| `capsule_audit/sg_walker.hpp` | 物理 SG 描述符链遍历、环路/重叠/回绕/资源耗尽检测 |
| `capsule_audit/fence_audit.hpp` | SMRAM/TSEG、ACPI NVS、MMIO、保留区与 DRAM 围栏审计 |
| `capsule_audit/capsule_audit.hpp` | 逻辑字节流、Capsule/FMP 首部与载荷守恒核验 |
| `capsule_audit/capsule_audit_engine.hpp` | 顶层一键流水线接口 |

## 顶层接口

```cpp
using namespace capsule_audit;

CapsuleAuditRequest request;
request.memory = &snapshot;            // IPhysicalMemory 实现
request.layout = &platform_layout;     // 平台物理内存布局契约
request.root_sg_address = sg_phys;     // 根 ScatterGatherList 物理地址
request.staging_target = {phys, len};  // 声明的重组暂存目标物理区间
request.allowed_guids = { fmp_capsule_guid(), /* ...授权 GUID... */ };
request.policy = AuditPolicy{};        // 可选：描述符/续链/总量/FMP 上限

CapsuleAuditResult result = audit_update_capsule(request);
if (result.status != AuditStatus::Ok) {
    // result.status 为精确错误码，result.reassembled_capsule 仅在成功时填充
}
```

流水线顺序为：SG 链遍历 → 物理隔离围栏 → Capsule/FMP 解析与守恒核验 →
逻辑连续字节重组。任一阶段失败立即返回对应状态码，后续阶段不再执行。

## 关键安全保证

### 1. Scatter-Gather 链

- 16 字节小端描述符（`uint64 Length` + 8 字节联合体）顺序解析。
- `Length > 0` 记录数据块 `[DataBlock, DataBlock+Length)`；
  `Length == 0 && CP != 0` 跳转续链；`Length == 0 && CP == 0` 终止。
- 拦截 64 位地址/长度加法回绕（`SG_ADDRESS_WRAP`）。
- 拦截续链指向任一已访问描述符节点或其区间内部（`SG_LIST_CYCLE`）。
- 拦截描述符数组相互重叠（`SG_DESCRIPTOR_OVERLAP`）、数据块相互重叠
  （`SG_DATA_BLOCK_OVERLAP`）、数据块与描述符节点别名
  （`SG_DESCRIPTOR_DATA_OVERLAP`），阻断自修改/双视图 TOCTOU。
- 强制 `max_descriptors`、`max_continuations`、`max_total_sg_bytes` 资源上限。

### 2. 物理隔离围栏

对全部描述符节点区间、全部数据块源区间与重组暂存目标区间逐一核验，
要求严格、完整地落于合法常规 DRAM。哪怕 1 字节交集也拒绝：

- `SMRAM_OVERLAP_VIOLATION`：SMRAM/TSEG 机密区。
- `MMIO_OVERLAP_VIOLATION`：PCIe/SPI Flash MMIO 寄存器区。
- `ACPI_NVS_OVERLAP_VIOLATION` / `RESERVED_OVERLAP_VIOLATION`：ACPI NVS/保留区。
- `OUTSIDE_DRAM`：未被任何 DRAM 区间覆盖（含布局空洞）。

布局契约优先于快照可读性，因此即使某机密区在快照中可读，也会先依据
平台布局拒绝越权区间。

### 3. Capsule / FMP 守恒

- 逻辑拼装后的总字节必须 `>= 28` 且精确等于首部 `CapsuleImageSize`，
  截断或尾部多余字节返回 `CAPSULE_SIZE_MISMATCH`。
- 校验 `HeaderSize >= 28` 且 `<= CapsuleImageSize`。
- `CapsuleGuid` 必须命中调用方授权白名单。
- `Flags` 保留位必须全零；置位 `POPULATE_SYSTEM_TABLE (0x20000)` 或
  `INITIATE_RESET (0x40000)` 时必须同时置位 `PERSIST_ACROSS_RESET (0x10000)`。
- FMP Capsule（`6DCBD5ED-E82D-4C44-BDA1-7194199AD92A`）进一步解析
  `EFI_FIRMWARE_MANAGEMENT_CAPSULE_HEADER`：要求 `Version == 1`，
  `ItemOffsetList[]` 单调递增且完整位于 `[HeaderSize, CapsuleImageSize)`，
  每个 `EFI_FIRMWARE_MANAGEMENT_CAPSULE_IMAGE_HEADER` 边界无越界，
  载荷子项两两互不重叠。

完整状态码见 `capsule_audit/types.hpp` 中的 `AuditStatus`，可通过
`status_name()` 获取稳定字符串名。

## 测试

`tests/` 使用自带的零依赖微型测试框架，共 49 个用例，覆盖：
合法跨多段含续链 FMP Capsule 全量通过与字节级重组一致性、续链环路、
数据块/描述符重叠、描述符-数据别名、长度回绕、SMRAM/TSEG/MMIO/ACPI NVS
越权（含 1 字节边界）、暂存目标越权、`CapsuleImageSize` 截断/多余、
非法 `Flags` 组合、GUID 未授权、FMP 偏移越界/非单调/首部越界/子项重叠等。
