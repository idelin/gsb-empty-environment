# WASM 1.0 安全准入引擎

纯 TypeScript、零运行时依赖的 WebAssembly 1.0 二进制准入校验器。输入为 `Uint8Array`，在模块实例化前完成格式、策略与函数体类型校验。

## 使用

```ts
import { validateWasmModule } from "./src/index.ts";

const report = validateWasmModule(bytes, {
  maxMemoryPages: 256,
  maxTableEntries: 10_000,
  allowedHostFunctions: [
    {
      module: "env",
      name: "log",
      params: ["i32", "i32"],
      results: [],
    },
  ],
});
```

校验失败时抛出 `WasmValidationError`，其中 `code` 为稳定的错误码，`offset` 指向二进制偏移（函数体错误为函数体内偏移）。也可使用 `WasmAdmissionEngine.validate` 或非抛异常的 `isWasmModuleSafe`。

## 校验范围

- 严格校验 `\0asm` 魔数、版本 1、0–12 Section ID、Section 顺序/重复、段长度和载荷完整消费。
- 手写有符号/无符号 32/64 位 LEB128，拒绝超长、溢出、截断及非最小编码。
- Section 顺序遵循规范的特殊位置：`DataCount(12)` 在 `Code(10)` 之前；Custom Section 可重复并出现在任意位置。
- 函数类型仅允许 WASM 1.0 的 0 或 1 个返回值；Block Type 仅允许空类型或单个值类型。
- 导入函数必须命中 `allowedHostFunctions`，且参数/返回值顺序完全一致。
- 内存必须有显式 `max`，且 `min <= max <= maxMemoryPages`；MVP 最多一个内存。表最多一个，并受 `maxTableEntries` 限制。
- 全局初始化表达式仅允许常量或不可变导入全局；Active Data/Element 的偏移必须是静态 `i32.const`，以便在准入阶段完成边界证明。
- Data Segment 使用 32 位地址语义检查 `offset + length` 不回绕且不超过初始内存字节数；Element Segment 同样检查初始表容量。
- 校验 Export、Start、DataCount 及函数/代码段数量的一致性。

## 指令校验

Code 段中每个函数使用抽象操作数栈和结构化控制帧验证，覆盖 WASM 1.0 MVP 全部数值、比较、转换、变量、内存和常量指令，并支持：

- `block` / `loop` / `if` / `else` / `end`
- `br` / `br_if` / `br_table` / `return`
- `call` / `call_indirect`
- `local.get/set/tee`、`global.get/set`
- 全部 MVP 内存加载/存储及 `memory.size/grow`
- `unreachable` 后的多态栈

会拒绝操作数栈下溢、类型不匹配、控制帧残留值、函数返回类型不符、分支深度越界、`br_table` 标签类型不一致、`call_indirect` 的 Type Index 越界及非法 Table Index。

## 测试

```bash
npm test
```

测试使用 Node 内置测试运行器，覆盖合规模块放行、乱序/重复 Section、超长 LEB128、Data Segment 32 位回绕、`br_table` 深度/类型错误、操作数栈类型混淆、`call_indirect` 索引和导入签名策略。
