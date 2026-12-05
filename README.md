# CBT Dirty Bitmap Replication Engine

零外部依赖的 C++17 块存储变更块追踪（Changed Block Tracking, CBT）与增量同步计划库。
库维护按可配置块粒度压缩的脏块状态、快照差异链、在线扩容标记、快照删除合并，
以及带 `IN_USE` 标记和校验和的崩溃恢复协议。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和测试目标均使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

测试程序也可直接运行：

```bash
./build/cbt_tests
```

## 核心语义

- 块粒度由构造参数配置，例如 `64 * 1024`。任意字节区间写入都会覆盖所有相交块，
  起始块向下对齐、结束块向上对齐；输出区间以块边界和卷尾为界。
- 每个块有两种变更状态：`Data`（普通写入，传输实际块数据）和 `Zero`
  （`TRIM`/`ZERO` 打洞，生成 `is_zero=true` 的零化/丢弃计划）。
- `S_0` 是引擎初始化时的隐式基线；`createSnapshot()` 返回从 `1` 开始的单调快照 ID。
  创建快照时，当前活跃位图被移动为该快照的不可变差异位图，并立即安装新的空白活跃位图。
- `diffSnapshots(from, to)` 合并 `(from, to]` 中存活快照的位图，按时间顺序组合块状态，
  再把相邻且状态相同的块压缩为 `ChangeRange{offset, length, is_zero}`。
- 删除中间快照时，其脏位图会合并进链表中的下一个存活快照；删除最后一个快照时合并进当前活跃位图。
  脏位按位 OR；同一时刻类型冲突时，较晚区间的 `Data/Zero` 状态优先，避免把后续写入误判为零洞。
- 在线扩容只把扩容事件记入当前活跃区间：全新块标记为 `Zero`，跨越旧卷尾的已存在边界块标记为
  安全的 `Data`。所有已有位图容器都会扩展到新几何，但不会把扩容事件回填到历史快照差异。
- 持久化文件包含魔数、版本、`IN_USE` 标志、几何/快照计数、payload 长度、
  FNV-1a payload 校验和及头部校验和。正常关闭时最终头部清除 `IN_USE`；
  若加载时发现 `IN_USE=1` 或校验和失败，引擎进入 `Invalidated`，所有差异查询返回整卷
  `(0, volume_size, false)` 并设置 `full_sync_required=true`。

## 快速示例

```cpp
#include "cbt/cbt_engine.hpp"

#include <cstdio>

int main() {
    using namespace cbt;

    CbtEngine engine(256ULL * 1024ULL * 1024ULL, 64U * 1024U);

    const uint64_t s1 = engine.createSnapshot();
    engine.write(0, 4096);
    engine.trim(64ULL * 1024ULL, 64ULL * 1024ULL);
    const uint64_t s2 = engine.createSnapshot();

    const DiffPlan plan = engine.diffSnapshots(s1, s2);
    for (const ChangeRange& range : plan.ranges) {
        std::printf("offset=%llu length=%llu is_zero=%d\n",
                    static_cast<unsigned long long>(range.offset),
                    static_cast<unsigned long long>(range.length),
                    range.is_zero ? 1 : 0);
    }

    engine.save("/var/lib/cbt/state.bin");
    RecoveryStatus recovery = RecoveryStatus::CleanShutdown;
    auto restored = CbtEngine::load("/var/lib/cbt/state.bin", &recovery);
    if (recovery != RecoveryStatus::CleanShutdown) {
        const DiffPlan full = restored->diffToActive(0);
        // 按 full.ranges 执行全量重同步。
        (void)full;
        restored->acknowledgeFullSync();
    }

    return 0;
}
```

引擎的所有公开方法都由内部互斥锁串行化，可被多个复制线程和快照线程并发调用；
`DirtyBitmap` 本身是无锁位图原语，通常通过 `CbtEngine` 使用。

## 测试覆盖

`tests/cbt_test.cpp` 是零外部测试框架的自包含测试程序，覆盖：

- 非对齐字节写入、跨块边界写入、`TRIM`/`ZERO` 与块类型覆盖。
- 多级快照 `(S_0,S_1)`、`(S_1,S_2)`、`(S_2,S_3)`、`(S_1,S_3)` 和 `(S_0,S_3)`。
- 删除中间快照、连续删除旧快照和删除最新快照到活跃位图的合并完整性。
- 删除合并中的 `Data/Zero` 时间顺序优先级。
- 64KiB 对齐扩容、非对齐卷尾扩容、历史快照差异不被扩容污染。
- 持久化往返、删除合并后落盘重载、`IN_USE=1` 断电降级、payload 校验和失败降级。
- 4 个写入线程与持续快照创建线程并发切换，最终全量块覆盖无丢失。

## 目录

- `include/cbt/types.hpp`：公共类型、计划结构、恢复状态和异常。
- `include/cbt/dirty_bitmap.hpp`：块位图、状态合并、区间压缩和序列化接口。
- `include/cbt/cbt_engine.hpp`：快照链、扩容、删除、差异查询和恢复 API。
- `include/cbt/persistence_format.hpp`：磁盘格式常量、小端编码和校验和。
- `src/dirty_bitmap.cpp`：位图实现。
- `src/cbt_engine.cpp`：引擎、持久化和恢复协议实现。
- `tests/cbt_test.cpp`：完整回归测试。
- `examples/cbt_demo.cpp`：可编译的最小嵌入用法示例。
