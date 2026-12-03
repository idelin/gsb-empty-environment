# lua_chunk_guard — Lua 5.4 二进制块静态校验库

零外部依赖的 C++17 静态反序列化校验库，供游戏风控引擎 / 边缘脚本沙箱在把
预编译 Lua 5.4 字节码（`luac` 产物）交给 Lua VM 加载**之前**调用。库只做
有界、只读的解析与审计，不执行字节码、不按不可信计数无界分配内存；任何
违例都以 `LuaChunkFinding` 列表返回，宿主据此拒绝加载。

对应任务要求的三类核心检测：

1. **头部与变长整数**：校验 `\x1bLua`、版本 `0x54`、格式 `0x00`、
   `LUAC_DATA`（`\x19\x93\r\n\x1a\n`）、宽度字节
   （`Instruction=4`/`Integer=8`/`Number=8`）、`LUAC_INT=0x5678` 与
   `LUAC_NUM=370.5` 的小端金丝雀（同时识别端序篡改）；安全解码 7-bit
   大端分组变长无符号整数（防移位溢出 / 超长分组 / 截断）；校验顶层
   `sizeupvalues` 与主原型一致、解析结束后无尾随脏字节。
2. **原型树 / 常量表 / Upvalue 拓扑**：递归解析 `Proto`（深度与数量均有
   策略上限）；校验 `2 <= maxstacksize <= 250`、`numparams <= maxstacksize`；
   解码全部常量变体 `VNIL(0x00)/VFALSE(0x01)/VTRUE(0x11)/VNUMFLT(0x03)/
   VNUMINT(0x13)/VSHRSTR(0x04)/VLNGSTR(0x14)`，拒绝非法 Tag；主原型至多
   1 个 `_ENV` Upvalue；子原型 `instack==1` 时 `idx < parent.maxstacksize`，
   `instack==0` 时 `idx < parent.upvalues.size()`。
3. **32 位指令边界**：按 Lua 5.4 编码逐条审计 83 个 OpCode（`0..82`，
   覆盖 `iABC/iABx/iAsBx/iAx/isJ`）；拒绝未定义 OpCode 与孤立
   `OP_EXTRAARG`（须紧跟 `OP_LOADKX` 或 `SETLIST C=0`）；校验寄存器操作数
   `< maxstacksize`（含 `SELF` 的 `A+1`、`LOADNIL`/`CALL`/`RETURN`/
   `VARARG`/`TFORCALL`/`SETLIST` 的派生区间）、常量索引
   `< constants.size()` 且字段名位置必须是字符串、Upvalue 与
   `OP_CLOSURE` 原型索引不越界；`OP_JMP/OP_FORLOOP/OP_FORPREP/OP_TFORLOOP`
   目标 PC 满足 `target = pc + 1 + signed_offset ∈ [0, code_size)`；
   每个 Proto 末尾必须是 `OP_RETURN/OP_RETURN0/OP_RETURN1` 之一。

## 目录结构

```
include/lua_chunk_guard/lua54_inspect.hpp   公开接口（LuaChunkPolicy / LuaChunkFinding / inspect_lua54_chunk）
src/lua54_inspect.cpp                        解析器、varint 解码、拓扑与指令审计实现
tools/lua54_chunk_writer.hpp                 测试/语料用确定性块构造器与指令编码器
tools/lua54_corpus_scenarios.hpp             48 个合法/攻击语料场景定义（生成器与测试共用）
tools/lua54_corpus_gen.cpp                   生成 tests/corpus/*.luac 与 manifest.tsv
tools/lua54_inspect_cli.cpp                 命令行校验器 lua54-inspect（支持 --json）
examples/basic_usage.cpp                     宿主集成最小示例
tests/test_lua54.cpp                         无第三方框架的测试运行器（315 项断言）
tests/corpus/                                已生成的 48 个 .luac + manifest.tsv 测试集
CMakeLists.txt                               构建 lua_chunk_guard / CLI / 生成器 / 示例 / 测试
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（本机验证：Apple clang 21、
CMake 4.2）。库本身零依赖、不联网。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

`ctest` 包含 4 个测试：`lua54_test_suite`（varint 边界、全部场景内存断言、
磁盘语料 + manifest 核对、API 与策略开关、指令端序变异，共 317 项检查）、CLI 合法块
退出码 0、CLI 篡改块退出码 1（`WILL_FAIL` 反转）、语料生成器冒烟。
构建 `lua54-tests` 前会自动重新生成 `tests/corpus/`，保证清单与场景定义一致。

也可单独使用 CLI：

```bash
./build/lua54-inspect tests/corpus/valid_hello.luac
./build/lua54-inspect --json tests/corpus/jump_negative_escape.luac
./build/lua54-corpus-gen /tmp/my-corpus     # 重新生成语料到指定目录
```

CLI 对全部 48 个语料的判定与 `manifest.tsv` 完全一致（12 个合法块接受、
36 个篡改/攻击块拒绝）。

> 无头 macOS 环境下 `/usr/bin/ar` 可能是指向 xcode-select 的失败 shim；
> `CMakeLists.txt` 在检测到 `/Library/Developer/CommandLineTools/usr/bin/ar`
> 时会在 `project()` 前固定 `CMAKE_AR/CMAKE_RANLIB` 为真实工具，静态库
> 归档不受影响。

## 公开接口

```cpp
#include "lua_chunk_guard/lua54_inspect.hpp"

using namespace lua_chunk_guard;  // 三个目标名字也在全局作用域导出

LuaChunkPolicy policy;            // 深度/数量上限、终止符开关等
policy.max_proto_depth = 64;

// 原始缓冲（不抛异常；空指针/空串返回 TruncatedChunk 报告）
LuaChunkReport report = inspect_lua54_chunk(data, size, policy);

// 便捷重载
LuaChunkReport r1 = inspect_lua54_chunk(vector_of_bytes);
LuaChunkReport r2 = inspect_lua54_file("/path/to/chunk.luac");

if (!report.accepted) {           // findings 非空即必须拒绝加载
    for (const LuaChunkFinding& f : report.findings) {
        // f.code / f.code_name / f.message / f.offset / f.proto_id / f.pc
        reject_or_quarantine(f);
    }
}
```

目标接口名 `LuaChunkPolicy`、`LuaChunkFinding`、`inspect_lua54_chunk` 同时
在 `lua_chunk_guard` 命名空间与全局作用域可用；另有 `LuaChunkReport`、
`LuaFindingCode`、`finding_code_name()` 与独立的
`decode_lua54_varint()` 工具。`LuaChunkReport::has_code(LuaFindingCode)`
便于宿主按攻击类别路由处置。

## 校验的字节格式

解析器实现的方言遵循 Lua 5.4 二进制块约定（头部常量与标签与参考实现一致；
长度/计数采用当前 5.4 转储中的 7-bit 分组变长编码）：

```
Header (31B)
  1B  "\x1bLua" | 1B 0x54 | 1B 0x00 | 6B LUAC_DATA
  1B Instruction width=4 | 1B Integer width=8 | 1B Number width=8
  8B LE LUAC_INT=0x5678 | 8B LE IEEE-754 LUAC_NUM=370.5
TopUpvalueCount : u8                      # 顶层主闭包 upvalue 数
Proto（递归，main 为 depth 0）
  source        : VarU len + bytes         # VarU=7-bit 大端分组，末组置 0x80
  linedefined  : i32 LE ; lastlinedefined : i32 LE
  numparams    : u8 ; is_vararg : u8 ; maxstacksize : u8
  code         : VarU count + count * u32 LE Instruction
  constants    : VarU count + Constant[]
  upvalues     : VarU count + UpDesc[]{u8 instack, u8 idx, u8 kind, LString name}
  protos       : VarU count + Proto[]      # 递归
  debug        : VarU lineinfoCount + bytes[]
                 VarU locvarCount + {LString name; i32 startpc; i32 endpc}[]
```

指令字（小端 u32）字段：`Op@0..6`（7 bit）、`A@7..14`（8）、
`C@15..22`（8）、`B@23..30`（8）；`Bx@15..30`（16，
`sBx = Bx - 32767`）、`Ax@7..30`（24，`sJ = Ax - 8388607`）。
跳转目标统一按 VM 语义 `target = pc + 1 + signed_offset` 计算。

## 测试语料覆盖

`tests/corpus/manifest.tsv` 每行：`文件 \t ok|reject \t 期望 FindingCode
（逗号分隔，`-` 表示仅核对判定）\t 说明`。覆盖：

- **合法块（12）**：最小 `RETURN0`、`print("hi")` 风格 GETTABUP/LOADK/CALL、
  算术 RK/ADDK/LOADI、`OP_CLOSURE` 原型树、两级合法 Upvalue 拓扑、
  数值/泛型 for 负偏移、`LOADKX+EXTRAARG`、`SETLIST` 两种块编码、
  全常量 Tag、8 层嵌套。
- **头部/端序/变长（12）**：签名/版本/格式/LUAC_DATA/三个宽度字节篡改、
  `LUAC_INT` 字节反转（端序）、`LUAC_NUM` 破坏、varint 截断/超长/溢出。
- **规则 2 攻击（10）**：`maxstacksize=1/251`、`numparams>maxstack`、
  两种 `instack` 的 Upvalue 拓扑越界（偷取父栈帧/父 Upvalue）、主原型双
  `_ENV`、顶层 `sizeupvalues` 不一致、非法常量 Tag、字段键非常量字符串。
- **规则 3 攻击（14）**：寄存器 A/B 越界、`OP_CLOSURE` 原型越界、
  JMP 负向/正向越界、FORLOOP 负跳转逃逸、未定义 OpCode、孤立 EXTRAARG、
  缺失 EXTRAARG、EXTRAARG 常量越界、UPVALUE/常量索引越界、缺失 RETURN
  终止符、尾随脏字节、200 层深度超限。

## 安全边界说明

- 库是**加载前的静态门禁**，不替代宿主的资源限额、内存安全与 Lua 沙箱；
  策略上限（深度 128、Proto 20 万、指令/常量各 100 万、Upvalue 255）可按
  宿主场景收紧。
- 解析全程边界检查；计数先经策略上限再使用；公开入口捕获异常并转为
  `InternalError` 报告，畸形输入不会使校验器崩溃或越界读。
- 判定为 `accepted` 仅表示通过本库实现的规则集；宿主仍应在受控环境中
  加载并继续实施其既有沙箱策略。
