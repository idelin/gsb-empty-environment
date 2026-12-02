# PFCP Verify

面向 UPF N4 控制面接入层的嵌入式 C++17 PFCP（3GPP TS 29.244）报文核验库。
库只依赖 C++17 标准库，不依赖第三方协议栈或 JSON 库；提供严格线格式解码、
递归 Grouped IE 边界检查、会话/关联安全状态机、CIDR 白名单和结构化诊断。

## 目录

- `include/pfcp_verify/pfcp_verify.hpp`：公共 API、常量、诊断和状态类型。
- `src/pfcp_verify.cpp`：头部/IE 解码、CIDR、规则提取和 `PfcpGuard` 状态机实现。
- `tests/test_pfcp.cpp`：无第三方测试框架的离线单元测试和报文构造器。
- `CMakeLists.txt`：构建静态库 `pfcp_verify` 与测试 `pfcp_tests`，注册 CTest。
- `Makefile`：不依赖 CMake 的独立构建入口。

## 构建与测试

使用题目要求的严格参数直接编译测试和库：

```sh
c++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -Iinclude tests/test_pfcp.cpp src/pfcp_verify.cpp \
    -o pfcp_tests
./pfcp_tests
```

使用 Make：

```sh
make test
```

使用 CMake/CTest：

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

CMake 与 Make 均为库和测试启用 `-Wall -Wextra -Wconversion -Werror`，
并通过 `CMAKE_CXX_STANDARD 17` / `-std=c++17` 指定语言标准。

在当前 macOS 环境中，如果 `/usr/bin/ar` 是触发 Xcode 选择器的垫片，
`Makefile` 与 `CMakeLists.txt` 会在检测到以下路径时自动选用 Command Line Tools 的归档器；
也可以显式覆盖工具链：

```sh
make test \
  CXX=/Library/Developer/CommandLineTools/usr/bin/clang++ \
  AR=/Library/Developer/CommandLineTools/usr/bin/ar
```

## 快速使用

```cpp
#include "pfcp_verify/pfcp_verify.hpp"

pfcp_verify::Policy policy;
policy.require_association = true;
policy.allowed_destination_interfaces = {
    pfcp_verify::kInterfaceAccess
};
policy.allowed_destination_cidrs = {"10.20.10.0/24"};
policy.denied_destination_cidrs = {"127.0.0.0/8"};

pfcp_verify::PfcpGuard guard(policy);
guard.set_tenant("10.1.0.1", "tenant-alpha");
guard.establish_association("10.1.0.1", /*recovery_time_stamp=*/1000);

const auto report = guard.inspect(pfcp_bytes);
if (!report.accepted) {
    std::cerr << report.to_text() << '\n';
    std::cerr << report.to_json() << '\n';
    // report.diagnostics 中包含错误码、偏移、IE 类型、深度、SEID 和 Node ID。
}
```

`PfcpGuard::inspect` 同时接受 `const std::vector<uint8_t>&`、
`(const uint8_t*, size_t)` 和 `ByteSpan`。只有全部结构、引用、授权和策略检查通过后，
关联/会话状态才会提交；被拒绝的报文不会覆盖已提交规则。

## 协议核验约定

### PFCP 头部

- 首字节高 3 位 `Version` 必须为 `1`（线值 `0x20`）。
- 首字节接下来 3 位 Spare 必须为 `0`；`MP` 为 `0x02`，`S` 为 `0x01`。
- `Message Length` 统计从该字段之后开始的全部字节；因此合法整包长度必须恰好为
  `4 + Message Length`。声明长度超过缓冲区、短包或存在尾部残余字节均拒绝。
- 节点级消息 `S=0`，固定 8 字节头：flags、Message Type、Length、24 位 Sequence、
  末尾 Spare。Heartbeat、Association Setup/Release、Version Report 等类型按节点类处理。
- 会话级消息 `S=1`，固定 16 字节头：flags、Message Type、Length、64 位 SEID、
  24 位 Sequence、优先级别/保留字节。`MP=1` 时高 4 位解释为 Message Priority。
- 节点类类型（当前实现覆盖 `1..12`）误置 `S=1`，或会话类类型（`50..57`）误置 `S=0`，
  均返回 `S_FLAG_MISMATCH`。未知消息类型按失败关闭处理。

### IE 与 Grouped IE

- 标准 IE 使用 2 字节 Type、2 字节 Length 和 Value；Type 最高位为 0。
- 厂商扩展 IE 的 Type 最高位为 `0x8000`，Length 覆盖后续 Enterprise ID 与 IE Value；
  库解析 2 字节 Enterprise ID，并保留原始厂商类型和值范围。
- `Create PDR(1)`、`PDI(2)`、`Create FAR(3)`、`Forwarding Parameters(4)`、
  `Update Forwarding Parameters(14)` 以及常见 Create/Update/Remove 容器按 Grouped IE
  递归解析。`Outer Header Creation(84)` 是携带外层头描述和地址的结构化叶子 IE，
  库会解析其 IPv4/IPv6 目的地址。
- 每个 IE 的 `4 + declared_length` 都不得超过当前父区域或报文区域；子 IE 声明长度
  突破父 Grouped IE 边界时返回 `IE_LENGTH_OUT_OF_BOUNDS`。
- 递归深度默认上限为 12，公共解析入口的绝对硬上限为 32；超过即返回
  `IE_DEPTH_EXCEEDED`，不会继续递归。

### 规则一致性

- 解析 `PDR ID(56)`、`FAR ID(108)`、`Destination Interface(25)`、
  `Outer Header Creation(84)`、`Node ID(60)`、`Recovery Time Stamp(96)`。
- 同一会话批次内重复 PDR ID 或 FAR ID 返回 `DUPLICATE_PDR_ID` /
  `DUPLICATE_FAR_ID`；Create 操作不得覆盖已存在 ID。
- Modification 中的 Update/Remove ID 必须已存在；同一批次内重复 ID 拒绝。
- PDR 中的 FAR ID 必须能在本批次 Create FAR 或已提交会话 FAR 表中找到，
  否则返回 `MISSING_FAR_REFERENCE`。

### 安全状态机

- 关联表维护 `(Node ID -> Recovery Time Stamp)`。Association Setup 的 Recovery
  Time Stamp 倒退返回 `RECOVERY_TIME_STAMP_ROLLBACK`，状态保持旧值。
- 会话表维护 `(SEID -> Node ID/租户 + PDR/FAR 规则)`。默认要求会话消息携带 Node ID
  或由可信传输/关联层提供 `peer_node_id`。
- 24 位 Sequence Number 按 Node ID 维护最近 128 个已接受序号和模 `2^24` 步进判断；
  覆盖 `0xFFFFFF -> 0x000000` 回绕，重复/倒退序号返回 `SEQUENCE_REPLAY` 或
  `SEQUENCE_REGRESSION`。
- 跨 Node ID 修改或删除同一 SEID 返回 `CROSS_TENANT_SEID_ACCESS`，且不提交任何变更。
- `Destination Interface` 必须位于 `Policy::allowed_destination_interfaces`。
- `Outer Header Creation` 的 IPv4/IPv6 目的地址先检查 `denied_destination_cidrs`，
  再检查 `allowed_destination_cidrs`；不在白名单或命中显式拒绝网段时返回
  `DESTINATION_NETWORK_DENIED`。

## 测试覆盖

`tests/test_pfcp.cpp` 中的离线用例覆盖：

- 正常 Association Setup、Session Establishment、Modification、Deletion 和规则合并。
- 节点/会话头部布局、Version/Spare、Message Length 溢出与尾部残余。
- 标准 IE、厂商 IE 和截断厂商 IE。
- `S=1` 节点消息与 `S=0` 会话消息错配。
- Grouped IE 子长度越界和超过递归深度硬限制。
- 同批次重复 PDR ID、重复 FAR ID、悬空 FAR 引用。
- 跨 SMF Node ID 修改/删除其他租户 SEID。
- Core/CP 接口、`10.0.0.5`、`10.30.30.7`、`192.168.1.10` 等非法外层重定向，
  以及白名单 `10.20.10.0/24` 正常放行。
- Sequence 跨 `0xFFFFFF` 回绕、立即重放和 Recovery Time Stamp 倒退。
- 结构化文本/JSON 诊断输出与空报文错误。

最近一次验证结果：严格告警编译零告警，126 项检查全部通过；
AddressSanitizer + UndefinedBehaviorSanitizer 下同样全部通过。

## 范围说明

该库是 N4 接入层的核验与策略决策组件，不实现 UDP 收发、PFCP 响应编码或完整 3GPP
IE 字典。它对任务重点列出的消息和 IE 做完整递归边界与语义核验；未知消息类型和
无法安全解释的关键编码默认拒绝，便于作为失败关闭的嵌入式门禁。
