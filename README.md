游戏风控引擎与边缘脚本沙箱加载预编译 Lua 5.4 二进制块（`luac`）时，外部篡改字节码可直接绕过源码沙箱：攻击者借助越界寄存器读写宿主栈帧、篡改 `Upvalue` 描述符偷取外部闭包、利用 `OP_JMP`/`OP_FORLOOP` 越界跳转至伪造指令区，或通过畸形常量与 `OP_CLOSURE` 原型越界实现沙箱逃逸。须交付零外部依赖的 C++17 静态反序列化校验库，供该脚本宿主在载入 Lua VM 前调用。

核心检测规则：
1. **Lua 5.4 头部与变长整数校验**：核验 `\x1bLua`、版本 `0x54`、格式 `0x00`、`LUAC_DATA`（`\x19\x93\r\n\x1a\n`）、宽度字节（`Instruction=4`/`Integer=8`/`Number=8`）及 `LUAC_INT(0x5678)`、`LUAC_NUM(370.5)`；安全解码 7-bit 变长无符号整数防移位溢出；确认顶层 `sizeupvalues` 与主原型一致且末尾无尾随脏字节。
2. **原型树、常量表与 Upvalue 拓扑审计**：递归解析 `Proto`（限嵌套深度），校验 `2 <= maxstacksize <= 250` 且 `numparams <= maxstacksize`；解码常量表全变体（`VNIL`/`VFALSE`/`VTRUE`/`VNUMFLT`/`VNUMINT`/`VSHRSTR`/`VLNGSTR`）拒绝非法 Tag；主原型至多 1 个 `_ENV` Upvalue，子原型 `instack == 1` 时 `idx < parent.maxstacksize`，`instack == 0` 时 `idx < parent.upvalues.size()`。
3. **32 位指令边界审计**：按 Lua 5.4 编码（7 位 `OpCode` `0..82`，覆盖 `iABC`/`iABx`/`iAsBx`/`iAx`/`isJ`）逐条检查：拒绝未定义 `OpCode` 与孤立 `OP_EXTRAARG`；校验寄存器操作数 `< maxstacksize`、常量索引 `< constants.size()` 且字段名须为字符串、Upvalue 与 `OP_CLOSURE` 索引不越界、`OP_JMP`/`OP_FORLOOP`/`OP_FORPREP`/`OP_TFORLOOP` 目标 PC 落于 `[0, code_size)` 且末尾以 `OP_RETURN` 类终止。

公开 `LuaChunkPolicy`、`LuaChunkFinding`、`inspect_lua54_chunk` 接口，附 CMake 构建文件与测试集，覆盖合法块及端序篡改、变长溢出、寄存器越界、Upvalue 偷取、`OP_CLOSURE` 越界与负向跳转逃逸用例。
