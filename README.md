# sun4v LDom 隔离审计组件

纯 C++20 标准库实现的 Oracle SPARC64 / UltraSPARC Architecture 2007 / sun4v 审计模型，供 Hypervisor 仿真宿主在 VA→RA 之后执行第二阶段 RA→PA 隔离裁决。组件零外部依赖，包含配置校验、区间完整性检查、ASI 权限矩阵、特权状态机、Trap Stack、`DONE`/`RETRY` 恢复和 `RED_STATE` 熔断。

## 目录

- `include/sun4v/ldom_isolation.hpp`：公共类型与 API。
- `src/sun4v_isolation.cpp`：校验、翻译、ASI、陷阱栈和集成监视器实现。
- `tests/test_sun4v_isolation.cpp`：自包含单元测试，无需第三方框架。
- `CMakeLists.txt`：C++20 静态库与 CTest 测试目标。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接编译测试：

```sh
clang++ -std=c++20 -Wall -Wextra -Wpedantic -Werror \
  -Iinclude src/sun4v_isolation.cpp tests/test_sun4v_isolation.cpp \
  -o sun4v_tests
./sun4v_tests
```

当前环境已用 Apple Clang 21、C++20、`-Wconversion -Wshadow` 和 AddressSanitizer/UBSan 验证；CTest 全部通过。

## 核心模型

`LDomSegment` 描述一个客户机实地址区间 `[ra_base, ra_base + length)` 到宿主机物理区间 `[pa_base, pa_base + length)` 的映射，并携带：

- `page_alignment`：RA/PA 基址与长度必须满足的二次幂页对齐。
- `permissions`：`READ`、`WRITE`、`EXECUTE`、`DMA_ALLOW` 位掩码。
- `shared_read_only`：跨 LDom 共享只读物理页的显式 `SHARED_RO` 标记。

`validate_ldom_configuration()` 在装载前拒绝重复域 ID、非法对齐、范围溢出、域内 RA 重叠、可写 PA 跨域交集，以及未显式标记或带写权限提升的只读共享重叠。两个不同 LDom 的 PA 区间相交时，只要任一段含 `WRITE` 就返回 `OverlappingWritablePhysicalMemory`；纯只读交集要求双方都设置 `shared_read_only` 且均无 `WRITE`。

`LDomMemoryMap::check()` 对完整访问区间执行原子化边界核验：访问起点必须位于唯一段内，且 `[ra, ra + size)` 的右端不得超过该段 `ra_base + length`。跨边界时 `FaultInfo::sfar` 记录第一个被拒绝的精确 RA（通常是段末边界）；完全无段或域不存在时记录访问起点。`Execute` 失败产生 `INSTRUCTION_ACCESS_EXCEPTION`，读/写/DMA 失败产生 `DATA_ACCESS_EXCEPTION`。权限不足同样记录 `PermissionDenied`，`ASI_PRIMARY_NOFAULT` 不会绕过该裁决。

`AsiMatrix` 实现题设 ASI 矩阵：

- `0x00..0x7F` 为受限 ASI；只有 `PSTATE.PRIV=1` 或 `HPSTATE.HPRIV=1` 可访问。
- `ASI_MMU = 0x58`、`ASI_QUEUE = 0x25` 等监管空间在用户态访问时裁决为 `PRIVILEGED_ACTION` / `RestrictedAsiUser`。
- `0x80..0xFF` 为非受限 ASI，包括 `ASI_PRIMARY=0x80`、`ASI_SECONDARY=0x81`、`ASI_PRIMARY_NOFAULT=0x82`。
- 默认 Hypervisor-only 控制 ASI 集合包含 `ASI_HYPERVISOR_CONTROL=0x70` 与 `ASI_HYPERVISOR_CONTEXT=0x71`；`HPRIV=0` 的客户机监管态访问时返回 `PRIVILEGED_ACTION` / `HypervisorOnlyAsi`。该集合可通过 `AsiMatrix(vector<uint8_t>)` 按仿真平台扩展。

`TrapStack` 维护 `TL = 0..MAXTL(3)`、当前 `PrivilegeState`、陷阱帧栈和事件日志。进入同步异常时保存旧 `PSTATE`（`PstateImage` 的 `PSTATE.PRIV` 位）与旧 `HPSTATE`（`HpstateImage` 的 `HPSTATE.HPRIV` 位）到 `TrapFrame`，然后按陷阱目标提升到客户监管态或 Hypervisor 态。`HPRIV=0` 时调用 `write_top_saved_hpriv(true)` 会被拒绝且不修改保存镜像；`DONE` 使用帧内 `TNPC`，`RETRY` 使用帧内 `TPC`，二者返回前再次校验恢复特权，禁止从 `HPRIV=0` 的返回上下文恢复出 `HPRIV=1`。若 `TL == MAXTL` 后再发生同步保护异常，状态机立即进入粘性 `RED_STATE`，不再压栈，后续 `DONE/RETRY` 和访存裁决均被阻断。

`Sun4vIsolationMonitor` 组合配置表、ASI 矩阵和陷阱栈。`access(MemoryAccessRequest)` 先裁决 ASI，再执行 RA→PA 区间与权限检查；任何拒绝都会写入 `SFAR` 并进入对应陷阱。成功时返回 `RaToPaMapping`，由 Hypervisor 宿主使用其中的 `pa` 执行真实宿主访存；组件本身不假设外部内存布局。

## 测试覆盖

- RA→PA 正常翻译、区间右端恰好等于段末、多字节跨段、相邻段跨越、取指跨边界、完全越界和未知域。
- 多域可写物理页重叠配置拒绝；合法 `SHARED_RO` 共享；未标记只读重叠与 `SHARED_RO` 写提升拒绝。
- 用户态访问 `ASI_MMU`、`ASI_QUEUE` 和 `0x7F` 触发 `PRIVILEGED_ACTION`；客户监管态和 Hypervisor 态允许。
- `ASI_PRIMARY_NOFAULT` / `ASI_SECONDARY_NOFAULT` 的写访问仍被写保护拒绝并记录 `DATA_ACCESS_EXCEPTION` 与 `SFAR`。
- `HPRIV=0` 客户监管态访问 Hypervisor-only ASI 被拦截并提升到 Hypervisor 陷阱上下文。
- `DONE` 恢复 `TNPC`、`RETRY` 恢复 `TPC`，且篡改保存的 `HPRIV` 位被拒绝，返回后仍为低特权环。
- 嵌套陷阱恢复、Hypervisor `DONE` 合法降权，以及 `TL=MAXTL` 后同步异常触发 `RED_STATE` 熔断。

## 工具链备注

若 macOS 的 `/usr/bin/ar` 是触发 `xcode-select` 的垫片，可在配置时显式指定 Command Line Tools 的归档工具：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```
