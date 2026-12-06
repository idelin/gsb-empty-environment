# FeliCa 双向认证状态机

纯 C++17、仅依赖标准库的可嵌入实现，包含：

- 读卡器安全模块 `felica::ReaderSecurityModule`
- 卡端仿真层 `felica::CardEmulator`
- 自实现 AES-128、AES-128-CBC、AES-128-CMAC 与截断 CMAC
- `Polling`、`Authentication1/2`、`ReadWithMAC`、`WriteWithMAC` 大端序编解码
- 单元测试与 CTest 构建配置

该实现使用 AES-128 会话加密配置，不依赖 Sony 专有 DES/认证实现。命令字和帧布局采用本项目定义的紧凑传输格式，认证不变量与 JIS X 6319-4 两步互认流程一致。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

目标输出：

- `felica_auth`：静态库
- `felica_tests`：自包含测试可执行文件

若本机 Apple 工具链的 `xcode-select` 未配置，可显式传入可用的 `ar`/`ranlib`：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 状态机

读卡器状态严格单向推进：

```text
IDLE -> AUTH1_SENT -> AUTHENTICATED
```

- `Authentication1` 只能在 `IDLE` 发起。
- 未收到并验证 `Authentication1Response` 前不能生成 `Authentication2`。
- 未收到并验证 `Authentication2Response` 前状态不会进入 `AUTHENTICATED`。
- `ReadWithMAC`/`WriteWithMAC` 仅能在 `AUTHENTICATED` 构造或处理。
- 超时、更换活动 `IDm`、连续认证/MAC/WCNT 错误达到阈值都会回到 `IDLE`。
- 回到 `IDLE` 时使用 `volatile` 写清零 `SK1`、`SK2`、挑战及中间状态。

卡端同样执行 `IDLE -> AUTH1_DONE -> AUTHENTICATED`，未完成 `Authentication2` 时拒绝安全读写。

## ServiceCode 策略

将 16 位 ServiceCode 的低 6 位划分为本实现的访问属性：

| 低 6 位 | 类别 | 读 | 普通写 | 扣减 |
|---|---|---:|---:|---:|
| `0x08`、`0x09` | `ReadWrite` | 是 | 是 | 否 |
| `0x0A`、`0x0B` | `ReadOnly` | 是 | 否 | 否 |
| `0x0C`-`0x0F` | `AuthenticatedWrite` | 否 | 是 | 否 |
| `0x12`-`0x15` | `Decrement` | 否 | 否 | 是 |
| 其他 | `Invalid` | 否 | 否 | 否 |

每次认证会规范化并保存本次 `ServiceCodeList`。读写时必须同时满足：

1. 完整 16 位 ServiceCode 出现在本次认证列表；
2. ServiceCode 已被卡片配置；
3. 操作类型与该属性的读/写/扣减权限一致。

## 密码学与密钥派生

协议中所有会话材料均以 `IDm(8) || ServiceCount(1) || ServiceCodeList(2*n)` 绑定。ServiceCodeList 在认证开始时排序去重并拒绝非法属性。

```text
SK1 = CMAC(K, 0x01 || IDm || Services || M1c || M2c)
SK2 = CMAC(K, 0x02 || IDm || Services || M1c || M2c || SK1)
```

认证证明与 CBC IV 均使用不同标签、方向和会话挑战，防止跨字段反射：

```text
M2r = CMAC(SK1, 0x21 || IDm || Services || "C2R" || M1c || M2c)
M3r = CMAC(SK1, 0x22 || IDm || Services || "C2R" || M1c || M2c || M2r)
M3c = CMAC(SK1, 0x23 || IDm || Services || "R2C" || M1c || M2c || M2r)
M4r = CMAC(SK2, 0x24 || IDm || Services || "C2R" || M1c || M2c || M2r || M3c)
```

`M2r`、`M3r` 与 `M3c` 经 CBC 加密传输，并分别使用不同的 IV 域标签；接收方解密后重新计算期望值并做常量时间比较。`M4r` 和所有 MAC 同样使用常量时间比较。

## 帧格式

所有多字节整数均为大端序，`WCNT` 为 24 位。

| 帧 | 命令 | 布局 |
|---|---:|---|
| `Polling` | `0x00` | `SystemCode(2), RequestCode(1), TimeSlot(1)` |
| `PollingResponse` | `0x01` | `IDm(8), PMm(8), RequestData(2)` |
| `Authentication1` | `0x10` | `IDm(8), NodeCount(1), ServiceCount(1), Nodes(2*n), Services(2*m), M1c(16), M2c(16)` |
| `Authentication1Response` | `0x11` | `M2rEnc(16), M3rEnc(16)` |
| `Authentication2` | `0x12` | `M3cEnc(16)` |
| `Authentication2Response` | `0x13` | `Status(1), M4r(16)` |
| `ReadWithMAC` | `0x14` | `IDm(8), ServiceCode(2), BlockCount(1), Blocks(2*n), WCNT(3), MAC(8)` |
| `ReadWithMACResponse` | `0x15` | `Status(1), IDm(8), ServiceCode(2), BlockCount(1), Blocks(2*n), WCNT(3), Data(16*n), MAC(8)` |
| `WriteWithMAC` | `0x16` | `IDm(8), ServiceCode(2), Block(2), WCNT(3), Data(16), MAC(8)` |
| `WriteWithMACResponse` | `0x17` | `Status(1), IDm(8), ServiceCode(2), Block(2), WCNT(3), MAC(8)` |

每个结构体提供 `encode()` 与静态 `decode()`；解码严格检查命令字、总长度、计数与 `WCNT <= 0xFFFFFF`。

## WCNT 防重放

- `WriteWithMAC` 请求 MAC 绑定 `IDm || ServiceCode || Block || WCNT || Data || "R2C"`。
- 卡片要求请求 `WCNT == current + 1`；等于或小于当前值判为重放，大于当前值加一判为跳跃。
- 成功写入后才会推进读卡器本地计数；失败响应不会推进。
- `0xFFFFFF` 可作为最后一个有效写入值；达到该值后进入永久耗尽锁止。
- 本地计数已经等于 `0xFFFFFF` 时，读卡器拒绝构造后续写请求。
- 响应 MAC 绑定状态、`IDm`、服务、块号、`WCNT` 及数据（读响应）。

## 使用示例

```cpp
#include "felica/felica.hpp"

felica::ReaderSecurityModule::Config reader_config;
reader_config.master_key = shared_key;
reader_config.failure_threshold = 3;
reader_config.timeout_ms = 5000;
felica::ReaderSecurityModule reader(reader_config);

felica::Authentication1 auth1;
auto status = reader.beginAuthentication(
    idm, {0x0001}, {0x0008, 0x000A}, now_ms, auth1);

// auth1.encode() 交给射频层；收到 Authentication1Response 后解码：
felica::Authentication1Response auth1_response;
status = reader.processAuthentication1Response(auth1_response, now_ms);

felica::Authentication2 auth2;
status = reader.buildAuthentication2(now_ms, auth2);

// 验证 Authentication2Response 后：
felica::ReadWithMAC read;
status = reader.buildReadWithMAC(0x0008, {0x0000}, now_ms, read);
```

状态机 API 不负责无线收发，也不保存射频重传状态；调用方应在同一逻辑会话内按顺序传入已解码帧和单调时钟。

## 测试覆盖

`felica_tests` 包含：

- AES-128 FIPS-197 向量、NIST CBC 向量、NIST CMAC 向量
- 大端序帧往返与畸形长度/错误命令字拒收
- 双向两步握手与加密认证后的读写
- 跨会话重放与跨方向密文反射拦截
- 未授权 ServiceCode、只读写、扣减服务普通写拒收
- 写 MAC 数据篡改、WCNT 重放、跳跃、最终值与耗尽锁止
- 连续认证错误、超时、活动 `IDm` 更换后的 `IDLE` 回退和密钥清零

## 安全边界

- 本实现提供协议状态与密码学校验，不提供射频层、存储持久化、密钥灌装或硬件侧信道防护。
- 读/写 MAC 提供完整性与防重放，`ReadWithMAC` 数据按该配置以明文传输；若需要数据保密，应在射频层增加独立数据加密。
- `std::random_device` 用于生成读卡器挑战。生产环境可替换为硬件 TRNG，但 `beginAuthentication` 的两个挑战必须每次会话唯一。
- 状态机实例非线程安全，应由单一射频会话串行调用。
