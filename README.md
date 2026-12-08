# bytepipe — C++17 高速字节流预处理组件

面向大模型预训练语料清洗与分布式日志摄取节点的嵌入式组件：对**连续或任意分块
（chunked）到达**的字节缓冲执行单趟（single-pass）流水线：

1. 单字节分隔符切分（默认 `\n`，可配置），语义等价于 `bytes.split(delimiter)`，
   完整保留连续空记录与零字节载荷；
2. 转义剥离：CRLF（`\r\n`）行尾归一，以及 C 风格反斜杠转义
   （`\n \r \t \\ \" \' \0 \a \b \f \v \/ \xHH \uXXXX \UXXXXXXXX`）；
3. 非法 UTF-8、过长编码、超范围码点与孤立代理码点（`D800–DFFF`）替换为
   `U+FFFD`（UTF-8 编码 `EF BF BD`）。

任意位置切分输入、断点续扫，分块喂入与整块一次性输入得到的**切片边界与输出逐字节
一致**（由差分测试与 6 万+ 次随机分块 fuzz 守护）。切分/规范化全程复用同一个
记录暂存缓冲，**不按记录申请堆内存**。

仅依赖 C++17 标准库（热路径使用 64 位 SWAR 并行字节判定 + `memcpy` 整段拷贝，
`__builtin_ctzll` 有可移植回退；不使用任何第三方库，也不强制 SIMD  intrinsics，
因此可在 arm64 / x86_64 上编译）。

## 目录结构

```
CMakeLists.txt                  # 根构建：库 / C ABI / CLI / 测试 / 基准 / CTest
include/bytepipe/bytepipe.hpp  # header-only C++17 核心（选项、参考状态机、高速引擎）
include/bytepipe/bytepipe_c.h  # 稳定 C ABI
src/bytepipe_c.cpp             # C ABI 实现
tools/bytepipe_cli.cpp         # 命令行清洗工具
tests/test_bytepipe.cpp        # 单元 + 随机分块等价 + 边界 + C ABI + 缓冲复用测试
tests/cli_smoke.sh             # CLI 黑盒冒烟（CTest）
bench/bench_bytepipe.cpp       # 吞吐基准 + 朴素逐字节状态机基线 + 验收闸门
```

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

构建产物：

- `bytepipe_core`：`INTERFACE` 库，头文件目录 `include/`，要求 C++17；
  直接 `#include "bytepipe/bytepipe.hpp"` 即可使用（核心全部 inline/模板）。
- `libbytepipe_c.a`：C ABI 静态库（`bp_*` 函数，见 `include/bytepipe/bytepipe_c.h`）。
- `bytepipe_cli`：流式命令行工具。
- `bytepipe_tests`：618 项断言的测试程序（`ctest` 目标 `bytepipe_unit`）。
- `bytepipe_bench`：基准与 `--check` 验收闸门（CTest 中的 `bytepipe_bench_smoke`
  只跑 `--smoke` 小负载，不设性能门槛，避免共享 CI 抖动）。

常用编译选项（评测环境已自带 clang/cmake/make 垫片时直接用 `cmake` 即可）：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER=clang
```

## 快速使用（C++）

```cpp
#include "bytepipe/bytepipe.hpp"
using namespace bytepipe;

ByteStreamPreprocessor pp;                 // 默认选项：'\n' / CRLF / 转义 / UTF-8 清洗
auto sink = [](ByteSpan rec) {            // rec 指向 pp 内部复用缓冲，仅回调期间有效
    // 在此消费 record；需要保留请自行拷贝
};
pp.feed(chunk1.data(), chunk1.size(), sink);   // 任意分块，可多次调用
pp.feed(chunk2.data(), chunk2.size(), sink);
pp.finish(sink);                               // 刷新跨块构造并交付尾记录
```

选项：

```cpp
Options opt;
opt.delimiter = '\n';        // 单字节分隔符
opt.strip_crlf = true;       // 剥离 LF 前的 CR（仅 delimiter=='\n' 时生效）
opt.unescape_backslash = true;
opt.sanitize_utf8 = true;
opt.emit_final_empty = true; // true=bytes.split 语义（N 个分隔符 -> N+1 段，含尾部空段）
                             // false=行读取语义（结尾分隔符不产生最终空记录）
```

另有语义完全同源的 `ScalarPreprocessor`（逐字节状态机参考实现，本身也支持分块），
以及一次性收集辅助 `process_all(data, len, opt) -> std::vector<std::vector<uint8_t>>`
（仅供测试/工具，会按记录分配）。

## C ABI

```c
#include "bytepipe/bytepipe_c.h"
bp_options o = bp_default_options();
bp_processor* p = bp_create(&o);
bp_feed(p, buf, n, my_record_cb, user);   // 任意分块
bp_finish(p, my_record_cb, user);
bp_destroy(p);
```

回调收到的 `(data,len)` 指向处理器内部复用缓冲，仅在回调内有效。

## 命令行

```sh
printf 'a\r\nb\\t\\u4e2d\n\ncaf\xc3\xa9\n' | ./build/bytepipe_cli
# a
# b<TAB>中
#
# café

./build/bytepipe_cli --delim '|' --no-utf8 file.log
./build/bytepipe_cli --chunk 1 < input > out   # 强制 1 字节读块（端到端跨块边界）
./build/bytepipe_cli --keep-final-empty         # 严格 split 尾部空记录语义
```

CLI 默认采用行读取输出语义（每条清洗后记录后写一个 `\n`，结尾换行不产生多余空行）；
`--keep-final-empty` 切换为严格 `split` 语义。开关：`--no-crlf --no-unescape
--no-utf8 --delim <字节> --chunk <N>`。

## 语义细则（与参考实现逐字节对齐）

- **切分**：先按原始字节中的分隔符切分；分隔符优先级高于转义消费（反斜杠后紧跟
  真实分隔符时，该反斜杠按悬空字面量保留，分隔符照常切分）。
- **CRLF**：`CR LF` 中的 CR 被丢弃；`CR` 后不是 LF 时作为普通载荷保留；
  CR 恰好落在分块末尾时挂起一个字节状态，下一块判定。
- **反斜杠转义**：识别上表中的两字符转义与 `\xHH`（至多两位十六进制）、
  `\uXXXX`/`\UXXXXXXXX`；代理码点与超范围码点输出一个 `U+FFFD`；
  未知转义剥离反斜杠并把后续字节交回正常分词（因此 `\é` 仍按合法 UTF-8 处理）；
  截断/畸形转义采用确定性的宽松恢复（如 `\x4` 尾 -> `0x04`，`\u12` 尾 -> 一个
  `U+FFFD`，单独的尾部 `\` 保留为字面反斜杠）。
- **UTF-8**：合法序列原样保留；结构完整但非法的码点（过长、`>U+10FFFF`、
  代理）整个序列替换为一个 `U+FFFD`；结构损坏（坏续接、截断前缀、孤立续接字节）
  按“每个被消费的非法字节一个 `U+FFFD`”恢复并在坏字节处重新同步，保证输出顺序。
  跨分块的多字节边界由解码器状态携带，只有在记录结束/流结束时才对真正截断的前缀
  做替换，因此分块不改变结果。

## 性能设计

- 热循环用 64 位 SWAR 并行判定一个 8 字节字中是否出现
  `delimiter / CR / '\\' / >=0x80`，`ctz` 定位首个特殊字节；普通 ASCII 段用
  `memcpy` 整段拷贝到复用缓冲，避免逐字节分支。
- 特殊构造（CR 前瞻、转义、UTF-8 序列）由紧凑专用处理器驱动共享解码器；
  常见两字符转义走查表快路径，合法 UTF-8 序列按长度定长直写原字节。
- 处理器只持有一个可增长的记录缓冲（容量按最大记录摊还增长，稳态不分配），
  无 per-record 容器/回调堆分配；测试 `test_long_records_and_capacity_reuse`
  验证 10 万条短记录处理前后缓冲容量不变。

## 基准与实测

```sh
./build/bytepipe_bench --check --profile mixed --bytes 128 --iters 7
./build/bytepipe_bench --profile harsh --bytes 64 --iters 5   # 极端特殊密度
./build/bytepipe_bench --profile utf8  --bytes 32 --iters 3    # 密集多字节
```

基准在同一确定性混合短长记录负载上对比三种实现，并校验记录数与 FNV 校验和完全一致：
`ByteStreamPreprocessor`（本组件）、`ScalarPreprocessor`（干净的逐字节状态机参考）、
`NaiveStateMachine`（教科书式逐字节循环基线，即题述“逐字节状态机循环”）。

实测环境：Apple MacBook Pro（`ARM64_T6000`，M1 Max 级）、macOS 27.3、
Apple clang 21.0.0、`-O3 -DNDEBUG -std=c++17`、单线程。测量期间该机正并行运行
同批 wave 任务（load average 长期 70–116），墙钟受调度/降频影响；线程 CPU 时间
口径更能反映内核算力。最后一次 `--profile mixed --bytes 128 --iters 7 --check`
（代表性混合短长记录，稀疏清洗事件）结果：

| 模式 | 墙钟中位 | 最佳轮次 | CPU 中位 |
| --- | ---: | ---: | ---: |
| optimized one-shot | 4.33 GB/s | 4.83 GB/s | 5.19 GB/s |
| optimized chunk4k | 3.93 GB/s | 4.27 GB/s | 5.04 GB/s |
| optimized chunk-random | 4.33 GB/s | 4.67 GB/s | 4.98 GB/s |
| naive byte loop | 0.36 GB/s | 0.38 GB/s | 0.41 GB/s |

- 最佳峰值吞吐 `4.83 GB/s ≥ 3.5 GB/s`，闸门 `PASS`（`--check` 退出码 0）。
- 相对朴素逐字节状态机：最佳墙钟加速 `12.76×`、CPU 中位加速 `12.59×`、
  墙钟中位 `12.03×`；相对 `ScalarPreprocessor` 约 `20×`。
- 隔离微基准中，纯 ASCII + 换行负载的扫描/整段拷贝内核可达约 `8.7–9.3 GB/s`
  CPU（`analyze` 微基准），扫描-only 约 `10 GB/s`。

说明：在 `harsh`（23%+ 高字节、token 汤式转义）与 `utf8`（密集中文）这类
远超真实日志/语料密度的对抗剖面下，构造路径（逐序列 UTF-8 校验/转义解码）成为
瓶颈，加速比约 3×；这些剖面用于压力与正确性，不代表题述“混合短长记录”场景。

## 测试覆盖

- 基础切分、空输入、连续空记录、零字节载荷、尾部空段开关、自定义分隔符；
- CRLF（含 `\r\r\n`、块尾 CR、关闭 CRLF）；
- 全部转义形式、全转义退化串、畸形/截断转义、孤立代理转义；
- 合法多字节原样保留、各类非法/代理/过长/超范围序列替换计数与顺序；
- **随机分块等价**：5 个种子 × 4 组选项 × 13 种分块策略（含 1/2/3/7/16/64/256、
  整块与随机 1–16 切分），优化引擎与标量参考分别和一次性 `process_all` 逐记录比对；
- 额外 fuzz（独立程序）：4000 轮 × 8 种分块模式 × 2 个引擎，偏置字节池与全 256
  随机字节池，全部一致；
- 扫描器偏移与逐字节谓词在 2 万+ 随机缓冲上一致（含关闭 UTF-8 的字路径回归）；
- 1 MiB 长记录、10 万短记录容量复用、C ABI 跨块与 `bp_reset`、CLI 五种黑盒场景。

## 原始任务要求（存档）

> 大模型预训练语料清洗流水线与分布式日志摄取节点要求嵌入一套 C++17 纯标准库
> 高速字节流预处理组件（附 CMake 构建配置），用于对连续或分块（chunked）到达的
> 字节缓冲执行单趟分隔符（delimiter）切分、转义剥离（CRLF 与反斜杠转义）及非法
> UTF-8 与孤立代理码点（surrogate）字节替换清洗。任意位置切分输入缓冲并断点续扫，
> 与整块一次性输入产生的切片边界及输出必须逐字节一致。在 MacOS 单核压测混合短长
> 记录时吞吐须达到 3.5 GB/s 以上，相较逐字节状态机循环提速不少于 12 倍，切分与
> 规范化期间严禁按记录动态申请堆内存，并正确处理全转义退化串、零字节载荷、连续空
> 记录及跨分块截断的多字节编码边界。
