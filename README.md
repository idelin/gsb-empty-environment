# UEFI Capsule 静态隔离审核库

面向服务器固件安全更新网关 / UEFI 引导前审核模块的可嵌入 C++17 静态库。
在将操作系统 `UpdateCapsule()` 提交的物理 Scatter-Gather 描述符移交
PEI/DXE 刷写前，对描述符链、`EFI_CAPSULE_HEADER` 与嵌入式 FMP 载荷执行
静态安全核验，阻断续链环路死锁、重叠/回绕导致的 TOCTOU 验签分歧，以及
指向 SMRAM/TSEG、MMIO 的越权物理访问。

- 纯 C++17，零第三方依赖，仅暴露头文件与静态库接口。
- `-std=c++17 -Wall -Wextra -Wconversion -Werror -pedantic` 零告警编译。
- 自带零依赖单元测试（49 个用例），覆盖全部要求的攻击与合法场景。

## 快速开始

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

产物：

- 静态库 `libuefi_capsule_audit.a`（目标 `uefi_capsule_audit`）。
- 测试可执行文件 `capsule_audit_tests`。

## 目录

- `include/capsule_audit/`：公共头文件与库接口。
- `src/`：静态库实现。
- `tests/`：零依赖测试框架、测试夹具与安全场景用例。
- `docs/API.md`：接口、状态码、安全保证与构建排障说明。

## 审核能力

1. 物理 SG 链环路检测、64 位防溢出、描述符/数据块重叠与别名拦截、
   资源耗尽上限、连续字节重组核验。
2. SMRAM/TSEG、ACPI NVS、PCIe/SPI MMIO、保留区与合法 DRAM 的物理围栏，
   1 字节交集即拒绝。
3. `EFI_CAPSULE_HEADER` 尺寸守恒、GUID 白名单、UEFI `Flags` 组合规则，
   以及 FMP `ItemOffsetList` 单调递增、边界与子项互不重叠核验。

顶层入口为 `capsule_audit::audit_update_capsule()`，详见 `docs/API.md`。
