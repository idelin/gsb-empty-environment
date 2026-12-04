石化与流程工业现场总线网关在监测 WirelessHART（IEC 62591）2.4GHz TDMA 无线传感网络流量时，需要同时把守数据链路层（DLPDU）与网络层（NPDU）两道加密认证防线。由于全网共享 5 字节绝对时隙号（`ASN`）并划分 `Join Key`、`Network Key` 与 `Session Key` 三类密钥域，攻击者极易重放历史时隙抓包绕过指令去重、利用出厂或已知 `Join Key` 向已入网仪表注入伪造控制报文、篡改 NPDU `TTL` 与源路由表制造转发环路，或跨 `Network ID` 伪造广播帧触发产线误动。

为工业无线网关安全监测宿主构建一套可嵌入的零外部依赖 C++17 协议分析与防重放库，离线解码并校验 WirelessHART 原始 DLPDU 帧序列。链路层解析器按规范字节序拆解帧控制字节（`DLPDU Specifier`：区分 `Advertise`、`Keep-Alive`、`Disconnect`、`Data` 与 `Ack`）、5 字节大端 `ASN`、2 字节 `Network ID`、地址类型（2 字节 Nickname 或 8 字节 EUI-64 源/目的地址）、载荷及 4 字节 `MIC`；验真通过后继续解码内嵌 NPDU 头（`Control`、`TTL`、2 字节 `ASN LSB`、目的/源地址、可选源路由列表、安全子头中的密钥类型位与 4 字节网络层 `MIC`）。密码核验层基于宿主提供的 AES-128 块加密回调实现规范 AES-CCM*，分别按链路层与网络层结构拼接 13 字节 Nonce（严格区分 `Broadcast`/`Join`/`Session` 场景下的 `ASN`、地址前缀与标志位布局）与 AAD，并执行常量时间 MIC 比对与密文解密。有状态检测引擎为每个已注册节点维护单调 40 位 `ASN` 高水位、允许漂移滑动窗与入网状态：阻断 `ASN` 落于已见或超窗历史的帧重放、核对 NPDU `ASN LSB` 与外层 DLPDU `ASN` 低 16 位严格一致、在节点完成入网切换为 `Session Key` 后拦截任何继续使用 `Join Key` 的数据帧、拒绝 `TTL == 0` 或源路由含重复跳点的环路报文，并阻断 `Network ID` 越界注入。提交 C++17 源码、头文件、CMake 构建配置及单元测试，覆盖合规双层加密帧、MIC 篡改、`ASN` 重放与低位失配、已入网节点 `Join Key` 降级注入及源路由环路检出。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库只依赖 C++17 标准库，不链接任何密码或测试框架。`whart` 默认生成静态库，
也可通过 `-DBUILD_SHARED_LIBS=ON` 生成共享库。

## 目录

- `include/whart/types.hpp`：地址、密钥、状态码与字节序工具。
- `include/whart/ccm.hpp`：宿主 AES 回调、AES-CCM*、Nonce 构造。
- `include/whart/frames.hpp`：DLPDU/NPDU 解析与编码、AAD 构造、环路检测。
- `include/whart/analyzer.hpp`：注册节点、入网状态、ASN 滑动窗与双层验真。
- `src/`、`tests/`：实现与自包含单元测试（测试内含仅供验证的 AES-128 参考实现）。

## 线格式约定

### DLPDU Specifier（1 字节）

| 位 | 含义 |
| --- | --- |
| 7..6 | 优先级 0..3 |
| 5 | 源地址为 EUI-64（1）或 Nickname（0） |
| 4 | 目的地址为 EUI-64（1）或 Nickname（0） |
| 3 | 安全使能（存在安全控制字节与 4 字节 MIC） |
| 2..0 | 类型：0 Advertise、1 Keep-Alive、2 Disconnect、3 Data、4 Ack |

### DLPDU

```text
specifier(1) | ASN(5, BE) | NetworkID(2, BE) | dst(2/8) | src(2/8)
  [secured: keyType byte(1) | ciphertext(N) | MIC(4)]
  [plain  : payload(N)]
```

链路层安全控制字节的低 2 位为密钥类型：`0 Join`、`1 Network`、`2 Session`，
其余位保留。链路层 AAD 覆盖 `specifier || ASN || NetworkID || dst || src ||
securityControl`，载荷整体由 CCM* 加密，4 字节 MIC 位于帧尾。

### NPDU（仅 `Data` DLPDU 的链路层明文载荷）

```text
control(1) | TTL(1) | ASN-LSB(2, BE)
  [route present: hopCount(1) | hop(2) x hopCount]
  dst(2/8) | src(2/8)
  [secured: keyType byte(1) | ciphertext(N) | MIC(4)]
  [plain  : payload(N)]
```

`control` 位：0 安全使能、1 源路由存在、2 目的地址 EUI-64、3 源地址 EUI-64。
网络层 AAD 覆盖 `control || TTL || ASN-LSB || NetworkID || route || dst || src ||
securityControl`。NPDU 头保持明文，只有应用载荷加密。

## Nonce 与密钥域

13 字节 Nonce 统一布局如下：

```text
flags(1) | ASN(5, BE) | addressPrefix(7)
```

- `flags` 低 2 位：`0 Broadcast`、`1 Join`、`2 Session`；bit2 目的地址为 EUI-64，
  bit3 源地址为 EUI-64。
- `Broadcast` 前缀：`NetworkID(2) || 0xFFFF || 0x000000`，用于 Network Key 广播/控制面。
- `Join` 前缀：源 EUI-64 低 7 字节；短地址时为 `NetworkID(2) || nickname(2) || 0`。
- `Session` 前缀：双方均使用 EUI-64 时为源低 4 字节加目的低 3 字节；否则为
  源/目的各 3 字节地址标签加 1 字节保留位。这样 Nonce 同时绑定会话两端。

链路层与网络层分别独立构造 Nonce/AAD/MIC；任何一层 MIC 失败都不会进入另一层。

## 宿主 AES 回调

```cpp
using whart::Aes128Block =
    std::function<void(const whart::Key& key,
                       const std::array<std::uint8_t, 16>& input,
                       std::array<std::uint8_t, 16>& output)>;
```

主机只需提供 AES-128 单块加密；密钥随每次调用传入，因此 Join、Network、Session
三个密钥域共用同一个回调。CCM* 的 Nonce 固定 13 字节（L=2），WirelessHART MIC
固定 4 字节；实现也支持 RFC 3610 的 8 字节 MIC 向量用于互操作测试。

## 有状态检测策略

- 每个已注册节点独立维护 40 位 ASN 高水位与窗口内已见 ASN 集合。
- `ASN > highWater` 接受；`highWater - ASN > window` 返回 `AsnOutOfWindow`；
  窗口内已见 ASN 返回 `Replay`。只有全部验真成功后才推进高水位。
- `NPDU ASN LSB` 必须等于外层 DLPDU ASN 的低 16 位，否则 `AsnLsbMismatch`。
- 节点 `complete_join` 后，任何链路层或网络层仍声明 `Join` 的帧返回
  `JoinKeyDowngrade`；未入网节点声明 `Session` 返回 `JoinRequired`。
- `TTL == 0` 返回 `TtlExpired`；源路由重复跳点返回 `RoutingLoop`。
- 默认要求 `Data` 帧同时具备链路 MIC 与 NPDU 安全子头；缺失时分别返回
  `InsecureDlpdu` / `InsecureNpdu`（可通过 `GatewayConfig` 显式放宽）。
- `Network ID` 采用显式白名单；未注册的 Network ID（包括广播帧）在密钥处理前
  直接返回 `NetworkIdRejected`。未注册源地址返回 `UnknownNode`。

## 主要 API

```cpp
whart::GatewayAnalyzer analyzer(host_aes_callback, config);
analyzer.set_network_key(network_key);
analyzer.allow_network_id(0x1ABC);
analyzer.register_node({eui64, nickname, join_key, session_key, joined});
analyzer.complete_join(device_address, session_key);

whart::AnalysisResult result = analyzer.analyze(raw_dlpdu_bytes);
if (result.ok()) {
  // result.dlpdu / result.npdu 为验真后明文视图
  // result.application_payload 为最终解密的应用载荷
}
```

`encode_dlpdu` / `encode_npdu` 与解析器共用同一线格式，便于网关上联仿真、
测试向量生成与离线回放。

## 单元测试覆盖

- AES-128 FIPS-197 向量与 RFC 3610 AES-CCM 向量。
- CCM* 往返、MIC 篡改拒绝、Nonce 三域区分、常量时间比较。
- 合规双层加密 Data 帧解析与重复 ASN 重放。
- 链路层 MIC 篡改、网络层 MIC 篡改分别检出。
- ASN 高水位、窗口内漂移、超窗历史、NPDU 低位失配。
- 节点入网完成后 Join Key 链路层/网络层降级注入拦截。
- `TTL == 0`、源路由重复跳点、跨 Network ID 广播注入。
