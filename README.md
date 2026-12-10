向量缓存客户端在升级至 RESP3 协议后，线上连续出现推送帧（`>`）、带内属性（`|`）与流式大块字符串（`$?` 分片 `;chunk\r\n` 直到 `;0\r\n`）交错到达时的解析错乱：当 `\r\n` 分隔符刚好跨越两个 Uint8Array 分片，或带内属性紧随其后修饰嵌套聚合类型时，原有正则按行切分器会把属性误当成下一条响应。

为该 TypeScript 客户端宿主开发零外部依赖的二进制安全流式状态机，接收任意切分的字节块并增量产出完整的带属性 RESP3 消息与流式字符串分片事件。需要完整支持 RESP3 核心标量与聚合类型（Map、Set、Push、Attribute、Double、BigNumber、VerbatimString），并对非法长度前缀、缺失 `\r\n`、超限嵌套深度与非法的流式分片终止符在首处违规字节立即报错。

要求逐字节切分、随机分块与整块输入产出的事件流及偏移严格一致；处理百兆级大块字符串流时内存仅保持当前块缓冲而不得拼接整串；类型检查与严格单元测试全通过。

## 实现

- `src/resp3-stream.ts`：零运行时依赖的二进制安全增量状态机，不使用正则按行切分。
- `src/index.ts`：公共导出入口。
- `test/resp3-stream.test.ts`：严格单元测试、切分等价性、偏移断言、错误首字节和 100 MiB 流式内存测试。

解析器按字节维护头部、定长载荷、CRLF、嵌套容器栈、属性前缀和 `$?` 分片状态；跨 `Uint8Array` 边界的 CRLF 与 `;length` 头会保留最小必要状态。普通定长字符串只持有当前完整值，流式字符串每个 `;length` 分片独立产出 `stream-chunk`，不会拼接成整串。

## 使用

```ts
import { Resp3StreamParser } from './src/index.ts';

const parser = new Resp3StreamParser({ maxDepth: 128 });

socket.on('data', (chunk: Uint8Array) => {
  for (const event of parser.push(chunk)) {
    switch (event.type) {
      case 'message':
        // event.message.root 是完整 RESP3 值；
        // event.message.attributes 是紧邻该响应的 | 属性帧。
        break;
      case 'stream-start':
        break;
      case 'stream-chunk':
        // event.data 仅为当前 ;length 分片，可直接写入下游或哈希。
        break;
      case 'stream-end':
        break;
    }
  }
});

socket.on('end', () => parser.end());
```

每个事件都携带协议流绝对偏移：消息使用 `startOffset`/`endOffset`；流式分片另含 `dataOffset`；被属性前缀修饰的消息还包含 `attributeStartOffset`/`attributeEndOffset`。同一字节流无论整块、逐字节还是随机分块，都会得到相同的事件类型、值和偏移。

错误类型为 `Resp3ParseError`，包含 `code` 与首个违规字节的绝对 `offset`。解析器进入失败状态后，后续 `push` 会继续抛出同一错误。

## 验证

```sh
npm test
npm run typecheck
```

`npm test` 使用 Node 内置 test runner 直接执行严格 TypeScript 测试；`npm run typecheck` 使用 `tsc --noEmit`。
