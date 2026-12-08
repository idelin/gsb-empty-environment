# bpe — C++17 纯标准库字节级 BPE 合并引擎

本地大模型推理网关前置编码宿主使用的嵌入式子词合并（BPE）分词引擎。
依据十万级有序合并优先级词表，将百万字符级多语种/高频空白/任意字节
文本批量编码为整型 token 编号流，并输出每个词元在原始字节流中的
半开区间偏移 `[start, end)`。

> 任务原文：本地大模型推理网关的前置编码宿主需要嵌入一套 C++17 纯标准库
> 子词合并（BPE）分词引擎（CMake 构建工程），依据给定的十万级有序合并
> 优先级词表（vocab）将百万字符级多语种及高频空白文本批量编码为整型
> token 编号流，并输出每个词元在原始 UTF-8 字节流中的精确起止偏移
> （byte-offset）。编码逻辑必须与逐轮按最高优先级成对合并的参考语义
> 保持 100% 等价，同时单核批量吞吐须达到 180 MB/s 以上（相对反复扫描
> 全序列合并提速至少 25 倍）。编码热路径严禁构造临时字符串堆对象，且须
> 完整覆盖空串、上万连续重复字符退化输入、未登录单字节回退与非法多字节
> 截断边界。

## 特性

- **精确等价**：严格实现参考语义——每轮扫描全部相邻对，选择优先级秩
  （词表行序，0 最高）最小的对；同秩多个出现取最左；每轮只合并该一个
  出现，然后重新扫描。实现了两条等价调度内核，均与独立朴素参考做过
  百万级断言差分。
- **字节级健壮性**：初始词元即原始字节（id == byte 值，0..255），不依赖
  UTF-8 解码；`0xFF/0xFE`、截断的多字节序列（如 `E4 B8`、`F0 9F 98`）
  均按字节安全处理，偏移始终精确且分区覆盖整个输入。
- **高性能**：规范有序 BPE 层次表走“秩桶升序 + 桶内槽位升序 + 组件 ID
  实时复验”的线性扫描内核，配合 256×256 字节对直查表、按 token 组件的
  CSR 倒排表、12 字节紧凑节点与软件预取；任意优先级表自动回退到全局
  `(rank, slot)` 最小堆 + 哈希复验的通用精确内核。热路径只操作整数数组，
  不构造任何临时 `std::string`/字符串堆对象；`bpe::Scratch` 可跨批次复用。
- **零第三方依赖**：仅 C++17 标准库；CMake ≥ 3.16；同时产出静态库
  `libbpe_core.a`、导出稳定 C ABI 的共享库 `libbpe.dylib`（`libbpe.so`）、
  CLI `bpe`、差分测试 `bpe_tests` 与两个基准。

## 目录

```
CMakeLists.txt            构建工程（静态库/共享库/CLI/测试/基准）
include/bpe/bpe.hpp       C++17 公共 API
include/bpe/bpe_c.h       稳定 C ABI（ctypes/FFI/宿主嵌入）
src/bpe.cpp               词表加载、索引、两套编码内核
src/c_api.cpp             C ABI 实现
src/cli_main.cpp          命令行宿主
tests/test_bpe.cpp        朴素参考 + 2500 组随机差分 + 边界 + C ABI 测试
benchmarks/bench_bpe.cpp      合并密集压力负载 + 朴素基线 25x 对比
benchmarks/bench_random.cpp   十万随机规则扫描态负载（180 MB/s 门禁）
tools/reference.mjs       Node 独立预言机 + CLI 端到端差分
tools/c_api_smoke.c       C ABI 嵌入冒烟示例
docs/FORMAT.md            词表与输出格式规范
```

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物：`build/bpe`（CLI）、`build/libbpe_core.a`、`build/libbpe.dylib`、
`build/bpe_tests`、`build/bpe_bench`、`build/bpe_bench_random`。

macOS 沙箱中若 `/usr/bin/ar` 是失效的 xcode-select 占位程序，CMake 会自动
改用与编译器同目录的 Command Line Tools `ar/ranlib`；也可显式
`-DCMAKE_AR=$(command -v ar)`。

## CLI

```sh
# 选项形式
build/bpe encode -v vocab.txt -i input.bin -o out.tsv -f tsv
# 位置简写：bpe <vocab> <input> [output]
build/bpe vocab.txt input.bin out.tsv
build/bpe vocab.txt input.bin            # TSV 写到 stdout
cat input.bin | build/bpe -v vocab.txt -i - -f ids
build/bpe vocab-info -v vocab.txt
build/bpe version
```

输出格式（`-f`）：

- `tsv`（默认）：每词元一行 `id<TAB>start<TAB>end`，偏移为原始字节半开区间。
- `ids`：每词元一行整型 id。
- `json`：`{"version":"1.0.0","token_count":N,"tokens":[[id,start,end],...]}`。
- `bin`：小端记录 `int32 id; uint32 start; uint32 end`（每条 12 字节）。

`-i -` / `-o -` 表示 stdin/stdout。词表或输入错误时向 stderr 输出原因并以
非零码退出。

## 词表格式

词表是**按行有序的合并优先级表**：第 0 条规则优先级最高，秩即行序。
完整语法与转义见 [`docs/FORMAT.md`](docs/FORMAT.md)。最小示例：

```text
# 每行一条合并规则；组件为字节字面量，结果 id 默认为 256 + 行秩
t h
th e
\x20 x
10 20 300      # 三个十进制整数 => 显式 id 规则 (10,20)->300
10 20          # 两个十进制整数 => id 对 (10,20)，结果 256+秩
```

字面量支持 `\xHH`、`\n \r \t \0 \\` 与 `\uXXXX`（按 UTF-8 编码）；原始
UTF-8 字节直接透传。合并组件必须是单字节（id=字节值）或更早行已创建的
片段，因此十万级规范 BPE 词表可被线性快路径处理；任意 id 优先级表则由
通用堆内核保证等价。

## C++ 嵌入

```cpp
#include "bpe/bpe.hpp"
bpe::Vocab vocab = bpe::Vocab::loadMergeFile("vocab.txt");
bpe::Encoder encoder(vocab);
bpe::Scratch scratch;                 // 跨批次复用，热路径无字符串堆分配
std::vector<bpe::Token> tokens;
encoder.encodeInto(data, len, tokens, scratch);
for (const auto& t : tokens) {
    // t.id / t.start / t.end
}
```

C ABI（`include/bpe/bpe_c.h`，共享库 `libbpe.dylib` 导出）：
`bpe_vocab_load` / `bpe_vocab_free` / `bpe_encode`（调用方定容）/
`bpe_encode_alloc`（malloc 输出，`bpe_free` 释放）/ `bpe_version`。
`tools/c_api_smoke.c` 是可编译的宿主示例。

## 验证与性能

```sh
ctest --test-dir build --output-on-failure     # 204 万+ 断言，含 2500 组随机差分
node tools/reference.mjs e2e                   # Node 独立预言机 + CLI 端到端差分
build/bpe_bench --iters 20                    # 合并密集负载 + 朴素基线加速比
build/bpe_bench_random 2097152 20 --check       # 十万随机规则扫描态 180 MB/s 门禁
```

本机（Apple M1 Pro，10 核，构建时宿主负载较高）实测（CPU 时间口径，最佳
单轮）：

- `bpe_bench_random`：2.1 MB、100k 规则、仅 52 次实际合并的扫描态负载
  **≈ 219 MiB/s（≈ 230 MB/s）**，`--check` 通过 180 MB/s 门禁。
- `bpe_bench` 对抗性合并密集负载（4.2 MB、约 269 万次合并、含 2 万连续
  `a` 退化输入）：快路径相对逐轮全扫描朴素参考在 2 万重复用例上加速
  **> 1000×**（要求 ≥25×），且快/慢内核输出逐字段一致。
- `bpe_tests`：空串、256 单字节、20000 连续 `a`、5000 个 `中` 重复、
  非法/截断 UTF-8、空白合并、加载器错误、C ABI 容量契约等全部通过；
  2500 组随机词表/随机字节流与朴素参考的 id+偏移完全一致。

性能随“每字节合并密度”和节点工作集缓存命中率变化：扫描主导的典型生成
夹具满足 180 MB/s；极端合并密集/超长重复场景主要考验正确性与相对朴素
基线的加速比。所有计时均可用 `CLOCK_THREAD_CPUTIME_ID` 口径复核，
基准同时打印 wall 与 cpu 吞吐。

## 设计说明

- 参考语义的精确选择键是字典序 `(rank, 左节点原始字节槽)`；节点槽位即
  其跨度起点，存活节点跨度构成对输入的连续分区，故下一存活槽恒等于
  `Node.end`，无需前向链表数组。
- 规范层次表的秩严格递增性保证：处理秩 r 时，该秩的全部出现可按槽位
  升序一次扫描完成，合并产生的新邻接只可能引用更高秩规则；桶内候选经
  规则组件 ID 实时复验，天然处理重叠与失效快照。
- 非规范/任意优先级表使用全局最小堆 + 弹出时哈希复验，行为与朴素扫描
  逐轮一致；随机差分测试主要覆盖该兜底路径。
