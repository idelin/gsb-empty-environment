# MQTT 5 字节级流式报文解析组件

零第三方依赖的 TypeScript ESM 组件，用于物联网接入代理在任意 TCP/WebSocket 分片到达时增量解析 MQTT v5 二进制报文。解析器覆盖固定报头标志位、最多 4 字节的规范可变字节整数（VBI）、MQTT v5 可变报头、带总长度前缀的多类型属性列表和各类载荷。

## 能力边界

- 任意分片投喂：支持 1 字节、固定块、随机块、跨 VBI 与跨属性列表撕裂。
- 同步增量 API：`push(chunk)` 返回本次已完整解出的报文数组；未完整帧保留在内部缓冲区。
- 精确违规异常：统一抛出 `ProtocolError`，包含全局流偏移 `offset`、包内偏移 `packetOffset`、错误码和字段名。
- 严格校验：
  - VBI 超过 4 字节。
  - 冗余/非最短 VBI 编码。
  - 非法固定报文类型与固定标志位、PUBLISH QoS 3。
  - 非规范 UTF-8：过长编码、代理项、越界码点和非法续字节。
  - 空/NUL 主题，以及 PUBLISH 主题中的通配符。
  - 未知属性、属性值越界和禁止重复属性。
  - User Property 可重复；PUBLISH 中的 Subscription Identifier 按 MQTT 语义可重复。
  - Property Length 超出 Remaining Length、属性列表未精确消费、报文尾部未消费等长度不匹配。
- 解码报文类型：`CONNECT`、`CONNACK`、`PUBLISH`、`PUBACK`、`PUBREC`、`PUBREL`、`PUBCOMP`、`SUBSCRIBE`、`SUBACK`、`UNSUBSCRIBE`、`UNSUBACK`、`PINGREQ`、`PINGRESP`、`DISCONNECT`、`AUTH`。
- 运行时仅使用 JavaScript 内置能力和 `TextDecoder`，不依赖 npm 包。

## 快速使用

```ts
import { MqttStreamParser, ProtocolError } from './src/index.ts';

const parser = new MqttStreamParser({
  onPacket(packet) {
    // 每个完整报文在解析成功后立即回调；也可以从 push() 返回值收集。
    console.log(packet.typeName, packet.topicName, packet.payload);
  },
});

for (const chunk of networkChunks) {
  try {
    const packets = parser.push(chunk);
    for (const packet of packets) {
      handlePacket(packet);
    }
  } catch (error) {
    if (error instanceof ProtocolError) {
      console.error(`协议违规 ${error.code} at offset ${error.offset}: ${error.message}`);
      // error.packetStart / error.packetOffset / error.field 可用于连接熔断和诊断。
    }
    throw error;
  }
}

parser.end();
```

`push` 接受 `Uint8Array`、Node `Buffer`、`ArrayLike<number>`、数字数组或单个字节数值；`feed()` 和 `write()` 是同义方法。单次完整字节流也可以直接使用：

```ts
import { parseMqttStream } from './src/index.ts';

const packets = parseMqttStream(inputBytes);
```

低阶单包入口适合已有帧游标或逐字节参考实现：

```ts
import { parsePacketAt } from './src/index.ts';

const first = parsePacketAt(stream, 0);
console.log(first.packet, first.nextOffset);
```

## 报文对象

核心对象为 `MqttPacket`，公共字段包括：

- 帧定位：`type`、`typeName`、`flags`、`packetStart`、`packetEnd`、`remainingLength`、`remainingLengthOffset`。
- PUBLISH：`topicName`/`topic`、`packetId`、`qos`、`dup`、`retain`、`payload`、`properties`、`userProperties`。
- CONNECT：`protocolName`、`protocolVersion`、`connectFlags`、`keepAlive`、`clientId`、`will*`、`userName`、`password`。
- 订阅：`topicFilters`，每项包含 `topicFilter`、`qos`、`noLocal`、`retainAsPublished`、`retainHandling`、`options`。
- 应答：`packetId`、`reasonCode`、`reasonCodeName`、`reasonCodes`、`sessionPresent`。
- 属性便捷字段：`contentType`、`responseTopic`、`correlationData`、`reasonString`、`receiveMaximum`、`topicAlias`、`subscriptionIdentifiers`、`maximumPacketSize` 等。
- `properties` 保留有序属性列表：`{ id, name, kind, value, offset }`；二进制值和 `payload` 均为独立复制的 `Uint8Array`。

## 偏移约定

`ProtocolError.offset` 是相对于投喂字节流起点的绝对字节偏移；同一违规在整包投喂、1 字节投喂和随机分片下保持一致。

| 违规 | `offset` 指向 |
| --- | --- |
| 非法报文类型或固定标志 | 固定头首字节 |
| 第五个 VBI 字节 | 第 5 个 VBI 字节 |
| 非规范 VBI | 导致编码可判定为冗余的最后一个 VBI 字节 |
| 非法 UTF-8 | 第一个非法首字节或非法续字节 |
| 重复禁止属性 | 第二个重复属性的 Identifier 字节 |
| 属性总长越界 | Property Length VBI 的首字节 |
| 字段截断/长度前缀越界 | 当前读取位置或对应长度前缀，错误对象同时提供 `expected`/`actual` |

除 `offset` 外，错误对象还提供 `absoluteOffset`、`byteOffset`、`at`、`position`、`packetStart`、`packetOffset`、`code`、`field`、`expected` 和 `actual` 别名/诊断字段；`ParseError` 与 `ProtocolError` 是同一个错误类的导出别名。

## 测试与性能

运行全部测试：

```bash
npm test
```

测试包含独立逐字节参考解码器 `test/byte-reference.ts`、规范化比较器、确定性随机报文生成器，以及以下分片矩阵：

- 固定块大小：1、2、3、5、7、13、64、256 字节。
- 多种种子的随机块，最大块分别覆盖小分片和普通网络分片。
- 覆盖 VBI 边界、属性列表边界、多类型属性、User Property、重复 Subscription ID、所有主要报文类型。
- 对拍内容包括报文类型、标志、全局起止偏移、主题、Packet ID、属性有序列表、User Property、订阅选项、原因码和逐字节载荷。
- 违规测试在整包、固定分片和随机分片下断言相同错误码与精确偏移。
- 随机字节健壮性测试保证畸形输入只产生 `ProtocolError`，不会以底层类型异常泄漏。

运行 10 MiB 基准：

```bash
npm run bench
```

基准构造约 9,540 个带属性和 1 KiB 载荷的 PUBLISH 报文，测量整包、最大 64/16 字节随机分片和单字节投喂。脚本对所有模式执行 1200 ms 门槛；在当前开发环境中各模式均有数量级余量。

## 源码结构

- `src/errors.ts`：`ProtocolError` 与违规码。
- `src/varint.ts`：规范 VBI 编解码、非规范和四字节上限检查。
- `src/utf8.ts`：严格 UTF-8 校验与 MQTT 主题检查。
- `src/reader.ts`：有界字节读取器、长度前缀字符串和二进制数据。
- `src/properties.ts`：MQTT v5 属性注册表、类型解码和重复规则。
- `src/packet-types.ts`：报文类型、固定头标志校验。
- `src/packet.ts`：`MqttPacket` 等对象模型和原因码名称。
- `src/packet-parser.ts`：各控制包布局解码与 `parsePacketAt`。
- `src/buffer.ts`：可增长、可压缩的流式字节缓冲区。
- `src/stream-parser.ts`：分片驱动器、回调、`end()` 和一次性 API。
- `src/index.ts`：统一公共导出；`src/parser.ts` 与根 `index.ts` 提供兼容入口。

## 运行环境

推荐 Node.js 23（本仓库验证版本为 `v23.9.0`）。测试脚本使用 Node 内置 TypeScript 类型剥离：

```bash
node --experimental-strip-types --test
```

组件源码只使用 ECMAScript、`Uint8Array`、`TextDecoder` 和 `performance`（仅基准脚本）等平台内置能力，不需要安装依赖或构建步骤。
