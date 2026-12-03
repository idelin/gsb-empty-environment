# 特征治理引擎使用说明

纯标准库 TypeScript 实现的 OpenFeature / flagd JSONLogic 扩展求值与分桶裁决模块。
零运行时依赖，可在 Node 20+ / 浏览器 / 边车进程中导入。

## 构建与测试

```bash
npm run typecheck   # strict TypeScript 全量类型检查（src + test）
npm test            # tsc 编译到 dist/，再用 node:test 运行 52 个用例
npm run build       # 仅编译（输出 dist/，含 .d.ts）
```

> 当前镜像的 `/usr/bin/node` 为 Debian 打包版本，未内建 TypeScript strip 支持
> （`--experimental-strip-types` 会抛 `ERR_NO_TYPESCRIPT`），因此 `npm test`
> 采用「全局 `tsc` 编译 + `node --test` 运行编译产物」的标准流程；测试源码本身
> 仍是完整 TypeScript（`test/*.test.ts`）。

## 模块导出

```ts
import {
  murmur3X86_32,          // 标准 MurmurHash3 x86 32（UTF-8，可指定种子）
  murmur3X86_32Signed,    // int32 解释（对齐 Python mmh3.hash）
  hashToPercent,           // hash -> [0,100) 连续坐标
  fractionalPick,          // 权重分桶裁决（判别式结果，不抛异常）
  fractionalOperator,      // JsonLogic fractional 操作符入口
  compareSemVer,           // SemVer 2.0 优先级比较 -1|0|1
  parseSemVer,
  satisfiesSemVer,         // = != < <= > >= ^ ~
  evaluateRule,            // 嵌套规则树求值
  evaluateBoolean,
  RefRegistry, globalRefRegistry, RefCycleError, RefNotFoundError,
  evaluateFlag,            // 完整开关裁决（类型严格校验 + Reason 回退）
} from './src/index.js';
```

包入口（构建后）：`import { evaluateFlag } from 'ps-712c28eee3'`
（`package.json` 的 `main`/`exports` 指向 `dist/src/index.js`）。

## 1. MurmurHash3 与跨语言分桶

```ts
murmur3X86_32('hello')            // 0x248bfa47
murmur3X86_32('foo')              // 0xf6a5c420（有符号 -156908512，对齐 mmh3）
murmur3X86_32('你好世界')          // 0x300f1ae1（TextEncoder UTF-8 字节）
murmur3X86_32('hello', 0x9747b28c) // 0x5d7f56e8（指定种子）
```

`fractionalPick(key, buckets, options)` 按 flagd `fractional` 语义裁决：

- 对 Targeting Key 的 UTF-8 字节做标准 MurmurHash3 x86 32（默认种子 `0`，
  可用 `options.seed` 指定）；
- 默认 `mode: 'ratio'`：把 uint32 哈希视为 `[0,2^32)` 不动点，按权重和归一化
  切分 `[0,100)`；整数权重使用精确整数交叉相乘
  `hash * total < cumulative * 2^32` 选桶，与 Go/Rust 边车逐请求一致，
  无浮点边界歧义；
- `mode: 'mod100'`：经典 `hash % 100` + 累计 `floor(weight*100/sum)` 阈值
  （flagd 早期 ADR 约定）。

```ts
const result = fractionalPick('user-12345', [
  ['red', 50],
  ['green', 50],
]);
if (result.ok) {
  result.variant;   // 'green'（hash 0xa8e286a0 -> 65.97%）
  result.hash;      // 0xa8e286a0
  result.coordinate; // 65.97065106...
  result.index;     // 1
}
```

校验失败返回判别式失败结果（不抛异常），错误码：
`MISSING_TARGETING_KEY`（`null`/`undefined`）、`INVALID_TARGETING_KEY`、
`INVALID_WEIGHT`（NaN/Infinity/负数/非数字）、`INVALID_WEIGHT_SUM`（和 ≤ 0）、
`INVALID_BUCKET_SHAPE`、`TOO_FEW_BUCKETS`。空字符串是合法 Key（哈希为 0）。

JsonLogic 形态同时支持 pair 数组与 legacy 扁平参数：

```jsonc
{ "fractional": [ { "var": "targetingKey" }, ["red", 10], ["green", 20], ["blue", 70] ] }
{ "fractional": [ { "var": "targetingKey" }, "red", 10, "green", 20, "blue", 70 ] }
```

## 2. SemVer 比较器

```ts
compareSemVer('1.0.0-beta.11', '1.0.0-beta.2'); // 1（数字标识符 11 > 2）
compareSemVer('1.0.0', '1.0.0-rc.1');            // 1（无预发布优先级更高）
satisfiesSemVer('1.4.2-beta.2', '>=', '1.4.0');  // true
satisfiesSemVer('0.2.9', '^', '0.2.3');         // true
satisfiesSemVer('0.3.0', '^', '0.2.3');         // false
satisfiesSemVer('1.2.9', '~', '1.2.3');         // true
satisfiesSemVer('1.3.0', '~', '1.2.3');         // false
```

预发布优先级严格遵循 SemVer 2.0：`1.0.0-alpha < alpha.1 < alpha.beta < beta <
beta.2 < beta.11 < rc.1 < 1.0.0`；构建元数据（`+build`）不参与比较；
`^` 正确处理 `^1.x / ^0.2.x / ^0.0.3 / ^0` 的零版本边界，`~` 锁定次版本。

规则树中的操作符：

```jsonc
{ "sem_ver": [ { "var": "client.version" }, ">=", "2.0.0" ] }
{ "sem_ver": [ { "var": "client.version" }, "^1.4.0" ] } // 操作符可内嵌
```

## 3. 规则树、`$ref` 片段与裁决

求值器支持 `if`（嵌套链式 / 分支表）、`and`、`or`（短路、JsonLogic 返回值语义）、
`!`、比较族 `== === != !== < <= > >=`、`in`（数组成员 / 字符串子串 / 对象键）、
`starts_with`、`ends_with`、`var`（点路径 + `[i]`/`['k']` + 默认值）、
`sem_ver`、`fractional`，并可用 `registerRuleOperator` 扩展。

`$ref` 解析到共享 `RefRegistry`（默认使用进程级 `globalRefRegistry`），
活跃引用栈检测循环：自循环抛 `RefCycleError`（含完整链路，如
`['a','b','a']`），缺失片段抛 `RefNotFoundError`；`if/and/or` 惰性求值，
未选中分支中的循环片段不会被强制解析。

完整开关裁决 `evaluateFlag(flag, context)` 按优先级处理：
`targetingRules`（有序首匹配）→ `targeting` JsonLogic 树（含内嵌
`fractional`/`$ref`）→ 显式 `fractional` → 静态 `defaultVariant`。
返回 `FlagDecision`：

```ts
{
  value, variant,
  reason,            // STATIC | DEFAULT | TARGETING_MATCH | SPLIT
                     // | TYPE_MISMATCH_FALLBACK | UNKNOWN_VARIANT_FALLBACK
                     // | MISSING_TARGETING_KEY_FALLBACK | INVALID_WEIGHTS_FALLBACK
                     // | REF_CYCLE_FALLBACK | REF_NOT_FOUND_FALLBACK | EVALUATION_ERROR
  openFeatureReason, // STATIC | DEFAULT | TARGETING_MATCH | SPLIT | ERROR
  ok,                // 正常裁决为 true；安全回退为 false
  errorCode, message,// 准确的机器可读错误与诊断
  hash, hashHex, coordinate, bucket, bucketIndex, cycle, // 分桶/循环诊断
}
```

当选中变体的值与 `flag.type`（`boolean | string | number | object`）严格不符时，
引擎安全回退到 `defaultVariant`，并给出 `reason: 'TYPE_MISMATCH_FALLBACK'`、
`errorCode: 'VARIANT_TYPE_MISMATCH'` 及包含期望/实际类型与变体名的 `message`；
缺失 Targeting Key、非法权重和、循环/缺失 `$ref`、未知变体同样全部降级到默认
变体，`evaluateFlag` 本身绝不向请求路径抛异常。

## 验证

- `test/murmur3.test.ts`：48 条 C/Go 跨语言标准向量 + 著名锚点 + UTF-8/长度/种子。
- `test/fractional.test.ts`：105 组 Go 预言机分桶向量双模式回放 + 校验/粘性/分布。
- `test/semver.test.ts`：SemVer 官方预发布序列、全部操作符与 `^`/`~` 边界。
- `test/rules.test.ts`：全部操作符、嵌套树、共享 `$ref` 与循环拦截。
- `test/resolve.test.ts`：类型严格回退与全部 Reason 路径。
- 离线额外验证：3,004 例随机 C↔TS Murmur 差分零差异；SemVer 与 `semver@7.6.1`
  238,144 对比较零差异。
