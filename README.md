# psbpf — 内存态 BPF Map 语义抽象与 RingBuf 合批库

面向云原生可观测性 / 网络策略代理的**可导入 C++17 库**：在用户态完整模拟
Linux BPF 的 `HASH` / `PERCPU_HASH` / `LPM_TRIE` / `RINGBUF` 语义，提供
双缓冲原子代际切换的 Per-CPU Hash + LPM-Trie 策略表，以及无锁 MPSC 变长
事件环形缓冲与消费者合批读取。**零第三方依赖**，仅使用 C++17 标准库与
pthread。

编译参数严格为：

```
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 目录结构

```
include/psbpf/
  version.hpp       版本号
  bpf_map.hpp       BpfMapType / BpfMapInfo（数值对齐内核 BPF map 枚举）
  types.hpp         IpAddr / Cidr（IPv4/IPv6 解析与包含判断）、
                    PolicyAction / PolicyDecision、FlowKey + 字段级哈希
  hash_map.hpp      FlatHashMap（开放寻址 + 线性探测 + 墓碑）、
                    PerCpuHashMap（按 CPU 分片的 PERCPU_HASH 模拟）
  lpm_trie.hpp      LpmTrie<V>：IPv4/IPv6 二进制最长前缀匹配（/0~/32、/0~/128）
  epoch.hpp         RcuDomain：每读核心一个临界区槽位的静默期回收域
  policy_table.hpp  PolicyBank（PerCpu Hash + v4/v6 LPM + 默认决策）、
                    PolicyTable（Active/Staging 双 Epoch + 原子指针交换 +
                    宽限回收 + Batch 提交 API）
  ringbuf.hpp       RingBuf：MPSC 变长环、8 字节打包头（length+BUSY/DISCARD/
                    PAD + lap 代际）、reserve/commit/discard、跨尾回绕填充、
                    drain_batch / read_batch 时间窗与字节阈值合批、统计与水位
  psbpf.hpp         一站式 umbrella 头文件
src/
  psbpf.cpp         版本字符串
tests/              零依赖自研测试框架 + 5 个测试可执行体（见下）
examples/demo.cpp   端到端用法示例
```

所有容器、协议与 IP/CIDR 解析/哈希实现均为头文件内联（`inline`），
仅 `psbpf_version()` 是外联符号；因此消费方既可以链接 CMake 目标
`psbpf::psbpf`，也可以直接 `-Iinclude` 做 header-only 编译。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
# 或一键脚本：
./build.sh
```

CTest 注册的套件：

| 测试 | 覆盖点 |
| --- | --- |
| `psbpf_smoke_test` | umbrella 头导入、策略表 + RingBuf 端到端 |
| `psbpf_lpm_test` | IPv4/IPv6 解析、LPM 最长前缀、upsert/erase、族隔离、约 8 万次随机前缀对拍暴力枚举 |
| `psbpf_policy_test` | FlatHashMap/PerCpu 分片、提交前不可见、**持锁读核心阻塞旧代回收**的确定性门控、回调、6 读线程 × 80 代切换原子性 |
| `psbpf_ringbuf_test` | 头协议、BUSY 队头阻塞、DISCARD 跳过与计数、自动 discard、零长载荷、**跨环尾填充回绕定点校验**、6000 次随机尺寸回绕零错包、记录/字节阈值、时间窗合批、背压与峰值水位 |
| `psbpf_ringbuf_mt_test` | 6 生产者 × 4000 事件 MPSC + 单消费者跨回绕逐包校验与每生产者序检查；4 生产者混合 commit/discard；阻塞消费者被 commit 唤醒；多线程背压恢复 |
| `psbpf_example` | 示例程序运行 |

也可以直接用严格标志编译单个测试（`smoke_test` 用到版本符号时链接
`src/psbpf.cpp`；其余测试仅需头文件与 pthread）：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -Itests \
    tests/ringbuf_mt_test.cpp -pthread -o rbmt
```

 sanitizer 验证（独立构建目录）：

```bash
cmake -S . -B build-asan -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
cmake --build build-asan -j && ctest --test-dir build-asan
cmake -S . -B build-tsan -DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer"
cmake --build build-tsan -j && ctest --test-dir build-tsan
```

## 策略表：双缓冲原子代际切换

`PolicyTable` 内固定两个物理 `Epoch` 槽（各含一个完整 `PolicyBank`），
通过 `std::atomic<Epoch*>` 在 Active/Staging 间交换：

1. `begin_batch()` 取得写锁并清空 Staging bank；批量规则只写入 Staging，
   已发布的 Active 对所有查询核心完全可见、不受影响（提交前不可见）。
2. `Batch::commit()` 为新代际分配单调 id，随后用**一次 seq_cst 原子指针
   交换**发布完整新 bank；新进入的读临界区立即看到完整新代际。
3. 提交线程调用 `RcuDomain::wait_for_quiescence()`：每个注册读核心有一个
   `atomic<unsigned>` 临界区标志，读守卫**先置位再加载 Epoch 指针**；
   交换后等待所有槽位归零，确认没有任何读核心仍在解引用旧代际。
4. 宽限结束后才 `clear()` 旧 bank（回收）并触发 `on_reclaim(旧id)`，随后
   交换 Active/Staging 下标，旧槽成为下一批的 Staging。

读侧用法：

```cpp
psbpf::PolicyTable table(/*cpu_count=*/8);
unsigned slot = table.register_reader();
table.update_batch([](psbpf::PolicyBank& bank) {
    bank.add_cidr(*psbpf::Cidr::parse("10.0.0.0/8"),
                  psbpf::PolicyDecision::deny(100));
    bank.add_exact(0, psbpf::FlowKey::tcp_v4("10.0.0.1", 1234,
                                              "10.0.0.2", 443),
                   psbpf::PolicyDecision::rate_limit(300));
});
{
    psbpf::PolicyTable::ReadGuard guard = table.read(slot);  // 固定本代
    auto decision = guard.bank().decide(cpu, flow, dst_ip);  // exact>LPM>default
}
```

一致性不变量：一个 `ReadGuard` 只绑定一个 Epoch；压测中每个守卫内多次查询
返回的 `rule_id` 必须等于其 `epoch_id`，任何跨代混合读都会被计为违规。

## RingBuf：MPSC 变长环与合批

- 容量向上取 2 的幂（最小 64），存储为 8 字节对齐的原子字数组；记录布局为
  **8 字节头 + 8 字节对齐载荷**，总长度按 8 取整。
- 头字低 32 位复刻 BPF 位约定：`BIT31=BUSY`、`BIT30=DISCARD`，低 29 位为
  长度；`BIT29=PAD` 标记跨尾填充间隙；高 32 位为 `lap` 回绕代际，用于关闭
  “CAS 占位后、头字写入前”的发布窗口（消费者见到 lap 不匹配即停等，绝不把
  上一圈残留字节解析成记录）。
- 生产者 `try_reserve(n)` 以 CAS 推进单调 `producer_pos` 领取不相交区间；
  尾部放不下时写入 PAD 间隙并把记录落到环首，记录本身永不跨环拆分。
  `Reservation` 支持 `commit()` / `discard()`，析构时未决自动 discard。
- 消费者单线程：`drain_batch(BatchLimits{max_records,max_payload_bytes}, cb)`
  非阻塞取批；`drain_batch_copy()` 返回拥有载荷的 `std::vector<Event>`；
  `read_batch(window, limits, idle_timeout)` 按**时间窗（首条到达后计时）**
  或**记录/字节阈值**合批，提交/丢弃时通过 condition_variable 唤醒。
- 统计 `RingStats`：预留尝试/授予/满拒绝（背压丢弃）、生产者 discard、
  消费者跳过 DISCARD、交付记录/字节、队头未就绪次数、PAD 次数、
  `peak_used_bytes` 背压水位等，全部原子计数、`stats()` 快照读取。

```cpp
psbpf::RingBuf ring(1 << 20);
auto ticket = ring.try_reserve(payload.size());
std::memcpy(ticket.data(), payload.data(), payload.size());
ticket.commit();                 // 或 ticket.discard();

auto batch = ring.read_batch(std::chrono::milliseconds(50),
                             psbpf::BatchLimits{1024, 64 * 1024},
                             std::chrono::milliseconds(500));
for (const psbpf::Event& e : batch) { /* e.lap / e.payload */ }
```

## 设计说明

- 所有并发原语均为 C++17 标准库原子/线程/互斥；数据通路（reserve/CAS、
  头字、位置、RCU 标志）无锁，互斥量仅用于批量提交串行化与消费者等待。
- 库为 header-only 友好：`#include <psbpf/psbpf.hpp>` 即可导入全部实现；
  `psbpf_core` 静态库仅提供版本符号，CMake 目标别名 `psbpf::psbpf` 传播
  包含目录与 pthread；未使用版本符号时可完全不链接任何库源文件。
- 测试在 `-O0`/`-O3` 以及 ASan+UBSan、TSan 下均验证通过；并发套件含
  确定性门控与多轮重复压测。
