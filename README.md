# F2FS 段分配、SSR、GC 与 Checkpoint 引擎

零外部依赖的 C++17 头文件与静态库实现，面向闪存文件系统引擎的段管理核心：

- 维护 SIT（`cur_valid_map` / `ckpt_valid_map` / `vblocks`）、NAT（`nid -> blkaddr` + 版本）与 SSA（物理块 -> `nid + ofs_in_node`）。
- 强制 Checkpoint 写时保护：SSR 与 LFS 都只使用 `cur_valid_map | ckpt_valid_map` 中为 `0` 的块。
- 6 条并发日志流（Hot/Warm/Cold × Node/Data），按空段水位在 LFS 与 SSR 之间切换，无空洞时触发前台 Greedy GC。
- GC 支持 Greedy 与 Cost-Benefit 选段，排除 6 条活跃写流所在段，迁移时同步原子更新 NAT、SSA 与源/目标 SIT。
- Checkpoint 快照提交与断电回滚恢复。

## 目录结构

```
include/f2fs/engine.hpp   公共头文件（库接口）
include/f2fs.hpp          汇总头文件
src/engine.cpp            实现
tests/test_engine.cpp     单元测试与一致性压力测试
CMakeLists.txt            构建、严格告警与 CTest 注册
```

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库与测试均以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。直接编译单个翻译单元：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -pthread -Iinclude -c src/engine.cpp
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -pthread -Iinclude \
    src/engine.cpp tests/test_engine.cpp -o f2fs_engine_tests
```

## 数据模型

### 地址与表

- 一个 Segment 固定 512 个 4 KiB Block；`blkaddr = segno * 512 + offset`。
- `SegmentEntry::cur_valid` 是当前有效位图，`ckpt_valid` 是上一次 Checkpoint 的有效位图快照。
- `vblocks` 必须等于 `cur_valid.count()`，`ckpt_vblocks` 必须等于 `ckpt_valid.count()`。
- NAT 记录 `nid -> blkaddr`、单调递增的 `version` 与有效标志。
- SSA 对每个物理块记录反向归属 `nid + ofs_in_node`；GC 迁移时保持 `ofs_in_node` 不变。
- 每个物理块还保存一个 64-bit payload 标签，用于验证 GC 迁移与回滚没有丢失块内容。

该引擎把一次逻辑写抽象为 `(nid, ofs_in_node)` 对应一个物理块：NAT 给出该 `nid` 的最新物理块，SSA 给出物理块的反向归属。该抽象保留了 F2FS 的 SIT/NAT/SSA 交叉校验关系，便于嵌入和测试。

### 六条日志流

`StreamId` 固定为 Hot/Warm/Cold × Data/Node：

```
HotData  WarmData  ColdData  HotNode  WarmNode  ColdNode
```

每条流有独立的当前段与写游标。段在首次绑定到流时记录 `kind`（Data/Node）与 `temperature`（Hot/Warm/Cold）。SSR 优先复用同 `kind` 且同温度的段；没有同温度空洞时，回退到同 `kind` 的任意温度段。

## 分配策略

需要为新块选择段时：

1. 当前流所在段仍有安全空洞：继续在该段顺序/跳洞分配。
2. `free_segments > lfs_free_segment_threshold`：LFS，取一个空段从 offset 0 顺序写。
3. 否则尝试 SSR：扫描非满旧段中 `cur_valid == 0 && ckpt_valid == 0` 的块。
4. 没有安全空洞时：
   - `enable_foreground_gc == false`：返回 `Status::NoSpace`，绝不覆写受保护块。
   - 否则执行前台 Greedy GC；迁移后提交一次 Checkpoint 释放受害段，再从该段 LFS 写入。

“空段”定义为 `vblocks == 0 && ckpt_vblocks == 0` 且不是任何活跃流的当前段。仅在当前周期变空、但旧 Checkpoint 仍认为有效的段不会进入空段池。

建议将 `lfs_free_segment_threshold` 设为至少 `1`，以便空段数为 0 时前台 GC 仍有目标段可用；阈值为 `0` 时，空段池耗尽后只能返回 `Status::NoSpace`。

## Checkpoint 保护不变量

核心规则：

```
SSR 可复用块  <=>  !cur_valid[offset] && !ckpt_valid[offset]
```

因此：

- 本周期刚失效、但旧 Checkpoint 中仍有效的块，在下次 Checkpoint 之前不可复用。
- 完全变空但 `ckpt_vblocks > 0` 的段，不会进入 LFS 空段池。
- 若某段只剩受保护空洞，SSR 会跳过它们；跳过次数累计在 `Stats::ssr_protected_skips`。
- 受保护块的 payload 保留到下一次 Checkpoint，以保证回滚后旧 Checkpoint 引用的数据仍然完整。

`is_block_free_for_allocation(blkaddr)` 直接实现上述位图谓词；`cur_valid_map(segno)` 与 `ckpt_valid_map(segno)` 可用于外部审计。

## GC 受害段选择与迁移

候选受害段必须满足：

- `0 < vblocks < 512`（有可回收失效块的非满段）；
- 已分配 `kind`；
- 不是当前 6 条活跃写流所在段。

两种评分均为“分数越高越优先”：

- Greedy：`score = -vblocks`，等价于选择最小 `vblocks`。
- Cost-Benefit：`u = vblocks / 512`，`score = (1 - u) / (2u) * age`，其中 `age = epoch - mtime`。

同分时按更小的 `segno` 选择，保证结果确定。

迁移流程：

1. 从空段池选择一个 GC 目标段（目标段必须两图全空）。
2. 先完整预校验受害段每个有效块的 SSA、NAT 回指、payload 与目标空闲块，任一不一致返回 `Status::Corrupted` 且不修改状态。
3. 预校验全部通过后一次性应用：目标段置位/源段清位、更新两侧 `vblocks`、更新 NAT 地址与版本、迁移 SSA、复制 payload。
4. 迁移后受害段仍受 `ckpt_valid` 保护，直到下一次 Checkpoint 才可复用。

整个操作在引擎互斥锁内完成；所有可能失败的检查都在写入前完成，因此迁移对外表现为原子操作。

## Checkpoint 与断电回滚

`checkpoint()` 执行：

1. 对每个段执行 `ckpt_valid = cur_valid`、`ckpt_vblocks = vblocks`。
2. `epoch++`，用于 Cost-Benefit 的 age。
3. 清理不再被当前 SIT 引用的旧 payload。
4. 刷新空段池（此时本周期释放的段才真正可复用）。
5. 深拷贝 SIT、NAT、SSA、流状态、payload、空段池与 epoch 到提交快照。

`recover()` 丢弃最后一次 Checkpoint 之后的所有修改，恢复上述快照，用于模拟断电回滚到旧 Checkpoint。回滚后 NAT、SSA、SIT、payload、流游标与空段池保持一致。

## 公共 API

```cpp
#include "f2fs/engine.hpp"

f2fs::Config config;
config.segment_count = 64;              // 64 * 512 个物理块
config.max_nids = 4096;
config.lfs_free_segment_threshold = 4;  // 空段数 > 4 时走 LFS

f2fs::Engine engine(config);            // 不可拷贝/移动，原地构造

const auto write = engine.write_block(42, 0, f2fs::StreamId::HotData,
                                      0x1122334455667788ULL);
if (write.status != f2fs::Status::Ok) {
  // Status::NoSpace 表示没有安全空洞且前台 GC 不可用
}

engine.checkpoint();                    // 提交

const auto nat = engine.nat_entry(42);  // nid -> blkaddr/version
const auto ssa = engine.ssa_entry(write.blkaddr);
const auto payload = engine.read_payload(42);

engine.recover();                       // 回滚到最后一次 Checkpoint

const auto report = engine.verify_consistency();
if (!report.ok) {
  // report.detail 给出不一致项
}
```

主要接口：

- `write_block(nid, ofs_in_node, stream, payload)`：逻辑写、COW 失效旧块、必要时触发 SSR/前台 GC。
- `free_nid(nid)`：失效该 `nid` 当前块，但不释放其 Checkpoint 保护。
- `checkpoint()` / `recover()`：提交与断电回滚。
- `run_gc(policy)` / `select_gc_victim(policy, &segno)` / `gc_score(segno, policy)`：GC 执行、选段与评分。
- `segment_info` / `stream_info` / `nat_entry` / `ssa_entry` / `cur_valid_map` / `ckpt_valid_map`：状态审计。
- `stats()`：LFS/SSR 段绑定次数、GC 次数、迁移块数、受保护空洞跳过次数、空/非满/满段计数。
- `verify_consistency()`：检查 SIT 计数、空段池、SIT↔SSA↔NAT 双向一致性、payload 与流状态。

所有公共操作由 `std::mutex` 串行化。`stats()` 是运行时诊断计数，不随 `recover()` 回滚。

## 测试覆盖

| 测试 | 验证点 |
| --- | --- |
| `lfs_and_tables` | 顺序 LFS、NAT 版本、SSA 反向映射、位图访问器 |
| `checkpoint_protected_bitmap` | 本周期失效块在 Checkpoint 前不可被 SSR 复用，旧 payload 完整；Checkpoint 后可复用 |
| `ssr_hole_reuse` | 非满段安全空洞复用 |
| `ssr_skips_protected_hole` | SSR 跳过受保护空洞并继续寻找后续安全空洞 |
| `empty_segment_protection` | 整段变空但仍受旧 Checkpoint 保护时，不进入空段池 |
| `ssr_temperature_preference` | Hot/Cold 流优先选择同温度段的空洞 |
| `gc_victim_selection` | Greedy 选最小 `vblocks`，Cost-Benefit 选出不同受害段 |
| `gc_migration_and_protection` | NAT/SSA/SIT/payload 同步迁移，受害段在 Checkpoint 前仍受保护 |
| `gc_excludes_active_streams` | 6 条活跃流所在段不作为 GC 受害段 |
| `checkpoint_rollback` | 回滚恢复 NAT、SSA、SIT、payload、流游标；连续两次 Checkpoint 回滚 |
| `recover_before_first_checkpoint` | 首次 Checkpoint 前断电回滚到构造时的空基线 |
| `recover_rolls_back_gc` | GC 后未 Checkpoint 即断电，回滚到 GC 前引用关系 |
| `six_streams` | 6 条流独立段、Node/Data 与 Hot/Warm/Cold 属性 |
| `foreground_gc` | 低水位无空洞时自动触发 Greedy GC 并完成写入 |
| `mixed_workload` | 3000 步混合写/失效/Checkpoint/GC 的一致性 |
| `randomized_workload` | 8000 步固定种子随机压力，周期性全量一致性检查 |
| `invalid_arguments` | 越界 `nid`/流/段与空指针参数 |
