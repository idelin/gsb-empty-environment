# GSB C++20 流式词法状态机

## 任务约束

即时编译算子前端在增量接收大段计算内核源码流时，物理反斜杠续行、行注释、跨行块注释、井号预处理指令行边界以及带自定义分隔符的原始字符串字面量经常被切分在最刁钻的位置，例如反斜杠与回车换行之间、或原始字符串闭合分隔符匹配到一半又退回普通文本的边界。为 C++20 算子编译宿主设计一套无第三方依赖的可嵌入流式词法状态机，在增量拼接物理续行的同时保留每个词法单元对应的真实物理起止行号与字节偏移；进入原始字符串后准确匹配前置分隔符，遇到形似闭合但未完整匹配的字符前缀时安全回退为正文内容而不得错误退出字面量。状态机不得缓存整份内核源码，前瞻与分隔符暂存上限锁定在 16 千字节以内，必须确保单字节喂入、随机碎片喂入与整文件扫描生成的词法序列及物理位置映射逐项相等。

## 交付内容

- `include/gsb/streaming_lexer.hpp`：header-only、无第三方依赖的 C++20 流式词法状态机。
- `tests/test_streaming_lexer.cpp`：位置映射、刁钻切分、原始串回退、随机碎片等价性和穷举短序列测试。
- `tools/gsb_lex_cli.cpp`：可扫描文件或标准输入的命令行演示。
- `CMakeLists.txt`：C++20、INTERFACE 库、CLI 与 CTest。

## 快速使用

```cpp
#include "gsb/streaming_lexer.hpp"

using namespace gsb::lex;

StreamingLexer lexer(LexerOptions{
    /* emitWhitespace */ true,
    /* emitComments */ true,
    /* classifyKeywords */ true,
    /* allowDollarIdentifier */ true,
});

lexer.feed(chunk1);
auto completed = lexer.takeTokens(); // 可在每个 chunk 后 drain
lexer.feed(chunk2);
lexer.finish();
auto tail = lexer.takeTokens();
```

也可以传入 `StreamingLexer::TokenCallback`，让每个完成的词法单元立即交给宿主，而不是保留在输出向量中。

`Token::span.start.offset` 与 `Token::span.end.offset` 是从零开始的物理字节偏移；`line` 为从 1 开始的物理行号，`column` 为按字节计算的列。`span.end` 是排他边界。跨物理续行的 token 会从首个物理字节连续覆盖到最后一个逻辑字节对应的物理边界，因此区间内包含被拼接删除的反斜杠和行结束序列。

## 状态机要点

- 物理游标独立维护字节偏移、行号和列号，并正确合并 `CRLF`；单独的 `CR` 也按行边界处理。
- 行拼接 FSM 只暂存一个待判定反斜杠，可安全处理 `\` 与 `CR`/`LF` 分块、`\` 与 `CRLF` 分块，以及 `\\\n` 中最后一个反斜杠参与续行的情况。
- 注释状态显式区分 `/*` 的起始星号与块注释内的闭合候选；`*` 与 `/` 可以位于不同 feed。
- `#` token 记录它是否位于仅含空白的逻辑行首，用于标识预处理指令起点；被续行删除的换行不会错误结束该逻辑行。
- 原始串先解析 `R"delimiter(` 或 `u8R"delimiter(` 等前缀，再构造 `)delimiter"` 闭合标记的 KMP failure 表。正文逐字节做 KMP 匹配；匹配到一半但后续字符不完整时，状态仅回退到最长合法后缀，已读前缀仍作为正文，绝不会提前退出字面量。
- 原始分隔符按 C++20 限制最多 16 字节；所有投机性前瞻/分隔符状态由 `kStreamingStagingLimitBytes = 16 * 1024` 约束，实际分隔符和匹配表远小于该上限。
- `feed(std::string_view)` 不保存输入片段，也不缓存整份源码；跨 chunk 状态只有少量 FSM 字段、KMP 匹配长度/failure 表和当前词法单元装配缓冲。

非法输入不会抛出异常：未终止注释/字符串/原始串和非法分隔符会生成带 `diagnostic` 的 `Error` 或 `terminated=false` 的词法单元，便于编译器前端恢复。

## 构建与验证

```sh
cmake -S . -B build
cmake --build build -j4
ctest --test-dir build --output-on-failure

./build/gsb_lex_cli path/to/kernel.cpp
printf 'R"x()xZ)x"\n' | ./build/gsb_lex_cli
```

测试会对同一源码比较整文件扫描、单字节喂入、固定碎片、多种随机碎片和边 drain 边扫描的结果，并逐字段比较 `TokenKind`、逻辑文本、物理 span、分隔符和诊断。当前测试还包含 41,371 个关键字母表短序列穷举、240 组随机边界语料和 2,000 组原始串闭合 oracle。
