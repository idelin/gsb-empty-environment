# SRDO Guard（C++17）

面向安全 PLC 通信宿主的 CANopen Safety / EN 50325-5 SRDO 入站帧核验库。库只依赖 C++17 标准库，不依赖 CAN 驱动、操作系统线程或第三方测试框架。

## 核验范围

- 多通道 `ChannelConfig`：方向、`channel_number`、`0x1301..0x1340` 通信参数索引、`0x1381..0x13C0` 映射索引、SCT/SRVT、传输类型、奇偶 COB-ID、期望 DLC 与映射项。
- COB-ID 规则：`COB-ID1` 为奇数且位于 `0x101..0x17F`，`COB-ID2 = COB-ID1 + 1`，因此偶帧最大为 `0x180`。
- 帧状态机：只接受 `COB-ID1` 作为主帧；禁止孤立 `COB-ID2`；DLC 必须等于配置且不超过 8。
- 反相校验：第二帧每个字节满足 `primary_byte ^ secondary_byte == 0xFF`。
- 时间窗：帧时间戳为微秒，配置阈值为毫秒；SRVT 内到达且边界值按 `<=` 处理。
- 周期监控：相邻 SRDO 周期起点间隔和连续验证完成间隔均检查 SCT；时间戳倒退或减法异常进入 `TimestampRegression` 安全态。
- 故障锁存：反相、DLC、SRVT、孤立偶帧、重复主帧、SCT、时间戳或签名错误都会把通道置为 `SafeFault`，不产生 `PairOutput`；需宿主显式 `resetChannel()` 后恢复。
- 配置签名：`crc16CcittFalse()` 使用多项式 `0x1021`、初始值 `0xFFFF`、不反射、不异或输出；`"123456789"` 的标准校验值为 `0x29B1`。
- `0x13FE` 配置有效标志必须为 `0xA5`；`0x13FF` 每个通道对应一个 CRC。默认按 CANopen 对象字典小端字节序编码通信/映射参数，也可选择大端。签名不匹配的通道不会激活，帧流只会得到拒绝报告。

## 目录

- `include/srdo_guard/srdo_validator.hpp`：公共类型与 `SrdoGuard` API。
- `src/srdo_validator.cpp`：CRC、规范序列化、配置校验和状态机实现。
- `tests/test_srdo_validator.cpp`：零依赖断言测试集。
- `CMakeLists.txt`：静态库与 CTest 测试目标。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接编译测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -Iinclude src/srdo_validator.cpp tests/test_srdo_validator.cpp \
  -o srdo_tests && ./srdo_tests
```

在 macOS 的 Command Line Tools 归档垫片异常时，可显式指定：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 快速用法

```cpp
#include "srdo_guard/srdo_validator.hpp"

using namespace srdo_guard;

ChannelConfig config = makeStandardChannel(
    1, Direction::Receive, 4,
    makeByteMapping(0x2001, 1, 4),
    /*sct_ms=*/100, /*srvt_ms=*/10);

SrdoGuard guard({config});

SignatureBlock signatures;
signatures.signatures_13ff = {calculateChannelSignature(config)};
auto activation = guard.activateAll(signatures);
if (!activation.allActivated()) {
  // 进入宿主安全响应，禁止该通道输出。
}

Frame primary{};
primary.cob_id = config.cob_id1;
primary.timestamp_us = 0;
primary.dlc = 4;
primary.data = {0x01, 0x02, 0x03, 0x04};

Frame secondary{};
secondary.cob_id = config.cob_id2;
secondary.timestamp_us = 1000;
secondary.dlc = 4;
secondary.data = {0xFE, 0xFD, 0xFC, 0xFB};

auto first = guard.processFrame(primary);
auto result = guard.processFrame(secondary);
if (result.kind == FrameKind::PairVerified && result.output) {
  // 使用 result->output->primary_data 作为已核验安全数据。
} else {
  // result.fault 给出 SafeState 原因；通道已锁存。
}

guard.checkTimeouts(/*now_us=*/5000);
```

## CRC 输入格式

`encodeChannelConfiguration()` 生成确定性的签名镜像，包含：

- `SRDO` 魔数与编码版本；
- 通道号、通信对象索引；
- CiA 304 子索引 0..6：方向、SCT（U16）、SRVT（U8）、传输类型、`COB-ID1`（U32）、`COB-ID2`（U32）；
- 库要求的期望 DLC；
- 映射对象索引、映射项数量，以及每个映射项的子索引和 32 位映射字
  `object_index << 16 | subindex << 8 | bit_length`。

默认 `ByteOrder::LittleEndian` 与 CANopen OD 多字节编码一致；`ByteOrder::BigEndian` 供显式网络字节序工具链使用。`calculateTableSignature()` 可对整张配置表连续计算 CRC。

## 测试覆盖

- CRC-16/CCITT-FALSE 标准向量与签名随配置变化；
- 正常双帧配对、SRVT/SCT 等号边界和多通道路由；
- 单比特反相篡改、DLC/字节数不符；
- SRVT 迟到帧与无第二帧的轮询超时；
- 孤立 `COB-ID2` 攻击；
- 配对完成前重复 `COB-ID1`；
- SCT 超期、轮询周期超时和 64 位时间戳倒退；
- `0x13FE` 魔术字错误、`0x13FF` CRC 失配、签名块缺失和配置篡改；
- 非法 COB 段、DLC、SRVT、映射长度和重复配置表；
- 故障锁存后显式复位恢复。

库的状态机不是线程安全的；宿主应在同一个接收线程或加锁后调用 `processFrame()` 与 `checkTimeouts()`。
