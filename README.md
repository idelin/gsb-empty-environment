# ikev2_guard — 纯 C++17 IKEv2 边界核验库

面向企业 SD-WAN 边界网关 / VPN 集中器的数据面：在把外网 UDP 500/4500
载荷交给 IKEv2 守护进程之前，对原始 UDP 载荷做**有界、fail-closed** 的
协议核验。库本身无任何外部依赖（仅 C++17 标准库 + 内置 SHA-256/HMAC），
可直接以

```
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

编译，静态库目标 `ikev2_guard`，并附带 25 个单元测试、一个随机模糊测试
程序和一个十六进制 CLI 示例。

## 威胁与对应机制

- **畸形载荷链越界**：所有读取经边界检查的大端游标；校验 28 字节
  IKEv2 头、`Length` 与实际缓冲一致、每个载荷 `Length >= 4` 且不越界、
  Next-Payload 链恰好闭合于 `Length`、SA/Proposal/Transform 与 TS 子结构
  的 `Last Substruc` 标记和数量闭合。
- **IKE_SA_INIT 状态耗尽 DoS**：结构核验全程不分配 SA 状态；Cookie
  防护使用无状态 HMAC-SHA256 绑定（源 IP/端口 + Initiator SPI），
  并强制 IKE_SA_INIT 请求 Responder SPI 全零、Message ID 为 0、
  Initiator 标志置位。
- **密码套件降级**：解析 SA 内全部 Proposal/Transform 与 KE 组，拒绝
  DES/3DES/NULL 加密（ID 1/2/3/9/11）、MD5/SHA-1 完整性（ID 1/2）、
  MODP-768/1024/1536（DH ID 1/2/5）。策略可通过 `CryptoPolicy` 扩展。
- **Traffic Selector 越权扩大 / 路由劫持**：校验 IPv4/IPv6 起止地址与
  端口区间 `start <= end`，并要求整个区间完全包含在 `TrafficPolicy`
  的授权 CIDR 白名单某一条目内（白名单为空即 fail-closed）；
  `MessageIdReplayTracker` 按 IKE SA 双 SPI 维护高水位，拒绝旧 Message ID。
- **未知关键载荷**：未知载荷类型且 `Critical=1` 时按 RFC 7296 直接拒绝；
  未知非关键载荷跳过（与 RFC 的忽略语义一致）。

## 目录结构

```
include/ikev2_guard/ikev2_guard.hpp   公共 API（类型、策略、Gate、Cookie、重放）
src/                                  实现（parser / guard / ip / policy / cookie / sha256）
tests/test_ikev2_guard.cpp            单元测试（25 个用例，自带微型断言框架）
tests/packet_factory.hpp              合规/畸形 IKE 报文构造器（测试与模糊测试共用）
tests/fuzz_guard.cpp                  确定性随机模糊测试（ASan/UBSan 下验证内存安全）
examples/guard_cli.cpp                十六进制 UDP 载荷核验 CLI（嵌入用法示例）
CMakeLists.txt                        库 + 测试 + 模糊器 + CLI，严格警告选项
```

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/ikev2_guard_tests            # 直接查看全部用例输出
```

不使用 CMake 时，可直接用要求的标志编译库与 CLI：

```bash
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  examples/guard_cli.cpp src/errors.cpp src/ip.cpp src/sha256.cpp \
  src/cookie.cpp src/policy.cpp src/parser.cpp src/guard.cpp \
  -o guard_cli
```

模糊测试（可选）：

```bash
./build/ikev2_guard_fuzz 300000 1     # 参数：迭代次数、随机种子
```

## 快速用法

```cpp
#include "ikev2_guard/ikev2_guard.hpp"

using namespace ikev2guard;

GuardConfig config;                       // 默认：Cookie 防护开 + 加固算法 + 私网 CIDR
config.cookie_authority = CookieAuthority(kGatewaySecret32Bytes);

Ikev2Gate gate(config);                   // 未显式提供 replay_tracker 时内置高水位表

FlowEndpoint flow;
flow.source_ip = IpAddress::parse("203.0.113.7");
flow.source_port = 51234;
flow.destination_port = 4500;             // 500 = 明文 IKE；4500 = 带 Non-ESP Marker

GuardVerdict verdict =
    gate.inspectUdpPayload(udp_payload.data(), udp_payload.size(), flow);

if (!verdict.accepted()) {
    // verdict.code 为 ErrorCode，verdict.detail 为人类可读原因
    metrics_drop(errorCodeName(verdict.code));
}
```

Cookie 挑战侧（网关收到无 Cookie 的首个 IKE_SA_INIT 后）：

```cpp
auto cookie = config.cookie_authority.issue(flow, initiator_spi);
// 构造仅含 Notify(COOKIE=16390, data=cookie) 的 IKE_SA_INIT 响应；
// 客户端重试时把该 Notify 作为链首，Gate 即完成 HMAC 绑定校验。
```

自定义 CIDR 白名单与算法策略：

```cpp
GuardConfig config;
Cidr cidr;
Cidr::parse("10.20.0.0/16", cidr);
config.traffic.authorized_cidrs = {cidr};
config.crypto.forbidden_encryption.push_back(/* 额外拒绝的 Transform ID */ 4);
```

无状态便捷入口（不维护重放表）：

```cpp
GuardVerdict v = inspectUdpDatagram(data, len, flow, config, /*replay=*/nullptr);
```

CLI 示例接收十六进制 UDP 载荷：

```bash
./build/ikev2_guard_cli <hex-datagram> [500|4500]
# 输出 ACCEPT/REJECT 与错误码；拒绝时退出码为 2，输入错误为 1
```

## 端口与 Length 语义

- **UDP/500**：缓冲即 IKE 报文，IKE 头 `Length` 必须等于 UDP 载荷长度。
- **UDP/4500**：UDP 载荷前 4 字节必须是全零 Non-ESP Marker；库剥离
  Marker 后解析 28 字节 IKE 头，且 `Length` 必须等于 `UDP 载荷长度 - 4`。

## 校验流水线（`src/guard.cpp`）

1. Marker 处理（仅 4500）→ `parseIkeMessage` 结构解析：头字段、版本
   `0x20`、Length、交换类型白名单、载荷链边界/闭合、关键未知载荷、
   核心载荷去重、SA/Proposal/Transform 闭合、Notify/KE/Nonce/ID/TS 解析。
2. `CryptoPolicy` 扫描全部 Transform 与 KE 组 → 弱套件错误码。
3. 按交换类型执行不变量：
   - `IKE_SA_INIT(34)`：I 标志、Responder SPI=0、Message ID=0、
     SA/KE/Nonce 形态、Cookie 链首与 HMAC 绑定。
   - `IKE_AUTH(35)` / `CREATE_CHILD_SA(36)`：TSi/TSr 区间顺序与 CIDR
     授权、Message ID 高水位重放检查。
   - `INFORMATIONAL(37)`：仅结构与策略检查。

## 测试覆盖（`tests/test_ikev2_guard.cpp`，25 用例 / 131 断言）

- 合规 UDP/4500 + Marker + 有效 Cookie 的 IKE_SA_INIT；合规 UDP/500
  （关闭 Cookie 模式）；合规 CREATE_CHILD_SA / IKE_AUTH 与 TSi/TSr。
- 未知 `Critical=1` 载荷拒绝、未知非关键载荷放行。
- DES/3DES/NULL（含 DES_IV64/DES_IV32）、MD5/SHA-1、MODP-768/1024/1536
  （提案与 KE）拒绝，混合提案含弱套件同样拒绝。
- 缺失 Cookie、首位非 COOKIE Notify、Cookie 不在链首、随机/异源 IP/
  异 SPI/截断/篡改 Cookie 拒绝。
- TS 地址反转、端口反转、IPv6 反转、越出 CIDR 白名单（含跨边界区间与
  空白名单 fail-closed）拒绝。
- Message ID 重放跟踪器单元语义与 Gate 级序列（1→2→1 拒绝）。
- 头/Length/载荷链/Marker 各类畸形、SA 标记与数量闭合、Transform 属性
  两种编码与截断、重复核心载荷、SA_INIT 头不变量、SHA-256/HMAC 标准
  测试向量、IP/CIDR 解析。

## 集成说明

- 库是**纯核验组件**：不做 UDP/IP 解析（由数据面传入 UDP 载荷与
  `FlowEndpoint`），不做 IKE 密码学协商；可按 worker 嵌入，
  `Ikev2Gate` 建议每 worker 一个实例或对共享 `MessageIdReplayTracker`
  加同步。
- 真实 IKEv2 中 IKE_AUTH / CREATE_CHILD_SA 的 TSi/TSr 通常位于
  `Encrypted(46)` 载荷内；本库按“可见的 IKE 载荷链”核验，既可直接用于
  任务模型中的明文链，也可在守护进程解密后的缓冲上调用
  `inspectIkeMessage` 复用同一套 TS 策略与重放检查。
- Cookie 密钥应由网关密钥管理/每启动随机生成并在集群副本间共享；
  `CookieAuthority` 默认构造使用随机密钥（仅适合单进程演示）。
