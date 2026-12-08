神经符号规划宿主实时接收由模型流式生成的 S 表达式规则片段，语句中混杂多层圆括号列表、点对构造、含十六进制与反斜杠转义的双引号字符串、单行分号注释以及支持任意层数嵌套的块注释，而网络切片随时会把块注释定界符、转义序列或 UTF-8 字符截成两半。需要为 C++20 规划宿主开发不依赖第三方库的可导入增量解析状态机，以非递归迭代方式实时输出列表起止、原子符号、点标记及完整转义字符串事件，并精确附带从 1 起算的行号、列号与字节偏移闭开区间。深层括号与块注释嵌套须受显式深度上限（最大 256 层）保护以防栈耗尽，注释内部任何定界符都不得提前泄露或切碎语法状态。保证逐字节、随机切分与整段文本产出的事件流及行列位置全等，总常驻内存控制在 64 千字节以内且内存泄漏检测全部通过。

## 实现

- `include/gsb/sexpr.hpp`：零第三方依赖的 C++20 header-only 增量解析器。
- `include/sexpr_parser.hpp`：便于宿主直接包含的兼容入口。
- `src/gsb_sexpr.cppm`：C++20 命名模块 `gsb.sexpr`。
- `tools/sexpr_dump.cpp`：从标准输入读取片段并输出事件与位置的 CLI。
- `tests/`：位置、转义、注释、深度、切分等价、分配平衡和模块导入测试。
- `cmake/run_module_smoke.cmake`：在 Make 生成器下直接用 Clang 验证模块编译与导入。

## 事件与位置

事件类型为 `ListStart`、`ListEnd`、`Atom`、`Dot` 和 `String`。每个事件携带 `SourceSpan`：

- 字节区间是闭开区间 `[begin.offset, end.offset)`，偏移从 0 起算。
- 行号和列号从 1 起算；列按字节计数，保证逐字节切分后坐标可复现。
- 列表事件区间是对应括号单字节；点事件区间是 `.` 单字节。
- 原子事件的 `text` 与 `value` 都是原始原子字节。
- 字符串事件的 `text` 是含引号和原始转义的完整词法文本，`value` 是解码后的 UTF-8 字节。

## 增量用法

```cpp
#include "gsb/sexpr.hpp"

gsb::sexpr::EventCollector sink;
gsb::sexpr::IncrementalParser parser;

for (std::string_view chunk : network_chunks) {
  if (auto error = parser.feed(chunk, sink); error) {
    // error.kind, error.span, error.message
    break;
  }
}

if (!parser.error()) {
  auto error = parser.finish(sink);
}

for (const gsb::sexpr::Event& event : sink.events) {
  // event.kind, event.span, event.text, event.value
}
```

需要同步回调时可使用 `gsb::sexpr::makeEventSink`；回调中的 `EventView` 字符串视图仅在回调期间有效，需要保留时复制。

## 语法与流切分

- 圆括号深度上限为 256；第 257 层返回 `DepthLimit`。
- `;` 开始单行注释并延续到 LF。
- `#|` 与 `|#` 构成可嵌套块注释，深度上限同样为 256；注释中的括号、引号、分号和其他定界符均不产生事件。
- `#|`、`|#`、反斜杠转义、`\x` 十六进制序列和 UTF-8 多字节字符都有跨 chunk 待决状态；切分不重置全局偏移、行列、深度或词法模式。
- 字符串支持常见 C 风格转义、`\xHH`、`\uXXXX`、`\UXXXXXXXX`，普通 UTF-8 字节原样保留。
- 解析主循环完全迭代；256 层括号栈是固定 `std::array`，没有递归下降或随嵌套增长的调用栈。
- `sizeof(IncrementalParser)` 实测为 4368 字节；解析器不缓存整段输入，只保留当前词法缓冲和有界控制状态。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
ctest --test-dir build --output-on-failure
./build/sexpr_dump < examples/rules.sexpr
```

Sanitizer 构建：

```sh
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug -DGSB_ENABLE_SANITIZERS=ON
cmake --build build-san -j4
ctest --test-dir build-san --output-on-failure
```

验证内容包括精确位置、转义解码、注释嵌套、256 层边界、2000 组随机输入的整段/逐字节/随机分区等价、分配计数平衡，以及 `import gsb.sexpr` 冒烟。
