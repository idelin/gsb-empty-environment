NATS JetStream 在单一流（Stream）之上支持 `Limits`、`Interest`、`WorkQueue` 三种保留策略以及复杂的持久消费者（Durable Consumer）确认与重投语义，各策略组合的边界极易出错：在 `WorkQueue` 策略下，任意两条消息过滤器（Filter Subject，支持 `*` 单段与 `>` 尾段通配）重叠的活跃消费者绝不可同时存在（创建冲突消费者必须立刻拒绝！），且消息一旦被唯一匹配消费者 `Ack` 确认即从流中物理删除；而在 `Interest` 策略下，消息仅在**所有**匹配该主题的活跃消费者均已确认后才可清理；在消费投递端，`AckExplicit` 模式下支持 `AckWait` 超时自动重投、`AckNak(delay)` 指定延迟重投、`AckProgress` 重置超时计时器、`AckTerm` 永久终止不再重投、阶梯 `BackOff` 序列（覆盖默认 `AckWait`）、`MaxDeliver` 上限达标推送 `Advisory` 并释放槽位，以及 `MaxAckPending` 飞行上限背压！为消息流处理引擎交付可导入的零外部依赖 TypeScript JetStream 流与消费者状态引擎库。规则：1）实现支持 `*`/`>` 主题通配匹配的 Stream 存储（含 `Limits` 按 `MaxMsgs`/`MaxBytes`/`MaxAge`/`MaxMsgsPerSubject` 及 `DiscardOld`/`DiscardNew` 淘汰、`WorkQueue` 过滤重叠互斥校验与单 Ack 即删、`Interest` 全匹配消费者确认即删）；2）实现消息去重窗口（`Nats-Msg-Id` 在 `DuplicateWindow` 内防重）与期望序列乐观锁（`ExpectedLastSeq`/`ExpectedLastSubjectSeq` 不符拒绝发布！）；3）完整实现 Push/Pull 消费者投递状态机（`DeliverAll`/`DeliverLast`/`DeliverNew`/`DeliverByStartSeq`/`DeliverLastPerSubject`），精确处理 `MaxAckPending` 背压、`AckExplicit`/`AckAll`（确认某序号同时级联确认所有更小在途序号！）、`AckNak(delay)`、`AckProgress`、`AckTerm`、`BackOff` 数组阶梯退避及 `MaxDeliver` 死信通知；4）支持 `MaxWaiting` 拉取队列限流与流 Purge（按主题过滤清空同时保留序列号单调递增）。验收覆盖 `WorkQueue` 通配过滤重叠拒绝、`Interest` 多消费者全确认清理、`AckAll` 级联确认、`BackOff` 阶梯与 `AckProgress` 续命、`Nats-Msg-Id` 去重窗口及 `ExpectedLastSubjectSeq` 乐观锁拦截。

## 实现概览

这是纯内存、零外部依赖的 TypeScript 状态引擎，不连接真实 NATS 服务器。时间参数
（`maxAge`、`ackWait`、`backoff`、拉取 `expires`）统一使用毫秒。

```ts
import {
  JetStream,
  RetentionPolicy,
  DeliverPolicy,
  AckPolicy,
} from "ps-48bdfe98d7";

const js = new JetStream();
const stream = js.addStream({
  name: "ORDERS",
  subjects: ["orders.>"],
  retention: RetentionPolicy.WorkQueue,
  maxMsgs: 10_000,
  maxAge: 60_000,
  discard: "old",
  duplicateWindow: 30_000,
});

const consumer = stream.addConsumer({
  durableName: "worker",
  filterSubject: "orders.*",
  deliverPolicy: DeliverPolicy.All,
  ackPolicy: AckPolicy.Explicit,
  ackWait: 1_000,
  backoff: [1_000, 5_000, 30_000],
  maxAckPending: 64,
  maxDeliver: 5,
});

const ack = stream.publish("orders.created", "payload", { msgId: "order-1" });
const [message] = consumer.pull(1);
message?.ack();
```

## 主要 API

- `JetStream#addStream(config | name, config?)` / `createStream`：创建流。
- `Stream#publish(subject, data?, options?)`：发布消息；支持 `msgId`、
  `Nats-Msg-Id`、`expectedLastSeq`、`expectedLastSubjectSeq`。
- `Stream#addConsumer(config | name, config?)`：创建 Push/Pull 消费者。
- `Consumer#pull(countOrOptions?, expires?)`：返回同步消息数组，同时可 `await`
  等待新消息；`fetch` / `pullAsync` 返回 Promise。
- `Consumer#consume(callback)` / `subscribe`：Push 投递，受 `maxAckPending` 背压。
- `message.ack()` / `nak(delay)` / `progress()` / `term()`：确认状态机。
- `consumer.ack(seqOrMessage)`、`nak`、`progress`、`term`：等价的服务端操作入口。
- `js.advanceTime(ms)`、`stream.advanceTime(ms)`：确定性推进时间，用于测试超时、
  BackOff、AckProgress 与 MaxDeliver。
- `Stream#purge(filter?)`：按主题过滤清理，序列号保持单调。
- `WorkQueue` 冲突会同步抛出 `JetStreamError`，错误码为
  `WORKQUEUE_FILTER_OVERLAP`。

发布后可直接使用生成的 ESM JavaScript（`index.js` / `src/index.js`），也可直接
阅读或编译 TypeScript 源码；`npm test` 会先编译再运行内置验收测试。
