import assert from "node:assert/strict";
import test from "node:test";
import {
  AckPolicy,
  DeliverPolicy,
  JetStream,
  JetStreamError,
  RetentionPolicy,
  matchesSubject,
  subjectsOverlap,
} from "../index.js";

function limitsStream(overrides = {}) {
  const engine = new JetStream();
  const stream = engine.addStream({
    name: "EVENTS",
    subjects: ["events.>"],
    retention: RetentionPolicy.Limits,
    ...overrides,
  });
  return { engine, stream };
}

test("subject wildcards and overlap", () => {
  assert.equal(matchesSubject("events.*", "events.one"), true);
  assert.equal(matchesSubject("events.*", "events.one.two"), false);
  assert.equal(matchesSubject("events.>", "events.one.two"), true);
  assert.equal(matchesSubject("events.>", "events"), false);
  assert.equal(subjectsOverlap("events.*", "events.>"), true);
  assert.equal(subjectsOverlap("events.*", "events.created"), true);
  assert.equal(subjectsOverlap("events.created", "events.deleted"), false);
  assert.equal(subjectsOverlap("events.>", "events"), false);
});

test("WorkQueue rejects overlapping filters and deletes on one ack", () => {
  const { stream } = limitsStream({ retention: RetentionPolicy.WorkQueue });
  stream.addConsumer({
    durableName: "orders",
    filterSubject: "events.order.*",
    deliverPolicy: DeliverPolicy.All,
  });
  assert.throws(
    () =>
      stream.addConsumer({
        durableName: "all-orders",
        filterSubject: "events.order.>",
      }),
    (error) =>
      error instanceof JetStreamError &&
      error.code === "WORKQUEUE_FILTER_OVERLAP",
  );

  const consumers = stream.consumers;
  const ack = stream.publish("events.order.created", "ok");
  const worker = consumers[0];
  const [message] = worker.pull(1);
  assert.equal(message.seq, ack.seq);
  message.ack();
  assert.equal(stream.getMessageCount(), 0);
});

test("Interest retains until every matching consumer acknowledges", () => {
  const { stream } = limitsStream({ retention: RetentionPolicy.Interest });
  const one = stream.addConsumer({
    durableName: "one",
    filterSubject: "events.>",
    deliverPolicy: DeliverPolicy.All,
  });
  const two = stream.addConsumer({
    durableName: "two",
    filterSubject: "events.created",
    deliverPolicy: DeliverPolicy.All,
  });
  const ack = stream.publish("events.created", "payload");
  const [messageOne] = one.pull(1);
  const [messageTwo] = two.pull(1);
  one.ack(messageOne);
  assert.equal(stream.messageCount, 1);
  two.ack(messageTwo);
  assert.equal(stream.messageCount, 0);
  assert.equal(ack.seq, 1);
});

test("AckAll cascades over all lower in-flight sequences", () => {
  const { stream } = limitsStream();
  const consumer = stream.addConsumer({
    durableName: "all-ack",
    ackPolicy: AckPolicy.All,
    deliverPolicy: DeliverPolicy.All,
    maxAckPending: 10,
  });
  stream.publish("events.one", "1");
  stream.publish("events.two", "2");
  stream.publish("events.three", "3");
  const messages = consumer.pull(3);
  assert.equal(messages.length, 3);
  assert.equal(consumer.numAckPending, 3);
  messages[2].ack();
  assert.equal(consumer.numAckPending, 0);
});

test("BackOff is stepped and AckProgress renews the current timer", () => {
  const { engine, stream } = limitsStream();
  const consumer = stream.addConsumer({
    durableName: "backoff",
    deliverPolicy: DeliverPolicy.All,
    ackWait: 1_000,
    backoff: [100, 250, 500],
    maxDeliver: 5,
  });
  stream.publish("events.one", "1");
  const [first] = consumer.pull(1);
  assert.equal(first.deliveryCount, 1);

  engine.advanceTime(90);
  first.progress();
  engine.advanceTime(90);
  assert.equal(consumer.numAckPending, 1);
  assert.equal(consumer.numRedelivered, 0);

  engine.advanceTime(10);
  const [second] = consumer.pull(1);
  assert.equal(second.deliveryCount, 2);
  assert.equal(second.redelivered, true);

  engine.advanceTime(249);
  assert.equal(consumer.pull(1).length, 0);
  engine.advanceTime(1);
  const [third] = consumer.pull(1);
  assert.equal(third.deliveryCount, 3);
  third.ack();
});

test("NAK delay, term, and max delivery advisory", () => {
  const { engine, stream } = limitsStream();
  const consumer = stream.addConsumer({
    durableName: "lifecycle",
    deliverPolicy: DeliverPolicy.All,
    ackWait: 100,
    maxDeliver: 2,
  });
  stream.publish("events.one", "1");
  const [first] = consumer.pull(1);
  first.nak(0);
  const [second] = consumer.pull(1);
  assert.equal(second.deliveryCount, 2);
  engine.advanceTime(100);
  assert.equal(stream.advisories.length, 1);
  assert.equal(consumer.numAckPending, 0);
  assert.equal(consumer.pull(1).length, 0);

  stream.publish("events.two", "2");
  const [third] = consumer.pull(1);
  third.nak(50);
  assert.equal(consumer.pull(1).length, 0);
  engine.advanceTime(50);
  const [fourth] = consumer.pull(1);
  assert.equal(fourth.deliveryCount, 2);
  fourth.term();
  assert.equal(consumer.pull(1).length, 0);
});

test("dedupe window and expected last subject sequence", () => {
  const { engine, stream } = limitsStream({ duplicateWindow: 50 });
  const first = stream.publish("events.one", "1", { msgId: "id-1" });
  const duplicate = stream.publish("events.one", "other", { msgId: "id-1" });
  assert.deepEqual(duplicate, {
    stream: "EVENTS",
    seq: first.seq,
    duplicate: true,
    duplicateSeq: first.seq,
  });
  assert.equal(stream.messageCount, 1);

  assert.throws(
    () =>
      stream.publish("events.one", "blocked", {
        expectedLastSubjectSeq: 0,
      }),
    (error) =>
      error instanceof JetStreamError &&
      error.code === "EXPECTED_LAST_SUBJECT_SEQ_MISMATCH",
  );
  const second = stream.publish("events.one", "2", {
    expectedLastSubjectSeq: first.seq,
  });
  assert.equal(second.seq, 2);

  engine.advanceTime(51);
  const afterWindow = stream.publish("events.one", "3", { msgId: "id-1" });
  assert.equal(afterWindow.duplicate, false);
  assert.equal(afterWindow.seq, 3);
});

test("deliver policies and MaxAckPending backpressure", () => {
  const { stream } = limitsStream();
  stream.publish("events.a", "1");
  stream.publish("events.b", "2");
  stream.publish("events.a", "3");

  const last = stream.addConsumer({
    durableName: "last",
    deliverPolicy: DeliverPolicy.Last,
  });
  assert.deepEqual(last.pull(1).map((message) => message.seq), [3]);
  assert.equal(last.pull(1).length, 0);

  const perSubject = stream.addConsumer({
    durableName: "per-subject",
    deliverPolicy: DeliverPolicy.LastPerSubject,
  });
  assert.deepEqual(
    perSubject.pull(10).map((message) => message.seq),
    [2, 3],
  );

  const bySequence = stream.addConsumer({
    durableName: "by-sequence",
    deliverPolicy: DeliverPolicy.ByStartSequence,
    optStartSeq: 2,
  });
  assert.deepEqual(
    bySequence.pull(10).map((message) => message.seq),
    [2, 3],
  );

  const newMessages = stream.addConsumer({
    durableName: "new",
    deliverPolicy: DeliverPolicy.New,
  });
  assert.equal(newMessages.pull(1).length, 0);
  stream.publish("events.c", "4");
  assert.equal(newMessages.pull(1)[0].seq, 4);

  const limited = stream.addConsumer({
    durableName: "limited",
    deliverPolicy: DeliverPolicy.All,
    maxAckPending: 1,
  });
  assert.equal(limited.pull(10).length, 1);
  assert.equal(limited.pull(10).length, 0);
});

test("MaxWaiting applies to outstanding pull requests", () => {
  const { stream } = limitsStream();
  const consumer = stream.addConsumer({
    durableName: "waiter",
    deliverPolicy: DeliverPolicy.New,
    maxWaiting: 1,
  });
  const first = consumer.pull({ batch: 1, expires: 20 });
  assert.equal(first.length, 0);
  assert.throws(() => consumer.pull({ batch: 1, expires: 20 }), {
    code: "MAX_WAITING_EXCEEDED",
  });
});

test("limits and purge preserve monotonic stream sequence", () => {
  const { engine, stream } = limitsStream({
    maxMsgs: 2,
    maxMsgsPerSubject: 1,
  });
  stream.publish("events.a", "1");
  stream.publish("events.a", "2");
  stream.publish("events.b", "3");
  assert.deepEqual(stream.getMessages().map((message) => message.seq), [2, 3]);

  const purged = stream.purge({ filter: "events.>" });
  assert.equal(purged.purged, 2);
  assert.equal(stream.messageCount, 0);
  const next = stream.publish("events.c", "4");
  assert.equal(next.seq, 4);

  engine.advanceTime(1);
});

test("MaxAge and discard-new limits", () => {
  const { engine, stream } = limitsStream({ maxAge: 100 });
  stream.publish("events.a", "1");
  engine.advanceTime(101);
  assert.equal(stream.messageCount, 0);

  const second = limitsStream({
    maxMsgs: 1,
    discard: "new",
  }).stream;
  second.publish("events.a", "1");
  assert.throws(
    () => second.publish("events.b", "2"),
    (error) => error.code === "MAX_MSGS_EXCEEDED",
  );
  assert.equal(second.lastSeq, 1);
});

test("push delivery honors MaxAckPending and timed redelivery", () => {
  const { engine, stream } = limitsStream();
  const consumer = stream.addConsumer({
    durableName: "push",
    deliverPolicy: DeliverPolicy.All,
    ackWait: 100,
    maxAckPending: 1,
  });
  const deliveries = [];
  consumer.consume((message) => deliveries.push(message));
  stream.publish("events.one", "1");
  stream.publish("events.two", "2");
  assert.equal(deliveries.length, 1);
  engine.advanceTime(100);
  assert.equal(deliveries.length, 2);
  assert.equal(deliveries[1].deliveryCount, 2);
  deliveries[1].ack();
  assert.equal(deliveries.length, 3);
  assert.equal(deliveries[2].seq, 2);
  deliveries[2].ack();
});

test("await pull waits for a future message", async () => {
  const { stream } = limitsStream();
  const consumer = stream.addConsumer({
    durableName: "waiter",
    deliverPolicy: DeliverPolicy.New,
  });
  const pending = consumer.pull({ batch: 2, expires: 200 });
  setTimeout(() => {
    stream.publish("events.one", "1");
    stream.publish("events.two", "2");
  }, 5);
  const messages = await pending;
  assert.deepEqual(messages.map((message) => message.seq), [1, 2]);
});

test("AckWait expires and redelivers; term prevents future delivery", () => {
  const { engine, stream } = limitsStream();
  const consumer = stream.addConsumer({
    durableName: "ack-wait",
    deliverPolicy: DeliverPolicy.All,
    ackWait: 50,
  });
  stream.publish("events.one", "1");
  const [first] = consumer.pull(1);
  assert.equal(first.deliveryCount, 1);
  engine.advanceTime(50);
  const [second] = consumer.pull(1);
  assert.equal(second.deliveryCount, 2);
  second.term();
  engine.advanceTime(100);
  assert.equal(consumer.pull(1).length, 0);
});

test("WorkQueue filter slot can be reused after consumer deletion", () => {
  const { stream } = limitsStream({ retention: RetentionPolicy.WorkQueue });
  const first = stream.addConsumer({
    durableName: "first",
    filterSubject: "events.*",
  });
  assert.throws(() =>
    stream.addConsumer({
      durableName: "second",
      filterSubject: "events.created",
    }),
  );
  first.delete();
  const second = stream.addConsumer({
    durableName: "second",
    filterSubject: "events.created",
  });
  assert.equal(second.name, "second");
});
