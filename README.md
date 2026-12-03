# rdma_guard

零外部依赖、可嵌入的 C++17 RoCEv2 内存访问安全核验库，面向高性能数据中心 RDMA 网卡驱动与安全卸载模块。库对 RoCEv2（UDP 目的端口 `4791` 承载 InfiniBand BTH/RETH）报文执行 fail-closed 核验，核心阻断能力：

- **QP ↔ R_Key 绑定校验**：每个 R_Key（内存区域 MR）维护显式允许使用它的 QP 白名单；报文目标 QP 不在绑定集合中即拒绝，直接阻断“R_Key 被复用到其他 QP”的跨 QP 越权/越界写。
- **读写权限掩码**：按 wire opcode 推导所需权限（Write=`REMOTE_WRITE`、Read Request=`REMOTE_READ`、Atomic=`REMOTE_ATOMIC`），取 `MR.access & QP.allowed_access` 求交后判定；原子操作额外要求 8 字节对齐。
- **24 位 PSN 滑动窗口**：每 QP 一个位图窗口（默认 1024 槽，可配 2–2^23），模 2^24 回绕安全；识别窗口内重复（重放）、窗口后旧 PSN（重放/陈旧）与窗口前过远 PSN（注入）。
- **内存区间强约束**：以溢出安全的算术校验 `[VA, VA+length)` 完整落在已注册 MR `[base, base+size)` 内，拒绝越界与 64 位地址回绕。
- **多包传输链关联**：`RDMA Write First` 授权后建立以起始 PSN 为键的传输链，`Middle/Last` 必须按 PSN 链匹配已核验的传输，孤立续包一律拒绝。
- **可审计**：每次核验返回 `Verdict`（ALLOW/DENY、原因码、opcode/QP/PSN/VA/R_Key/长度/MR 偏移/权限快照），并维护 `Stats` 计数；`SecurityVerifier` 内部加锁，单实例可被多线程共享。

仅使用 C++17 标准库（Linux 下链接 `pthread`），无任何第三方依赖。

## 目录结构

```
include/rdma_guard/
  rdma_guard.hpp          # 伞形头，包含全部公共 API
  byte_order.hpp          # 大端读写（BE16/24/32/64）
  types.hpp               # 枚举、配置、Verdict、Stats、QP/MR 描述符
  wire.hpp                # UDP/BTH/RETH 结构、opcode 分类表、解析声明
  psn_window.hpp          # 24 位 PSN 滑动位图窗口
  memory_registry.hpp     # MR/R_Key 注册表、QP 绑定、区间校验
  qp_table.hpp            # QP 上下文、状态、策略掩码、每 QP PSN 窗口
  verifier.hpp            # SecurityVerifier 聚合门面
src/                      # 上述组件的实现，编译为静态库 rdma_guard
tests/                    # 零依赖微型测试框架 + 38 个单元测试
examples/demo.cpp         # 13 个脚本化攻击/正常场景的端到端演示（兼作冒烟测试）
CMakeLists.txt            # CMake 构建（静态库 + 测试 + 示例 + ctest）
Makefile                  # 不依赖 CMake 的等价构建入口
```

## 线协议布局

库的输入契约：`verifyRoceV2(frame, len)` 的 `frame` 从 **UDP 头**开始；`verifyBthFrame(...)` 从 **BTH** 开始。

```
UDP (8B):  sport(2) | dport(2)=4791 | length(2) | checksum(2)
BTH (12B): opcode(1) | flags(1)[SE/M/PadCnt] | P_Key(2) | rsvd(1)
           | DestQP(3,24bit) | ack(1) | PSN(3,24bit)
RETH(16B): VirtualAddress(8) | R_Key(4) | DMALength(4)   # 仅 RETH opcode
```

携带 RETH 的 RC opcode（与 IB 规范一致）：`0x06` Write First、`0x0A/0x0B` Write Only(/Imm)、`0x0C` Read Request、`0x13` Compare&Swap、`0x14` Fetch&Add（UC 对应 `0x26/0x2A/0x2B`）。`0x07/0x08/0x09` 为 Write Middle/Last，无 RETH，走传输链关联。

## 构建与测试

### CMake（推荐）

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物：`build/librdma_guard.a`、`build/rdma_guard_tests`、`build/rdma_guard_demo`。ctest 包含单元测试与 demo 冒烟两个用例。可用 `-DRDMA_GUARD_BUILD_TESTS=OFF` / `-DRDMA_GUARD_BUILD_EXAMPLES=OFF` 裁剪。

### Make（无 CMake）

```bash
make test     # 构建并运行 38 个单元测试
make demo     # 构建并运行攻击演示
make          # 构建库 + 测试 + demo（产物在 build/make/）
make clean
```

工具链自动选择 `clang++`/`g++`；在本机 macOS 沙箱中若 `/usr/bin/ar` shim 不可用，Makefile 与 CMake 兼容逻辑会自动改用 `/Library/Developer/CommandLineTools/usr/bin/ar`。

### 演示

```bash
./build/rdma_guard_demo
```

演示依次执行：合法写、PSN 重放、跨 QP 密钥复用、越界写、伪造 R_Key、注入续包、只读 MR 写、只读 MR 读、三包写链、原子操作、窗口外 PSN，共 13 个场景并逐条比对期望原因码。

## 集成用法

```cpp
#include "rdma_guard/rdma_guard.hpp"

rdma_guard::SecurityVerifier guard;  // 默认严格配置

// 1) 注册目标 QP（状态、PD、QP 级操作掩码）
guard.addQp(rdma_guard::QpDescriptor{
    /*qp_number*/ 0x000100,
    /*protection_domain*/ 1,
    rdma_guard::QpState::Rts,
    rdma_guard::kAccessRemoteAll | rdma_guard::kAccessLocalWrite});

// 2) 注册内存区域并显式绑定允许使用该 R_Key 的 QP
uint32_t rkey = guard.registerMemoryRegion(rdma_guard::MrDescriptor{
    /*base_address*/ 0x10000000ULL,
    /*length*/       1u << 20,
    /*access*/       rdma_guard::kAccessRemoteRead |
                     rdma_guard::kAccessRemoteWrite |
                     rdma_guard::kAccessRemoteAtomic,
    /*protection_domain*/ 1,
    /*rkey=0 自动分配*/ 0,
    /*lkey*/ 0,
    /*name*/ "dma-buffer",
    /*bind_qps*/ {0x000100}});

// 3) 对收到的 RoCEv2 UDP 帧做核验（frame 从 UDP 头开始）
rdma_guard::Verdict verdict = guard.verifyRoceV2(frame.data(), frame.size());
if (!verdict.allowed()) {
    log_audit(verdict.describe());   // 含 reason 与报文字段快照
    drop_or_trap(frame);
}
```

嵌入方式：将 `include/` 加入头文件路径，编译 `src/*.cpp` 或链接 `librdma_guard.a`；也可直接把 `include/rdma_guard` 与 `src/` 纳入驱动/卸载固件的构建。热路径为 O(1)（PSN 位图压缩为窗口字长的小规模移位），参考基线单线程约 3.4 M 包/秒（Apple Clang 21 / -O2，含互斥与完整核验，500 万包全允许）。

## 核验顺序与失败原因

每包在同一把锁内按序执行，任一环节失败即 `DENY` 并返回对应 `Reason`：

1. 解析 UDP/BTH/RETH（截断、UDP 长度/端口策略）→ `PacketTruncated` / `UdpLengthMismatch` / `UdpPortMismatch`
2. QP 存在且状态可收包（默认接受 RTR/RTS/SQDrain，`require_qp_rts` 可收紧为仅 RTS）→ `UnknownQp` / `QpNotReady`
3. 未知 opcode 策略（默认放行已知非内存 opcode 的 QP+PSN 检查；`deny_unknown_opcode=true` 时拒绝）→ `OpcodePolicyDenied`
4. RETH 内存操作：R_Key 存在 → `UnknownRkey`；QP 绑定 → `RkeyQpNotBound`；权限交集 → `PermissionDenied`；原子对齐 → `AtomicAlignmentFault`；区间/溢出 → `RangeOutOfBounds` / `AddressOverflow`
5. 多包写续包链匹配 → `ContinuationWithoutTransfer`
6. PSN 窗口提交 → `PsnDuplicate` / `PsnReplay` / `PsnOutsideWindow`

关键安全语义：**PSN 与传输链状态只在全部检查通过后提交**，被拒绝的报文不会推进窗口，攻击者无法用伪造包污染 PSN 前沿造成合法流量被误判。

## 测试覆盖

- `test_wire.cpp`：大端编解码、字段级解析、各类截断/长度异常、opcode/RETH/权限映射表。
- `test_psn_window.cpp`：顺序/重复/乱序位图压缩、24 位回绕、窗口外注入、尺寸钳制、reset。
- `test_registry.cpp`：R_Key 分配/去重、绑定白名单、区间边界与溢出、快照。
- `test_verifier.cpp`：38 个用例中的集成部分，覆盖合法放行、跨 QP 绑定阻断、解绑/吊销、双层权限掩码、原子对齐、全部区间拒绝原因、重放/窗口、拒包不占 PSN、写链三程与孤立续包/断链、UDP 策略、BTH 入口、严格 opcode、统计计数、配置钳制。

测试已在 `-Wall -Wextra -Wpedantic` 下零警告通过，并经 `-fsanitize=address,undefined` 全量运行无报告。

## 边界与非目标

- 库解析的输入是 UDP 数据报（或裸 BTH），不包含 Ethernet/IP 头解析；不校验 UDP checksum 与 IP 层字段。
- 绑定白名单是本库实现的显式 QP–R_Key 授权模型；真实 verbs 中该关联由 Protection Domain 隐式限定（库同时记录 `pd_id` 供审计/上层策略使用）。
- 本库是软件核验参考实现/可嵌入组件，不替代硬件 IOMMU/PD 隔离、QE/固件级保护或完整 RC 重传协议；PSN 窗口与传输链策略可按部署调参。
