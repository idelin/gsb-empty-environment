# SSCP (IEEE 1711.2 风格) 嵌入式加密库

零外部依赖的 C++17 静态库，面向电力 SCADA 主站与串行 RTU 在窄带串口/透明隧道上的
安全串行通信。仅使用 C++17 标准库，密码原语全部自包含，适合交叉编译到无文件系统、
无 OS 服务的嵌入式目标。

## 目录结构

- `include/sscp/sscp.h` — 公共 API：`Session` 状态机、`StreamDecoder`、配置与错误码
- `src/crypto/` — 自包含 SHA-256、HMAC-SHA-256、HKDF-SHA-256、AES-128、AES-128-GCM
- `src/frame.*` — 大端序 30 字节帧头解析、12 字节方向化 IV、AAD 构造
- `src/reassembly.*` — 多片重组、区间冲突检测、炸弹/超时防护
- `src/session.*` — 握手、双向密钥生命周期、KEY_UPDATE 双密钥窗口、全部安全策略
- `src/stream_decoder.*` — 字节流增量分帧与再同步
- `tests/test_sscp.cpp` — 113 项断言：官方向量、全状态机、边界攻击拦截

## 帧格式（大端序）

| 偏移 | 长度 | 字段 |
| --- | --- | --- |
| 0 | 2 | 同步字 `0x1711` |
| 2 | 1 | 协议版本（当前为 1） |
| 3 | 1 | 标志位：ENCRYPT(0x80)/AUTH_ONLY(0x40)/KEY_UPDATE(0x20)/FRAGMENT(0x10)，低 4 位保留必须为 0 |
| 4 | 2 | Session ID |
| 6 | 2 | Key ID |
| 8 | 4 | 32 位单调序号 |
| 12 | 2 | 载荷长度 |
| 14 | 16 | GCM 认证标签 |
| 30 | N | 载荷 |

GCM IV（12 字节）= Session ID(2) | Key ID(2) | 方向位(1) | 序号(4) | 0x000000。
方向位发起方为 `0x01`、响应方为 `0x02`，使两个方向的密钥流与标签互不兼容，
从根上阻止把对端帧反射回发送端的重放。AAD 为标签字段清零后的完整 30 字节帧头。

## 握手与密钥派生

1. 发起方发送明文 `CLIENT_HELLO`，携带 16 字节随机挑战 C。
2. 响应方回 `SERVER_HELLO`（挑战 S），用 `HKDF(PSK, C, "SSCP-HS")` 派生的
   一次性握手密钥做 GCM 保护。
3. 双方以 C||S 为 IKM、固定盐经 HKDF 分别派生方向隔离的 `C2S`/`S2C` 密钥。
4. 发起方回 `FINISHED`，内含覆盖 PSK||C||S 的 HMAC-SHA-256，完成双向认证。

## 密钥更新窗口

`KEY_UPDATE` 在当前密钥下认证并携带随机 nonce 与新 Key ID；双方用当前密钥经
HKDF 独立派生新方向密钥。接收方在窗口内同时保留新旧两个 RX 密钥槽，使在途帧
仍可验证；成功认证帧数超过 `rekey_window_frames` 后旧密钥被安全擦除。

## 强制安全策略（命中即拒绝并返回独立错误码）

- 保留位非零、同步字/版本错误、标志互斥冲突
- 32 位序号重放，以及满值 `0xFFFFFFFF`（序号永不回绕）
- ENCRYPT 被降级为 AUTH_ONLY（默认策略）
- 跨方向标签反射（IV 方向位不匹配导致 GCM 标签校验失败）
- 分片重叠字节内容冲突、声明总长超限（分片炸弹）、区间越界、重组超时
- 未知 Session/Key ID、AAD 或密文篡改导致的标签失配

## 构建与测试

CMake（不依赖静态归档器，测试直接编译全部源码）：

```sh
cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure
```

Make：

```sh
make && ./sscp_tests
```

库本身不分配传输缓冲，熵源（`IRng`）与时钟（`IClock`）可注入，便于在确定性
单元测试与无标准时钟的嵌入式环境中移植。
