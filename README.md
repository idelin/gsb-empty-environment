# pdbx-star

零外部依赖的 C++20 流式 PDBx/mmCIF / STAR 1.1 解码库。它面向 GB 级连续文本流，
按小块增量喂入，不保存整个文件，也不把超长 `loop_` 表物化为行对象数组。

## 能力

- 增量解析大小写无关的 `data_<block>`、`LOOP_`、`SAVE_<frame>` 与 `save_`。
- 解析 `#` 注释、`_tag value` 键值对和 `loop_` 多列循环表。
- 按 STAR 1.1 上下文规则处理单/双引号：闭合引号后必须是空白或输入结束；
  引号后紧跟非空白字符时，该引号作为内容保留。
- 处理行首 `;` 定界的多行文本块，保留文本行中的前导空格和字节内容。
- 区分未加引号的 `.`（Missing）与 `?`（Unknown）；引号或分号中的 `.`、`?`
  仍是普通文本。
- 循环单元格逐个事件输出；每填满一列数立即输出一条完整记录事件。
- 报告孤立值、缺失值、重复标签、循环列数不整除、无标签循环、未闭合引号、
  截断文本块和超长 token，并给出 1-based 行列与 0-based 字节偏移。
- 引号跨行等局部词法错误后进入恢复状态，忽略当前损坏 `data_` 块的剩余内容，
  在下一个合法 `data_` 块恢复事件产出。
- 任意分片边界都保持与整段输入相同的事件、位置和计数；测试覆盖每个两刀切分点
  以及 1/2/3/4/7/13/64/257 字节分片。

## 构建与测试

要求支持 C++20 的编译器和 CMake 3.16+；没有第三方依赖。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

生成的目标包括：

- `pdbx_star`：静态库，CMake 别名 `pdbx_star::pdbx_star`。
- `star_decode`：流式 CLI，默认输出 JSONL 循环记录，也支持 `--format tsv`。
- `star_bench`：文件解析吞吐与 `getrusage` 峰值 RSS 测量。
- `star_link_example`：最小链接和 `RowCollector` 示例。
- `star_tests`：语法、错误恢复、分片等价和百万行循环测试。

安装：

```sh
cmake --install build --prefix /path/to/install
```

## CMake 链接

在你的 CMake 工程中使用 `add_subdirectory`：

```cmake
add_subdirectory(path/to/pdbx-star)

add_executable(my_importer main.cpp)
target_link_libraries(my_importer PRIVATE pdbx_star::pdbx_star)
target_compile_features(my_importer PRIVATE cxx_std_20)
```

也可以直接把 `src/star_parser.cpp` 加入目标，并把 `include/` 加入头文件搜索路径。

## 流式 API

核心接口是 `pdbx::star::Parser` 与 `pdbx::star::StarEventHandler`。所有事件中的
`string_view` 只在回调期间有效；需要保留时应复制。

```cpp
#include "pdbx/star/row_collector.hpp"
#include "pdbx/star/star_parser.hpp"

using namespace pdbx::star;

int main() {
  RowCollector collector([](const LoopRowEvent& row) {
    // row.cells[i].text 是当前一行第 i 列；回调返回后失效。
    for (const LoopCell& cell : row.cells) {
      // 逐行写入数据库或输出，不在内存中累积整张表。
    }
  });

  Parser parser(&collector);

  std::string chunk;  // 可以是网络、管道或文件读取缓冲区
  while (read_next_chunk(chunk)) {
    parser.feed(chunk);
  }
  parser.finish();

  const ParseCounters& stats = parser.counters();
  // stats.loop_records、stats.empty_data_blocks、
  // stats.truncated_text_blocks、stats.diagnostics 等。
}
```

需要更底层的零拷贝单元格事件时，直接派生 `StarEventHandler` 并实现
`on_loop_start`、`on_loop_cell`、`on_loop_record` 和 `on_loop_end`。
`RowCollector` 只是把同一行的单元格聚合为 `LoopRowEvent` 的便捷适配器。

诊断通过 `on_diagnostic` 推送；`Diagnostic::location` 是发现位置，
`Diagnostic::token_location` 通常是相关 token 或块头起点。`Parser::last_diagnostic()`
保存最近一条诊断。

## CLI

```sh
# 每个完整 loop 记录输出一行 JSONL
./build/star_decode structure.cif > records.jsonl

# 输出转义后的 TSV；. 与 ? 保留为原始单元格文本
./build/star_decode --format tsv structure.cif

# 自定义读取分片并输出计数到 stderr
./build/star_decode --chunk 65536 --stats structure.cif

# 从标准输入读取
cat structure.cif | ./build/star_decode
```

存在诊断时 CLI 向 stderr 打印错误码、消息、行列和偏移，并以状态码 2 退出；
合法文件返回 0。

## 基准验证

仓库附带零依赖 Node 数据生成器，可生成接近真实原子坐标表的 12 列循环流：

```sh
node tools/generate_benchmark.js star-large.cif 6000000
./build/star_bench star-large.cif 65536 --events
```

在本次开发环境的一次 Release/`-O3` 验证中，文件为 443,855,947 字节，
包含 6,000,000 行、72,000,000 个循环单元格；64 KiB 分片的最佳实测吞吐约
335 MB/s 十进制，`ru_maxrss` 约 1.6 MiB。共享主机负载较高时单次数值会波动，
但解析路径不缓存整张表，常驻内存只取决于当前分片、一个循环标签列表和当前行适配器。

## 语义说明

- 行号从 1 开始，列号按字节从 1 开始；`offset` 是从流起点开始的 0-based 字节偏移。
- 文本块内容保留原始字节，换行按输入字节处理；独立开界 `;` 后紧跟的行结束符
  视为定界行结束符，不计入值；闭界 `;` 后的行结束符也不计入值。
- 库不做字典校验、数值转换或 DOM 建模；调用方按 `ValueSemantic` 和业务字典处理
  `.`、`?`。
- 输入按字节透明处理；非 ASCII 字节不会被拒绝，列位置按字节计数。

## 目录

- `include/pdbx/star/star_parser.hpp`：公共事件、类型和 `Parser` API。
- `include/pdbx/star/row_collector.hpp`：逐行聚合适配器。
- `src/star_parser.cpp`：分片词法/语法状态机。
- `tools/star_decode.cpp`：流式解码 CLI。
- `tools/star_bench.cpp`：吞吐与 RSS 基准。
- `tools/generate_benchmark.js`：基准数据生成器。
- `tests/test_star_parser.cpp`：功能、恢复、分片等价和百万行测试。
- `tests/fixtures/`：CLI 与解析夹具。
- `examples/link_example.cpp`：CMake 链接使用示例。
