# Jsonnet 流式解析模块

零依赖 TypeScript/Node ESM 模块，用于增量消费任意字节片段形式的 Jsonnet 模板。解析器不构建整棵 AST，也不保留完整源文档；它通过状态机跨分片维护词法、字符串、文本块、对象字段、括号栈和推导式上下文，并输出带字节偏移、行号和字节列的事件。

## 导入

```ts
import {
  JsonnetStreamParser,
  parseJsonnetEvents,
  collectJsonnetEvents,
  streamJsonnetEvents,
  JsonnetStreamError,
} from './src/index.ts';
```

也可以直接导入 `src/jsonnet-stream.ts` 或 `src/jsonnet-stream-parser.ts`。Node 23 可直接运行 `.ts`；测试脚本显式使用 `--experimental-strip-types`。

## 流式使用

```ts
import { createReadStream } from 'node:fs';
import { JsonnetStreamParser } from './src/index.ts';

const parser = new JsonnetStreamParser({
  emitTokens: true,
  onEvent(event) {
    switch (event.type) {
      case 'string:end':
        console.log(event.id, event.value);
        break;
      case 'text-block:line':
        process.stdout.write(event.text + (event.lineEnding ?? ''));
        break;
      case 'object:field':
        if (event.phase === 'start') {
          console.log(event.name, event.operator, event.visibility, event.merge);
        }
        break;
      case 'comprehension':
        console.log(event.phase, event.container, event.clause);
        break;
    }
  },
});

for await (const chunk of createReadStream('template.jsonnet', { highWaterMark: 64 * 1024 })) {
  parser.push(chunk as Uint8Array);
}
parser.finish();
```

`push()` 接受 `Uint8Array`、`Buffer`、`ArrayBuffer` 或 `ArrayBufferView`。所有位置均以源文件字节为基准：`offset` 为 0-based 字节偏移，`line` 为 1-based 行号，`column` 为 1-based 字节列，`byteColumn` 为 0-based 字节列。

也可以使用等价的流风格别名 `parser.write(chunk)` 和 `parser.end(finalChunk?)`；`JsonnetParser` 与 `createJsonnetStreamParser()` 是同一解析器的兼容导出。

## 一次性读取

```ts
const events = parseJsonnetEvents(await readFile('template.jsonnet'));

const chunks = [new Uint8Array([...]), new Uint8Array([...])];
const splitEvents = collectJsonnetEvents(chunks);

for await (const event of streamJsonnetEvents(asyncChunks)) {
  // event
}
```

任意切分只改变 `push()` 边界，不改变事件顺序、事件载荷或位置。大型普通字符串和文本块在超过 `literalValueLimit`（默认 64 KiB）后通过 `string:data` 或 `text-block:line` 流式给出；小字面量在结束事件中直接提供 `value`。

## 已覆盖语法与验收点

- `#`、`//` 行注释和 `/* ... */` 块注释；注释可跨 chunk。
- 单/双引号字符串、`\"`、`\'`、`\\`、`\/`、`\b`、`\f`、`\n`、`\r`、`\t` 和 `\uXXXX`。
- `\uD800..\uDBFF` 高代理必须后接 `\uDC00..\uDFFF` 低代理；孤立代理、错误配对和非法十六进制在首个违规位置报错。
- `@'...'`、`@"..."` 原始字面量，双写引号 `''` / `""` 表示一个引号；定界符和双写引号可跨片。
- `|||` 与 `|||-` 文本块：以首个非空行的前导空格/制表符字节序列 `W` 严格去缩进；空白行按空行处理；首个不匹配 `W` 的非空行必须是可选空白加 `|||` 的闭合行；`|||-` 去掉最后一个换行。CRLF 行尾按字节保留。
- 对象字段操作符 `:`、`::`、`:::` 与合并前缀 `+`，生成 `object:field` 事件，包含 `visibility`（`default` / `hidden` / `forced`）、`merge` 和实际 `operator`。
- `local` 根/表达式/对象成员绑定、函数定义与方法参数、`if/then/else`、数组/对象推导式的 `for`、`in`、`if` 子句，以及 `{}`、`[]`、`()` 嵌套边界。
- 括号类型匹配与 EOF 未闭合检查；`::::` 等超过三档的可见性组合在第四个冒号字节报错。
- 错误统一为 `JsonnetStreamError`，包含 `code`、`offset`、`line`、`column`、`byteColumn`、`startOffset` 和可选 `relatedOffset`。出错后解析器进入 failed 状态，后续 `push()` / `finish()` 继续抛出同一错误，不会发出 `document:end`。

## 测试与基准

```bash
npm test
npm run check
npm run bench -- --mb=100 --chunk=262144
npm run bench:parse -- --mb=100 --chunk=262144 --no-tokens
```

`test/jsonnet-stream.test.ts` 包含富文档解码、逐字节切分深比较、小文档全部分割点、定界符/代理/缩进跨片、CRLF/`|||-`、精确错误偏移、错误切分一致性和异步事件流测试。

文件基准在 `$TMPDIR` 生成约 100 MiB 富特性模板，以 256 KiB 块读取并统计 parser CPU 吞吐、事件数和 GC 后堆占用。解析器不保存完整文档或全部事件；测试中的 GC 后 V8 堆通常为个位数 MiB。

当前环境的一次完整结果（104,858,156 字节、6,985,374 个事件、`emitTokens: true`）为：解析计时 1,417.4 ms，约 70.55 MiB/s（约 74.0 MB/s）；含文件读取的 wall 吞吐约 67.84 MiB/s（约 71.1 MB/s）；解析后 `heapUsed` 9.11 MiB，强制 GC 后 4.43 MiB。共享宿主负载会影响绝对数值，可用上述命令在目标环境复现。

## 范围说明

该模块是流式词法/结构事件解析器，不实现 Jsonnet 求值、导入解析、标准库或完整语义类型检查。它负责在任意字节切分下稳定产出边界与字面量事件，并对题目列出的词法/结构违规精准失败。
