# KNX Data Secure 帧防护库

面向嵌入式楼宇控制宿主的自包含 C++17 库。实现 KNX 扩展帧解析、APCI
`0x03F1` 安全报文编解码、AES-128-CCM / CBC-MAC、48 位 SeqNo 回放防护，
以及基于随机挑战的 `S-A_Sync_Req` / `S-A_Sync_Res` 失步恢复状态机。

全部实现仅依赖 C++17 标准库，不依赖 OpenSSL、mbedTLS 或测试框架。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接运行测试程序：

```sh
./build/knxsecure_tests
```

## 目录

- `include/knxsecure/aes128.hpp`、`src/aes128.cpp`：FIPS-197 AES-128 加解密。
- `include/knxsecure/ccm.hpp`、`src/ccm.cpp`：CBC-MAC、CTR、32 位截断 MAC 的 KNX CCM。
- `include/knxsecure/security.hpp`、`src/security.cpp`：SCF 位域与安全服务解析。
- `include/knxsecure/frame.hpp`、`src/frame.cpp`：TP1 扩展帧、`0x03F1` 安全 APDU。
- `include/knxsecure/key_store.hpp`、`src/key_store.cpp`：Tool / Group / Peer 密钥槽。
- `include/knxsecure/endpoint.hpp`、`src/endpoint.cpp`：收发、回放防护与同步状态机。
- `tests/tests.cpp`：单播、组播、同步恢复、跨组重放、SCF 篡改、截断填充等测试。

## 报文格式

TP1 扩展帧按以下字段解析/生成：

```text
control1 | source(2) | destination(2) | control2 | APDU... | XOR checksum
```

`control2` 为扩展帧控制字节：bit 7 是目的地址类型（1 = 组地址，0 = 个体
地址），bits 6..4 是 hop count，bits 3..0 是 extended frame format。APDU
从 TPCI 开始，TP1 帧长由输入缓冲区长度确定。

安全 APDU 固定使用 APCI `0x03F1`：

```text
TPCI | 0xF1 | SCF | SeqNo(6) | secure data... | MAC(4)
```

若宿主已经解析出 cEMI 的 `L_Data` 头，可直接构造 `ExtendedFrame` 并调用
`SecureEndpoint::receiveExtendedFrame()`；也可单独使用
`parseSecureApdu()` 校验 APDU 层字段。

### SCF

```text
bit 7   Tool Access
bit 6   reserved (0)
bit 5   reserved (0)
bit 4   Confidentiality（1 = 加密 ASDU；0 = 仅认证）
bit 3   System Broadcast
bit 2..0 Secure service
        0 = S-A_Data
        2 = S-A_Sync_Req
        3 = S-A_Sync_Res
```

认证对所有安全服务强制生效。保留位非 0、服务值未知、Tool Access 用于组播、
System Broadcast 未发送到组地址 0 等情况都会被拒绝。

### B0 / Ctr0

`NonceContext` 绑定源个体地址、目的组/个体地址、扩展帧控制字节、TPCI/APCI、
SCF 和 48 位 SeqNo：

```text
B0  = SeqNo(6) | Src(2) | Dst(2) | control2(1) |
      TPCI(1) | APCI-low(1) | payloadLen(1) | SCF(1) | 0x00
Ctr0 = SeqNo(6) | Src(2) | Dst(2) | control2(1) | 0x00(5)
```

`B0` 作为 CBC-MAC 的初值；`Ctr0` 是 CTR 的起始计数块，低 32 位为块计数器。
明文先做 CBC-MAC，得到的 128 位链值截断为 32 位，再用 `Ctr0` 的 AES 输出
异或后作为截断 MAC。认证加密时明文使用 CTR（从计数器 1 开始）加密；仅认证
时 ASDU 保持明文，但 MAC 校验不变。

由于目的地址、控制字节与 SeqNo 都在 B0 中，把同一帧的组地址改成另一个组
或修改 hop count / EFF 都会导致 MAC 校验失败。SCF 也在 B0 中，因此把
Tool Access、System Broadcast 或安全服务位翻转同样不能通过认证。

## 回放防护

接收状态以 `(source individual address, key slot)` 为键：

- 首个合法帧可接受任意 `SeqNo >= initialReceiveSequence`。
- 之后只接受严格递增的 48 位 `SeqNo`。
- 与最后已接受值相同返回 `ReplayDetected`。
- 更小的值返回 `SequenceRollback`；不会推进高水位。
- MAC 验证先于状态更新，伪造高序号不能污染接收状态。
- 发送序号按 key slot 独立维护，成功发送后才递增；超过 `2^48-1` 返回
  `SequenceExhausted`。

组密钥按精确组地址与 key slot 查找，密钥选择和 nonce 都绑定目的组地址，
因此 `A -> G1` 的合法帧不能作为 `A -> G2` 的重放帧通过校验。

## 同步状态机

`requestSync()` 生成 48 位随机挑战，并构造 `S-A_Sync_Req`。请求帧只携带
挑战，不会修改接收高水位。收到请求的一端：

1. 校验 SCF、MAC 与报文长度。
2. 记录 `(source, destination, destination type, key slot)` 对应的挑战。
3. 选择 `currentNextSendSeq = current + 1`，与挑战异或。
4. 返回 `S-A_Sync_Res`，载荷为
   `masked new SeqNo(6) | challenge echo(6)`。
5. 发送响应消耗当前发送序号，后续数据从 `current + 1` 开始。

发起同步的一端只在以下条件全部满足时更新接收状态：

- 存在对应 `(peer, destination, type, key slot)` 的未过期挑战；
- MAC 校验通过；
- 响应中回显的挑战与本地待处理挑战按常量时间比较一致；
- 解出的新 SeqNo 在 `1..2^48-1` 范围内。

成功后把该源的期望序号设置为响应中的新序号，并删除挑战，保证响应只能使用
一次。过期、伪造、旧挑战响应或重复挑战请求分别返回
`SyncChallengeExpired`、`AuthenticationFailed`、`SyncChallengeMismatch`、
`SyncRequestReplay` 等错误，均不会降低接收序号。

针对组播同步，发起端只记录 `(destination group, key slot)` 的挑战；第一个
携带正确挑战回显且 MAC 合法的组成员响应生效。这样既能支持多播失步恢复，
又不会因为伪造或重放同步包把某个源的接收高水位拉低。

## 使用示例

```cpp
#include "knxsecure/endpoint.hpp"

using namespace knxsecure;

Key peerKey{/* 16 bytes provisioned out of band */};

SecureEndpoint device({0x1102});                  // 本机个体地址
device.keys().addPeerKey(0x1101, 0, peerKey);     // 对端 + key slot
device.keys().addGroupKey(0x2101, 0, peerKey);    // 组地址 + key slot

SecureEndpoint::DataRequest request;
request.destination = 0x1102;
request.destinationType = DestinationType::Individual;
request.keySlot = 0;
request.scf.confidentiality = true;
request.plainApdu = {0x00, 0x81, 0x01};           // APCI + data

auto encoded = device.encodeData(request);
if (encoded.error != Error::Ok) {
    // 处理错误
}

SecureEndpoint receiver({0x1102});
auto decoded = receiver.receiveFrame(encoded.frame);
if (decoded.ok()) {
    // decoded.plaintext 已认证并解密
}
```

发送端需要为目标设备或目的组安装对应密钥；接收端按源地址与 key slot 维护
回放状态。Tool Access 单播使用目标设备的 Tool Key；组播使用目的组密钥。

## 安全边界

- 随机挑战默认来自 `std::random_device`；嵌入式产品可注入平台 TRNG
  （`SecureEndpoint::RandomFn`），并应保证挑战不可预测。
- 密钥管理（ETS keyring、组密钥分发、密钥槽映射）不在本库范围内，需由宿主
  安全存储并保证同一 `(address, slot)` 的密钥一致。
- 序号状态需要持久化时，宿主应将 `lastAcceptedSequence()` 与
  `nextSendSequence()` 纳入掉电保存；掉电丢失后应通过同步流程恢复，不能
  直接信任总线上收到的序号。
- 本库是单线程状态机；多个总线线程共享一个端点时需由宿主加锁。
- TP1 checksum 只用于帧完整性快速检查，不提供密码学认证；安全属性来自
  AES-128-CCM / CBC-MAC。
