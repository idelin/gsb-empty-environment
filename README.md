# PROFIsafe V2.6 C++17 核验库

`profisafe_v26` 是一个纯 C++17 标准库实现的 PROFIsafe V2.6 黑通道安全帧核验组件，覆盖 F-Parameter 参数块编码/校验、`F_Par_CRC`（CRC-16 `0x4EAB`）核算、CRC-24（`0x5D6DCB`）/CRC-32（`0xF4ACFB13`）、隐藏 24 位 MNR 与 `F_Par_CRC` 的 CRC2 绑定，以及 Toggle、FV、OA 确认和看门狗状态机。

库不依赖 PROFINET/PROFIBUS 协议栈或第三方库，可直接嵌入 F-Host/F-Device 通信层；网络收发仍由宿主黑通道完成，库只负责构造和核验安全 PDU。

## 目录

- `include/profisafe_v26/crc.hpp`：CRC-16/24/32、大端编解码和 CRC2 种子绑定。
- `include/profisafe_v26/parameters.hpp`：F-Parameter 结构、记录编解码、地址冲突注册表。
- `include/profisafe_v26/frame.hpp`：安全 PDU 结构、长度规则、Control/Status 位定义和帧编解码。
- `include/profisafe_v26/session.hpp`：F-Host/F-Device 角色状态机、MNR/Toggle 同步、FV 锁存、看门狗和 OA 恢复。
- `src/`：对应实现。
- `tests/test_profisafe.cpp`：无外部框架的自动化测试，共 10 组、283 项检查。
- `examples/basic_cycle.cpp`：合法双向周期交互示例。
- `scripts/build.sh`：配置、构建并运行 CTest。
- `build.sh`：根目录包装入口。

## 构建与测试

```bash
./build.sh
```

也可以手动执行：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/profisafe_v26_demo
```

测试可执行文件为 `build/profisafe_v26_tests`。在 macOS 最小工具链环境中，若 `/usr/bin/ar` 是指向缺失 Xcode 的 `xcode-select` shim，`CMakeLists.txt` 会自动改用 `/Library/Developer/CommandLineTools/usr/bin/ar`。

## 快速使用

```cpp
#include "profisafe_v26/session.hpp"

using namespace profisafe::v26;

FParameterBlock params;
params.f_sil = SilLevel::Sil3;
params.f_crc_length = CrcLength::Crc24;
params.f_source_add = 1001;
params.f_dest_add = 2002;
params.f_wd_time_ms = 150;
params.f_i_par_crc = 0x12345678;
params.f_par_crc = calculate_f_par_crc(params);

SafetyChannel host(params, Role::FHost, /*now_ms=*/0);
SafetyChannel device(params, Role::FDevice, 0);

std::vector<std::uint8_t> output_data{0x01, 0x02, 0x03};
std::vector<std::uint8_t> host_pdu = host.build_outgoing(output_data, 20);

AcceptResult device_result = device.accept_incoming(host_pdu, 20);

std::vector<std::uint8_t> input_data{0x10, 0x20, 0x30};
std::vector<std::uint8_t> device_pdu = device.build_outgoing(input_data, 20);
AcceptResult host_result = host.accept_incoming(device_pdu, 20);

Status watchdog = host.tick(200);       // 距上次有效帧 180 ms > F_WD_Time=150
// watchdog.code == ResultCode::WatchdogTimeout，此时 host.fv_activated()==true。
// 先接收一帧通过 Toggle/MNR/CRC2 核验的重同步 PDU，再执行显式 OA_C：
Status ack = host.operator_acknowledge(210);
```

`SafetyChannel` 构造时会校验参数字段、源/目标地址以及 `F_Par_CRC`；参数非法或 CRC 不匹配时抛出 `std::invalid_argument`。

## F-Parameter 记录

库使用与公开 PROFIsafe 参数记录顺序一致的紧凑大端编码：

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 1 | `F_Prm_Flag1`：`F_SIL`、`F_CRC_Length` 代码、`F_Check_iPar`、`F_CRC_Seed`、iPar 存在标志 |
| 1 | 1 | `F_Prm_Flag2`：`F_Par_Version`、`F_Block_ID` |
| 2 | 2 | `F_Source_Add`，大端，范围 1..65534 |
| 4 | 2 | `F_Dest_Add`，大端，范围 1..65534 |
| 6 | 2 | `F_WD_Time`，毫秒，范围 10..65535 |
| 8 | 4 | 可选 `F_iPar_CRC`；`F_Block_ID=1` 时存在 |
| 12 或 8 | 2 | `F_Par_CRC`，CRC-16/`0x4EAB`，大端 |

`F_CRC_Length` 参数代码按公开 GSD/设备手册映射：`0` 表示 3 字节 CRC24，`2` 表示 4 字节 CRC32；旧的 2 字节 CRC 代码会被本 V2.6 CRC2 核验路径拒绝。

`F_Par_CRC` 由 `crc16_f_par()` 按 MSB-first 非反射流程计算，初始寄存器为 0、无最终异或。`calculate_f_par_crc()` 对不含尾部 CRC 的参数前缀核算；`decode_parameter_block()` 会独立重算并比较。

## CRC2 与 MNR 绑定

安全 PDU 线格式为：

```text
F-I/O process data (1..123 octets)
Control Byte (F-Host -> F-Device) or Status Byte (F-Device -> F-Host)
CRC2 (3 octets CRC-24 or 4 octets CRC-32, big-endian)
```

CRC2 计算流程在 `calculate_crc2()` 中固定为：

1. CRC 寄存器初值绑定会话已核验的 16 位 `F_Par_CRC`；
2. 按 MSB-first 流程处理全部过程数据和 Control/Status 字节；
3. 将隐藏的 24 位 MNR 编码为 3 个大端字节继续进入同一 CRC；
4. 输出原始 CRC 余数并按大端写入尾部。

MNR 不出现在报文中；发送方和接收方依靠 Toggle 同步期望序号。单字节 `0x01` 的固定向量分别为 CRC-16 `0x4EAB`、CRC-24 `0x5D6DCB`、CRC-32 `0xF4ACFB13`，测试用这些向量锁定多项式接线。

## Control/Status 位

| 位 | F-Host Control Byte | F-Device Status Byte |
|---:|---|---|
| 7 | Loopcheck/保留 | 保留/Loopcheck |
| 6 | 保留 | `Cons_nr_R` |
| 5 | `Toggle_h` | `Toggle_d` |
| 4 | `Activate_FV` | `FV_activated` |
| 3 | `Use_TO2` | `WD_timeout` |
| 2 | `R_cons_nr` | `CE_CRC` |
| 1 | `OA_Req`/操作员确认服务 | `Device_Fault` / `ChF_Ack_Req`（OA_Req 语义） |
| 0 | `iPar_EN` | `iPar_OK` |

## 状态机语义

- 每个逻辑周期使用 `committed_mnr + 1` 作为递增候选 MNR，并要求 Toggle 等于当前同步值。
- 只有 Toggle、MNR 绑定的 CRC2 全部匹配时，才提交 MNR、翻转下一轮 Toggle 并更新看门狗时间。
- Toggle 重复/冻结返回 `ReplayToggleFrozen`；Toggle 正确但 CRC2 与递增 MNR 不符返回 `MnrDesync`；结构或 CRC 损坏返回相应错误。
- 看门狗在注入时钟超过 `F_WD_Time` 后返回 `WatchdogTimeout`。
- 所有通信/序列/超时故障都会立即置位 `fv_activated()` 与 `acknowledgement_required()`。
- 故障后收到合法重同步帧只恢复通信跟踪，不会自动清除 FV；必须调用 `operator_acknowledge()`（OA_C 显式确认）且已有近期合法帧，保护状态才清除。
- F-Host 的 OA_C 命令会在下一帧 Control Byte 的操作员确认服务位中发出；F-Device 收到该有效确认后清除本地锁存。

## 测试覆盖

- CRC-16/24/32 多项式向量、流式更新和种子/MNR 绑定差异。
- F-Parameter 合法编解码、字段往返、`F_Par_CRC` 篡改拦截、版本/地址/看门狗校验和地址注册表冲突。
- CRC-24 下 1/2/12/13 字节过程数据的连续合法 V2.6 周期，校验 Toggle 交替、MNR 递增和独立 CRC。
- CRC-32 下 123 字节长帧及 1 字节短帧。
- 隐藏 MNR 跃迁失步拦截且序号不推进。
- CRC-24/32 尾部或过程数据篡改、错误 `F_Par_CRC` 种子阻断。
- Toggle 位冻结/旧帧重放进入 FV，合法重同步后仍需 OA_C。
- 看门狗超时进入 FV，恢复帧与显式确认后清除。
- 双端 OA_C 线帧握手。
- PDU 最小/最大长度和 Control/Status 位解码。

测试同时在普通构建和 AddressSanitizer + UndefinedBehaviorSanitizer 构建下通过；当前默认 `./build.sh` 运行 283/283 项检查。
