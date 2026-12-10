# gsb-stream-unpacker

面向分布式训练监控采集宿主的 **零外部依赖、C++20、可嵌入流式二进制解包组件**。

它解析“变长整型前缀流”（与 protobuf wire 子集兼容的 schema-less 语法），在任意网络切分下增量产出
**字段编号、编码类型（wire type）、解码整数、嵌套子记录起止边界**事件，并对三类违例在
**首个违规字节**立即报错、返回**绝对偏移**。不做整帧缓存，常驻堆内存只与最大嵌套深度有关，
与流经的字节总量无关。

## 线格式

```
field := key_varint value
key   := (field_number << 3) | wire_type          # 无符号 LEB128 变长整数
wire 0 Varint           : 后续一个 <=10 字节的 uint64 LEB128 整数
wire 1 Fixed64          : 8 字节小端固定整数
wire 2 LengthDelimited  : length_varint + payload；payload 即嵌套子记录，
                          按声明长度作为父记录预算递归解析，发出 Begin/End 边界事件
wire 3 StartGroup / 4 EndGroup : 旧式 group，按相同字段号配对（可选支持）
wire 5 Fixed32          : 4 字节小端固定整数
```

长度前缀的 payload 也可以是“连续打包数值序列”。核心的 `VarintAccumulator` 是所有整数
（key / length / value / 打包元素）共用的同一套增量解码器与 64 位溢出规则；
`PackedVarintDecoder<sink>` 与 `PackedFixedDecoder<Width>` 可按任意切分增量解码
packed varint / packed fixed32 / packed fixed64 序列，并给出每个元素的绝对偏移。

## 快速使用

组件是 header-only，把 `include/` 加入包含路径即可（也提供 `include/stream_unpacker.hpp`
便捷头）。无需代码生成、无第三方依赖。

```cpp
#include "gsb/stream_unpacker.hpp"
using namespace gsb::unpack;

struct MySink {
  void on_event(const Event& e) {
    switch (e.kind) {
      case EventKind::Field:
        // e.field 字段号；e.wire 编码类型；e.value 解码整数/声明长度；
        // e.offset 键首字节绝对偏移；e.end 字段排他结束偏移
        break;
      case EventKind::BeginRecord:  // 进入 wire-2 嵌套子记录
      case EventKind::EndRecord:    // 恰好到达声明边界
        break;
      default: break;
    }
  }
};

UnpackerCore unpacker;          // 每个实例单线程使用；实例间可并行
MySink sink;
while (true) {
  auto [data, n] = read_from_network();   // 任意大小的块，甚至 1 字节
  if (n == 0) break;
  ParseError err = unpacker.feed(sink, data, n);
  if (!err.ok) {
    // err.code / err.offset / err.detail / err.message
    report(err.code, err.offset);          // 首个违规字节的绝对偏移
    break;                                  // 出错后丢弃该 unpacker
  }
}
ParseError err = unpacker.finish(sink);    // 流结束：冲刷边界、检查未闭合层级
```

需要虚回调边界时使用 `StreamUnpacker` + `IEventHandler`；需要直接收集事件时用 `EventCollector`
（`std::vector<Event>`，适合测试/离线工具，热路径请用自定义零分配 sink）。

命令行工具可直接查看任意二进制流：

```bash
stream_unpack_cli [--chunk 65536] [--byte] record.bin   # 或 `-` 读 stdin
```

## 事件与偏移语义

所有偏移都是**相对整条流起点的 0 基绝对字节位置**，与切块方式无关。

| 事件 | `offset` | `end` |
| --- | --- | --- |
| `Field` | key 变长整数首字节 | 整个字段编码的排他结束（wire-2 为声明的 payload 末端） |
| `BeginRecord` | payload 首字节 | payload 排他结束（=`offset+length`） |
| `EndRecord` | 与对应 `BeginRecord` 相同的 payload 起点 | 相同的排他末端 |
| `BeginGroup`/`EndGroup` | 对应 group 键首字节 | 该键的排他结束 |

`ParseError.offset` 的精确约定：

| `ErrorCode` | 触发条件 | `offset` |
| --- | --- | --- |
| `VarintOverflow` | 变长整数超过 64 位：第 10 字节仍带续位，或第 10 字节携带 bit63 以上载荷 | **首个违规字节**（第 10 字节自身） |
| `InvalidWireType` | key 低 3 位为保留的 6/7 | key 首字节 |
| `BudgetExceeded` | wire-2 子字段声明的 `[payload_start, payload_end)` 越过父记录的硬边界 | **父记录的排他结束边界**（即越界后的第一个字节）；`detail` 为子字段声明末端 |
| `NestingTruncated` | 喂入期间某构造需要读取父边界之外的字节；或 `finish()` 时仍有未闭合的长度子记录/半完成构造 | 喂入期为父边界字节偏移；EOF 期为已喂入总字节数（切流位置）；`detail` 为声明边界 |
| `VarintTruncated` | EOF 时变长整数未终止 | EOF 偏移 |
| `GroupMismatch` / `GroupUnterminated` | end-group 无匹配/字段号不符；group 到 EOF 未闭合 | 不匹配 end-group 键首字节 / EOF |

流式语义说明：喂入阶段一旦能确定违例（例如长度解码后立即发现子记录越过父预算，或下一字节落在
已声明边界之外）就**立即返回**，不等后续块；只有“流是否在嵌套中途结束”这类信息需要生产者调用
`finish()` 给出 EOF 信号。错误发生前已产生的事件会先投递到 sink，随后 `feed` 返回错误。

## 切分等价性与性能设计

- **单一字节状态机**：每个字节在唯一的 `step` 中按其绝对偏移处理；跨块的变长整数/定长值只保留
  至多 10 字节累加器与少量状态，帧栈保存每层 `[start,end)` 边界。因此逐字节、随机切分、整块输入
  走的是同一条代码路径，事件序列与错误偏移天然一致（测试中用 1200 个随机字节块 + 2500 个变异树 +
  300 棵结构化随机树，对每种输入比较整块 / 逐字节 / 12 组随机切分 / 固定 2..8 切分的完整事件日志与错误）。
- **内存**：不复制输入块、不缓存整帧；引擎堆分配只有嵌套帧栈 `std::vector<Frame>`，复杂度
  `O(最大嵌套深度)`，与流长度无关。基准以同一约 1 MiB 自洽模板循环喂入 2 GiB，RSS 全程恒定
  （实测约 2.8 MiB，8 次采样无增长）。解析器完全迭代、无递归，可安全处理数万层嵌套。
- **吞吐**：热路径模板化 sink 并对字节泵/状态处理强制内联；Release `-O3` 下在本机
  （Apple Silicon，共享主机、负载较高）由 `scripts/verify.sh` 实测：mixed 指标帧
  **420 MB/s**、密集小字段 tiny 模式 **455 MB/s**（十进制 MB/s，含每字段事件回调与
  校验和），`bench_throughput --check 350` gate 通过；多轮 1 GiB 复测区间约 370–475 MB/s。
  纯 varint 扫描底层在同机可达约 1.4 GB/s，事件状态机仍保留数倍余量。

## 目录

```
include/gsb/stream_unpacker.hpp   # 核心：UnpackerCore / StreamUnpacker / Event / 错误 / packed 解码器
include/stream_unpacker.hpp       # 便捷 include
tools/unpack_cli.cpp              # 流式命令行
tests/test_stream_unpacker.cpp    # 黄金向量 + 精确偏移 + 独立参考解析器 + 切分等价/fuzz + 深嵌套
tests/bench_throughput.cpp        # 吞吐与 RSS 稳定性基准（--check 350）
tests/memory_stress.cpp           # 长流随机切分 / 深链 / 海量随机 blob 压测
tests/rss_sample.hpp              # macOS/Linux RSS 采样
scripts/verify.sh                 # 配置+构建+ctest+吞吐 gate 一键验证
CMakeLists.txt                    # C++20 INTERFACE 库 gsb::stream_unpacker + 全部目标
```

## 构建与验证

需要 C++20 编译器（AppleClang 21 / Clang / GCC 均可）与 CMake ≥ 3.16；无网络与第三方依赖。

```bash
bash scripts/verify.sh                 #  Release 构建、ctest、350 MB/s gate

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/bench_throughput --bytes 1073741824 --pattern mixed --check 350
./build/bench_throughput --bytes 1073741824 --pattern tiny
./build/memory_stress --bytes 2147483648 --depth 20000 --fuzz-count 20000
```

`memory_stress` 在 2 GiB 随机切分长流上带 RSS 增长闸门（非消毒构建下采样 64 次，
实测常驻 RSS 恒定约 2.7 MiB），并附带 2 万层深链与 2 万随机 blob 压测。

严格内存安全压测（ASan + UBSan，`-fno-sanitize-recover=all`，任何越界/未定义行为即失败）：

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DGSB_SANITIZE=ON
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure
ASAN_OPTIONS=detect_leaks=0 ./build-asan/memory_stress --bytes 134217728 \
    --depth 30000 --fuzz-count 60000
```

已在本机通过：普通 Release 构建 11/11 测试组与 2/2 CTest，`scripts/verify.sh` 全绿且
350 MB/s gate 通过；ASan+UBSan（`-fno-sanitize-recover=all`）全新构建下 2/2 CTest 通过，
并额外跑过 128 MiB 随机切分长流 + 3 万层深链 + 6 万随机 blob 的重浸泡零报告；
全部四个翻译单元在 `-Wall -Wextra -Wpedantic -Wshadow -Werror` 下无警告。

## 集成说明

- `gsb::stream_unpacker` 是 `INTERFACE` 目标：`target_link_libraries(your_host PRIVATE gsb::stream_unpacker)`
  并确保 C++20；或直接把 `include/` 加入包含路径。
- `UnpackerCore` 是高性能模板引擎，`feed<Sink>`/`finish<Sink>` 以具体 sink 类型实例化，事件分发可内联；
  `StreamUnpacker` + `IEventHandler` 提供虚回调的 ABI 友好封装（虚调用只在事件粒度，不在字节粒度）。
- 一个 `UnpackerCore` 实例同一时刻只由一个线程驱动；多个独立实例可在不同线程并行。
- 出错后解析器状态不再保证有效，应丢弃实例并从上层重置连接/帧。
