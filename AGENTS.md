# AGENTS.md

本仓库是 Burroughs B6700/B7700 标签字隔离仲裁引擎的纯 C++17 实现，
源码位于 `include/b6700/`（header-only），测试在 `tests/`，示例在 `examples/`。

## 构建与验证

- 工具链：C++17 编译器（本机验证使用 Apple clang 21）与 CMake ≥ 3.16。
- 配置/构建（构建目录请放在 `$TMPDIR` 下，勿写共享 `/tmp`）：
  - `cmake -S . -B "$TMPDIR/b6700-build" -DCMAKE_BUILD_TYPE=Release`
  - `cmake --build "$TMPDIR/b6700-build" -j4`
  - `ctest --test-dir "$TMPDIR/b6700-build" --output-on-failure`
  - 直接运行：`"$TMPDIR/b6700-build/b6700_tests"` 与 `b6700_demo`
- 严格检查（可选）：`clang++ -std=c++17 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Werror -fsanitize=address,undefined tests/test_arbiter.cpp -o /tmp/...`（输出到 `$TMPDIR`）。

## 架构约定

- 所有仲裁逻辑集中在 `include/b6700/arbiter.hpp` 的 `b6700::TagArbiter`；
  `types.hpp` 定义标签/原因码，`word.hpp` 是 48+3 位字与各控制字位域，
  `memory.hpp` 是带标签平面的存储器，`stack.hpp` 是 `D0..D31` 显示文件与 MSCW 链。
- 新增安全规则时遵循“先完整校验、后提交状态”：拒绝路径不得修改任何状态，
  并在 `tests/test_arbiter.cpp` 中添加带 `snapshot()` 全等断言的用例。
- 仅使用 C++17 标准库；不要引入第三方依赖或网络拉取。
- 标签编码沿用 B6500/B6700/B7700 史实：Data=0、IRW/SIRW=1（stuffed 位区分）、
  Code/MSCW/RCW/TOSCW=3（2-bit subtype 区分）、DD=5、PCW=7；奇数标签为硬件
  控制标签，用户态不可写标签平面。
