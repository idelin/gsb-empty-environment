# PCIe 6.0 IDE TLP / IDE_KM 核验库

面向 TDX Connect、SEV-TIO 等机密计算平台的零外部依赖 C++17 库。库直接接收
PCIe TLP 与 IDE Prefix 的原始字节流，完成结构校验、AES-GCM 回调验签、密钥槽
状态机、Invocation Counter 防重放以及 Selective IDE 地址/RID 绑定检查。

## 构建

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和测试均使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`。公开头文件为
`include/pcie_ide/ide.h`，实现位于 `src/ide.cpp`，无第三方依赖。

## IDE Prefix 与 TLP 线格式

IDE Prefix 固定为 4 字节，按小端 DWORD 解释：

| 位域 | 字段 |
|---|---|
| `31:24` | 保留，必须全零 |
| `23` | `M`，存在 96 位 MAC |
| `22` | `K`，密钥槽 0/1 |
| `21` | `PR`，Posted Request 子流 |
| `20` | `NPR`，Non-Posted Request 子流 |
| `19` | `CPL`，Completion 子流 |
| `18` | `T`，可信执行环境来源 |
| `17` | `P`，存在 PCRC |
| `16` | 保留，必须为零 |
| `15:8` | Stream ID |
| `7:4` | Prefix Type，固定为 `0b1001` |
| `3:0` | Prefix Format，固定为 `0b0010`，因此首字节为 `0x92` |

`PR`、`NPR`、`CPL` 必须恰好置一位，并与 TLP 类型一致：MWr 为 `PR`，MRd 为
`NPR`，Completion 为 `CPL`。任何保留位非零、缺少 MAC 的 IDE Prefix、明文 TLP
进入 Secure 流、或 Prefix 中 Stream ID 与绑定流不一致，都会拒绝报文并锁存熔断。
当前核验器未实现 PCRC 校验，因此遇到 `P=1` 会以 `UnsupportedTlp` 拒绝，避免
把未核验的 PCRC 当作已认证字段。

解析器支持 3DW/4DW 内存请求，严格核对长度字段、Payload 长度、可选 TLP Digest
和尾部 12 字节 MAC。`ParsedTlp::aad` 指向 Prefix + TLP Header，
`ParsedTlp::ciphertext` 指向加密 Payload，MAC 始终为报文最后 12 字节。

## 密钥槽与 Invocation Counter

每个 `(StreamID, SubStream, KeySet, Direction)` 拥有独立的 64 位计数器。首个
计数器值由 `KeySlotConfig::initial_counter` 配置，之后只接受严格的下一个值。
由于原生 IDE Prefix 不携带完整 64 位计数器，正常 `verifyTlp` 使用接收端期望值
构造 IV；若平台可从带外元数据取得接收计数值，应使用
`verifyTlpAtCounter`，它会区分回退（`SequenceRollback`）和跳号
（`SequenceGap`）。同一子流最近 8 个 MAC 会进入重放窗口，重复报文直接报
`ReplayDetected`；更早的重放也会因 IV 不匹配而验签失败。

96 位 IV 布局为：

```text
bytes 0..1   = 0
byte  2      = Stream ID
byte  3      = (Direction << 7) | (SubStream << 4)
bytes 4..11  = 64 位 Invocation Counter，大端
```

密钥轮换通过 IDE_KM 事件驱动：

- `applyIdeKmEvent()` 可直接接收 `KeySetGo`/`KeySetStop` 协议事件。
- `keySetGo()` 打开新密钥槽及其计数器；旧槽保持可用，实现无缝过渡。
- `keySetStop()` 关闭旧槽；此后任何仍带旧 `K` 位的报文立即熔断。
- 活动密钥槽达到 `max_tlp_count` 后自动关闭；之后旧 `K` 位报文立即熔断。
- 未激活、已停止或已耗尽的密钥槽都不会被重新隐式启用。

## Selective IDE 地址绑定

`StreamConfig::associations` 配置地址区间与 Requester ID 区间，二者均为闭区间。
对于 Selective 流上的 MRd/MWr，解析器要求：

1. 请求起始地址和完整数据长度均落在同一关联区间内；
2. Requester ID 落在同一关联的 RID 区间内；
3. 关联缺失、地址越界或 RID 越界都会拒绝并熔断。

Link 流不强制地址关联，但仍执行 Prefix、密钥槽、计数器、MAC 和子流校验。

## AES-GCM 回调

库不持有 AES 密钥。调用方提供 `AesGcmOpenCallback`，库传入 Stream ID、方向、
子流、密钥槽、Key Set、IV、AAD、12 字节截断 Tag 和密文。回调必须在验签成功
后写入 Plaintext；若调用方不需要明文，可传入空输出缓冲，此时回调仍应完成验签。
`AesGcmSealCallback` 用于测试或设备侧封装，核验路径只调用 `open`。
Tag 比较应由调用方以常量时间完成。`IdeVerifier` 本身不做并发加锁，每个链路
实例应由单一审计线程持有。

## 熔断语义

`IdeVerifier` 在明文降级、Prefix 非法、MAC 失败、重放/回退、密钥槽违规、地址或
RID 越界等安全违规时锁存全局熔断。熔断后所有报文与配置操作返回
`FuseLatched`；原始原因可从 `fuseRecord()` 获取。安全策略一旦熔断，调用方应
重置链路和全部 IDE 密钥槽，而不是在库内清除状态。

## 测试

`tests/ide_tests.cpp` 使用确定性假 AEAD 回调覆盖：

- 合规 IDE 封装、解密输出与各方向/子流独立计数器；
- `K_SET_GO`/`K_SET_STOP` 无缝密钥槽轮换及旧槽报文熔断；
- 明文 TLP 降级注入、MAC 损坏、重放和计数器回退；
- Stream ID 混淆、Selective 地址越界、RID 越界；
- Prefix Type/保留位错误、子流分类错误、缺少 MAC 和截断报文。
