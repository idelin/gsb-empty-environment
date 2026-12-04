# TCP-AO C++17 认证库

面向网络协议栈宿主的可嵌入 TCP Authentication Option（TCP-AO，RFC 5925）库。仅使用 C++17 标准库，内置 RFC 5926 要求的 `HMAC-SHA-1-96`、`AES-128-CMAC-96` 以及 RFC 5926 counter-mode KDF，不依赖 OpenSSL、Botan 或其他第三方包。

## 已实现能力

- 解析原始 IPv4/IPv6 报文、TCP 首部和 TCP 选项；支持 IPv6 常见扩展头链的基本跳过。
- 严格识别 TCP-AO 选项：`Kind=29`、`Length>=16`、`KeyID`、`RNextKeyID` 和 12 字节 MAC。
- 检测长度截断、选项长度越界、重复 TCP-AO、EOL 后走私等畸形/混淆情况。
- 按 MKT 的 `include_other_options` 策略决定其余 TCP 选项是否进入摘要；忽略选项时跳过而非置零，并保留原始 Data Offset 与伪首部长度。
- 验签前将 TCP 校验和与 TCP-AO MAC 字段置零，MAC 输入顺序为：4 字节 SNE、IP 伪首部、规范化 TCP 首部/选项/载荷。
- 从双方 ISN 和四元组派生 `Send_SYN`、`Receive_SYN`、`Send_Other`、`Receive_Other` 四把流量密钥。
- 内置 SHA-1/HMAC-SHA1、AES-128、AES-CMAC、RFC 4615 AES-CMAC-PRF-128 和 RFC 5926 KDF。
- 使用 32 位 SNE 候选与已验证 MAC 判定跨 `2^32` 回绕的乱序段，并提供有界重放缓存和 SNE 回退窗口检查。
- 通过 `KeyID` 查找 MKT，通过 `RNextKeyID` 和多 MKT 注册表支持新旧密钥重叠期热轮换。
- 对无匹配 MKT、MAC 不符、截断、选项走私、伪造 RST/SYN、重放和 SNE 回退返回明确错误码。

## 目录结构

- `include/tcp_ao/tcp_ao.hpp`：统一公共头文件。
- `include/tcp_ao/crypto.hpp`：哈希、HMAC、AES-CMAC 与 KDF 接口。
- `include/tcp_ao/packet.hpp`：原始 IP/TCP 解析、MAC 消息构造和签名接口。
- `include/tcp_ao/address.hpp`：IP 地址、流四元组、ISN 与四方向密钥派生。
- `include/tcp_ao/mkt.hpp`：Master Key Tuple 与 MKT 注册表。
- `include/tcp_ao/sne.hpp`：SNE 状态机和重放缓存。
- `include/tcp_ao/session.hpp`：单流签名/验签会话引擎。
- `src/`：对应实现。
- `tests/test_tcp_ao.cpp`：无第三方测试框架的单元测试。
- `CMakeLists.txt`：静态库、测试和安装规则。

## 构建与测试

需要支持 C++17 的编译器和 CMake 3.16+。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

只构建库而不构建测试：

```sh
cmake -S . -B build -DTCP_AO_BUILD_TESTS=OFF
cmake --build build --parallel
```

安装头文件和静态库：

```sh
cmake --install build --prefix /path/to/install
```

## 嵌入用法

下面示例展示服务端验签会话；客户端需要使用交换后的本地/远端地址、端口和朝向对应的 ISN：

```cpp
#include "tcp_ao/tcp_ao.hpp"

using namespace tcp_ao;

FlowTuple flow{
    make_ipv4(0xac1b1c1dU), // local server
    make_ipv4(0x0a0b0c0dU), // remote client
    179,
    59863
};

IsnPair isns{0x11c14261U, 0xfbfbab5aU}; // local server ISN, remote client ISN
TcpAoSession session(TcpAoSessionConfig{flow, isns, true, 4096});

MasterKeyTuple mkt;
mkt.key_id = 61;
mkt.rnext_key_id = 84;
mkt.master_key = "testvector"; // 生产环境应使用安全密钥存储
mkt.algorithm = MacAlgorithm::HmacSha1_96;
mkt.include_other_options = true;
session.add_mkt(mkt);

std::vector<uint8_t> packet = receive_raw_ip_packet(); // 来自原始套接字/协议栈
const VerifyResult result = session.verify_incoming(packet);

if (!result.valid) {
    // result.error 区分 NoMatchingMkt、MacMismatch、ReplayDetected 等
    handle_tcp_ao_failure(result.error, result.detail);
}
```

发送方向可先构造包含 TCP-AO 选项和 12 字节零 MAC 的原始报文，然后调用：

```cpp
session.set_active_send_key(84);
session.sign_outgoing(packet); // 使用会话 SNE 状态和正确方向流量密钥写入 MAC
send_raw_ip_packet(packet);
```

密钥轮换时，双方预先注册旧/新 MKT。旧报文的 `RNextKeyID` 指向下一 `KeyID`；发送端可调用：

```cpp
session.rotate_active_send_key_to_rnext(old_key_id);
```

接收端在重叠窗口内接受注册表中的旧、新 MKT；看到新 `KeyID` 后即可完成平滑切换。

## 协议映射与验证

- KDF 输入严格为 `0x01 || "TCP-AO" || Context || Output_Length(16-bit big-endian)`；HMAC-SHA-1 输出 160 bit，AES-CMAC-PRF-128 输出 128 bit。
- IPv4 Context 长度为 20 字节：源地址、目的地址、源端口、目的端口、源 ISN、目的 ISN。
- IPv6 Context 长度为 44 字节，地址字段各 16 字节。
- 初始纯 SYN 的未知对端 ISN 使用 `0`；SYN-ACK 及其他段使用双方 ISN。
- 测试包含 RFC 9235 的 IPv4 HMAC-SHA-1-96 服务端 SYN-ACK 已知向量，完整复现 MAC `eeab0fe24c3010815116b3be`，并校验勘误后的 TCP 校验和 `0x86cb`。
- AES-CMAC 使用 NIST SP 800-38B/RFC 4493 已知向量；测试还覆盖 IPv6、选项忽略策略、跨 `2^32` 回绕乱序、热轮换、RST 伪造和各类畸形报文。

当前内置测试包含 10 个测试套件、138 项断言；Debug、Release、AddressSanitizer + UndefinedBehaviorSanitizer 构建均通过，`ctest` 结果为 `100% tests passed`。

## 边界说明

该库是协议认证核心，不包含 TCP 状态机、socket I/O、IP 分片重组、密钥管理或时间型密钥链。宿主应负责安全保存 Master Key、按部署策略配置 MKT、在完整 TCP 栈中处理重传与序列号、将验签结果接入连接状态，并根据自身威胁模型调整重放窗口和密钥轮换周期。
