# IEC 60870-5-104 安全核验库

面向电力监控安全网关的离线 APDU 深度审计库。库无第三方依赖，仅使用 C++17 标准库；可直接静态链接到网关宿主进程。

## 能力范围

- 严格校验 APCI：起始字节 `0x68`、1 字节长度 `4..253`、缓冲区长度完全一致。
- 解析 I/S/U 帧；I 帧提取 15 位小端 `N(S)/N(R)`，S 帧校验固定 `01 00`，U 帧只允许单个 `STARTDT`/`STOPDT`/`TESTFR` 激活或确认位。
- 校验 ASDU：Type ID、VSQ（`SQ` 与 `N`）、COT（T、P/N、6 位原因值、Originator Address）、COA。
- 按固定对象布局消费 3 字节小端 IOA 和载荷；支持离散与顺序信息对象；拒绝截断、尾随数据、保留/未知 Type ID。
- 对 `CP56Time2a` 检查毫秒、分钟、小时、日、月、年及 IV/保留位。
- 按 `(ClientID, COA)` 隔离有状态仲裁；`STARTDT_CON` 前拒绝 I 帧。
- 校验 `N(S)` 模 32768 连续递增、`k` 发送窗口、`w` 接收确认窗口与累计 `N(R)`，阻断重放、乱序与超前确认。
- 对 `C_SC_NA_1`、`C_DC_NA_1`、`C_SC_TA_1`、`C_DC_TA_1` 强制 Select-Before-Operate：
  - 选择帧必须为 `COT=ACTIVATION(6)` 且命令字节 bit7 的 `S/E=1`；
  - 站端 I 帧 `COT=ACTCON(7)` 且 P/N 为正后，记录进入已确认状态；
  - 执行帧必须在 `sboTimeout` 内，且 Type/COA/IOA/QOC（低 7 位）与选择完全一致；
  - 执行成功即消费选择记录，直接执行、提前执行、参数篡改、超时与重放均被拒绝。

已支持的常见 Type ID 包括 `M_SP_NA_1`、`M_DP_NA_1`、`M_ST_NA_1`、`M_BO_NA_1`、`M_ME_NA_1`、`M_ME_NB_1`、`M_ME_NC_1`、`M_IT_NA_1`、`M_ME_ND_1`、`30..37` 的 CP56 时标监视类型，以及 `45..51`、`58..64` 的控制类型和 `70`、`100..107` 的系统类型。未列入白名单的 Type ID 一律拒绝。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试无需 GTest 或其他外部框架，覆盖合法 I/S/U 流转、双向确认、SBO 单点与双点遥控、15 位序号重放/跳跃、`k`/`w` 窗口越界、VSQ 越界截断、保留 Type ID、尾随字节、非法 CP56 时间、多控制位 U 帧与绕过选择直接执行等场景。

## 快速使用

```cpp
#include "iec104/iec104.hpp"

iec104::SessionArbiter session("client-42");

iec104::Error decodeError;
auto frame = iec104::decode(completeApdu, &decodeError);
if (!frame) {
    // decodeError.code / offset / message
}

auto result = session.process(*frame, iec104::Direction::MasterToStation);
if (!result) {
    // result.code / offset / message
}
```

`decode` 要求传入一个完整 APDU（`2 + length` 字节），不会自行猜测或吞掉后续字节。TCP 重组由宿主完成；可使用 `SessionArbiter::inspect(apdu, direction, now)` 一步完成解码与仲裁。

方向约定：

- `MasterToStation`：主站到变电站 RTU，用于下行遥控与主站 I 帧。
- `StationToMaster`：RTU 到主站，用于监视上送、S 帧与 `ACTCON`。

时间参数使用 `std::chrono::steady_clock::time_point`，可在单元测试中注入固定时间。每个 TCP 客户端应创建一个独立 `SessionArbiter`；引擎内部按 COA 维护链路状态。实例不提供内部锁，宿主需保证同一实例不被并发调用。

## 会话参数

```cpp
iec104::SessionConfig config;
config.k = 12;                                       // 最大未确认发送帧数
config.w = 8;                                        // 对端必须确认的接收窗口
config.sboTimeout = std::chrono::milliseconds(5000); // 选择-确认后执行时窗
iec104::SessionArbiter session("client-42", config);
```

`k`、`w` 必须位于 `1..32767`，负的 SBO 时窗会使构造函数抛出 `std::invalid_argument`。

## 安全边界

本库负责协议结构、序号窗口与遥控状态机校验，不提供报文加密、身份认证、密钥管理或 TCP 会话认证。生产部署仍需结合 TLS/专网隔离、设备白名单、审计日志与主备通道一致性判断。
