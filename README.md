# TOAST 行式存储引擎库（C++17）

面向定长 8KB 堆页的关系型行式存储引擎，自包含实现 PostgreSQL 风格的
TOAST（The Oversized-Attribute Storage Technique）编码、多列贪心瘦身调度、
行外切片存储、18 字节指针解析与按需局部读取。**零第三方依赖**，仅使用 C++17
标准库；全部目标以 `-Wall -Wextra -Wconversion -Wpedantic -Werror` 编译零告警。

## 能力与需求对照

| 需求 | 实现 | 测试 |
| --- | --- | --- |
| 四种列策略严格执行 | `StorageStrategy::{Plain,Extended,External,Main}`，调度器按策略约束动作 | `test_four_strategy_mixed_schedule`、`test_main_last_resort_and_gain_fallback`、`test_plain_never_offloaded_residual` |
| 多列贪心瘦身 | 超 `tupleThreshold`(默认 2000) 触发；压缩扫描按原始大小降序，行外化每轮取当前最大可缩减列，直到 ≤ `tupleTarget`(默认 2000) 或无可缩减列，返回 `ResidualOversized` | `test_greedy_descending_externalization_order` 等 |
| 最小压缩收益门禁 | `ToastConfig::minCompressionGain` 默认 `0.25`；收益不足（含不可压缩随机数据）放弃压缩、保留原始载荷 | `test_main_last_resort_and_gain_fallback` 场景 C/D、`test_pglz_roundtrip_and_ratio` |
| 18 字节行外指针 | `ToastPointer` 固定 18 字节：`magic(1)+algo(1)+raw_size u32+ext_size u32+value_id u32+toast_rel_id u32`（小端） | `test_pointer_wire_format` |
| 固定切片 + 复合键 | `ToastChunkTable` 按 `(chunk_id=value_id, chunk_seq)` 存储，切片大小 `maxChunkSize` 默认 `1996` | `test_chunk_splitting_and_range_reads` |
| EXTERNAL O(1) 区间子串 | `ToastEngine::readSubstring` 对未压缩外部值用 `offset/chunkSize` 定位首切片，仅加载覆盖 `[offset,offset+len)` 的切片；计数器验证单切片命中 | `test_engine_substring_boundaries`、`test_chunk_splitting_and_range_reads` |
| 更新复用 `value_id` | `ColumnInput::unchanged` 或 `updateRow(..., detectUnchanged=true)` 内容比对复用旧列；外部值 `retain` 增加引用，不写新切片（`insertCalls/chunksWritten` 计数断言） | `test_update_reuse_and_reference_cleanup` |
| 删除/更新引用清理 | `ToastChunkTable` 引用计数：行持有 1 个引用，复用 `retain`，`deleteRow` 逐指针 `release`；归零删除该 `value_id` 的全部切片 | 同上 |
| 自包含 LZ77/PGLZ | `toast::pglz` 控制字节 + 字面量/匹配项格式，哈希表 + 前向匹配，支持 3..273 匹配长度、1..4096 距离；严格越界校验 | `test_pglz_roundtrip_and_ratio`（含 30 万字节往返、最大偏移边界、截断/畸形流） |

测试共 12 个用例、约 294 项断言；另经 ASan+UBSan 构建与 6 万轮 PGLZ
模糊往返/变异测试验证。

## 目录结构

```
include/toast/
  types.h         常量、ToastConfig、StorageStrategy/ColumnKind/ErrorCode、ToastError、ByteView、LE 编解码
  pglz.h          PGLZ 风格 LZ77 压缩/解压 API 与收益判定
  pointer.h       18 字节 ToastPointer 与内联压缩信封 [algo:1][raw_size:u32][stream]
  chunk_store.h   独立 TOAST 关系：(chunk_id,chunk_seq) 切片表、引用计数、区间读、统计
  engine.h        ToastEngine：编码/更新调度、全值/子串读取、行生命周期、RowGuard
  row_codec.h     EncodedRow <-> 堆页元组镜像序列化（"TOASTROW" 格式）
src/              上述接口实现
tests/test_toast.cpp  自带零依赖断言框架的完整测试套件
examples/demo.cpp     端到端用法演示
CMakeLists.txt    静态库 toast + toast_tests(ctest) + toast_demo，严格告警
```

## 快速开始

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/toast_demo
```

只编译库并在自己的引擎中链接：

```cmake
add_subdirectory(path/toast-lib)   # 或直接链接静态目标 toast
target_link_libraries(my_engine PRIVATE toast)
```

## 核心 API 用法

```cpp
#include "toast/engine.h"
#include "toast/row_codec.h"
using namespace toast;

ToastEngine engine;  // 默认 2000/2000/1996、最小收益 0.25、TOAST rel id=1

std::vector<ColumnInput> row = {
    {StorageStrategy::Plain,   plainBytes,   false},  // 永不压缩/行外
    {StorageStrategy::Extended, bigText,     false},  // 先压缩，再行外
    {StorageStrategy::External, blobBytes,   false},  // 仅行外、不压缩
    {StorageStrategy::Main,     dataBytes,   false},  // 可压缩，行外最后手段
};
EncodedRow encoded = engine.encodeRow(row);

for (const EncodedColumn& col : encoded.columns) {
    if (col.kind == ColumnKind::External) {
        // col.pointer 即 18 字节指针；可 serialize() 写入元组
        Bytes wire = col.pointer.encode();
        (void)wire;
    }
}

// 按需子串（EXTERNAL 未压缩值只读取覆盖切片）
Bytes part = engine.readSubstring(encoded.columns[2], /*offset=*/5000, /*len=*/100);

// 模拟堆页持久化：序列化整行镜像 -> 落页 -> 反序列化 -> 经同一 TOAST 表解析
Bytes image = serializeEncodedRow(encoded);
EncodedRow restored = deserializeEncodedRow(ByteView(image));
Bytes value = engine.readColumn(restored.columns[2]);

// 行版本删除：释放其全部外部引用（复用共享的值在引用归零时才清理切片）
engine.deleteRow(encoded);
```

更新行并复用未修改的大字段：

```cpp
std::vector<ColumnInput> next = {
    {StorageStrategy::External, {}, /*unchanged=*/true},  // 直接复用旧 value_id
    {StorageStrategy::Plain,   newSmall, false},
};
EncodedRow updated = engine.updateRow(oldRow, next);   // 旧行仍需单独 deleteRow
// 或 engine.updateRow(oldRow, nextWithSameBytes, /*detectUnchanged=*/true)
```

所有权约定：`encodeRow`/`updateRow` 返回的 `EncodedRow` 对其中每个 External
指针持有一个引用；调用方须对每个行版本调用一次 `ToastEngine::deleteRow`
（或使用 `RowGuard`）。`updateRow` 复用列时会 `retain`，因此新旧两个行版本
各持一个引用；先删旧行不会影响新行读取，最后一个引用释放时切片才被删除。
反序列化得到的 `EncodedRow` 是只读指针视图，不持有引用，不应 `deleteRow`。

## 调度算法（与 PostgreSQL TOAST 语义对齐）

1. 计算整行存储尺寸 = 各列 `storedSize()` 之和：内联列为实际字节数（压缩列含
   5 字节信封头），外部列为 18。
2. 若 `size <= tupleThreshold`：不触发 TOAST，所有列原样内联（即使策略允许压缩）。
3. 压缩扫描：对 `EXTENDED`/`MAIN` 列按原始大小降序执行 PGLZ；仅当
   `(raw-compressed)/raw >= minCompressionGain` 且流更短时接受压缩，否则回退原始
   载荷。`EXTERNAL`/`PLAIN` 不压缩。
4. 行外贪心循环（`size > tupleTarget`）：
   - 候选一：未行外的 `EXTENDED`/`EXTERNAL` 列，取当前存储尺寸最大者，
     将其当前表示（压缩流或原始字节）按 `maxChunkSize` 切片写入 TOAST 表，
     列替换为 18 字节指针；
   - 候选二（仅当候选一为空）：`MAIN` 列作为最后手段按同样规则行外；
   - 无候选则停止，状态为 `ResidualOversized`（典型原因是 `PLAIN` 大块无法处理）。

策略细节：`PLAIN` 全程零动作；`EXTENDED` 压缩结果同时用于内联与行外
（指针 `algo=Pglz`、`ext_size` 为压缩流长度）；`EXTERNAL` 恒为原始未压缩切片，
因此支持随机区间的切片局部读取；`MAIN` 先压缩，且只有在其他可处理列均已处理
后仍超目标时才行外。

## 线格式

- **TOAST Pointer（18 字节，小端）**：`[0] magic=0x54`、`[1] algo(0=none,1=pglz)`、
  `[2..5] raw_size`、`[6..9] ext_size`、`[10..13] value_id`、`[14..17] toast_rel_id`。
- **PGLZ 流**：控制字节（8 个标志位，LSB 先）+ 至多 8 个条目；标志 0 为字面量，
  标志 1 为匹配 `b0 b1 [b2]`，距离 = 1 + 12 位编码值（1..4096），长度
  3..17 用 4 位长度码，码 15 时附加 1 字节扩展（长度 18..273）。
- **元组镜像**：`"TOASTROW"` magic + `version u16=1` + `count u16`，每列
  `strategy u8 / kind u8 / inlineAlgo u8 / rawSize u32`，外部列跟 18 字节指针，
  内联列跟 `payloadLen u32 + payload`。

## 验证

- `cmake --build build`：严格告警零警告（已用 g++ 15.2 验证 Debug/Release）。
- `ctest`：12 个测试用例全部通过。
- 可选消毒构建：
  ```bash
  cmake -S . -B build-asan -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g"
  cmake --build build-asan -j
  ASAN_OPTIONS=detect_leaks=0 ./build-asan/toast_tests
  ```
- `./build/toast_demo` 打印一次四策略混合行的真实调度结果与单切片命中计数。

## 非目标

本库提供可嵌入的编码/切片/读取核心与内存 TOAST 表模型；不包含堆页管理、
WAL、MVCC 与持久化 B-tree 索引——`ToastChunkTable` 的复合键映射可直接替换为
引擎自己的 `(chunk_id, chunk_seq)` 持久化表，`ToastPointer` 线格式保持不变。
