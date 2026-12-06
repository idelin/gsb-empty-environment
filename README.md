# DXBC 静态安全检测库

这是一个仅依赖 C++17 标准库的 DXBC（DirectX Bytecode）静态安全检查库，可用于图形驱动的前置校验、着色器加载器和沙箱内容审核网关。库只读取不可信字节流，不执行着色器，也不依赖 Direct3D 运行时。

## 检测范围

- 容器头：`DXBC` 魔数、`total_size` 精确匹配、64 位安全块表运算、块偏移对齐、块表范围。
- 块表：拦截 `offset + 8 + chunk_size` 回绕、越界、任意块区间重叠、块偏移回指容器头或偏移表。
- 反射块：校验 `RDEF` 头、常量缓冲/绑定资源表跨度、`name`/`creator` 字符串偏移与 NUL 终止。
- 签名块：校验 `ISGN`/`OSGN` 元素表边界与语义名字符串。
- 指令流：解析 `SHDR`/`SHEX` 版本令牌、总 DWORD 数、操作码、7 位长度、扩展操作码链、custom-data 块和操作数令牌。
- 操作数：解析寄存器类型、索引维度、32/64 位立即索引、相对索引子操作数，并限制递归深度。
- 寄存器：临时寄存器必须小于已声明的 `dcl_temps`；常量缓冲/立即常量缓冲槽位受配置上限约束。
- 控制流：校验 `if`/`else`/`endif`、`loop`/`endloop`、`switch`/`case`/`default`/`endswitch` 配对及最大嵌套深度。
- 资源限制：输入大小、块数量、着色器 DWORD 数、扩展令牌数、控制流深度和相对索引递归深度均可配置。

每次调用返回首个阻断诊断。解析器内部抛出的失败对象都在 `check()` 边界转换为 `Result`，不会泄漏异常给调用方。

## 公共 API

```cpp
#include "dxbc/dxbc_safety.h"

std::vector<std::uint8_t> bytes = load_from_untrusted_source();

dxbc::Options options;                 // 可按驱动/网关策略调整
options.max_control_flow_depth = 64;
options.max_temp_registers = 4096;
options.max_constant_buffer_slots = 16;

dxbc::Result result = dxbc::check(bytes, options);
if (!result.ok()) {
    const dxbc::Diagnostic& d = result.diagnostics.front();
    // d.code, d.offset, d.chunk_index, d.message
}
```

也支持裸指针和长度：

```cpp
dxbc::Result result = dxbc::check(data, size, options);
```

`ErrorCode` 可用 `dxbc::to_string(code)` 转为稳定英文名称。诊断偏移为输入字节流的绝对偏移；若错误位于块内，`chunk_index` 标识对应块。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

产物：

- `libdxbc_safety.a` 或平台对应的静态库，以及 `dxbc_safety` CMake 目标
- `dxbc_check` 命令行检查器
- `dxbc_acceptance_tests` 验收测试

命令行用法：

```sh
./build/dxbc_check shader.dxbc
# 合法输入输出 OK，退出码 0
# 非法输入输出 REJECT <ErrorCode> ...，退出码 1
```

## 验收测试覆盖

`tests/acceptance_tests.cpp` 内的样例是自行构造的最小化 DXBC 容器，不依赖外部编译器：

- 合法样例：`RDEF` + `ISGN` + `OSGN` + `SHEX`，包含 `dcl_temps`、CB 声明、临时/CB 操作数、`if/else/endif`、`loop/endloop`、`switch/endswitch`。
- 容器攻击：`total_size` 篡改、块重叠、块偏移回指容器头/偏移表、非对齐块、块尺寸越界、超大块数量表。
- 反射与签名攻击：`RDEF` creator 字符串偏移越界、签名元素表越界。
- 指令攻击：零长度死循环、指令长度越过流末尾、扩展操作码链超限。
- 寄存器攻击：临时寄存器超过 `dcl_temps`、常量缓冲槽位超过上限。
- 控制流攻击：未闭合嵌套块、错误闭合类型。

## 集成注意

该库是静态前置检查，不替代 GPU 驱动或 D3D 运行时的最终验证。建议加载器在分配着色器私有内存或启动 JIT/编译器线程前调用 `dxbc::check()`；网关可将非零诊断直接映射为拒绝响应。
