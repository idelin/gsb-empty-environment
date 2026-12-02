# TSN PSFP 策略核验库

零外部依赖的 C++17 库，用于 TSN 转发面宿主的 IEEE 802.1Qci
Per-Stream Filtering and Policing 实时仲裁。公共接口位于
`include/tsn/psfp.hpp`，实现位于 `src/psfp.cpp`。

## 仲裁流水线

1. **流过滤表**：按 Stream Handle 与 Priority 匹配，二者均可为空以表示通配。
   精确 Stream Handle 优于通配 Handle；同等 Handle 精度下，精确 Priority
   优于通配 Priority。
2. **MaxSDU 检查**：帧长超过 `max_sdu` 时丢弃当前帧。若
   `stream_blocked_due_to_oversize_frame_enable` 为真，则将整个 Stream
   Handle 永久锁定，直到调用 `reset_stream()`。
3. **流门控**：定位门控条目的 `interval_ns` 时间片，检查 Open/Closed、
   `ipv` 与 `interval_octet_max`。门关或字节配额不足时，按对应保护开关
   永久关闭门控；`reset_gate()` 或 `reset_stream()` 可显式复位。
4. **双桶计量**：通过门控的帧进入 RFC 4115/MEF 10.3 计量器，产生
   Green/Yellow/Red 结论。红标帧默认丢弃；若
   `mark_all_frames_red_enable` 为真，则永久锁定整个 Stream Handle。

未命中流过滤表的帧按 fail-closed 策略丢弃。

## 时间与门控语义

- `arrival_time_ns`、`admin_base_time_ns`、`admin_cycle_time_ns` 与
  `admin_cycle_time_extension_ns` 均为无符号 64 位纳秒值。
- `AdminBaseTime` 是配置生效点：到达该时刻后，行政配置复制为
  `OperBaseTime`；在此之前继续使用旧的 Oper 配置。
- 建议管理面总是下发未来的 `AdminBaseTime`。若该时刻已经过去，实例会在
  下一次 `process()` 时立即采用它，并以该 BaseTime 对齐周期相位。
- 周期定位只使用无符号差值、除法和取模，不计算
  `BaseTime + k * CycleTime`，因此不会发生 64 位加法溢出。
- 时间比较采用模 2^64 的半区间规则，支持跨越 `UINT64_MAX` 的短时间推进。
- `admin_cycle_time_extension_ns` 属于当前 Oper 配置。存在更新的
  `AdminBaseTime` 时，如果最后一个完整旧周期会在扩展值以内提前结束，
  则将该旧周期延长到新 BaseTime，期间保持其最后一个 GCL 条目的门状态。
  新配置在生效后接管自己的扩展值，用于下一次切换。
- 门控列表各时间片之和必须精确等于 `admin_cycle_time_ns`。
- `interval_octet_max == 0` 表示该时间片不限制字节数。

## 计量器语义

- 令牌以字节计；速率参数为 bit/s。补充量使用 64x64 无符号乘法和
  128/64 除法精确换算，不依赖浮点或 `__int128`。
- CIR/CBS 对应 committed 桶，EIR/EBS 对应 excess 桶。
- `ColorMode::Blind` 忽略入站颜色；`ColorMode::Aware` 禁止提升入站颜色。
- `coupling_flag` 为真时，committed 桶满溢的令牌可流入 excess 桶。
- 时间戳回绕按无符号差值补充；明显倒退的时间戳不会触发超长补桶。

## API 示例

```cpp
#include "tsn/psfp.hpp"

tsn::psfp::Engine engine;

tsn::psfp::StreamFilterConfig filter;
filter.stream_handle = 0x100;
filter.priority = 5;                 // 二者省略时对应字段为通配
filter.max_sdu = 1500;
filter.stream_blocked_due_to_oversize_frame_enable = true;
filter.stream_gate_id = 1;
filter.flow_meter_id = 10;
engine.set_stream_filter(filter);

tsn::psfp::FrameMetadata frame;
frame.stream_handle = 0x100;
frame.priority = 5;
frame.frame_length_octets = 1200;
frame.arrival_time_ns = 1000000;

const tsn::psfp::Verdict verdict = engine.process(frame);
if (!verdict.forwarded) {
    // 记录 verdict.reason / verdict.lock_reason，并交由管理面复位。
}
```

`Engine` 不内置锁。宿主的转发面应串行化对同一实例的配置和 `process()`
调用；管理面与数据面并发时由宿主加锁或采用双缓冲配置切换。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

测试覆盖精确/通配优先级、超长帧永久锁流、Admin/Oper 配置切换、
跨周期时间片边界、切换前旧周期扩展窗、64 位时间戳回绕、门关/字节超额保护、
色盲/色敏双桶、CF 耦合、红标全流锁定及配置校验。
