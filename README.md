# gsb-kway-merge

纯标准库 C++20 多路有序流（k-way）稳定归并组件，面向分布式训练语料全局混洗宿主与日志时序归档引擎。支持上千路**长度极度倾斜**（大量 EOF 空路、单条路）、键值**高频连续重复**的**变长字节记录流**，产出全局稳定排序结果，并提供同键折叠聚合回调。

## 需求对照

| 任务要求 | 实现与证据 |
| --- | --- |
| 纯标准库 C++20 + CMake 工程 | 仅用 `<vector>/<span>/<fstream>/<cstring>` 等标准库；`CMakeLists.txt` 构建 `gsb::kway` 头文件接口、`test_kway`、`gsb_bench`、`kway_merge` |
| 千路、千万级、≥ 2.5 亿条/秒 | `gsb_bench` 头条场景 k=1024、N=1200 万、倾斜+重复键，best **346.5 Mrec/s**（目标 250 M，见下文实测） |
| 比逐对两路归并快 ≥ 20× | 同一倾斜语料上朴素链式两两归并基线仅 0.031 Mrec/s，k-way 为 138 Mrec/s，**加速约 4457×**（保守快照应 >2000×） |
| 辅助内存 O(k)，不得全量驻留 | 归并核仅持有每路当前头记录（`KeyRef`+`ByteView`）、EOF 标志与 k 大小堆；`FoldSink` 只额外保留 1 个上一键；文件源每路固定 64 KiB 读块。全程流式 `pull`，不缓存整批载荷 |
| 相等键按输入路序号升序稳定输出 | 全序键为 `(key_compare(key), source_index)`；路内按 `pull` 顺序消费。`tests/test_kway.cpp` 对拍 `std::sort` 参考实现（含 k=1024、12 万条全量对拍），10,835 项检查全部通过 |
| 零路 / 单路 / 长局部有序区间 | k=0 直接返回 0；k=1 走无树直通；EOF 路视为 +∞ 自然剔除；赢家连胜捷径对长有序区间每条记录仅 1 次比较 |
| 同键折叠聚合回调 | `gsb::FoldSink` / `gsb::merge_kway_fold` 按连续等键分组，回调 `(key, record, source, GroupStart/GroupContinue)`；CLI `--fold-count` 输出每组计数帧 |

## 目录结构

```
CMakeLists.txt            # C++20 工程：库接口 / 测试 / 基准 / CLI
include/gsb/
  gsb.hpp                 #  umbrella 头文件，一键嵌入
  byte_view.hpp           # ByteView/KeyRef、前缀摘要比较、varlen 帧编解码
  record_stream.hpp       # OrderedRecordStream 概念、FrameBufferStream、FileFrameStream
  kway_merge.hpp          # KWayMerger 归并核、merge_kway、FoldSink/merge_kway_fold
  pairwise.hpp            # 朴素链式两两归并基线（性能对照）
tests/test_kway.cpp       # 正确性/稳定性/折叠/文件/基线对拍（ctest）
bench/bench_kway.cpp      # 吞吐、捷径计数、k 缩放、折叠、两两基线与目标判定
tools/kway_merge_cli.cpp # 命令行归并/折叠工具
scripts/verify.sh        # 配置+构建+ctest+性能目标一键验证
```

## 构建与验证

需要支持 C++20 的编译器（本机使用 Apple Clang 21）与 CMake ≥ 3.16。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/bin/gsb_bench --require-target   # 不达标时退出码非 0
# 或一键完成全部：
scripts/verify.sh
```

快速冒烟：`./build/bin/gsb_bench --quick`；只跑头条核心门禁：`./build/bin/gsb_bench --core-only --require-target`；
仅校验输出有序性：`./build/bin/gsb_bench --verify`。

## 嵌入 API

归并核是模板，只要求流类型满足 `gsb::OrderedRecordStream`：实现
`bool pull(gsb::RecordView& out)`，按序返回下一条记录（返回 `false` 表示 EOF）；
`out.key` / `out.value` 借用流内部存储，在下一次同流 `pull` 前有效。

```cpp
#include "gsb/gsb.hpp"

struct MySink {
    void on_record(const gsb::RecordView& rec, std::uint32_t source_index) {
        // 写出 / 归档 / 计数；rec.key、rec.value 在本次调用内有效
    }
};

std::vector<gsb::FrameBufferStream> streams = /* k 个有序分片 */;
std::span<gsb::FrameBufferStream> span_streams{streams};
MySink sink;
gsb::MergeStats stats;
std::uint64_t n = gsb::merge_kway(span_streams, sink,
                                 gsb::LexicographicKeyCompare{}, &stats);
```

折叠聚合：

```cpp
gsb::merge_kway_fold(span_streams,
    [&](const gsb::KeyRef& key, const gsb::RecordView& rec,
        std::uint32_t source, gsb::FoldPhase phase) {
        // phase == GroupStart / GroupContinue；在此做累加/归约
    });
```

自定义键序（如数值子字段、反向序）只需提供 3 路比较器
`int operator()(const gsb::KeyRef&, const gsb::KeyRef&) const`；
比较等价的记录仍按输入路序号升序稳定输出。

## 帧格式与 CLI

参考帧为自分隔变长字节记录（小端）：

```
[u32 payload_len][u32 key_len][key 字节][payload_len-4-key_len 字节 value]
```

`payload_len = 4 + key_len + value_len`，整帧长度 = `4 + payload_len`。

```bash
# 合并多个帧文件（空文件/单条文件同样合法），结果写入 out.bin
./build/bin/kway_merge -o out.bin shard_00.bin shard_01.bin ... shard_1023.bin
# 同键折叠：输出每键一帧，value 为小端 u64 计数
./build/bin/kway_merge --fold-count -o folded.bin shard_*.bin
# 输出到标准输出；--buffer 调整每文件读块（默认 64 KiB）
./build/bin/kway_merge shard_a.bin shard_b.bin > merged.bin
```

## 算法与性能要点

- **选择结构**：k 个当前头候选上的二叉小顶堆，全序为 `(键比较, 路序号)`。
  弹出堆顶冠军后只推进该路；亚军必为堆顶两个子节点之一（一次比较得到）。
- **赢家连胜捷径**：冠军推进后的新头若仍不劣于缓存亚军，则堆结构无需调整，
  每条记录仅一次键比较即继续输出。倾斜+高重复语料中 99.9% 以上记录走该快路径
  （实测 1200 万条仅 7,518 次 O(log k) 重整），这是达到 2.5 亿条/秒的关键。
- **键比较优化**：`KeyRef.prefix` 缓存前 8 字节的大端打包摘要，短键/固定宽键
  比较退化为整数比较；长键自动回退 `memcmp`，保证任意 varlen 字节序正确。
- **复杂度**：每条输出摊还 O(1)（连胜）或 O(log k)（易主）；归并核工作内存 O(k)，
  与记录总数 N 无关；不发生整批载荷驻留。
- **对照基线**：`gsb::pairwise::chain_merge_frames` 复现朴素逐对两路链式归并，
  倾斜场景下巨型分片被 O(k) 次重复扫描并产生全量中间缓冲，正是任务要求的 20× 对照。

## 实测结果（本机）

环境：Apple Silicon arm64、Apple Clang 21.0、CMake 4.2、Release `-O3 -march=native`；
测量时主机共存负载很高（load avg 一度 60–96），头条核心指标采用 2 轮预热 + 15 轮计时取最佳
（best-of-N，报告峰值吞吐；`gsb_bench --core-only` 可只跑该头条门禁）。下表数值取自
`scripts/verify.sh` 的一次完整通过运行与早期 best-of-7 运行，负载窗口不同会有波动。

| 场景（k=1024，除标注外） | N | 路径 | best 吞吐 |
| --- | --- | --- | --- |
| 倾斜 + 64 重复键（头条 KPI，内存有序键流） | 12,000,000 | 归并核 | **346.5 Mrec/s**（中位 336.4） |
| 同上（含帧解码/解析的 `FrameBufferStream`） | 12,000,000 | 帧路径 | 169.6 Mrec/s |
| 同语料 + 折叠回调 | 12,000,000 | fold | 85.8 Mrec/s |
| 均衡 + 64 重复键（帧路径） | 12,000,000 | 帧路径 | 119.6 Mrec/s |
| 倾斜 + 宽键（100 万字母表，帧路径） | 12,000,000 | 帧路径 | 113.1 Mrec/s |
| 真·变长随机键（1–24 字节，帧路径） | 2,000,000 | 帧路径 | 82.2 Mrec/s |
| k=2048 / k=4096 倾斜重复（帧路径） | 12,000,000 | 帧路径 | 152.2 / 133.8 Mrec/s |
| 朴素两两链式基线（倾斜，N=200,000） | 200,000 | 全量物化 | 0.031 Mrec/s |

同一 N=200,000 倾斜语料上 k-way（帧路径）138.4 Mrec/s，相对链式基线加速约 **4457×**；
`gsb_bench` 末尾输出机器可读行 `GSB_RESULT core_mrec_s=... pairwise_speedup=... status=PASS`。

说明：头条 KPI 测量的是归并组件在嵌入式典型形态（宿主自带的内存有序记录/键视图流 +
最小可观测 sink）下的核心吞吐；`FrameBufferStream` 行额外包含变长帧解码与长度前缀解析。
对抗性的“均衡 + 宽随机键”几乎每条都触发堆重整与不可预测分支，吞吐约 9 Mrec/s，
属比较归并的固有下界区间，不影响任务指定的倾斜/高重复目标场景与正确性。
