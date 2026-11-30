# rack-sack: RFC 2018/6675 scoreboard + RFC 8985 RACK-TLP

可嵌入用户态 TCP 协议栈的零外部依赖 C++17 丢包检测组件。实现包括：

- 32 位回绕安全的序列号工具与 SACK 区间记分板。
- RFC 2018 SACK/D-SACK 选项解析（最多 4 个块）。
- RFC 6675 风格的乱序分段插入、相邻合并、部分删除与重传拆分。
- RFC 8985 RACK 采样、`RACK.xmit_ts`/`end_seq`/`rtt`/`min_rtt` 追踪。
- 基于 `RACK.rtt + RACK.reo_wnd` 与包阈值的丢包标记和精确定时器。
- TLP 单探测包、伪 TLP 恢复识别、SACK reneging 与 RTO 清空处理。

实现只使用 C++17 标准库，不依赖平台 API。公共头文件可单独嵌入；同时提供
`librack_sack.a` 目标和一个 `rack_sack::version()` 符号。

## 文件布局

```text
include/rack_sack/rack_sack.hpp      公共声明
include/rack_sack/rack_sack_impl.hpp inline 实现（由公共头自动包含）
src/rack_sack.cpp                    库版本符号
tests/rack_sack_tests.cpp            无第三方依赖的单元测试
CMakeLists.txt                       static library + CTest
```

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库和测试目标均使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 快速接入

```cpp
#include "rack_sack/rack_sack.hpp"

using namespace std::chrono_literals;
namespace rs = rack_sack;

rs::RackSack engine(initial_snd_una);

// 应用层发送数据后调用；timestamp 必须是同一时钟源下的精确发送时刻。
engine.on_send(seq, length, steady_clock::now());

// 收到 ACK；option 可以是完整 SACK option，也可以传入解析后的块数组。
const rs::AckResult result =
    engine.on_ack(ack, sack_option_bytes, sack_option_length,
                  steady_clock::now());

if (!result.valid) {
    // 非法/过旧 ACK，不改变状态。
}

for (const rs::Retransmission& item : result.lost) {
    // result.lost 已按 RACK 判定标记 LOST，并已进入内部重传队列。
    send_segment(item.seq, item.length);
    engine.on_retransmit(item.seq, item.length, steady_clock::now());
}

// 定时器回调：用 next_wakeup() 决定下一次唤醒。
const auto wake = engine.next_wakeup();
if (wake && steady_clock::now() >= *wake) {
    engine.detect_losses(steady_clock::now());
    if (const auto probe = engine.on_tlp_timer(steady_clock::now())) {
        send_segment(probe->seq, probe->length);  // 只发送这一个探测包
    }
    // 同时按 next_rto_timer() 处理 RTO。
}
```

`on_ack` 默认会自动调用 `detect_losses(now)`，并把结果放入
`AckResult::lost`。若不希望自动判定，将 `Config::detect_losses_on_ack`
设为 `false`，再显式调用 `detect_losses()`。

## 序列号与记分板

`rack_sack::seq` 中的比较、距离和区间函数采用标准 32 位序列号回绕算法，
假设窗口内两端距离小于 `2^31`。以下操作均支持跨 `0xFFFFFFFF -> 0`：

- `Scoreboard::insert(start, end)`：插入 `[start, end)`，自动合并重叠或相邻区间。
- `Scoreboard::remove(start, end)`：删除部分区间并将剩余部分拆成多段。
- `Scoreboard::advance(new_snd_una)`：推进累计 ACK，裁掉已确认字节。
- `Scoreboard::apply(option, update)`：应用最多 4 个 SACK 块；`Replace` 可检测
  SACK reneging，`Preserve` 保留未被新报文覆盖的旧 SACK 状态。

`parse_sack_option()` 接收包含 `kind=5` 与 length 的完整 option；
`parse_sack_blocks()` 接收 8 字节块数组形式的透明数据。长度、块数、
空区间及超过半个序列号空间的范围会被标记为 `malformed`。

D-SACK 按 RFC 2883 判定：首块起点早于 `SND.UNA`，或首块被第二块完全包含。
D-SACK 只作为重复数据/重排证据，不把 `SND.UNA` 以下的数据重新加入 SACK 集。

## RACK 状态

`RackState` 暴露：

- `has_sample`、`xmit_ts`、`end_seq`：最近一次可信交付对应的发送时刻与右边界。
- `rtt`：该样本对应的 RTT。
- `min_rtt`、`srtt`：最小 RTT 与平滑 RTT。
- `reo_wnd`：当前乱序时间窗口。

每个发送记录都保存 `first_xmit_ts`、`last_xmit_ts`、发送次数、重传标志、
SACK/LOST 状态和丢包轮次。部分重传会在原记录边界处拆分，绝不覆盖未重传
部分的精确时间戳。

只有以下样本可更新 RACK：

- 非重传分段被累计 ACK 或 SACK 确认；
- 重传分段被 D-SACK 明确证实。

普通重传后的 ACK 存在歧义，不采信为 RACK 时间样本。`RACK.rtt` 随最新
可信样本更新；`min_rtt` 与 SRTT 使用全部可信样本更新。

初始 `reo_wnd = min_rtt / 4`。每个观察到 D-SACK 的 RTT 轮次将窗口线性
扩大一档，并限制在一个 SRTT 以内：

```text
reo_wnd = min(SRTT, (dsack_rounds + 1) * min_RTT / 4)
```

这使用真实重排延迟扩张窗口，从而抑制轻度乱序下的误重传。

## 丢包与重排定时器

`detect_losses(now)` 对每个未确认、未 SACK 的分段检查：

```text
seg.last_xmit_ts < RACK.xmit_ts
&& now - seg.last_xmit_ts >= RACK.rtt + RACK.reo_wnd
```

同时支持包阈值：若候选分段之后已有至少 `Config::reorder_threshold`
个发送记录被 SACK，也可标记为 LOST。设为 `0` 可禁用包阈值，仅依赖时间。

新判定的分段会以 `TimeThreshold` 或 `PacketThreshold` 原因优先进入内部
重传队列。尚未到期的候选被跳过，`next_reorder_timer()` 返回其中最早的
精确唤醒时刻。

## TLP

`next_tlp_timer()` 使用：

```text
max(2 * SRTT, Config::tlp_min_timeout)
```

当只有一个未确认发送记录在途时，再叠加 `Config::wc_delack`（WCDelAckT）。
`on_tlp_timer(now)` 只在到期时选择一个最高序列号的未确认记录发送单个
探测包，并置为已重传。探测未恢复前不会重复发 TLP。

探测范围被累计 ACK/SACK 覆盖时，`AckResult::tlp_recovered` 为真；若随后
收到覆盖该范围的 D-SACK，则 `spurious_tlp_recovery` 为真，表示原始包
实际已到达，TLP 属伪恢复。若历史 LOST 范围被 D-SACK 证实，则
`spurious_loss_recovery` 为真。

## Reneging 与 RTO

- 新 ACK 报告的 SACK 集合缩小且旧区间仍高于 `SND.UNA` 时，`Replace`
  模式会清除消失的 SACK 标记，`AckResult::reneging` 为真，相关字节重新
  成为可重传候选。
- `on_rto(now)` 清空整个 SACK 记分板，将所有未累计确认记录（包括曾被
  SACK 的记录）标为 LOST 并以 `LossReason::Rto` 加入重传队列，同时撤销
  TLP 状态并重置 RACK 时间采样。
- 已交付/已重传范围的排队条目会被裁剪，避免超时后重复发送已由 ACK 或
  D-SACK 证明收到的数据。

## 测试覆盖

`tests/rack_sack_tests.cpp` 覆盖：

- `0xFFFFFFFF -> 0x00000000` 回绕下的插入、相邻合并、拆分和累计 ACK。
- 完整 SACK option 解析及两种 D-SACK 判定。
- D-SACK 扩张 `reo_wnd` 后抑制误重传，并与未扩张窗口场景对照。
- RACK 精确唤醒时刻及包阈值丢包。
- 尾包丢失触发单次 TLP、非歧义采样、D-SACK 证实及伪 TLP 恢复识别。
- SACK reneging 恢复和 RTO 清空 SACK/重排队列。
- 跨回绕的 RACK 发送记录及部分重传拆分时间戳。
