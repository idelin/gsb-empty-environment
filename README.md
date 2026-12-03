# vsafe — Virtio 1.2 描述符核验与 DMA 防御库（C++17，零第三方依赖）

面向虚拟化监控程序（VMM）与用户态 vhost 后端：在读取不可信客户机填充的
Split / Packed Virtqueue 描述符环之前，对队列几何、链完整性、Indirect
嵌套、环绕位、GPA 授权与读写序做全量核验，输出后端可直接使用的、已审计
的 DMA 段列表（`vsafe::ChainReport::segments`）。任何违规都以明确的
`vsafe::GuardError` 拒绝，而不是让后端继续解引用恶意描述符。

## 公开接口

命名空间 `vsafe`，伞头文件 `include/vsafe/vsafe.hpp`：

- `vsafe::GpaMemoryMap` — 调用方注入的合法 GPA 区间表：每个区间带
  `GpaAccess::{Read,Write,ReadWrite}` 权限；描述符/环/间接表通过注入的
  `GpaReadCallback(gpa, dst, len)` 读取，库本身不直接访问宿主内存。
  提供溢出安全的 `contains()` / `findRegion()` 授权判定与 LE 读取辅助。
- `vsafe::VirtqueuePolicy` — 策略与硬限：`maxQueueSize=32768`、Split
  16/2/4 对齐、Packed 16/2 对齐、事件字段跨度、读写序开关、Indirect
  开关、布局权限检查、严格环绕位等。
- `vsafe::SplitQueueGuard` — Split 队列核验：`validateLayout()`、
  `verifyAvailChain(cfg, availIdx, lastAvailIdx)`、
  `verifyNextAvailable(cfg, lastAvailIdx)`（自行解码 `avail.idx`）、
  `verifyChainHead(cfg, head)`、`readAvailIndex()`。
- `vsafe::PackedQueueGuard` — Packed 队列核验：`validateLayout()`、
  `verifyChain(cfg, head, driverWrapCounter)`、`readDescriptor()`、
  静态 `checkWrapBits(flags, wrap)` / `wrapBitsFor(wrap)`。

核心数据类型：`SplitQueueConfig` / `PackedQueueConfig`（三区 GPA +
queue_size）、`DmaSegment{gpa,length,deviceWritable,depth,descriptorIndex}`、
`ChainReport{error,message,segments,descriptorsChecked,indirectTablesExpanded}`。

## 快速使用

```cpp
#include "vsafe/vsafe.hpp"

vsafe::GpaMemoryMap mem;
mem.addRegion(0x1000'0000, 0x20'0000, vsafe::GpaAccess::ReadWrite);
mem.setReadCallback([](uint64_t gpa, void* dst, uint64_t n) {
    // 后端把 GPA 翻译到自己的共享内存 / vhost memory 并 memcpy；
    // 返回 false 表示读取故障。
    return backend_read_guest(gpa, dst, n);
});

vsafe::VirtqueuePolicy policy;                 // Virtio 1.2 默认硬规则
vsafe::SplitQueueGuard guard(mem, policy);

vsafe::SplitQueueConfig cfg{
    /*desc*/ 0x1000'0000,
    /*avail*/ 0x1001'0000,
    /*used*/  0x1002'0000,
    /*q*/ 8};

auto report = guard.verifyAvailChain(cfg, avail_idx, last_avail_idx);
if (!report.ok()) {
    // report.error 给出规则编号，report.message 为诊断；丢弃该链并上报设备错误。
    handle_violation(report.error, report.message);
} else {
    for (const auto& seg : report.segments) {
        // seg 已通过溢出 / GPA 权限 / 读写序审计，可安全发起 DMA。
        dma_transfer(seg);
    }
}
```

Packed 调用等价：`guard.verifyChain(packedCfg, head, driver_wrap_counter)`，
其中 `driver_wrap_counter` 由后端按其消费游标维护（0/1）。

## 构建与测试

无第三方依赖，仅需 C++17 编译器与 CMake ≥ 3.16。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可直接运行测试二进制 `./build/vsafe_tests`（自研极简注册框架，无测试框架
依赖）；`./build/vsafe_example` 是端到端示例，同时作为公开 API 编译冒烟。

> macOS 注意：若 `xcode-select` 无活跃开发者目录，`/usr/bin/ar` 垫片会报
> `xcode-select: error`。`CMakeLists.txt` 会在检测到该情况且存在独立
> Command Line Tools（`/Library/Developer/CommandLineTools/usr/bin/ar`）时
> 自动改用真实 archiver；Linux/其他环境不受影响。

 sanitizer 验证（可选）：

```bash
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1"
cmake --build build-san -j --target vsafe_tests
./build-san/vsafe_tests
```

## 检测规则与覆盖映射

| 需求规则 | 实现位置 | 拒绝码 | 测试用例 |
| --- | --- | --- | --- |
| GPA 区间表 + 读写权限 + 读回调 | `GpaMemoryMap` | `ReadFault` 等 | `gpa_map:*` |
| Split `queue_size` 为 ≤32768 的 2 的幂 | `SplitQueueGuard::checkGeometry` | `InvalidQueueSize` | `split: queue_size must be a power of two...` |
| Split 三区合法 GPA / 16·2·4 对齐 / 不重叠 | `detail::validateZones` | `BadAlignment`/`RegionOutOfGpa`/`RegionAccessDenied`/`RegionsOverlap` | `split: zone alignment...`、`overlapping...`、`used ring in read-only...` |
| Packed `queue_size∈[1,32768]` + 事件抑制区边界 | `PackedQueueGuard::checkGeometry` | 同上 | `packed: head and queue_size bounds`、`event suppression...`、`device event...` |
| `avail_idx-last_avail_idx <= q`、链头 `< q` | `verifyAvailChain` | `AvailCountExceeded`/`HeadIndexOutOfRange` | `avail count delta...`、`head index...` |
| NEXT 位图防重入阻断成环 / 越 index | `detail::VisitedBitmap` + `walkTable` | `ChainLoop`/`DescriptorIndexOutOfRange`/`ChainTooLong` | `NEXT descriptor ring cycle...`、`NEXT index beyond...`、`packed: contiguous NEXT ring cycle` |
| INDIRECT 禁带 NEXT/WRITE、`len>0` 且 16 倍数、`len/16<=q`、表可读 | `SplitQueueGuard::walkTable` / `PackedQueueGuard::walkPackedTable` | `IndirectNextForbidden`/`IndirectWriteForbidden`/`IndirectBadLength`/`IndirectTableUnreadable` | `indirect flag combinations and length validated`、`packed: double indirect...` |
| 间接表内严禁再 INDIRECT（双层嵌套逃逸） | 递归展开 + `insideIndirectTable` | `IndirectNested` | `double-layer indirect nesting rejected`、`packed: double indirect nesting...` |
| `addr+len` 64 位回绕 | `GpaMemoryMap::addNoOverflow` + `SegmentAuditor` | `SegmentOverflow` | `64-bit addr+len wrap rejected`、`packed: GPA wrap...` |
| 段落授权 GPA、写段具写权 | `SegmentAuditor` | `SegmentGpaDenied`/`SegmentWriteDenied` | `segment outside GPA...`、`writable segment in read-only...`、`packed: GPA wrap, out-of-map...` |
| 可读段严格先于可写段（含 Indirect 展平后） | `SegmentAuditor` 顺序状态 | `ReadWriteOrderViolation` | `read-after-write ordering inversion...`、`packed: read-after-write inversion...` |
| Packed `AVAIL==wrap && USED!=wrap`，拦截半同步 | `PackedQueueGuard::checkWrapBits` | `PackedWrapMismatch` | `wrap bit predicate truth table`、`forged AVAIL...`、`half-synchronized...`、`forged wrap bit on a mid-chain...` |
| Packed 同等防环/禁嵌套/序/GPA 审计 | `walkPackedTable` | 同上各码 | `packed:*` 全套 |

测试共 41 个用例、170 条断言，覆盖任务要求的全部攻击样例：合法 Split/Packed
链与合法 Indirect、NEXT 环（含不含链头的子环与 Packed 连续环）、双层
Indirect、读写倒置（主链与间接表内）、GPA `addr+len` 回绕、越界 GPA、
只读 GPA 写段、读回调故障，以及 Packed 环绕位伪造（AVAIL 错、USED 同向、
代际极性反转、链中单个描述符错位）。

## 目录结构

```
include/vsafe/        公开头文件（vsafe.hpp 为伞头）
  VsafeCommon.hpp     错误码 / ChainReport / DmaSegment / LE 编解码 / 标志位
  GpaMemoryMap.hpp    GPA 区间表 + 读回调
  VirtqueuePolicy.hpp 策略与 Split/Packed 配置、跨度计算
  SplitQueueGuard.hpp
  PackedQueueGuard.hpp
src/                  库实现（GuardDetail.hpp 为内部共享审计/几何/位图）
tests/                自研测试框架 + FakeGuest 夹具 + 三类测试
examples/usage_example.cpp  端到端示例（也是 ctest 冒烟用例）
CMakeLists.txt        静态库 vsafe + vsafe_tests + vsafe_example + ctest
```

## 设计要点

- **默认拒绝、失败闭合**：任何读取/解码/授权失败都返回错误码，调用方拿不到
  “部分可信”的段列表；只有全链通过才填充 `segments`。
- **不信任任何客户机字段**：`queue_size`、索引、`next`、`len`、标志位、
  环绕位全部经范围/一致性核验；所有地址运算先做溢出检查。
- **Split 与 Packed 标志位分别建模**：Packed 的 `NEXT/WRITE/INDIRECT`
  位于 0x4/0x8/0x10，低两位是 AVAIL/USED 环绕位，不复用 Split 的位值。
- **展开顺序即 DMA 顺序**：Indirect 表按链位置递归展平，读写序检查跨
  间接层级保持同一个状态机。
- **无第三方依赖、无异常跨越 API 边界**（库内部不抛异常），可直接嵌入
  vhost 后端或固件式宿主。

---

## 附：原始任务说明

虚拟化监控程序（VMM）与用户态 vhost 后端模拟 Virtio 1.2 设备时，直接读取
不可信客户机填充在共享内存的 Virtqueue 描述符环。恶意驱动可借此发起 DoS
或越界 DMA 逃逸：在 Split 队列置位 `VRING_DESC_F_NEXT` 令描述符成环或超
`queue_size`；在 `VRING_DESC_F_INDIRECT` 间接表内再次置位 `INDIRECT`
嵌套逃逸，或伪造非 16 字节倍数间接表长；在 Packed 队列伪造 `AVAIL`/`USED`
环绕位；或提交越界客户机物理地址（GPA）、`addr + len` 64 位回绕及设备可读
段排在可写段之后的违规链。面向该虚拟化宿主编写无第三方依赖的 C++17 描述符
核验与 DMA 防御库，供设备后端直接调用。

核心检测规则：

1. **GPA 布局与队列几何**：调用方注入合法 GPA 区间表（含读写权限与读回调）；
   校验 Split `queue_size` 为 `<= 32768` 的 2 的幂，Descriptor/Available/
   Used 三区落于合法 GPA、16/2/4 字节对齐且互不重叠；校验 Packed
   `queue_size(1..32768)` 及事件抑制区边界。
2. **Split 环路、Indirect 嵌套与读写序**：校验
   `avail_idx - last_avail_idx <= queue_size` 与链头索引 `< queue_size`；
   沿 `NEXT(0x1)` 用位图防重入阻断成环；遇 `INDIRECT(0x4)` 禁同时带
   `NEXT`/`WRITE`、校验 `len > 0` 为 16 倍数且 `len / 16 <= queue_size`、
   间接表位于可读 GPA，展开内部时严禁再出现 `INDIRECT`；逐段校验
   `addr + len` 无 64 位溢出、落于授权 GPA（写段具写权），且全部设备可读
   段严格先于可写段。
3. **Packed 环绕位校验**：解码 16 字节 Packed 描述符，据
   `driver_wrap_counter` 核验 `AVAIL == wrap && USED != wrap`，拦截半同步
   错位，并执行同等防环、禁嵌套、读写序与 GPA 审计。

公开 `GpaMemoryMap`、`VirtqueuePolicy`、`SplitQueueGuard`、
`PackedQueueGuard` 接口，附 CMake 配置与测试，覆盖合法链及 NEXT 环、
双层 Indirect、读写倒置、GPA 回绕和 Packed 环绕位伪造用例。
