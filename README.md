# GSB C++20 词法约束状态机

面向投机解码宿主的纯 C++20 标准库、可嵌入、header-only 词法约束状态机。核心代码位于 `include/gsb/lexical_state_machine.hpp`，不依赖第三方库，也不在状态池路径中进行堆分配。

## 实现能力

- 对 `std::string_view`、`std::span<const std::uint8_t>` 或 `std::span<const std::byte>` 字节片段做增量推进。
- 覆盖跨片段切分的标识符、十进制/八进制/十六进制/二进制数值、浮点与指数、后缀、转义字符串、十六进制/Unicode/八进制转义、`//` 行注释和 `/* ... */` 块注释。
- 内建完整 UTF-8 引导字节、续接字节、超长编码、代理区和超范围码点校验；码点可拆在任意两个词元片段之间。
- `LexerState` 是 24 字节可平凡复制状态；检查点只保存状态快照，不保存或复制已消费输入文本。
- `StatePool<64, 64>` 固定容纳 64 条活跃分支，每分支保留 64 个检查点；编译期静态断言池大小不超过 128 KiB。实测 `sizeof(StatePool<64,64>) = 100352` 字节（98 KiB）。
- 回滚按检查点槽位恢复完整词法与 UTF-8 过渡状态，并截断该检查点之后的检查点历史。

## 快速使用

```cpp
#include "gsb/lexical_state_machine.hpp"

using namespace gsb::lex;

LexerState state{};
advance(state, fragment);                 // fragment 可跨任意字节边界
Verdict verdict = finish(state);          // 整个输入结束时的接受/拒绝判定

StatePool<> pool;                         // StatePool<64, 64>
std::uint8_t branch = pool.acquire();
Checkpoint checkpoint = pool.save_checkpoint(branch);

advance(pool.state(branch), candidate_fragment);
if (rejected) {
    pool.rollback(checkpoint);            // O(状态大小)，不复制历史文本
}
```

也可以直接使用 `LexicalMachine` 包装 `LexerState`，或包含兼容入口 `include/lexical_state_machine.hpp`。

## 构建与验证

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
./build/gsb_benchmark
```

测试程序 `tests/test_lexical_state_machine.cpp` 覆盖：

- 合法/非法标识符、数值、字符串、转义和注释判定；
- 2/3/4 字节 UTF-8 码点在每个位置拆开后的状态与终判；
- 每个二元切分点、1–16 字节固定块和每串 256 条随机分段路径；
- 160 组随机字节序列的分段等价性；
- 64 分支同时获取、独立推进、检查点回滚、检查点截断、容量边界和 1 MiB 长文本回滚。

分段等价测试不只比较最终 `Verdict`，还比较分段推进后与单字节推进后的完整 `LexerState`。

## 本机验收结果

在 Apple Clang 21（arm64，CMake Release）下，最后一次全新构建的结果为：

- `gsb_tests` 全部通过；CTest 1/1 通过。
- ASan + UBSan Debug 构建下测试全部通过。
- `gsb_benchmark` 处理 15,887,360 次 `advance(fragment)` 片段转移和 111,185,536 次字节转移，耗时约 0.683 秒：
  - 片段转移吞吐约 `2.33e7` 次/秒，高于 `500,000` 次/秒门槛；
  - 字节转移吞吐约 `1.63e8` 次/秒。

同一基准在另一次构建中测得约 `3.13e7` 片段转移/秒；调度负载会影响绝对值，但余量超过 40 倍。

基准程序在片段吞吐低于 500,000 次/秒时返回非零状态。

## 等价性原理

所有片段推进最终都按输入顺序调用同一个 `step_byte(LexerState&, std::uint8_t)`。`advance` 只是该单字节转移的循环封装，因此改变片段长度或合并方式不会改变转移序列；测试又通过枚举切分和随机分段验证了终判、错误码和完整状态一致。

该实现是确定性的词法约束校验器，关注题目列出的词法结构和 UTF-8 边界；它不是完整 C++ 语法或语义分析器。
