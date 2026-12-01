# tailer-engine — C++17 日志文件尾追 / 多行合并 / 断点续传缓冲库

面向宿主机日志采集 Agent 的可导入静态库。零外部依赖（仅 C++17 标准库与
Linux/POSIX 系统调用），使用
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 全量编译通过（干净构建
零警告），自带 29 个单元测试 / 344 项断言，`ctest` 全绿。

## 能力与需求对应

- **轮转处理（Rename/Create 新 inode）**：每轮 `poll()` 对监听路径 `stat`，
  发现 `st_ino` 变化即判定轮转。切换前先用旧句柄 `pread` 把旧 inode 尾部
  读到 EOF，并 `flush` 解析器残留事件，再打开新路径；旧代批次全部先入队，
  新代批次后入队，保证“先读完旧句柄尾部再无缝切换”，顺序确定、零重复、
  零漏行。
- **原地截断（CopyTruncate）**：双信号检测——
  1. 当前文件大小 `< 已读偏移`；
  2. 文件头前 256 字节指纹变化。
  指纹为两段独立 FNV-1a-64（128 bit）。检测使用“捕获的头部样本必须仍是
  当前头部前缀”的稳定前缀规则：文件初始小于 256 字节、追加增长越过窗口时
  不会误判截断（纯哈希窗口会伸长导致误重置）。命中后先交付已读旧代残留，
  再以新 `(inode, fingerprint)` 从偏移 0 重读。
- **流式多行合并**：`LineParser` 按“首行模式（内置时间戳规则，可注入
  谓词）+ 缩进（空格/Tab）+ 续行前缀（`Caused by:`、`Suppressed:`、
  `\tat ` 等）”把跨任意分片边界的异常堆栈合并为单条 `LogEvent`；偏移量
  按字节精确记账（含 CRLF）。强制 `maxEventBytes` 上限（超界在事件边界
  切分，超长单行硬切并置 `truncated`）与 `flushTimeoutMs` 挂起超时
  （`tick()` 强制冲刷尾部完整事件/无换行残行），杜绝无尾行卡死。
- **内存 + 模拟磁盘双层环形缓冲**：`RingBuffer<T>` 为定容 FIFO 内存环；
  `DiskRingBuffer` 是基于 `IDiskStore` 的定槽持久环，提供
  `MemoryDiskStore`（模拟磁盘，确定性测试）与 `FileDiskStore`（真实
  文件 + `pread/pwrite/fsync`）。`TieredOutputRing` 先内存后磁盘、
  溢出按序落盘、双层满时返回失败由上层 outbox 重试（背压不丢数据）。
- **Ack-based Checkpoint**：批次是确认单位，支持整批 `ackBatch(id)` 与
  逐事件 `ackEvent(seq)`（批内事件全部确认才算批次完成）。`AckManager`
  按 `(inode, fingerprint)` 维护按偏移顺序的待确认批次，乱序 Ack 时只推进
  最长连续已确认前缀，后续已 Ack 批次在缺口闭合时合并推进；每次推进立即
  原子重写 `checkpoints.dat`（临时文件 + `rename` + fsync）。重启后
  `Tailer` 以当前 `(inode, fingerprint)` 查持久化位点并从该行对齐偏移精确
  恢复。投递语义为 at-least-once：未 Ack 的尾部在重启后重放，保证零丢失。

## 目录结构

```
include/tailer/
  types.hpp         公共类型/配置/时钟 (Fingerprint, CheckpointKey, Event, Batch, Config)
  fingerprint.hpp   FNV-1a 128bit 指纹与 hex
  file_util.hpp     stat/mkdir/原子写/PosixFile(pread)/FileDiskStore 依赖的 POSIX 封装
  line_parser.hpp   流式跨分片多行合并器（字节上限 + flush 超时）
  ring_buffer.hpp   内存定容环形队列
  disk_ring.hpp     IDiskStore + MemoryDiskStore(模拟磁盘) + FileDiskStore + DiskRingBuffer
  batch_codec.hpp   Batch 二进制序列化（磁盘环记录）
  checkpoint.hpp    CheckpointStore(持久化) + AckManager(乱序合并/连续推进)
  output_ring.hpp   TieredOutputRing（内存环 + 磁盘环协调）
  tailer.hpp       Tailer 引擎门面 + decideGeneration 纯决策表
src/tailer.cpp      Tailer 实现与 SteadyTimeSource
tests/              自研零依赖迷你测试框架 + 7 个测试文件（29 个用例）
examples/basic_tail.cpp  命令行尾追示例
CMakeLists.txt      静态库 tailer + tailer::tailer 导入目标 + 测试 + 示例 + install/export
```

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行：./build/tailer_tests
```

严格标志已在 CMake 中对库、测试、示例统一施加：
`-std=c++17 -Wall -Wextra -Wconversion -Werror`（`CMAKE_CXX_EXTENSIONS=OFF`）。

安装为可导入包（可选）：

```bash
cmake --install build --prefix /path/to/install
# 下游：
find_package(tailer REQUIRED)
target_link_libraries(my_app PRIVATE tailer::tailer)
```

## 快速使用

```cpp
#include "tailer/tailer.hpp"

int main() {
    tailer::TailerConfig cfg;
    cfg.path = "/var/log/app.log";
    cfg.stateDir = "/var/lib/tailer/state";      // checkpoints.dat + spool-ring.dat
    cfg.readChunkBytes = 64 * 1024;
    cfg.parser.continuationPrefixes = {"Caused by:", "Suppressed:", "\tat "};
    cfg.parser.maxEventBytes = 256 * 1024;
    cfg.parser.flushTimeoutMs = 2000;

    tailer::Tailer tailer(cfg);                   // 默认 SteadyTimeSource + 真实磁盘环
    for (;;) {
        tailer.poll();                            // 扫描/轮转检测/读取/合并/入环
        tailer::Batch batch;
        while (tailer.fetchBatch(batch)) {        // 内存环优先，其次磁盘环
            for (const auto& ev : batch.events) {
                std::cout << ev.text << '\n';     // 已合并的完整事件
            }
            tailer.ackBatch(batch.id);            // 全部消费后确认 -> 推进持久位点
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}
```

确定性测试可注入 `tailer::ManualTimeSource` 与 `std::make_shared<MemoryDiskStore>(...)`。

## 测试覆盖（`tests/`）

- `test_core.cpp`：指纹稳定性/区分度、`decideGeneration` 决策表、头部前缀稳定规则、
  内存环 FIFO/回绕/满则拒写、模拟磁盘环回绕与重开恢复、真实文件磁盘环重开、Batch 编解码。
- `test_multiline.cpp`：1/2/3/7/64 字节分片下异常栈精确合并、跨 feed 续行、
  `flush_timeout`（完整事件/无换行残行/残行续片）、最大事件字节切分与超长行硬切。
- `test_ack.cpp`：乱序 Ack 合并到连续高水位、增量推进、事件级 Ack 完成批次、
  多 key 独立水位、检查点文件原子格式重载。
- `test_rotation.cpp`：rename/create 轮转竞争（rename 后旧 inode 仍被追加、
  新 inode 重建），断言旧句柄尾部先读完、批次按代分组有序、token 全序列
  `0..17` 无重复无遗漏、两代位点分别精确落盘；以及轮转后空闲幂等。
- `test_truncate.cpp`：CopyTruncate 尺寸收缩信号 + 指纹重置（同 inode 新 key、
  旧位点不动、新代从 0）、尺寸越过偏移时的纯指纹信号、小于 256 字节文件增长
  越过窗口不误重置的回归、全新文件从 0 读。
- `test_recovery.cpp`：全部连续确认后重启仅回放后缀（精确位点、零重复）；
  仅前两批乱序连续确认后崩溃重启，回放 `8..29` 且跨进程并集覆盖 `0..29` 零丢失；
  停机期间轮转后新进程直接跟随新 inode。
- `test_ring_tier.cpp`：内存 2 槽 + 模拟磁盘 8 槽溢出保序与 tier 模式复位、
  双层满背压后重试不丢批、Tailer 注入模拟磁盘且内存容量为 1 时 12 批次全序交付。

## 语义说明

- `LogEvent::startOffset/endOffset` 为文件绝对字节偏移，`endOffset` 行对齐
  （含换行），是检查点推进的安全水位；解析器内部可能持有的无换行残片不进入
  已确认位点，重启后从行对齐位点重读即可补齐。
- 引擎为单线程驱动模型（`poll`/`fetchBatch`/`ack` 由同一 Agent 循环调用）；
  检查点写入为原子替换，崩溃不会产生撕裂文件。
- 磁盘环默认在 `stateDir/spool-ring.dat` 以稀疏文件预分配固定槽；检查点为
  `stateDir/checkpoints.dat` 行文本格式（`CKP1 <inode> <fp16h1> <fp16h2> <offset>`）。
