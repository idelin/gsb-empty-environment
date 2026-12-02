# GRE 编解码与乱序重组滑窗库（C++17，零外部依赖）

面向 SD-WAN 隧道转发面的可嵌入库，实现 RFC 2784（GRE）与 RFC 2890
（Key / Sequence Number 扩展）的严格编解码，以及按租户 Key 隔离的
32 位模 `2^32` 序列号乱序重组滑窗。仅依赖 C++17 标准库，头文件即可集成。

## 目录结构

- `include/gre/codec.hpp`：GRE 报文编解码与一补码校验和。
- `include/gre/reorder.hpp`：按 Key 隔离的有界乱序重组滑窗（虚拟时钟）。
- `include/gre/tunnel.hpp`：整合“严格解析 + 按 Key 重组”的转发面入口。
- `tests/test_gre.cpp`：覆盖全部需求的自包含测试（无测试框架依赖）。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

也可直接编译集成：

```bash
g++ -std=c++17 -Iinclude your_app.cpp
```

## GRE 编解码（RFC 2784 / RFC 2890）

- 基础头固定 4 字节：`C/K/S + Version(16 bit)` 与 `Protocol Type`。
- 可选字段长度按标志位精确计算，总头长：
  `4 + 4*C + 4*K + 4*S`（C 块含 16 位校验和与 16 位 Reserved1）。
- 严格校验：
  - `Version` 低 3 位必须为 0，否则返回 `kBadVersion`。
  - 除 `C/K/S` 外的保留位与 `R` 位必须清零，否则 `kReservedBitsSet`。
  - C 标志存在时 `Reserved1` 必须为 0，且按标志位声明逐段核验长度，
    截断返回 `kTruncated`。
  - C 标志存在时对整包做 16 位一补码校验和核验（奇数字节补 0），
    失败返回 `kBadChecksum`；无 C 标志则不校验。
- 多字节字段统一按网络字节序（大端）读写。

## 乱序重组滑窗

- 每个 Key 独立维护状态，互不影响；序列号在模 `2^32` 环上运算，
  以 64 位前向距离处理回绕，内部以无符号 32 位绝对序号保持有序遍历。
- 连续报文立即按序交付；未来序号在有界窗口内缓存；重复（重放）报文丢弃。
- 强制滑动推进（均上报丢失计数 `lost` 与累计 `lost_packets`）：
  - **窗口溢出**：前向缺口超过 `max_window_size` 个缺失序号时，
    前沿跳到该报文，中间序号全部计为丢失。
  - **虚拟时钟超时**：调用方注入时间 tick，最旧缓存报文等待时长达到
    `timeout_ticks` 后，缺口被强制推进并交付其后连续报文；
    `poll(tick)` 可在无新报文时驱动超时。
- 模 `2^32` 环的固有歧义采用半环约定：前向距离大于 `2^31` 视为
  回绕到前沿之后的过期重放，按 `kDuplicate` 丢弃。

## 快速示例

```cpp
#include "gre/tunnel.hpp"

gre::TunnelConfig cfg;
cfg.reorder.max_window_size = 64;
cfg.reorder.timeout_ticks = 1000;
gre::TunnelEngine engine(cfg);

gre::GreHeader h;
h.checksum_present = true;   // C
h.key_present = true;        // K
h.sequence_present = true;   // S
h.protocol_type = 0x0800;
h.key = tenant_key;
h.sequence = seq;
auto packet = gre::encode(h, payload);

auto result = engine.ingress(packet, now_tick /* 虚拟时钟 */);
if (!result.accepted) {
    // result.parse_error 给出严格解析失败原因
}
for (const auto& event : result.reorder.delivered) {
    // 严格按序、按 Key 交付
}
```
