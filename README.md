# ljbcscan — LuaJIT 2.x 字节码静态漏洞检测库

纯 C++17 标准库实现的 LuaJIT 2.x 二进制字节码（`\x1bLJ` 原始转储）静态解析与
漏洞检测库。面向高性能边缘脚本沙箱宿主：在预加载第三方预编译字节码之前，对原始
字节流做严格的结构校验与操作数/跳转合法性检查，**不执行任何字节码**。

## 检测能力

解析流程覆盖 LuaJIT 2.1 经典转储格式：`1B 4C 4A` 魔数、版本号、标志位
（`BE=0x01` 大端指令、`STRIP=0x02`、`FFI=0x04`、`FR2=0x08` 双槽帧）、
ULEB128 计数原型头（`numparams / framesize / sizeuv / sizekgc / sizekn /
sizebc`）、32 位指令数组（按 BE 标志字节交换）、上值描述表、KGC 常量
（`BCDUMP_KGC_CHILD/TAB/I64/U64/COMPLEX/STR`）、`ULEB128_33` 数值常量，
以及非 STRIP 调试尾（最佳 effort 解析）。

| 攻击类别 | 结构化告警码 | 拦截要点 |
| --- | --- | --- |
| ULEB128 位移溢出/超长/非规范 | `ULEB_TOO_LONG` `ULEB_OVERFLOW` `ULEB_NONCANONICAL` | 有界移位 + uint64 累加 + 最小编码校验；覆盖 32 位 ULEB 与 ULEB128_33 |
| 原型截断 / 表长乘积溢出 | `TRUNCATED_STREAM` `LENGTH_PRODUCT_OVERFLOW` `COUNT_INVALID` | 所有块先做边界与 `count*stride` 乘积检查（含 32 位回绕判定） |
| 原型栈失衡 / 嵌套炸弹 | `PROTO_STACK_UNDERFLOW` `PROTO_STACK_RESIDUAL` `PROTO_DEPTH_LIMIT` `TOO_MANY_PROTOS` | 显式迭代原型栈（避免 C++ 递归爆栈）、深度/总数上限、残余帧报告 |
| 寄存器越界 | `REGISTER_OUT_OF_RANGE` | 按操作数模式校验 A/B/C/D 中所有寄存器槽 `< framesize`；`FUNCF*` 的 A 是帧大小，按格式豁免 |
| 上值越界 | `UPVALUE_OUT_OF_RANGE` | `UGET` 的 D、`USETV/USETS/USETN/USETP` 的 A 均 `< sizeuv` |
| 常量越界 | `CONST_INDEX_OUT_OF_RANGE` | 16 位 D 与 8 位 C 常量索引分别校验 `< sizekn` / `< sizekgc` |
| 非法指令 | `BAD_OPCODE` | 操作码超出 97 项标准 LuaJIT 2.1 BCDEF 表（`JMP=88` 与官方编号一致） |
| 非法跳转 | `JUMP_OUT_OF_RANGE` `JUMP_TARGET_INVALID` | `target = pc + 1 + (D - 0x8000)`；校验 `JMP/FORL/IFORL/ITERL/IITERL/LOOP/ILOOP/UCLO/ISNEXT` 目标在 `[0,sizebc)` 且目标操作码已知 |
| 头部/尾部异常 | `BAD_MAGIC` `TRUNCATED_HEADER` `BAD_VERSION` `BAD_FLAGS` `TRAILING_DATA` `DEBUG_INFO_TRUNCATED` | 魔数、版本（接受 1/2）、保留标志位、根原型后多余字节 |

每条告警（`ljbcscan::Finding`）携带稳定字符串码、严重级、流偏移、原型路径、
`pc`、原始指令字、操作数槽位、实际值/上限与表名，可序列化为 JSON。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

CTest 包含三个用例：

- `unit_tests`：`build/ljbc-tests`，19 组、132 项断言，覆盖
  ULEB 溢出/非规范、表长乘积溢出、原型栈下溢/残余/深度炸弹/平衡嵌套、
  A/B/C/D 寄存器越界、上值与 knum/kgc 越界、`JMP/FORL/ITERL` 越界与非法目标、
  大端、FFI/FR2 标志、非 strip 调试尾、JSON 与文件 API。
- `cli_corpus`：对 `tests/corpus/` 下 24 个手工构造的二进制样本运行
  `build/ljbc-scan --json`，按 `tests/corpus/expect.tsv` 比对期望告警码。
- `fuzz_smoke`：对语料变异 + 10 万组随机字节做扫描，验证无崩溃/越界。

语料可由 `build/ljbc-make-corpus tests/corpus` 重新生成（生成器与单测共用
`tests/ljbc_builder.hpp`）。

卫生验证：所有翻译单元以 `-Wall -Wextra -Wpedantic -Wshadow` 零警告通过；
`build-asan` 目录下使用 `-fsanitize=address,undefined` 运行单测与 10 万次
fuzz 均无报告。

## 库 API

```cpp
#include "ljbcscan/ljbc_scan.hpp"

using namespace ljbcscan;

ScanOptions options;            // 可调 max_proto_depth 等
ScanReport report = scan(data, size, options); // 或 scan(vector) / scan_file(path)

if (report.has_errors()) {
    for (const Finding& f : report.findings) {
        std::cerr << f.toString() << '\n';   // 人类可读
    }
    std::string json = report.toJson();       // 结构化输出
}
bool bomb = report.has(Code::ProtoDepthLimit);
```

库目标为静态库 `ljbcscan`，公共头仅依赖 C++17 标准库；`scan()` 对畸形输入
不抛异常（除 `std::bad_alloc`）。

## 命令行

```bash
ljbc-scan [--json|--text] [--max-depth N] [--max-protos N] \
          [--allow-noncanonical] <bytecode-file>
```

退出码：`0` 无 Error 级告警；`1` 发现告警/载荷被拒绝；`2` 用法或文件 I/O 错误。

## 目录结构

- `include/ljbcscan/ljbc_scan.hpp`：公共 API（`ScanReport`/`Finding`/`ScanOptions`）。
- `src/ljbc_scan.cpp`：头部解析、迭代原型栈、常量/数值解码、指令与跳转校验、JSON。
- `src/ljbc_opcodes.hpp`：LuaJIT 2.1 BCDEF 操作码表与操作数模式、打包/字段提取。
- `src/ljbc_uleb.hpp`：有界安全 ULEB128 / ULEB128_33 解码器。
- `src/ljbc_proto_stack.hpp`：显式原型栈守卫（下溢计数与告警）。
- `tools/ljbc_scan_cli.cpp`：`ljbc-scan` 命令行。
- `tests/test_ljbc.cpp`：单元测试；`tests/ljbc_builder.hpp`：字节码构造器；
  `tests/make_corpus.cpp` + `tests/corpus/`：CLI 语料与清单；
  `tests/fuzz_smoke.cpp`：鲁棒性 fuzz；`tests/cli_check.sh`：语料端到端检查。

## 实现说明

- 原型嵌套采用**单游标 + 显式栈的迭代状态机**：`BCDUMP_KGC_CHILD` 入栈子原型，
  子体自界定解析完成后出栈回到父 KGC 循环；深度与总数有硬上限，恶意深链不会
  消耗宿主 C++ 栈。
- ULEB 解码全部在 `uint64_t` 累加并显式判定字节数/宽度/最小编码，杜绝原版
  读取器中移位 `>= 32` 的未定义行为。
- 指令操作数语义按 LuaJIT `lj_bc.h` 的模式打包（A 为 8 位；B/C 为 8 位；
  当 B 模式为空时第三操作数为 16 位 D）逐操作码建模，避免对 `FUNCF` 帧大小、
  `KSHORT` 立即数、`CALL` 计数等非寄存器字段误报。
- 目标格式为经典 LuaJIT 2.1 转储（BCVERSION 1/2、含 FR2 标志的 97 操作码表）；
  2025 年 OpenResty 分支“省略首条 FUNC 头指令”的新变体不在本库目标范围内。
