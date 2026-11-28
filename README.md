# RFC 9204 QPACK (TypeScript)

零运行时依赖、严格 `Uint8Array` 线缆处理的 QPACK 编解码与流同步库，面向
HTTP/3 边缘代理。实现覆盖 RFC 9204 静态表、动态表、前缀整数、规范静态
霍夫曼、字段块、编码器/解码器指令流，以及乱序到达时的阻塞与确认状态机。

## 快速开始

```ts
import {
  QpackDecoder,
  QpackEncoder,
} from "./src/index.ts";

const encoder = new QpackEncoder({
  maxTableCapacity: 4096,
  maxBlockedStreams: 16,
});
const decoder = new QpackDecoder({
  maxTableCapacity: 4096,
  maxBlockedStreams: 16,
});

// 编码器可以选择把字段插入动态表并引用它。
const fieldSection = encoder.encodeFieldSection(
  0,
  [
    { name: ":method", value: "GET" },
    { name: "x-request-id", value: "abc-123" },
  ],
  { useDynamicTable: true },
);

// 请求流可能先于编码器流到达。
const first = decoder.decodeFieldSection(0, fieldSection);
// first.status === "blocked"（当 RIC 尚未满足时）

// 编码器流补齐动态表后，自动按到达顺序唤醒并产出 Section Acknowledgment。
const processed = decoder.processEncoderStream(fieldSection.encoderStream);
// processed.decodedSections[0].fields

// 将确认写回编码器，释放该请求流对动态表条目的引用锁。
encoder.processDecoderStream(decoder.takeDecoderStreamData());
```

`encodeFieldSection()` 返回的 `Uint8Array` 还附带只读元数据：

```ts
fieldSection.fieldSection;        // Uint8Array
fieldSection.encoderStream;       // 本次编码产生的编码器流字节
fieldSection.requiredInsertCount; // RIC
fieldSection.base;                // Base
```

也可以使用 `takeEncoderStreamData()` 统一取出编码器流字节。

## 主要 API

### 静态表与霍夫曼

- `STATIC_TABLE` / `QPACK_STATIC_TABLE`：完整 99 项 RFC 9204 静态表。
- `getStaticEntry(index)`、`findStaticIndex(name, value)`、
  `findStaticNameIndex(name)`。
- `huffmanEncode(bytes)`、`huffmanDecode(bytes)`、`huffmanEncodedLength(bytes)`。
- `encodeString(value, options)`、`decodeString(bytes, prefixBits, offset)`。
  字符串编码自动采用“霍夫曼编码更短”时使用霍夫曼，并校验 EOS 填充。

### 动态表

```ts
import { DynamicTable } from "./src/index.ts";

const table = new DynamicTable({
  maxCapacity: 4096,
  initialCapacity: 4096,
  knownReceivedCount: 0,
});

const entry = table.insert("x-name", "value");
entry.size; // "x-name".length + "value".length + 32
entry.absoluteIndex; // 动态表绝对索引从 0 开始
```

索引转换 API：

- `relativeToAbsolute(relativeIndex, base)`：`abs = base - relative - 1`
- `postBaseToAbsolute(postBaseIndex, base)`：`abs = base + postBaseIndex`
- `absoluteToRelative(abs, base)`
- `absoluteToPostBase(abs, base)`

驱逐规则严格为：

```text
evictable(entry) =
  entry.absoluteIndex < knownReceivedCount &&
  entry.referenceCount === 0
```

`pinAbsolute(abs)` / `unpinAbsolute(abs)` 用于未确认请求流的引用锁。
`setKnownReceivedCount(count)` 推进受保护窗口。任何无法满足的插入或缩容都会
抛出 `QpackDynamicTableError`，不会静默驱逐被引用条目。

### RIC 与 Delta Base

- `encodeRequiredInsertCount(ric, maxTableCapacity)`
- `decodeRequiredInsertCount(encoded, maxTableCapacity, totalNumberOfInserts)`
- `encodeFieldSectionPrefix(ric, base, maxTableCapacity)`
- `decodeFieldSectionPrefix(bytes, maxTableCapacity, totalNumberOfInserts)`

其中 `MaxEntries = floor(MaxTableCapacity / 32)`，
`EncodedInsertCount = (RIC % (2 * MaxEntries)) + 1`（RIC 非零）。
解码端会拒绝超过 `2 * MaxEntries` 的非法编码值。

字段块前缀的 `S` 位还原规则：

```text
S=1: Base = RIC - DeltaBase - 1
S=0: Base = RIC + DeltaBase
```

### 字段块与字段行

- `decodeFieldLines(bytes, offset, table, base, ric)`
- `encodeIndexedFieldLine(table, index)`，其中 `table` 为 `"static"`、
  `"dynamic"` 或 `"post-base"`。
- `encodeLiteralFieldLineWithNameReference(...)`
- `encodeLiteralFieldLineWithPostBaseNameReference(...)`
- `encodeLiteralFieldLineWithLiteralName(...)`

实现覆盖 Indexed、Literal With Name Reference、Literal With Literal Name、
Indexed With Post-Base Index、Literal With Post-Base Name Reference 五种
表示，并检查动态索引必须小于 RIC 且条目仍然存在。

### 指令流

编码器流：

- `encodeSetDynamicTableCapacity(capacity)`
- `encodeInsertWithNameReference(table, nameIndex, value, options)`
- `encodeInsertWithLiteralName(name, value, options)`
- `encodeDuplicate(index)`
- `encodeEncoderInstruction(instruction)` /
  `encodeEncoderInstructions(instructions)`

解码器流：

- `encodeSectionAcknowledgment(streamId)`
- `encodeStreamCancellation(streamId)`
- `encodeInsertCountIncrement(increment)`
- `encodeDecoderInstruction(instruction)` /
  `encodeDecoderInstructions(instructions)`

增量解析器 `EncoderInstructionStreamDecoder` 和
`DecoderInstructionStreamDecoder` 支持任意分片输入，保留不完整尾部字节并
在下一块输入时继续解析。

### 连接同步器

`QpackDecoder`：

- `decodeFieldSection(streamId, block)`：返回 `"decoded"` 或 `"blocked"`。
- `processEncoderStream(bytes)` / `feedEncoderStream(bytes)`：应用指令并自动
  唤醒所有 RIC 已满足的阻塞流。
- `cancelStream(streamId)` / `cancel(streamId)`：移出阻塞队列、释放已挂载
  引用锁，并生成 `Stream Cancellation`。
- `takeDecoderStreamData()`：取走待发送的确认/取消/增量指令字节。
- `takeDecodedSections()`：取走已自动唤醒解出的字段块。

阻塞流数量达到 `maxBlockedStreams` 后，新阻塞流会立即抛出
`QpackBlockedStreamsError`，其 `code` 为
`QPACK_DECOMPRESSION_FAILED`，`http3ErrorCode`/`errorCode` 为 `0x200`。

`QpackEncoder`：

- `encodeFieldSection(streamId, fields, options)`
- `encodeStaticFieldSection(...)`、`encodeDynamicFieldSection(...)`
- `setDynamicTableCapacity(capacity)`、`insertEntry(name, value)`、
  `duplicateEntry(index)`
- `processDecoderStream(bytes)` / `feedDecoderStream(bytes)`：处理
  `Section Acknowledgment`、`Stream Cancellation`、`Insert Count Increment`，
  及时释放引用锁并推进 `knownReceivedCount`。
- `takeEncoderStreamData()`：取走待发送的编码器流字节。

## 错误

所有协议错误继承自 `QpackError`：

- `QpackDecompressionError`：`QPACK_DECOMPRESSION_FAILED` (`0x200`)
- `QpackBlockedStreamsError`：阻塞流超限，同为 `0x200`
- `QpackEncoderStreamError`：`QPACK_ENCODER_STREAM_ERROR` (`0x201`)
- `QpackDecoderStreamError`：`QPACK_DECODER_STREAM_ERROR` (`0x202`)
- `QpackDynamicTableError`：动态表容量/驱逐约束失败

## 验证

```bash
npm test
```

测试使用 TypeScript 编写，先由 `tsc` 编译为 ESM，再由 Node 内置测试运行器
执行。覆盖：

- 99 项静态表与 RFC 霍夫曼向量；
- 前缀整数边界、截断和 62 位整数；
- RIC 模运算、非法 `EncodedInsertCount`、正负 Delta Base；
- 绝对/相对/Post-Base 索引与容量公式；
- 四类编码器指令、三类解码器指令及逐字节增量解析；
- 乱序到达触发阻塞、自动唤醒与 Section Acknowledgment；
- 超出 `maxBlockedStreams` 报错；
- 未确认引用与 `KnownReceivedCount` 阻止驱逐；
- `Stream Cancellation` 释放引用锁并允许后续驱逐。
