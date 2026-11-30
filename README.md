# ReDoS Audit Engine

零外部依赖的 TypeScript 正则 ReDoS 静态分析与攻击串合成组件，可作为 Web 应用防火墙、表单校验服务或安全审计宿主的可导入模块使用。

组件从零实现以下流水线：

1. 正则子集解析器与 AST。
2. 带 epsilon 边的 Thompson NFA。
3. NFA 乘积自动机与循环分析。
4. EDA（指数级歧义）和 IDA（多项式级歧义）检测。
5. 受限步数回溯模拟器。
6. 最小 `(prefix, pump, suffix)` 攻击串合成与实测验证。

## 快速开始

```ts
import { analyzeReDoS } from "./src/index.ts";

const result = analyzeReDoS("^(a+)+$");

console.log(result.complexity); // "EXPONENTIAL"
console.log(result.eda);        // true
console.log(result.attack);
// {
//   prefix: "",
//   pump: "a",
//   suffix: "!",
//   superlinear: true,
//   exponent: 7.5,
//   samples: [...]
// }
```

也可以直接传入 `RegExp`：

```ts
analyzeReDoS(/^(a|aa)+$/);
```

## 主要 API

| API | 说明 |
| --- | --- |
| `parseRegex(source)` | 解析正则并返回 AST |
| `compileRegex(source)` | 解析并编译 Thompson NFA |
| `buildProductGraph(nfa)` | 构建 `N × N` 乘积自动机 |
| `analyzeProduct(nfa)` | 返回 EDA/IDA 见证与乘积自动机 |
| `analyzeReDoS(pattern, options?)` | 完整分析、复杂度评级和攻击串 |
| `classifyRegex(pattern)` | 仅返回 `SAFE` / `POLYNOMIAL` / `EXPONENTIAL` |
| `isSafeRegex(pattern)` | 安全布尔判断 |
| `backtrack(pattern, input, options?)` | 受限步数回溯模拟 |
| `measureAttack(ast, prefix, pump, suffix)` | 测量攻击串随 pump 次数的增长 |
| `synthesizeEdaAttack(ast, analysis)` | 针对 EDA 合成攻击串 |
| `synthesizeIdaAttack(ast, nfa, idaWitnesses)` | 针对 IDA 合成攻击串 |

`analyzeReDoS` 的结果包含：

```ts
interface ReDoSAnalysis {
  pattern: string;
  complexity: "SAFE" | "POLYNOMIAL" | "EXPONENTIAL";
  safe: boolean;
  eda: boolean;
  ida: boolean;
  attack?: Attack;
  edaWitnesses: EdaWitness[];
  idaWitnesses: IdaWitness[];
  nfa: Nfa;
  ast: RegexAst;
  product: ProductGraph;
  nfaStates: number;
  productStates: number;
}
```

## 支持的语法

- 字面量，包括 `\n`、`\r`、`\t`、`\xHH`、`\uHHHH`、`\u{...}`。
- 字符类：`[a-z]`、`[^...]`、`\d`、`\D`、`\w`、`\W`、`\s`、`\S`。
- `.`，按 JavaScript 默认语义排除换行符。
- 捕获组 `(...)` 与非捕获组 `(?:...)`。
- 分支 `|`。
- 量词 `*`、`+`、`?`、`{m}`、`{m,}`、`{m,n}`，以及惰性后缀 `?`。
- 锚点 `^` 和 `$`。

不支持后向引用、前后瞻、命名捕获、Unicode property escape 和 flags。这些构造会在解析阶段抛出明确的 `RegexParseError`，审计宿主应将其视为不可安全装载的输入，而不是悄悄交给原生正则引擎。

## 算法

### Thompson NFA

每个 AST 节点编译为带唯一入口和出口状态的小片段。`concat`、`alternation` 和量词通过 epsilon 边组合。`{m,n}` 会展开为确定数量的必需副本和可选副本；解析器与编译器分别限制重复上限与状态数，避免审计过程本身被超大输入拖垮。

### Product NFA `N × N`

乘积节点为 NFA 状态对 `(q1, q2)`。构造同时同步两侧的字符迁移，并允许任一侧独立走 epsilon 边，因此能观察嵌套量词中不同的 epsilon 选择。

EDA 检测额外使用“路径计数上限为 2”的精化：从候选状态 `q` 出发，按同一输入串推进路径多重集。只有非空 `pump` 后 `q` 仍至少有两条不同 NFA 路径时才判为歧义。这样可以避免把单纯交错执行同一条 epsilon 边误报为歧义，例如 `a+b+` 或 `^(a|b)+$`。

### EDA

指数级歧义需要同时满足：

- 某状态 `q` 存在非空 `pump`，使 `q` 以两条不同路径回到 `q`。
- 从起始状态可达 `q`。
- 能合成导致匹配失败的后缀 `suffix`。
- 在受限回溯模拟器上，随 `pump` 次数增加出现超线性步数增长。

### IDA

IDA 通过 NFA 强连通分量识别循环。若两个循环满足以下条件，则判为多项式级歧义：

- 第一个循环可经 epsilon 路径直接到达第二个循环，即两个循环相邻，不要求中间消费分隔字符。
- 两个循环消费的字符集有交集。
- 第二个循环可到达接受状态。

因此 `a+a+`、`\d+\d+` 会被识别；而 `[a-z]+@[a-z]+` 因 `@` 分隔而不会误报。

## 攻击串合成与实证

分析器从 EDA 见证或 IDA 循环对生成候选 `prefix` 与 `pump`，再搜索最短的失败 `suffix`。对每个候选攻击串运行内置回溯模拟器：

```ts
const input = prefix + pump.repeat(k) + suffix;
const result = backtrack(ast, input, { maxSteps: 1_000_000 });
```

`measureAttack` 采样多个 `k`，要求：

- 所有样本均不匹配。
- 步数随输入长度呈超线性增长。
- 返回拟合指数 `exponent`，并附带逐步实测 `samples`。

内置模拟器是教学/验证用的简单回溯器，并不声称复刻 V8 的全部优化策略；步数用于比较同一引擎下的相对增长。

## 内置测试语料

`src/corpus.ts` 导出：

- `CLASSIC_REDOS_CORPUS`：嵌套量词、重叠分支、相邻加号等经典漏洞。
- `SAFE_LINEAR_CORPUS`：邮箱、日期、UUID、分离循环等安全样例。
- `REDOS_CORPUS`：二者合并，每条均带期望复杂度。

实测验证覆盖：

- `EXPONENTIAL`：`^(a+)+$`、`^(a|aa)+$`、`^(a*)*$`、`^(\w+\s?)*$`。
- `POLYNOMIAL`：`^a+a+$`、`^\d+\d+$`、`^[a-z]*[a-z]*$`。
- `SAFE`：`^[a-z]+@[a-z]+\.[a-z]+$`、`^\d{4}-\d{2}-\d{2}$`、`^a+b+$`、UUID 等。

## 运行

需要 Node.js 23+（使用内置 TypeScript type stripping）：

```bash
npm test
```

测试包括解析器、NFA、乘积自动机、零误报安全集、经典漏洞分类、攻击串增长实测和内置语料回归。

## 设计限制

- 分析基于 JavaScript 默认、非 multiline、非 unicode-flag 的语义子集。
- `^` / `$` 按严格字符串首尾处理。
- 攻击串最小化以字符长度优先，不保证在所有等价攻击中全局唯一。
- 对超过 `maxStates` / `maxProductNodes` 的输入会抛出限制错误，宿主应将此类正则拒绝装载。
