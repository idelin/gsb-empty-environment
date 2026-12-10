# MessagePack 流式解码器

面向跨语言微服务网关的零第三方依赖 TypeScript 组件。实现 MessagePack
二进制协议的严格增量解码，对网络分片边界完全透明。

## 支持范围

- 正负 fixint、int8/16/32/64、uint8/16/32/64
- float32 / float64
- fixstr、str8/16/32，严格 UTF-8 校验
- bin8/16/32
- fixext1/2/4/8/16、ext8/16/32
- 标准 timestamp 扩展类型 `-1` 的 32/64/96 位布局
- 嵌套 fixarray/array16/array32、fixmap/map16/map32
- nil、false、true

`0xc1` 保留标记、非法 UTF-8、超深嵌套、长度头或载荷截断都会抛出带
绝对字节偏移的错误。

## 快速开始

```ts
import { MessagePackStreamDecoder } from "./src/index.ts";

const decoder = new MessagePackStreamDecoder({
  maxDepth: 512,
  maxStringLength: 64 * 1024 * 1024,
});

for await (const chunk of socket) {
  for (const value of decoder.feed(chunk)) {
    consume(value); // 每完成一个顶层值立即产出
  }
}

decoder.end(); // 检查是否仍有未完成长度头或载荷
```

也可以逐字节投喂：

```ts
for (const byte of wireBytes) {
  const values = decoder.push(Uint8Array.of(byte));
  for (const value of values) consume(value);
}
decoder.end();
```

一次性接口：

```ts
import { decode, decodeMulti, decodeStream } from "./src/index.ts";

const one = decode(bytes);
const all = decodeMulti(concatenatedRecords);
const values = [...decodeStream(chunkIterable)];
```

## API

`MessagePackStreamDecoder`（别名 `StreamDecoder`、`MessagePackDecoder`、
`Decoder`、`Unpacker`）：

- `push/feed/write/decode(...chunks): unknown[]`：返回本次投喂后完成的顶层值。
- `pushEvents/feedEvents(...chunks): DecodeEvent[]`：返回带 `offset`、
  `endOffset` 和 `depth` 的值事件。
- `end/finish/flush()`：结束流并检查截断。
- `reset()`：清空状态，复用实例。
- `offset`、`bufferedBytes`、`depth`、`done`：运行时状态。

支持 `Uint8Array`（含 Node.js `Buffer`）、`ArrayBuffer`、任意
`ArrayBufferView` 与 `number[]` 分片。

映射默认解码为 `Map`，可设置 `mapType: "object"` 转为普通对象。64 位整数在
超过 JS 安全整数范围时返回 `bigint`；设置 `useBigInt64: true` 可对所有
64 位标记返回 `bigint`。时间戳默认返回 `Date`，设置
`timestamp: "raw"` 返回 `{ seconds, nanoseconds }`。`Date` 上还以不可枚举
属性保留无损的 `seconds` 与 `nanoseconds`。

常用限制项：`maxDepth`（默认 512）、`maxStringLength`、
`maxBinaryLength`、`maxExtensionLength`、`maxArrayLength`、
`maxMapLength`，以及统一限制 `maxLength`。

## 错误与偏移

所有解码错误继承 `MessagePackDecodeError`，包含从 0 开始的绝对
`offset`（同时提供 `byteOffset`）与稳定 `code`：

- `ReservedByteError`：保留标记 `0xc1`
- `InvalidUTF8Error`：UTF-8 首个非法字节；`sequenceOffset` 给出序列起点
- `MaxDepthError`：触发深度限制的容器标记
- `TruncatedError`：流结束时首个缺失字节的位置
- `LengthLimitError`、`InvalidTimestampError`

## 验证

```sh
npm test
```

测试覆盖所有标记、逐字节与随机分片、长度头/扩展载荷撕裂、错误偏移、
嵌套深度、截断，以及 10 MiB 载荷低于 1.2 秒的性能门槛。
