# GSB JavaScript 静态安全审查引擎

零外部依赖、纯 TypeScript（`strict: true`）的词法/AST 静态安全审查引擎。输入租户编写的 JavaScript 规则脚本源码字符串，输出带源码行列定位的诊断结果；不执行被审查代码。

## 接入

```ts
import { reviewScript } from './src/index.ts';

const result = reviewScript(scriptSource);
if (!result.ok) {
  // result.diagnostics: Diagnostic[]
  // Diagnostic: { code, ruleId, severity: 'error'|'warning', message,
  //               line, column, endLine, endColumn, confidence?, evidence?, detail? }
  return { allowed: false, diagnostics: result.diagnostics };
}
return { allowed: true };
```

其他入口：

- `review(source, options?)` / `isScriptAllowed(source, options?)`
- 别名：`analyzeScript`、`scanScript`、`auditScript`
- 类接口：`new SecurityReviewEngine().review(source)` / `.isAllowed(source)`
- 高级复用：`Lexer`、`Parser`、`SecurityAnalyzer`、`constantFold`/`foldString`

`reviewScript` 是 total 函数：非字符串、超长（默认 100 万字符）、词法/语法错误、超深嵌套（解析深度上限 256、括号深度上限 512）与内部异常都会转换为 error 级诊断并返回 `ok: false`（fail-closed）。

## 分析能力

- **词法/解析**：手写递归下降解析器，覆盖变量声明与解构（含默认值/rest）、函数/箭头/异步/generator、对象/数组字面量（方法、展开、计算键）、解构赋值、`.` 与 `a[b]`、可选链、模板字符串（含 `${}` 子表达式位置映射）、`+` 拼接与全套运算符、条件/逻辑/三元、`if/while/do/for/for-in/for-of/switch/try-catch-finally/with/break/continue/label`。
- **键还原与污点**：常量折叠支持字符串字面量（Unicode 转义由词法器 cooked 解码）、`'__pro' + 'to__'`、模板字面量、`['__','proto','__'].join('')`、`String.fromCharCode`；跨赋值/别名传播常量与污点；所有函数参数默认按不可信处理；跟踪 `target[k1][k2] = v`、解构目标写入、`Object.assign`、对象展开、`for...in` 深度合并循环与经方法转换（如 `k.toLowerCase()`）的动态键。
- **逃逸阻断**：`eval`（直接/别名/成员/逗号表达式）、`Function`/`AsyncFunction`/`GeneratorFunction`、动态 `import()`、`with`、`Proxy`/`Reflect`（含别名）、`globalThis`/`window`/`global`/`self`/`process`/`require`/`module`/`exports`/`Buffer`/`Deno`/`Bun`/`document` 等敏感全局读取、`({}).constructor.constructor('return this')()` 链及其别名/二次调用、`Symbol.unscopables`、`arguments.callee/caller`。

## 诊断码

| code | severity | 含义 |
| --- | --- | --- |
| `PROTOTYPE_POLLUTION` | error | 危险键/不可信动态键写入、解构污染、`Object.assign`/展开/深度合并路径 |
| `DYNAMIC_KEY_WRITE` | warning | 计算写入键无法静态确定，建议白名单 |
| `CONSTRUCTOR_ESCAPE` | error | `*.constructor.constructor` 获取 Function 构造器的逃逸链 |
| `EVAL_USAGE` | error | eval 直接/间接/别名调用 |
| `FUNCTION_CONSTRUCTOR` | error | Function/AsyncFunction/GeneratorFunction 引用或调用 |
| `DYNAMIC_IMPORT` | error | 动态 `import()` |
| `WITH_STATEMENT` | error | with 作用域劫持 |
| `PROXY_USAGE` / `REFLECT_USAGE` | error | Proxy/Reflect 劫持能力 |
| `SENSITIVE_GLOBAL_ACCESS` | error | 宿主敏感全局对象读取 |
| `ESCAPE_GADGET` | error/warning | `Symbol.unscopables`、`arguments.callee/caller` 等 gadget |
| `SYNTAX_ERROR` / `LEX_ERROR` / `PARSE_DEPTH_EXCEEDED` | error | 词法/语法/深度 fail-closed |
| `INVALID_INPUT` / `SOURCE_TOO_LARGE` / `ENGINE_ERROR` / `ANALYSIS_ERROR` | error | 输入与引擎级 fail-closed |

## 验证

```bash
npm test          # node --experimental-strip-types --test，53 个用例
npm run typecheck # tsc --noEmit（strict）
```

测试位于 `test/engine.test.ts`，富业务合法脚本夹具位于 `test/fixtures/legal-business.txt`。

## 边界

引擎为静态保守审查：无法证明安全的动态计算写入会给出 warning，确认的污染/逃逸路径为 error；服务端可以 `result.ok`（无 error）作为准入条件，warning 进入复核。静态审查不替代沙箱隔离，建议与 `vm`/容器、最小全局环境叠加使用。
