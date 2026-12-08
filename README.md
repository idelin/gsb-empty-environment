# gsb_mpsc_ring

可嵌入的 **C++17 纯标准库** 定容、变长、多生产者-单消费者（MPSC）环形字节传输库，
面向高并发模型推理网关与实时特征收集宿主：多个工作线程并发预留/提交不等长二进制
张量载荷，单个消费者按最大字节配额批量拉取 **zero-copy 连续只读帧切片**。

- 仅依赖 C++17 标准库与 CMake（≥3.16），无任何第三方依赖；头文件-only，
  目标 `gsb::mpsc_ring` 为 `INTERFACE` 库，`#include "gsb/mpsc_ring.hpp"` 即可嵌入。
- 生产者/消费者全程**无互斥锁、无条件变量等待**：分配用 CAS 自旋重试，队列满时
  `reserve` 立即返回 `Full`，由调用方无锁重试（基准/压测内置 `cpu_relax` 退避）。
- 帧**绝不跨环尾撕裂**：跨边界帧前自动写入 16 字节对齐的 `SKIP` 尾隙记录，帧本身
  始终物理连续；消费者一个批次跨环尾时得到**至多两段连续 segment**（scatter/gather），
  帧迭代器透明跨越边界，每帧仍是单个连续 `FrameView`。
- 发布协议使用 `单调位置 | 状态` 的带身份标签原子字，彻底消除环形复用的 ABA/陈旧状态，
  消费者只接受与当前遍历位置身份一致的终态记录，**杜绝撕裂读与未提交脏数据**。
- 支持撤回已预留但取消的槽位（`cancel()`，终态 `Canceled`，消费者跳过）；每条分配
  字节（含帧头、对齐填充、SKIP/租约尾隙）都被恰好遍历一次，静止时
  `reserved_cursor() == consumed_cursor()`，字节配额严格守恒。
- 提供每工作线程一个的 **chunk-lease `gsb::Producer`** 高速路径：每个租约仅一次 CAS
  申领多帧字节块，块内顺序打包，显著降低 8 线程争用同一分配游标缓存行的开销。
- 附带单元测试、极限并发压测、吞吐基准与 ASan/TSan 校验脚本。

## 目录结构

```
include/gsb/mpsc_ring.hpp   # 库本体（头文件-only，C++17）
tests/test_mpsc_ring.cpp     # 确定性单元/不变量测试（55k+ 断言）
tests/stress_mpsc_ring.cpp   # 8 线程极限压测（完整性校验/取消/账本，ASan/TSan 友好）
bench/bench_mpsc_ring.cpp    # 吞吐基准（contended/peak/wrap 配置 + 阈值门）
examples/basic.cpp           # 单线程用法示例
CMakeLists.txt               # 顶层工程与选项
CMakePresets.json            # release/debug/asan/tsan 预设
scripts/run_bench.sh         # Release 构建 + 多次试验中位数 12M fps 门
scripts/validate.sh          # ctest + 性能门 + ASan + TSan 全量校验
```

## 快速开始

```bash
cmake -S . -B build -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/examples/gsb_example_basic
```

一键全量校验（Release 测试、12M 性能门、ASan、TSan；构建树默认放在 `$TMPDIR`）：

```bash
bash scripts/validate.sh
# 可选：GSB_BENCH_TRIALS=5 GSB_BENCH_GATE_FPS=12000000 bash scripts/validate.sh
```

仅跑性能门（默认 3 次试验取中位数；共享主机噪声下比单次运行更稳健）：

```bash
bash scripts/run_bench.sh
# 直接单次严格门（机器空闲时可复现更高数值）：
./build/bench/gsb_bench --profile contended --require-fps 12000000
```

Sanitizer 构建（也可用 `cmake --preset asan|tsan`）：

```bash
cmake -S . -B build-asan -DGSB_SANITIZE_ADDRESS=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-asan --target gsb_unit_tests gsb_stress_test -j
./build-asan/tests/gsb_unit_tests
ASAN_OPTIONS=abort_on_error=1:halt_on_error=1 \
  ./build-asan/tests/gsb_stress_test --producers 8 --frames 400000 \
  --capacity 16384 --payload-max 96 --cancel 0.15 --chunk 2048

cmake -S . -B build-tsan -DGSB_SANITIZE_THREAD=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-tsan --target gsb_unit_tests gsb_stress_test -j
TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
  ./build-tsan/tests/gsb_stress_test --producers 8 --frames 120000 \
  --capacity 32768 --payload-max 96 --cancel 0.15 --chunk 4096
```

> macOS 的 AddressSanitizer 不含 LeakSanitizer，脚本不设置 `detect_leaks`。

## 使用方式

### 多生产者高速路径（推荐，每个工作线程一个 `Producer`）

```cpp
#include "gsb/mpsc_ring.hpp"

gsb::MpscRing ring(1 << 20);           // 容量（字节），内部向上取 2 的幂，最小 4096

// 每个 worker 线程持有自己的 Producer（chunk 租约，默认 4096B）
gsb::Producer producer(ring);

// worker 线程循环：
gsb::Reservation r = producer.reserve(payload_size);   // 满时返回 invalid(Full)，自旋重试
if (!r.valid()) { /* r.error()==ReserveStatus::Full: 稍后无锁重试 */ }
std::memcpy(r.bytes(), tensor.data(), payload_size);   // 零拷贝可写载荷
// ... 填充不等长张量
r.commit();      // 发布；或 r.cancel() 撤回（析构也会自动 cancel 未提交槽位）

producer.flush(); // 线程结束前发布租约尾部 SKIP（Producer 析构也会调用）
```

`reserve` 在队列暂时写满时返回 `ReserveStatus::Full`（不阻塞、不加锁）；
`ReserveStatus::TooLarge` 表示载荷超过 `ring.max_payload_size()`（=`capacity-16`）。

### 单消费者批量零拷贝拉取

```cpp
while (true) {
  gsb::Batch batch = ring.poll(/*max_payload_bytes=*/1 << 20);
  // 跨环尾时 batch.segment_count()==2；每段是环内连续只读字节区间（含帧头/SKIP）
  for (const gsb::FrameView& frame : batch) {
    // frame.data()/size() 指向环内连续张量载荷，frame.ticket() 为全局单调帧身份
    consume(frame.bytes(), frame.size());
  }
  batch.release();   // 或让 Batch 析构自动 release；此后视图失效、空间可复用
  if (batch.empty() && all_producers_done) break;
  if (batch.empty()) gsb::cpu_relax();
}
```

- `Batch` 为 move-only、RAII；同一消费者线程同一时刻至多一个未 `release` 的批次。
- `poll(max_bytes)` 以**载荷总字节配额**限制本批领先前缀；首个可用头帧即使超过配额
  也会单独返回以避免队头阻塞，其余帧严格受配额约束。
- 需要直接做 scatter/gather 时使用 `batch.segment_data(i)` / `segment_size(i)`
  （`i=0..segment_count()-1`，最多 2 段）；帧迭代器只产出已提交的 `FrameView`，
  自动跳过 `SKIP` 与已取消记录。

### 细粒度单帧 API

不使用 chunk 租约时可直接用 `gsb::MpscRing::reserve(len)`，语义与 `Producer::reserve`
相同（每次预留一次游标 CAS），适合单生产者或需要逐帧精细控制的场景。

## 设计要点

- **单调字节坐标 + 容量窗口**：分配游标 `cursor_` 只增；消费者在批次处理完后
  `release()` 推进 `consumed_`。预留前检查 `cursor - consumed + allocation <= capacity`，
  CAS 领取区间，保证任何预留区间都不与未释放批次重叠。
- **记录布局**：16 字节 `RecordHeader{total_len,payload_len,type,flags}` + 载荷，
  记录总长按 16 对齐；容量为 2 的幂且所有边界 16 对齐，因此跨尾时的尾隙
  `gap=capacity-physical` 若非零必 ≥16，足以容纳一个 `SKIP` 头，帧始终连续。
- **带身份的发布字**：每个 16 字节记录起点对应一个
  `std::atomic<uint64_t>`，值为 `monotonic_start | state`
  （`Committed=1/Canceled=2`）。消费者以 acquire 加载并要求身份恰等于当前遍历位置，
  旧环圈的陈旧终态身份不同，直接视为“头未就绪”停止；匹配的 release/acquire 对
  发布帧头与载荷的全部写入。
- **双段批次**：计划遍历确定 `[start,end)` 后，按 `start_physical+length` 是否越界
  生成 1 或 2 个 `span`；段长之和恒等于 `end-start`。
- **取消守恒**：取消仅把记录类型置 `Canceled` 并发布 `Canceled` 标签；消费者按
  `total_len` 越过该记录。取消不归还游标（MPSC 下无需协调），字节随消费者前缀推进
  统一回收，账本 `Σ batch(end-start) == reserved_cursor()`。
- **chunk 租约**：`Producer` 一次 CAS 申领 `chunk`（默认 4096，自动 16 对齐且不超过
  容量）字节区间，块内顺序打包；装不下下一帧或跨尾且块内不足时，用 `SKIP` 覆盖
  租约剩余尾部再申领新块；线程结束 `flush()` 兜底。所有字节均有记录覆盖。
- **缓存行隔离**：`cursor_` 与 `consumed_` 各自 `alignas(64)`；基准的每线程重试计数
  按 64 字节对齐，避免伪共享。

## 验证结果（本机实测）

环境：macOS（Apple clang 21.0.0，arm64，`hardware_concurrency=10`），CMake 4.2.1，
Release=`-O3 -DNDEBUG`，RelWithDebInfo 用于 sanitizer。测试期间该共享主机负载较高
（load average 约 35–50），单次运行有调度噪声，因此性能门采用多次试验中位数。

- 单元测试：`unit checks=55856 failures=0`；`ctest` 4/4 通过
  （`unit_tests`、`stress_quick`、`stress_default`、`bench_smoke`）。
- 性能门 `scripts/run_bench.sh`（contended：8 生产者 × 200 万帧，payload=64B，
  capacity=64KiB，batch 配额=4KiB，chunk=4KiB；5 次试验 fps）：
  `24.14M / 28.55M / 22.08M / 25.59M / 11.72M`，**中位数 24.14M ≥ 12M**；
  低负载/空闲时段同一配置多次稳定在约 **29–42M fps**，单生产者细粒度路径约 36M fps。
  每次运行均产生约 1.8 万次跨尾批次与数千万次无锁 Full 重试，覆盖“写满 + 高频回绕”。
- AddressSanitizer 极限压测（8×400,000=320 万次预留，cap=16KiB，payload≤96，
  取消率 15%，chunk=2048）：提交 2,720,367 + 取消 479,633；
  `traversed=cursor=232,394,752`；跨尾批次 11,681；`failures=0`，无 ASan 报告。
- ThreadSanitizer 极限压测（8×120,000=96 万次，cap=32KiB，取消率 15%）：
  提交 815,921 + 取消 144,079；账本 `69,103,616` 严格相等；跨尾批次 1,960；
  `failures=0`，**无 data race 报告**，进程退出码 0。
- 追加更极端的 TSan 运行（8×300,000=240 万次，cap=16KiB，取消率 20%，chunk=2048）：
  提交 1,920,208 + 取消 479,792；账本 `174,266,368` 严格相等；跨尾批次 9,818；
  零竞争报告、退出码 0。另有 `-fsanitize=undefined` 下单元测试（55,856 断言）与
  `stress --quick` 全部通过，无 UB 报告。
- 全量 `bash scripts/validate.sh` 退出码 0（Release ctest + 中位性能门 + ASan + TSan）。

复现这些数字：`bash scripts/validate.sh`（日志中含每条 `STRESS done` 与
`BENCH_RESULT`）。数值随主机负载/调度变化，门槛以脚本的中位数判定为准。

## 集成说明

- 直接把 `include/gsb/mpsc_ring.hpp` 加入工程，或 `add_subdirectory`/安装后链接
  `gsb::mpsc_ring`（INTERFACE，仅传递 C++17 与 include 目录；线程库由 CMake 链接）。
- 库不使用异常之外的运行时依赖；所有共享状态均为标准 `std::atomic`，在
  Apple clang / GCC / Clang（macOS、Linux）的 C++17 下可编译。
- 契约：`MpscRing` 生命周期必须长于所有 `Reservation`/`Batch`/`Producer`；
  `Batch`/`FrameView` 仅在所属批次 `release()` 前有效；消费者只有一个线程。
