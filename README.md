# CLOCK-Pro 缓冲池页面替换引擎

零外部依赖、可嵌入的 C++17 CLOCK-Pro 页面替换引擎。引擎只负责替换元数据
（环形链表、三根时钟指针、冷热/测试状态、配额），页面帧与磁盘 I/O 由嵌入方
缓冲池持有，通过回调接入脏页刷盘。

## 特性

- 单一侵入式环形链表 + 哨兵节点，三根指针永不悬空（无裸 `nullptr` 遍历）。
- 严格维护三类节点：驻留热页、驻留冷页、非驻留测试页（Non-resident Cold Page）。
- 上限约束：驻留页数 `<= M`，非驻留测试页数 `<= M`，冷热目标配额 `1 <= m_c <= M`。
- 三指针协同推进，语义对齐 Jiang/Chen/Zhang USENIX ATC'05 论文及 CLOCK-Pro+
  的 Adapt() 形式化规则。
- 自适应配额 `m_c`：测试期内命中则升、测试期过期未再访问则降。
- 脏页同步刷盘回调、Pinned 页多引用锁定保护（任何指针都跳过固定页）。
- 头文件可直接 `#include` 嵌入；同时提供 CMake 静态库目标。

## 目录结构

```
include/clockpro/clockpro.h   核心引擎（零依赖，header-only 可用）
src/clockpro.cpp              静态库锚点与常用整数 Key 显式实例化
tests/                        零依赖测试框架 + 26 个测试（含 ASan 压测）
examples/buffer_pool_demo.cpp 缓冲池集成示例（帧管理 + 刷盘 + pin/unpin）
```

## 三指针与配额语义

| 指针 | 职责 |
| --- | --- |
| `HAND_hot` | 顺时针扫描，清除热页引用位；对未引用且未固定的热页降级为冷页，使冷区向 `m_c` 靠拢；途中遇到测试节点先交由 `HAND_test` 回收。 |
| `HAND_cold` | 顺时针扫描寻找替换帧。引用冷页获二次机会：首次复用开启测试期，测试期内再复用则晋升热页并调高 `m_c`；未引用、未固定冷页被淘汰，处于测试期者保留为非驻留测试节点，其余直接离环。固定页一律跳过。 |
| `HAND_test` | 回收最旧的非驻留测试页，终止其测试期并调低 `m_c`；同时负责把测试节点数压回 `<= M`。 |

配额 `m_c` 自适应（论文 4.4 节），始终夹在 `[1, M]`：

- 冷页在测试期内被再次访问（驻留晋升或非驻留测试命中）→ `m_c++`。
- 冷页走完测试期仍未被访问，被 `HAND_test` 清理 → `m_c--`。

## 指针不变量（`check_invariants` 全量核验）

- 哨兵 `prev/next` 与每个节点双向链接闭合，无悬空链接。
- 哈希索引条目数 == 环上三类节点计数之和，且每个环节点都能在索引中找到属主。
- 热节点不带测试标记；测试节点必带测试标记且不脏、不固定。
- 驻留总数 `<= M`、测试节点数 `<= M`、`m_c` 在 `[1, M]`。
- 每根指针要么指向哨兵（该状态节点不存在），要么指向状态匹配的存活节点。

## 快速上手

```cpp
#include "clockpro/clockpro.h"

clockpro::ClockProEngine<uint64_t> engine(1024);  // M = 1024 帧
engine.set_writeback_callback([&](const uint64_t& page_id) {
    disk.flush(page_id);  // 脏页淘汰前同步刷盘
});

auto r = engine.touch(page_id);                 // 命中/准入/测试命中晋升
if (r == clockpro::AccessResult::NoEvictablePage) {
    // 池满且所有驻留页都被 pin，嵌入方应稍后重试
}
engine.pin(page_id);                            // 固定，替换器跳过该页
engine.mark_dirty(page_id);                     // 标记脏
// ... 使用页面帧 ...
engine.unpin(page_id);
```

嵌入方在 `Admitted` / `PromotedFromTest` 时分配/加载帧，在刷盘回调里释放帧；
完整示例见 `examples/buffer_pool_demo.cpp`。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/examples/buffer_pool_demo
```

开关：`CLOCKPRO_BUILD_TESTS`、`CLOCKPRO_BUILD_EXAMPLES`（默认均为 ON）。

测试覆盖：容量与三状态约束、测试期晋升、`m_c` 升降与边界、Pinned 全固定
拒绝准入、脏页刷盘、容量为 1、3 万次混合操作每步全量不变量核验，以及
256 页大扫描穿插热点访问的抗扫描污染断言。CI 另以
`-fsanitize=address,undefined` 运行以保证零指针悬空/无内存错误。

## 线程模型

引擎本身不加锁、单线程使用；多线程缓冲池请在分片或外层互斥锁内调用，
这也是 CLOCK-Pro 在真实系统（如 Pebble 分片缓存）中的常见嵌入方式。
