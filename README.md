# ibrc — 可嵌入的 InfiniBand / RoCEv2 RC QP 协议库

`ibrc` 是一个零外部依赖、header-only 的 C++17 库，实现了 Reliable
Connection（RC）队列对的核心传输语义：24 位 PSN 环序、BTH/AETH/RETH 原始
包头编解码、Send/Write/Read/Atomic 多包切分与重组、完整 QP 状态机、累积
ACK、NAK-PSN-Seq-Error Go-Back-N、NAK-RNR 指数退避、重复包幂等响应缓存
以及多 RDMA Read 流水线。所有状态都在进程内完成，不依赖真实网卡或 verbs
运行时，适合嵌入软 RDMA（RXE）实现、硬件模型、协议一致性测试或网络仿真器。

## 特性

- 24 位 PSN：`0..0xFFFFFF`，使用有符号环差 `[-2^23, 2^23-1]` 判定
  Expected / Future / Duplicate，跨 `0xFFFFFF -> 0` 回绕安全。
- 原始包头：12 字节 BTH、4 字节 AETH（8 位 syndrome + 24 位 MSN）、
  16 字节 RETH，以及 16 字节 AtomicETH；全部按网络字节序编解码。
- 数据面：Send、RDMA Write、RDMA Read（Request 与多包 Response）、
  Atomic Fetch&Add / Compare&Swap；支持 FIRST/MIDDLE/LAST/ONLY 以及
  Immediate 变体。
- QP 状态机：`RESET -> INIT -> RTR -> RTS`，任意协议错误或重试超限进入
  `ERR`；`reset()` 可回到 `RESET`。
- 发送端：累积 ACK、部分 WQE 确认、窗口限制、WQE 起始 PSN Go-Back-N、
  本地超时重传、RNR 单 PSN 定时恢复。
- 接收端：无接收 WQE 或无 Read 响应资源时发送 RNR NAK；按到达顺序为并发
  Read 请求分配连续响应 PSN 区间；重复 Send/Write 只回 ACK，重复
  Read 重放原响应，重复 Atomic 重放原结果且不二次执行。
- 严格编译：库与测试均以
  `-std=c++17 -Wall -Wextra -Wconversion -Werror` 构建为零告警。

## 目录结构

```text
include/ibrc.hpp              # 单头文件入口
include/ibrc/psn.hpp          # 24 位 PSN 环序算术
include/ibrc/bytes.hpp        # 大端读写
include/ibrc/headers.hpp      # BTH/AETH/RETH、opcode 分类
include/ibrc/packet.hpp       # Packet、序列化、切分、重组状态机
include/ibrc/memory.hpp       # 扁平远程内存与 64 位原子操作模型
include/ibrc/qp.hpp           # RcQp 收发状态机
tests/                        # 无外部依赖的单元测试
examples/rc_pingpong.cpp      # 最小双 QP 收发示例
```

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以只编译库头文件和自己的程序：

```sh
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -Iinclude your_program.cpp -o your_program
```

CMake 提供 `ibrc::ibrc` INTERFACE target，并安装
`ibrcConfig.cmake` / `ibrcTargets.cmake`，可通过 `find_package(ibrc)` 使用。

## 快速上手

```cpp
#include <ibrc/ibrc.hpp>

ibrc::QpConfig a_cfg;
a_cfg.local_qp = 1;
a_cfg.remote_qp = 2;
a_cfg.mtu = 256;
a_cfg.initial_send_psn = 0xFFFFFF;
a_cfg.initial_expected_psn = 0xFFFFFF;

ibrc::QpConfig b_cfg = a_cfg;
b_cfg.local_qp = 2;
b_cfg.remote_qp = 1;

ibrc::RcQp initiator(a_cfg);
ibrc::RcQp responder(b_cfg);

initiator.init(); initiator.rtr(); initiator.rts();
responder.init(); responder.rtr(); responder.rts();

responder.post_recv(/*wr_id=*/1, /*capacity=*/4096);
initiator.post_send(
    ibrc::WorkRequest::make_send(/*wr_id=*/2, {/* bytes */}));

std::uint64_t now_us = 0;
for (int round = 0; round < 32; ++round) {
    for (const auto& packet : initiator.poll(now_us)) {
        responder.receive(packet, now_us);
    }
    for (const auto& packet : responder.poll(now_us)) {
        initiator.receive(packet, now_us);
    }
}

for (const auto& cqe : initiator.take_send_completions()) { /* ... */ }
for (const auto& cqe : responder.take_recv_completions()) { /* ... */ }
```

`poll(now_us)` 返回当前应发出的包并清空内部出队列；`receive(packet, now_us)`
只更新状态并排队控制响应，下一次 `poll` 才会真正发出。`now_us` 使用任意
单调微秒时钟，RNR 退避与本地重传超时都以它为准。

## 关键语义

### PSN 环序

```cpp
ibrc::psn_add(0xFFFFFF, 1)          // == 0
ibrc::psn_delta(0, 0xFFFFFF)        // == +1
ibrc::psn_delta(0xFFFFFF, 0)        // == -1
ibrc::psn_classify(psn, expected)   // Duplicate / Expected / Future
```

距离恰为 `2^23` 时由于环上两边等距而不可判定，库将其映射为 `-2^23`
（视为历史包）。只有严格小于半空间的距离才是合法比较。

### ACK、NAK 与重试计数器

- ACK 的 BTH.PSN 是“已正确接收到的最后一个 PSN”，因此天然是累积确认。
- 当消息包数大于发送窗口时，发送端会按窗口长度周期性设置 BTH.AckReq，
  避免窗口小于消息长度时只等 LAST 包 ACK 造成停顿；完成消息仍总会回 ACK。
- `NAK-PSN-Seq-Error` 的 BTH.PSN 是接收端当前期望 PSN；发送端收到后回退到
  首个未完全确认 WQE 的起始 PSN，重新发送整个窗口，并递增 `retry_count`。
  接收端对同一个 expected PSN 只发送一次 Seq-Error NAK，避免乱序突发包造成
  重传风暴；收到期望包后解除抑制。
- 本地重传超时走同一 Go-Back-N 路径，也递增 `retry_count`。
- `NAK-RNR` 的 AETH 5 位 timer index 编码 `0.01ms * 2^index`，库将其限制在
  文档范围 `10us .. 655360us`（index 16 封顶）。发送端只暂停并重传 NAK 指定
  的 PSN，递增独立的 `rnr_retry_count`，不触碰 `retry_count`。
- `retry_limit == 7` 与 `rnr_retry_limit == 7` 均表示无限重试；其他值表示
  允许的最大次数，超限进入 `QpState::Error`，错误码分别为
  `RetryExceeded` / `RnrRetryExceeded`。
- 两个计数器在 `reset()` 时清零，之后累计；它们彼此独立，便于观测和断点
  测试。若需要每 WQE 独立的预算，可在应用层读取计数器并自行复位 QP。

### 重复包幂等性

接收端维护最近完成消息的 PSN 区间缓存（`duplicate_cache_messages`）：

- 重复 Send/Write：按当前累积确认点回 ACK，不再次投递到接收 WQE。
- 重复 RDMA Read Request：重放原始 `READ_RESPONSE_*` 包，PSN 与载荷完全不变。
- 重复 Atomic：重放原始 `ATOMIC_ACKNOWLEDGE` 结果，不再次修改远程内存。

缓存按消息起始 PSN 和包数记录，因此重复消息内部的任意 PSN 都能命中。

### 多包 RDMA Read 流水线

响应端按 Read Request 到达顺序为每个请求分配一段连续 PSN：

```text
Read #1 (base=0, 3 packets) -> response PSN 0,1,2
Read #2 (base=3, 2 packets) -> response PSN 3,4
Read #3 (base=5, 5 packets) -> response PSN 5..9
```

请求可以同时在途，响应仍保持每个请求内部连续且整体按请求顺序递增。若
`max_read_jobs` 已满，新 Read Request 收到 RNR NAK，发送端退避后重试。

## 远程内存与原子操作

`MemoryRegion` 是扁平字节数组模型，支持：

- `read` / `write` 任意字节范围；
- 8 字节自然对齐的 `load_u64` / `store_u64`（网络字节序）；
- `fetch_add` / `compare_swap`，返回值是操作前的 64 位值。

Write/Read/Atomic 的 RETH `rkey` 会在非零时与内存区域 rkey 校验，不匹配返回
`NAK-Remote-Access-Error`。

## 测试覆盖

`tests/` 覆盖：

- PSN 跨 `0xFFFFFF -> 0` 回绕、半空间分类、窗口判断；
- BTH/AETH/RETH 字节布局与 round-trip，非法包拒绝；
- FIRST/MIDDLE/LAST/ONLY 切分、Immediate、重组与长度错误；
- QP 合法/非法状态迁移、零长度消息、部分 WQE 累积 ACK；
- 丢包乱序触发 NAK + Go-Back-N，并验证从 WQE 起始 PSN 重传；
- 本地超时有限重试与 `RetryExceeded`；RNR 定时、单 PSN 重传、
  timer index 增长/封顶、`rnr_retry_limit=7` 无限重试与有限超限；
- 重复 Send/多包内部 PSN、重复 Read 重放、重复 Atomic 不二次执行；
- 3 路并发 Read 流水线的连续 PSN 区间，以及 Read 资源耗尽后的 RNR 恢复。

## 范围与限制

- 这是协议核心与仿真模型，不实现真实 verbs、完成队列事件通知、内存注册、
  GRH/ICRC、拥塞控制或 RoCEv2 UDP/IP 封装。
- 数据包在进程内以 `Packet` 结构传递；需要上线时可调用
  `serialize_packet` / `parse_packet` 转为原始字节流。
- 发送窗口按包计数（`max_outstanding_packets`），不建模硬件 SRQ、多路径或
  自适应重传。
- 重试计数器为 QP 生命周期内的累计值；`reset()` 或重新建 QP 后清零。
