# PikeRegex — 零依赖 C++17 PikeVM 正则库

面向日志查询与路由引擎的可嵌入正则匹配库。解析用户正则后编译为 Thompson/Pike 风格
NFA 字节码，使用按优先级排序的线程表、每线程捕获偏移表和同状态去重，避免回溯引擎在
`(a+)+b`、`(a?){n}a{n}`、`(a*)*` 等模式上的指数级 ReDoS。

## 支持的语法

- 连接、选择 `|`，以及左优先的 Alternation 顺序。
- 捕获组 `(...)` 与非捕获组 `(?:...)`；组号按左括号出现顺序分配，`0` 表示整个匹配。
- 贪婪/非贪婪量词：`*`、`+`、`?`、`{m}`、`{m,}`、`{m,n}`，以及 `*?`、`+?`、`??`、`{m,n}?`。
- 字符类 `[a-z]`、`[^a-z]`、类内范围与转义；支持 `.`、`\d \D \w \W \s \S` 和常见转义。
- 锚点 `^`、`$`。默认按整串边界处理；`pike_regex::Options::line_anchors = true`
  可启用 `\n` 行边界。
- 字节导向匹配；UTF-8 文本可按字节匹配 ASCII 结构，但不提供 Unicode 码点/属性语义。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

CTest 包含：

- 基础语法、Alternation 左优先、嵌套/重复捕获组和贪婪/懒惰边界。
- `(a*)*`、`(a*)*b`、`(a*?)*b`、`()*` 等零宽循环边界。
- `(a+)+b`、`(a*)*`、`(a?){250}a{250}` 的耗时与结果检查。

命令行示例：

```bash
./build/pike_regex_cli '(a+?)(a+)' aaaa
./build/pike_regex_cli '([a-z]+)([0-9]+)' abc123 --full
```

开发期差分对拍使用本机 Python `re` 作为语义参照（Python 不是库依赖）：

```bash
python3 tests/fuzz_against_python.py
FUZZ_SEED=777001 FUZZ_CASES=1800 python3 tests/fuzz_against_python.py
PIKE_FULL=1 python3 tests/fuzz_against_python.py
```

## C++ API

```cpp
#include <pike_regex/pike_regex.hpp>

using namespace pike_regex;

Regex re(R"((\w+)@(\w+)\.([a-z]+))");
if (!re.valid()) {
    // re.error() contains a parse/compilation diagnostic.
}

std::string_view text = "contact: alice@example.com";
Match match;
if (re.search(text, match)) {
    auto whole = match.text(text, 0);       // "alice@example.com"
    auto user  = match.text(text, 1);       // "alice"
    auto domain = match.text(text, 2);      // "example"
    auto tld   = match.text(text, 3);       // "com"

    for (const Span& group : match.groups) {
        // group.begin / group.end are byte offsets; kNpos means unmatched.
    }
}

Match full = re.full_match("alice@example.com");
std::vector<Match> all = Regex(R"(\d+)").find_all("a12 b34");
```

- `Regex::search` 执行最左优先搜索；`start` 可指定扫描起点。
- `Regex::full_match` 要求整个输入匹配。
- `Regex::find_all` 返回非重叠匹配；零宽匹配后前进一个字节，避免死循环。
- `Match::span(group)` 中 `group == 0` 是整个匹配，`group >= 1` 对应捕获组。

## 实现要点

- Parser 生成 AST，Compiler 生成带 `Jump/Split/Save/Anchor/Char/Match/LoopEnter/LoopContinue`
  的 NFA 字节码；捕获动作在组进入/离开和量词迭代时写入线程自己的偏移表。
- 同步 Pike 扫描在每个输入边界维护有序线程表，并用 `seen[PC]` 对同一状态的低优先级线程去重；
  每边界最多处理固定数量 NFA 状态，扫描阶段最坏为 `O(N·P)`，其中 `P` 是编译后 NFA 规模。
- 搜索先由线性扫描 NFA 定位最左可行起点，再用优先级线程回放解析该起点的贪婪/懒惰与
  重复捕获槽位；计数循环帧和零宽进度保护防止 `(a*)*` 这类 ε/零宽循环无限展开。
- 库本身只依赖 C++17 标准库，不链接正则库或第三方组件。

## 目录

- `include/pike_regex/pike_regex.hpp`：公共 API。
- `src/pike_regex.cpp`：解析器、NFA 编译器、PikeVM 与匹配入口。
- `tests/test_pike_regex.cpp`：CTest 正确性与防 ReDoS 性能测试。
- `tests/fuzz_against_python.py`：可选的随机差分对拍脚本。
- `tools/pike_regex_cli.cpp`：命令行调试入口。
