# doe-mailbox-security

面向 PCIe DOE（Data Object Exchange，PCIe Base Spec 6.0 §6.30 / Extended Capability §7.9.24）邮箱机制的可嵌入 C++17 协议解析与安全会话库，并附带“设备安全管理代理”参考接入实现。

库以 DW（Double Word，4 字节）序列为基本粒度解析 DOE 数据对象，在设备配置空间邮箱之上提供三道防线：

1. **长度边界校验**：严格解码 2-DW DOE 头中的 18 位 Length（以 DW 计、含头），校验最小 2 DW、规范上限 2^18 DW（1 MiB，字段值 0 的零编码约定与 Linux 内核一致）、策略上限；流式重组时逐 DW 计数，截断、声明长度不符、多余 DW/尾随字节、分片序列缺口全部拒绝。
2. **Vendor / Protocol ID 白名单**：以 `(Vendor ID, Data Object Type)` 二元组为授权键，对请求与响应双向强制；默认放行 PCI-SIG 标准协议 `0001:00` Discovery、`0001:01` SPDM、`0001:02` CMA，代理可追加厂商私有安全协商对象；区分 `VendorNotAllowed` 与 `ProtocolNotAllowed`。
3. **多会话原子性与状态隔离**：每个管理方（party）拥有独立 `DoeSession`（独立 `FrameDecoder` 与有序分片重组器）；`SessionManager` 以互斥锁 + 条件变量仲裁唯一邮箱租约，RAII `Lease` 保证异常/提前返回时释放；并发方阻塞等待或立即得到 `SessionBusy`；邮箱 DW 路由只送达当前租约持有者，从机制上杜绝交错写入导致的分片重组污染。所有拒绝/争用/接受均写入线程安全审计日志。

## 需求映射

| 任务要求 | 实现位置 | 验证 |
| --- | --- | --- |
| 数据对象长度边界校验 | `include/doe/types.hpp`、`src/types.cpp`、`include/doe/frame_parser.hpp`、`src/frame_parser.cpp` | `length_boundaries`、`stream_decoder` |
| Vendor/Protocol ID 白名单 | `include/doe/whitelist.hpp`、`src/whitelist.cpp` | `whitelist_policy`、`agent_blocks_*` |
| 分片重组与畸形分片拦截 | `FrameDecoder`、`include/doe/assembler.hpp` | `stream_decoder`、`sequenced_assembler`、`agent_rejects_malformed_responses` |
| 多方交错的会话原子性/隔离 | `include/doe/session.hpp`、`src/session.cpp` | `session_isolation_arbitration`、`blocking_lease_wait`、`concurrent_agent_parties_isolated`、`arbiter_route_stress` |
| 设备安全管理代理接入 | `include/doe/agent.hpp`、`src/agent.cpp` | `agent_happy_path_discovery`、`doe_agent_demo` |
| 配置空间邮箱接入面 | `include/doe/mailbox.hpp`（`ConfigSpaceIo`、`DoeMailbox`、`SimulatedDoeDevice`） | 全部代理/并发测试 |
| 审计与可观测 | `include/doe/audit.hpp`、`src/audit.cpp` | 审计计数断言 + 演示输出 |

## 线格式（与 Linux UAPI 一致）

DOE Extended Capability 基址后的寄存器：

| 偏移 | 寄存器 | 关键位 |
| --- | --- | --- |
| `0x00` | Extended Capability Header | Cap ID `0x002E`（DOE），Version 1 |
| `0x04` | DOE Capabilities | Interrupt Support / Message Number |
| `0x08` | DOE Control | `Abort` bit0、`Interrupt Enable` bit1、`GO` bit31 |
| `0x0C` | DOE Status | `Busy` bit0、`Interrupt` bit1(RW1C)、`Error` bit2、`Data Object Ready` bit31 |
| `0x10` | Write Data Mailbox | 逐 DW 写入对象 |
| `0x14` | Read Data Mailbox | 逐 DW 读取响应（读后推进） |

数据对象头（两个 DW，小端线序）：

- DW0 `Header 1`：`Vendor ID[15:0]`、`Data Object Type[23:16]`。
- DW1 `Header 2`：`Length[17:0]`（DW 数，含 2 个头部 DW；`0` 编码 `2^18`）。
- 其后为 Length−2 个载荷 DW。

Discovery（`0001:00`）请求第三 DW：`Index[7:0]`（+ `Discover Version[15:8]`）；响应条目第三 DW：`Vendor[15:0]`、`Protocol[23:16]`、`Next Index[31:24]`，`Next Index=0xFF` 结束枚举。库提供 `doe/discovery.hpp` 编解码与走查助手。

## 目录结构

```
include/doe/      公开头文件（types/whitelist/frame_parser/assembler/session/
                  audit/mailbox/discovery/agent/doe.hpp 伞头）
src/              静态库 doe 的实现
tests/test_doe.cpp 14 个测试套件、201 项检查（自研轻量断言，无外部依赖）
examples/security_agent_demo.cpp  代理端到端场景演示（含攻击与并发）
scripts/build_and_test.sh         本环境一键配置/构建/测试
docs/task-spec.md                 原始任务说明
CMakeLists.txt                    构建 doe 静态库 + doe_tests + doe_agent_demo
```

## 构建与测试

要求 CMake ≥ 3.16、支持 C++17 的编译器（Apple Clang / GCC / Clang 均可）、线程库。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/doe_agent_demo
```

在本任务容器中可直接使用封装脚本（自动处理 run-local 工具链与 Command Line Tools 的 `ar`）：

```bash
./scripts/build_and_test.sh
```

仅构建库并安装头文件：

```bash
cmake -S . -B build && cmake --build build --target doe
cmake --install build --prefix /path/to/install   # 安装 libdoe.a 与 include/doe
```

## 快速使用

### 1. 纯协议解析（嵌入既有固件/代理）

```cpp
#include "doe/doe.hpp"
using namespace doe;

// 增量喂入邮箱 DW（每个配置空间 DW 读/写回调一次）
FrameDecoder decoder(SecurityPolicy{}.limits);   // 或 PolicyLimits::embedded()
Status st;
for (uint32_t dw : mailbox_dw_stream) {
    if (!decoder.pushDword(dw, &st)) {
        // st.code == LengthTooSmall / LengthTooLarge / PayloadOverflow ...
        reject_and_audit(st);
        break;
    }
}
if (decoder.finished()) {
    const DoeDataObject& obj = decoder.object();
    Status policy = SecurityPolicy{}.inspectObject(obj, Direction::Response);
    if (!policy.ok()) { /* 白名单/长度拦截 */ }
}

// 整帧缓冲一次性解析也可：
auto obj = parseFrame(frame_bytes, PolicyLimits{});
auto frame = encodeFrame(ProtocolId{0x0001, 0x01}, spdm_payload); // 自动 DW 对齐
```

### 2. 接入设备安全管理代理

实现 `ConfigSpaceIo`（真实硬件映射到 DOE capability 寄存器窗口，例如 Linux
`/sys/bus/pci/devices/<bdf>/config` 的 32 位 `pread/pwrite`、VFIO 或安全代理寄存器窗），
然后由代理统一发起事务：

```cpp
class PciConfigDoeIo : public doe::ConfigSpaceIo {
public:
    PciConfigDoeIo(int config_fd, uint32_t doe_cap_offset)
        : fd_(config_fd), base_(doe_cap_offset) {}
    doe::Status readDword(uint32_t off, uint32_t& v) override {
        uint32_t tmp = 0;
        ssize_t n = ::pread(fd_, &tmp, sizeof(tmp), base_ + off);
        return n == 4 ? doe::Status::success()
                      : doe::Status::failure(doe::ErrorCode::IoError, "config read");
        // 注意：配置空间 DW 按小端语义，内核以 FIELD_PREP 直接操作 DW 值
    }
    doe::Status writeDword(uint32_t off, uint32_t v) override { /* pwrite */ }
private:
    int fd_; uint32_t base_;
};

doe::AgentConfig cfg;
cfg.policy.whitelist = doe::ProtocolWhitelist::secureDefaults();
cfg.policy.whitelist.allow(0x51A7, 0x10);   // 追加厂商链路安全协商协议
cfg.poll.lease_timeout_ms = 5000;

doe::DoeSecurityAgent agent(io, cfg);

auto protocols = agent.discover("sec-mgmt");          // DOE Discovery 走查
auto reply = agent.exchange("sec-mgmt",
                            doe::ProtocolId{0x0001, doe::spec::kTypeSpdm},
                            spdm_blob);                // 认证/安全协商
if (!reply) {
    // reply.code() 精确给出 VendorNotAllowed / ProtocolNotAllowed /
    // LengthTooLarge / TruncatedObject / MailboxError ...
    log(agent.auditLog().events());
}
```

多管理方并发调用同一个 `DoeSecurityAgent` 是安全的：内部 `SessionManager` 串行化邮箱租约，
每个调用使用独立会话与重组缓冲；审计日志线程安全。若集成方在中断/轮询上下文直接收 DW，
可使用 `SessionManager::routeReadDword()`，数据只会进入当前租约持有者的解码器。

## 测试与演示

- `doe_tests`（ctest `doe_unit_tests`）：线格式字节级断言、长度边界（含 0 编码最大值、截断、尾随、策略上限、超规格编码、非对齐填充）、流式/逐字节解码、白名单与策略、有序分片序列、租约仲裁与阻塞等待、Discovery 走查、代理 happy path/Discovery、请求侧与响应侧未授权拦截、四种畸形/故障响应（坏长度头、截断、Busy 卡死、设备 Error）、8×25 并发代理交换无串扰、4×40 路由压力。
- `doe_agent_demo`（ctest `doe_agent_demo`）：6 个场景 15 项断言全部通过，输出审计事件，包括 `0xBADF:0x09` 未授权协商被拦、截断分片被拒、6 方 72 次交错交换各自取回自己的对象。

## 设计说明

- **无第三方依赖**：仅 C++17 标准库（`mutex`/`condition_variable`/`thread`/`atomic`），静态库可直接嵌入固件/管理代理；错误以 `ErrorCode` + `Status` + `Result<T>` 显式传播，核心路径不依赖异常。
- **传输无关**：库不直接访问 PCI 配置空间，所有寄存器 I/O 经 `ConfigSpaceIo`；仓库附带 `SimulatedDoeDevice` 作为可脚本化、可故障注入的参考端点（实现 GO/BUSY/READY/ERROR 状态机与读邮箱弹出语义）。
- **纵深防御**：调用方策略门（请求）→ 会话独占 → 帧解析边界 → 响应策略门（响应）→ 审计；任一环节失败都会 best-effort 写 `ABORT` 并记录审计。
- **已知规范常量**：`0x0001:00/01/02` 分别为 Discovery/SPDM/CMA；`0x0001:03..05` 为 PCI-SIG 后续分配对象，白名单按部署策略显式授权。

## 许可

SPDX-License-Identifier: MIT
