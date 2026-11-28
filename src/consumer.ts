import { Clock } from "./clock.js";
import { normalizeConsumerConfig } from "./config.js";
import { JetStreamError } from "./errors.js";
import { TinyEmitter, callableView } from "./info.js";
import { subjectMatchesAny } from "./subjects.js";
import type { Stream } from "./stream.js";
import {
  AckPolicy,
  DeliverPolicy,
  type AckResult,
  type Advisory,
  type ConsumerCallback,
  type ConsumerConfig,
  type ConsumerInfo,
  type ConsumerInfoView,
  type ConsumerState,
  type ConsumerStateView,
  type DeliveredMessage,
  type Headers,
  type PullOptions,
  type ResolvedConsumerConfig,
  type StoredMessage,
} from "./types.js";

interface Flight {
  seq: number;
  deliveryCount: number;
  deadline: number;
  delay: number;
}

interface RetryEntry {
  seq: number;
  dueAt: number;
}

interface PullWaiter {
  messages: DeliveredMessage[];
  batch: number;
  resolve: (messages: DeliveredMessage[]) => void;
  reject: (error: Error) => void;
  timer?: ReturnType<typeof setTimeout>;
  deadline?: number;
  settled: boolean;
}

interface ConsumerEvents {
  message: DeliveredMessage;
  advisory: Advisory;
  error: Error;
}

export type PullBatch = DeliveredMessage[] & PromiseLike<DeliveredMessage[]>;

export type PushSubscription = (() => void) & {
  unsubscribe: () => void;
  close: () => void;
};

function isObject(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null;
}

function unrefTimer(timer: ReturnType<typeof setTimeout>): void {
  const candidate = timer as ReturnType<typeof setTimeout> & {
    unref?: () => void;
  };
  candidate.unref?.();
}

function refTimer(timer: ReturnType<typeof setTimeout>): void {
  const candidate = timer as ReturnType<typeof setTimeout> & {
    ref?: () => void;
  };
  candidate.ref?.();
}

function messageSequence(value: unknown): number | undefined {
  if (typeof value === "number" && Number.isInteger(value) && value > 0) {
    return value;
  }
  if (typeof value === "string" && /^\d+$/.test(value)) {
    return Number(value);
  }
  if (isObject(value)) {
    for (const key of [
      "seq",
      "streamSequence",
      "stream_seq",
      "sequence",
      "deliverySeq",
    ]) {
      const candidate = value[key];
      if (
        typeof candidate === "number" &&
        Number.isInteger(candidate) &&
        candidate > 0
      ) {
        return candidate;
      }
    }
    if (isObject(value.message)) {
      return messageSequence(value.message);
    }
  }
  return undefined;
}

function parsePullArguments(
  first?: number | PullOptions,
  second?: number | PullOptions,
): { batch: number; expires?: number; noWait: boolean } {
  let batch = 1;
  let expires: number | undefined;
  let noWait = false;
  const options: PullOptions =
    isObject(first) ? first : isObject(second) ? second : {};

  if (typeof first === "number") {
    batch = first;
  } else if (isObject(first)) {
    const raw = first as Record<string, unknown>;
    batch = Number(
      raw.batch ??
        raw.count ??
        raw.maxMessages ??
        raw.max_messages ??
        raw.batch_size ??
        1,
    );
  }

  if (typeof second === "number") {
    expires = second;
  }
  const optionExpires =
    options.expires ??
    options.timeout ??
    (options as Record<string, unknown>).expires_at;
  if (optionExpires !== undefined) {
    expires = Number(optionExpires);
  }
  noWait =
    Boolean((options as Record<string, unknown>).no_wait) ||
    Boolean(options.noWait) ||
    options.wait === false;
  if (options.wait === true && expires === undefined) {
    expires = 30_000;
  }

  if (!Number.isFinite(batch) || batch <= 0) {
    throw new JetStreamError(
      "INVALID_CONFIG",
      "pull batch must be a positive number",
    );
  }
  batch = Math.floor(batch);
  if (expires !== undefined && (!Number.isFinite(expires) || expires < 0)) {
    throw new JetStreamError(
      "INVALID_CONFIG",
      "pull expiration must be a non-negative number",
    );
  }
  return { batch, expires, noWait };
}

export class Consumer {
  readonly stream: Stream;
  readonly config: ResolvedConsumerConfig;
  readonly clock: Clock;
  readonly name: string;
  readonly created: number;
  readonly advisories: Advisory[] = [];
  active = true;
  paused = false;

  private readonly emitter = new TinyEmitter<ConsumerEvents>();
  private readonly inFlight = new Map<number, Flight>();
  private readonly deliveries = new Map<number, number>();
  private readonly acknowledged = new Set<number>();
  private readonly terminated = new Set<number>();
  private readonly retry = new Map<number, RetryEntry>();
  private readonly eligible: number[] = [];
  private readonly eligibleSet = new Set<number>();
  private readonly waiters: PullWaiter[] = [];
  private readonly timers = new Map<string, ReturnType<typeof setTimeout>>();
  private cursor = 1;
  private handler?: ConsumerCallback;
  private dispatching = false;
  private closed = false;
  private deliveredCount = 0;
  private redeliveredCount = 0;
  private ackFloorValue = 0;

  constructor(
    stream: Stream,
    config: ResolvedConsumerConfig | ConsumerConfig,
    clock: Clock = stream.clock,
  ) {
    const resolved = normalizeConsumerConfig(config as ConsumerConfig);
    if (!resolved.name) {
      resolved.name = `consumer-${Date.now().toString(36)}`;
    }
    this.stream = stream;
    this.config = resolved;
    this.clock = clock;
    this.name = resolved.name;
    this.created = clock.now();
    this.initializeDeliveryPosition();
  }

  get maxAckPending(): number {
    return this.config.maxAckPending;
  }

  get durableName(): string {
    return this.config.durableName ?? this.name;
  }

  get filterSubject(): string | undefined {
    return this.config.filterSubjects[0];
  }

  get filterSubjects(): string[] {
    return [...this.config.filterSubjects];
  }

  get ackPolicy(): AckPolicy {
    return this.config.ackPolicy;
  }

  get deliverPolicy(): DeliverPolicy {
    return this.config.deliverPolicy;
  }

  get numAckPending(): number {
    return this.inFlight.size;
  }

  get ackPending(): number {
    return this.inFlight.size;
  }

  get numRedelivered(): number {
    return this.redeliveredCount;
  }

  get delivered(): number {
    return this.deliveredCount;
  }

  get waiting(): number {
    return this.waiters.filter((waiter) => !waiter.settled).length;
  }

  get numWaiting(): number {
    return this.waiting;
  }

  get numPending(): number {
    return this.computePending();
  }

  get pending(): number {
    return this.computePending();
  }

  get ackFloor(): number {
    return this.ackFloorValue;
  }

  get deliveryCount(): number {
    return this.deliveredCount;
  }

  matchesSubject(subject: string): boolean {
    return (
      this.config.filterSubjects.length === 0 ||
      subjectMatchesAny(this.config.filterSubjects, subject)
    );
  }

  pull(
    first?: number | PullOptions,
    second?: number | PullOptions,
  ): PullBatch {
    this.assertOpen();
    const { batch, expires, noWait } = parsePullArguments(first, second);
    const now = this.clock.now();
    this.stream.tick(now);
    const messages = this.takeDeliveries(batch, now);
    const result = messages as PullBatch;

    let resolvePromise!: (messages: DeliveredMessage[]) => void;
    let rejectPromise!: (error: Error) => void;
    let waiterReference: PullWaiter | undefined;
    const promise = new Promise<DeliveredMessage[]>((resolve, reject) => {
      resolvePromise = resolve;
      rejectPromise = reject;
    });
    const then = (
      onFulfilled?: ((value: DeliveredMessage[]) => unknown) | null,
      onRejected?: ((reason: unknown) => unknown) | null,
    ) => {
      if (waiterReference?.timer !== undefined) {
        refTimer(waiterReference.timer);
      }
      return promise.then(onFulfilled, onRejected);
    };
    const catchMethod = (onRejected?: ((reason: unknown) => unknown) | null) => {
      if (waiterReference?.timer !== undefined) {
        refTimer(waiterReference.timer);
      }
      return promise.catch(onRejected);
    };
    const finallyMethod = (onFinally?: (() => void) | null) => {
      if (waiterReference?.timer !== undefined) {
        refTimer(waiterReference.timer);
      }
      return promise.finally(onFinally);
    };
    Object.defineProperties(result, {
      then: { value: then, enumerable: false },
      catch: { value: catchMethod, enumerable: false },
      finally: { value: finallyMethod, enumerable: false },
    });

    if (
      result.length >= batch ||
      noWait ||
      expires === undefined ||
      expires <= 0
    ) {
      resolvePromise([...result]);
      return result;
    }

    waiterReference = this.addWaiter({
      messages: result,
      batch,
      resolve: resolvePromise,
      reject: rejectPromise,
      deadline: now + expires,
      settled: false,
    });
    return result;
  }

  pullBatch(
    first?: number | PullOptions,
    second?: number | PullOptions,
  ): PullBatch {
    return this.pull(first, second);
  }

  fetch(
    first?: number | PullOptions,
    second?: number | PullOptions,
  ): Promise<DeliveredMessage[]> {
    this.assertOpen();
    const { batch, expires, noWait } = parsePullArguments(first, second);
    const now = this.clock.now();
    this.stream.tick(now);
    const messages = this.takeDeliveries(batch, now);
    if (
      messages.length >= batch ||
      noWait ||
      expires === undefined ||
      expires <= 0
    ) {
      return Promise.resolve(messages);
    }
    return new Promise<DeliveredMessage[]>((resolve, reject) => {
      this.addWaiter(
        {
          messages,
          batch,
          resolve,
          reject,
          deadline: now + expires,
          settled: false,
        },
        true,
      );
    });
  }

  pullAsync(
    first?: number | PullOptions,
    second?: number | PullOptions,
  ): Promise<DeliveredMessage[]> {
    return this.fetch(first, second);
  }

  async next(timeout = 30_000): Promise<DeliveredMessage | undefined> {
    const messages = await this.fetch(1, timeout);
    return messages[0];
  }

  pullOne(timeout?: number): PullBatch {
    return this.pull(1, timeout);
  }

  pullMessages(
    first?: number | PullOptions,
    second?: number | PullOptions,
  ): PullBatch {
    return this.pull(first, second);
  }

  consume(
    callbackOrOptions:
      | ConsumerCallback
      | {
          callback?: ConsumerCallback;
          handler?: ConsumerCallback;
          cb?: ConsumerCallback;
        },
  ): PushSubscription {
    this.assertOpen();
    const callback =
      typeof callbackOrOptions === "function"
        ? callbackOrOptions
        : callbackOrOptions.callback ??
          callbackOrOptions.handler ??
          callbackOrOptions.cb;
    if (!callback) {
      throw new JetStreamError(
        "INVALID_CONFIG",
        "a push consumer requires a message callback",
      );
    }
    this.handler = callback;
    const unsubscribe = (() => {
      if (this.handler === callback) {
        this.handler = undefined;
      }
    }) as PushSubscription;
    unsubscribe.unsubscribe = unsubscribe;
    unsubscribe.close = unsubscribe;
    this.dispatchPush();
    return unsubscribe;
  }

  subscribe(
    callback:
      | ConsumerCallback
      | {
          callback?: ConsumerCallback;
          handler?: ConsumerCallback;
          cb?: ConsumerCallback;
        },
  ): PushSubscription {
    return this.consume(callback);
  }

  onMessage(callback: ConsumerCallback): PushSubscription {
    return this.consume(callback);
  }

  push(callback: ConsumerCallback): PushSubscription {
    return this.consume(callback);
  }

  ack(value: unknown, options?: Record<string, unknown>): AckResult {
    return this.acknowledge(value, options);
  }

  acknowledge(value?: unknown, _options?: Record<string, unknown>): AckResult {
    this.assertOpen();
    const seq = value === undefined ? this.highestInFlight() : messageSequence(value);
    if (seq === undefined) {
      return { ok: false, status: "none" };
    }
    if (this.config.ackPolicy === AckPolicy.None) {
      return { ok: false, status: "none", seq };
    }
    if (this.config.ackPolicy === AckPolicy.All) {
      return this.acknowledgeSequences(
        [...this.inFlight.keys()].filter((candidate) => candidate <= seq),
        "all",
        seq,
      );
    }
    return this.acknowledgeSequences([seq], "explicit", seq);
  }

  nak(value: unknown, delayOrOptions: number | { delay?: number } = 0): AckResult {
    this.assertOpen();
    const seq = messageSequence(value);
    if (seq === undefined) {
      return { ok: false, status: "none" };
    }
    const delay = isObject(delayOrOptions)
      ? Number(delayOrOptions.delay ?? 0)
      : Number(delayOrOptions);
    if (!Number.isFinite(delay) || delay < 0) {
      throw new JetStreamError(
        "INVALID_CONFIG",
        "NAK delay must be a non-negative number",
      );
    }
    const flight = this.inFlight.get(seq);
    if (flight) {
      this.clearTimer(`flight:${seq}`);
      this.inFlight.delete(seq);
    }
    if (this.acknowledged.has(seq)) {
      this.retry.delete(seq);
      this.removeEligible(seq);
      this.clearTimer(`retry:${seq}`);
      return { ok: false, status: "nak", seq };
    }
    if (!this.stream.getStoredMessage(seq)) {
      return { ok: false, status: "nak", seq };
    }
    const count = this.deliveries.get(seq) ?? 0;
    if (this.atMaxDeliver(count)) {
      this.emitMaxDeliver(seq, count);
      this.dispatchPush();
      this.drainWaiters();
      return { ok: true, status: "term", seq };
    }
    this.removeEligible(seq);
    if (delay <= 0) {
      this.retry.delete(seq);
      this.clearTimer(`retry:${seq}`);
      this.addEligible(seq);
    } else {
      this.retry.set(seq, {
        seq,
        dueAt: this.clock.now() + delay,
      });
      this.scheduleRetry(seq);
    }
    this.dispatchPush();
    this.drainWaiters();
    return { ok: true, status: "nak", seq };
  }

  ackNak(
    value: unknown,
    delayOrOptions: number | { delay?: number } = 0,
  ): AckResult {
    return this.nak(value, delayOrOptions);
  }

  ackMessage(value: unknown): AckResult {
    return this.ack(value);
  }

  progress(value: unknown): AckResult {
    this.assertOpen();
    const seq = messageSequence(value);
    if (seq === undefined) {
      return { ok: false, status: "none" };
    }
    const flight = this.inFlight.get(seq);
    if (!flight) {
      return { ok: false, status: "progress", seq };
    }
    const now = this.clock.now();
    flight.deadline = now + flight.delay;
    this.scheduleFlight(flight);
    return { ok: true, status: "progress", seq };
  }

  working(value: unknown): AckResult {
    return this.progress(value);
  }

  ackProgress(value: unknown): AckResult {
    return this.progress(value);
  }

  term(value: unknown): AckResult {
    this.assertOpen();
    const seq = messageSequence(value);
    if (seq === undefined) {
      return { ok: false, status: "none" };
    }
    return this.terminateSequence(seq);
  }

  ackTerm(value: unknown): AckResult {
    return this.term(value);
  }

  termMessage(value: unknown): AckResult {
    return this.term(value);
  }

  pause(): void {
    this.paused = true;
  }

  resume(): void {
    this.paused = false;
    this.dispatchPush();
    this.drainWaiters();
  }

  delete(): boolean {
    return this.stream.removeConsumerObject(this);
  }

  close(): boolean {
    return this.delete();
  }

  getInfo(): ConsumerInfo {
    return {
      stream: this.stream.name,
      name: this.name,
      config: this.config,
      numAckPending: this.inFlight.size,
      numPending: this.computePending(),
      numRedelivered: this.redeliveredCount,
      delivered: this.deliveredCount,
      ackFloor: this.ackFloorValue,
      created: this.created,
      active: this.active && !this.closed,
    };
  }

  get info(): ConsumerInfoView {
    const snapshot: ConsumerInfo = {
      stream: this.stream.name,
      name: this.name,
      config: this.config,
      numAckPending: this.inFlight.size,
      numPending: this.computePending(),
      numRedelivered: this.redeliveredCount,
      delivered: this.deliveredCount,
      ackFloor: this.ackFloorValue,
      created: this.created,
      active: this.active && !this.closed,
    };
    return callableView(() => this.getInfo(), snapshot);
  }

  get state(): ConsumerStateView {
    const snapshot = this.stateSnapshot();
    return callableView(() => this.stateSnapshot(), snapshot);
  }

  on<K extends keyof ConsumerEvents>(
    event: K,
    listener: (value: ConsumerEvents[K]) => void,
  ): () => void {
    return this.emitter.on(event, listener);
  }

  once<K extends keyof ConsumerEvents>(
    event: K,
    listener: (value: ConsumerEvents[K]) => void,
  ): () => void {
    return this.emitter.once(event, listener);
  }

  onAdvisory(listener: (advisory: Advisory) => void): () => void {
    return this.emitter.on("advisory", listener);
  }

  onError(listener: (error: Error) => void): () => void {
    return this.emitter.on("error", listener);
  }

  notifyNewMessage(message: StoredMessage): void {
    if (this.closed || !this.matchesSubject(message.subject)) {
      return;
    }
    this.scan();
    this.dispatchPush();
    this.drainWaiters();
  }

  messageRemoved(seq: number): void {
    this.clearTimer(`flight:${seq}`);
    this.clearTimer(`retry:${seq}`);
    this.inFlight.delete(seq);
    this.retry.delete(seq);
    this.removeEligible(seq);
  }

  tick(now = this.clock.now()): void {
    if (this.closed) {
      return;
    }
    const timedOut: number[] = [];
    for (const flight of this.inFlight.values()) {
      if (flight.deadline <= now) {
        timedOut.push(flight.seq);
      }
    }
    for (const seq of timedOut) {
      const flight = this.inFlight.get(seq);
      if (!flight || flight.deadline > now) {
        continue;
      }
      this.clearTimer(`flight:${seq}`);
      this.inFlight.delete(seq);
      if (!this.stream.getStoredMessage(seq) || this.acknowledged.has(seq)) {
        continue;
      }
      if (this.atMaxDeliver(flight.deliveryCount)) {
        this.emitMaxDeliver(seq, flight.deliveryCount);
      } else {
        this.retry.set(seq, { seq, dueAt: now });
        this.scheduleRetry(seq);
      }
    }

    for (const entry of [...this.retry.values()]) {
      if (entry.dueAt <= now) {
        this.clearTimer(`retry:${entry.seq}`);
        this.retry.delete(entry.seq);
        if (
          !this.acknowledged.has(entry.seq) &&
          this.stream.getStoredMessage(entry.seq) &&
          !this.inFlight.has(entry.seq)
        ) {
          this.addEligible(entry.seq);
        }
      }
    }

    for (const waiter of [...this.waiters]) {
      if (
        !waiter.settled &&
        waiter.deadline !== undefined &&
        waiter.deadline <= now
      ) {
        this.settleWaiter(waiter);
      }
    }

    if (this.handler) {
      this.dispatchPush();
    }
  }

  nextDeadline(): number | undefined {
    let earliest: number | undefined;
    for (const flight of this.inFlight.values()) {
      if (earliest === undefined || flight.deadline < earliest) {
        earliest = flight.deadline;
      }
    }
    for (const entry of this.retry.values()) {
      if (earliest === undefined || entry.dueAt < earliest) {
        earliest = entry.dueAt;
      }
    }
    for (const waiter of this.waiters) {
      if (
        !waiter.settled &&
        waiter.deadline !== undefined &&
        (earliest === undefined || waiter.deadline < earliest)
      ) {
        earliest = waiter.deadline;
      }
    }
    return earliest;
  }

  advanceTime(milliseconds: number): number {
    this.stream.advanceTime(milliseconds);
    return this.clock.now();
  }

  deleteInternal(): void {
    if (this.closed) {
      return;
    }
    this.closed = true;
    this.active = false;
    this.handler = undefined;
    for (const timer of this.timers.values()) {
      clearTimeout(timer);
    }
    this.timers.clear();
    this.inFlight.clear();
    this.retry.clear();
    this.eligible.length = 0;
    this.eligibleSet.clear();
    for (const waiter of [...this.waiters]) {
      this.settleWaiter(waiter, true);
    }
    this.emitter.removeAllListeners();
  }

  private initializeDeliveryPosition(): void {
    const now = this.clock.now();
    const matching = this.stream
      .getStoredMessages()
      .filter((message) => this.matchesSubject(message.subject));

    switch (this.config.deliverPolicy) {
      case DeliverPolicy.New:
        this.cursor = this.stream.nextSeq;
        break;
      case DeliverPolicy.Last: {
        const last = matching.at(-1);
        if (last) {
          this.addEligible(last.seq);
        }
        this.cursor = this.stream.nextSeq;
        break;
      }
      case DeliverPolicy.LastPerSubject: {
        const perSubject = new Map<string, number>();
        for (const message of matching) {
          perSubject.set(message.subject, message.seq);
        }
        for (const seq of [...perSubject.values()].sort((a, b) => a - b)) {
          this.addEligible(seq);
        }
        this.cursor = this.stream.nextSeq;
        break;
      }
      case DeliverPolicy.ByStartTime: {
        const start = this.config.optStartTime ?? now;
        const first = matching.find((message) => message.timestamp >= start);
        this.cursor = first?.seq ?? this.stream.nextSeq;
        break;
      }
      case DeliverPolicy.ByStartSequence:
        this.cursor = Math.max(1, this.config.optStartSeq || 1);
        break;
      case DeliverPolicy.All:
      default:
        this.cursor = 1;
        break;
    }
    this.scan();
  }

  private scan(): void {
    const limit = this.stream.nextSeq;
    while (this.cursor < limit) {
      const seq = this.cursor;
      this.cursor += 1;
      if (
        this.acknowledged.has(seq) ||
        this.terminated.has(seq) ||
        this.inFlight.has(seq) ||
        this.retry.has(seq) ||
        this.eligibleSet.has(seq)
      ) {
        continue;
      }
      const message = this.stream.getStoredMessage(seq);
      if (message && this.matchesSubject(message.subject)) {
        this.addEligible(seq);
      }
    }
  }

  private takeDeliveries(limit: number, now: number): DeliveredMessage[] {
    this.scan();
    const results: DeliveredMessage[] = [];
    let remaining = Math.min(
      Math.floor(limit),
      Math.max(0, this.config.maxAckPending - this.inFlight.size),
    );
    this.eligible.sort((left, right) => left - right);
    while (remaining > 0 && this.eligible.length > 0) {
      const seq = this.eligible.shift()!;
      this.eligibleSet.delete(seq);
      if (
        this.acknowledged.has(seq) ||
        this.terminated.has(seq) ||
        this.inFlight.has(seq)
      ) {
        continue;
      }
      const message = this.stream.getStoredMessage(seq);
      if (!message || !this.matchesSubject(message.subject)) {
        continue;
      }
      const delivery = this.deliver(message, now);
      if (delivery) {
        results.push(delivery);
        remaining -= 1;
      }
    }
    return results;
  }

  private deliver(
    message: StoredMessage,
    now: number,
  ): DeliveredMessage | undefined {
    const seq = message.seq;
    const deliveryCount = (this.deliveries.get(seq) ?? 0) + 1;
    if (this.atMaxDeliver(deliveryCount - 1)) {
      this.emitMaxDeliver(seq, deliveryCount - 1);
      return undefined;
    }
    this.deliveries.set(seq, deliveryCount);
    this.deliveredCount += 1;
    const redelivered = deliveryCount > 1;
    if (redelivered) {
      this.redeliveredCount += 1;
    }

    if (this.config.ackPolicy !== AckPolicy.None) {
      const delay = this.delayFor(deliveryCount);
      const flight: Flight = {
        seq,
        deliveryCount,
        deadline: now + delay,
        delay,
      };
      this.inFlight.set(seq, flight);
      this.scheduleFlight(flight);
    } else {
      this.acknowledged.add(seq);
      this.stream.acknowledge(this, seq);
    }

    const delivered = this.createDeliveredMessage(
      message,
      deliveryCount,
      redelivered,
    );
    this.emitter.emit("message", delivered);
    return delivered;
  }

  private createDeliveredMessage(
    message: StoredMessage,
    deliveryCount: number,
    redelivered: boolean,
  ): DeliveredMessage {
    const headers: Headers = { ...message.headers };
    const seq = message.seq;
    const delivered: DeliveredMessage = {
      stream: this.stream.name,
      consumer: this.name,
      seq,
      streamSequence: seq,
      subject: message.subject,
      data: message.data,
      payload: message.data,
      headers,
      timestamp: message.timestamp,
      time: new Date(message.timestamp),
      msgId: message.msgId,
      id: message.msgId,
      sequence: seq,
      deliveryCount,
      redeliveryCount: deliveryCount - 1,
      redelivered,
      ack: () => this.ack(seq),
      acknowledge: () => this.ack(seq),
      nak: (delay?: number) => this.nak(seq, delay),
      ackNak: (delay?: number) => this.nak(seq, delay),
      progress: () => this.progress(seq),
      working: () => this.progress(seq),
      ackProgress: () => this.progress(seq),
      term: () => this.term(seq),
      ackTerm: () => this.term(seq),
      json: <T = unknown>() => {
        if (typeof message.data === "string") {
          return JSON.parse(message.data) as T;
        }
        if (message.data instanceof Uint8Array) {
          return JSON.parse(new TextDecoder().decode(message.data)) as T;
        }
        return message.data as T;
      },
      header: (name: string) => {
        const wanted = name.toLowerCase();
        for (const [key, value] of Object.entries(headers)) {
          if (key.toLowerCase() === wanted) {
            return value;
          }
        }
        return undefined;
      },
    };
    return delivered;
  }

  private acknowledgeSequences(
    sequences: number[],
    sequencer: "explicit" | "all",
    requestedSeq: number,
  ): AckResult {
    const unique = [...new Set(sequences)].sort((left, right) => left - right);
    if (unique.length === 0) {
      unique.push(requestedSeq);
    }
    for (const seq of unique) {
      this.clearTimer(`flight:${seq}`);
      this.clearTimer(`retry:${seq}`);
      this.inFlight.delete(seq);
      this.retry.delete(seq);
      this.removeEligible(seq);
      this.acknowledged.add(seq);
      this.ackFloorValue = Math.max(this.ackFloorValue, seq);
      this.stream.acknowledge(this, seq);
    }
    this.dispatchPush();
    this.drainWaiters();
    return {
      ok: true,
      status: "ack",
      seq: requestedSeq,
      sequencer,
      acknowledged: unique,
    };
  }

  private terminateSequence(seq: number): AckResult {
    this.clearTimer(`flight:${seq}`);
    this.clearTimer(`retry:${seq}`);
    this.inFlight.delete(seq);
    this.retry.delete(seq);
    this.removeEligible(seq);
    this.acknowledged.add(seq);
    this.terminated.add(seq);
    this.ackFloorValue = Math.max(this.ackFloorValue, seq);
    this.stream.acknowledge(this, seq);
    this.dispatchPush();
    this.drainWaiters();
    return { ok: true, status: "term", seq };
  }

  private delayFor(deliveryCount: number): number {
    if (this.config.backoff.length === 0) {
      return this.config.ackWait;
    }
    const index = Math.min(
      Math.max(0, deliveryCount - 1),
      this.config.backoff.length - 1,
    );
    return this.config.backoff[index];
  }

  private atMaxDeliver(deliveryCount: number): boolean {
    return (
      this.config.maxDeliver > 0 &&
      deliveryCount >= this.config.maxDeliver
    );
  }

  private emitMaxDeliver(seq: number, deliveryCount: number): void {
    const message = this.stream.getStoredMessage(seq);
    if (!message) {
      return;
    }
    const advisory = this.stream.emitAdvisory(
      this,
      seq,
      message.subject,
      deliveryCount,
    );
    this.advisories.push(advisory);
    this.emitter.emit("advisory", advisory);
  }

  private scheduleFlight(flight: Flight): void {
    const key = `flight:${flight.seq}`;
    this.clearTimer(key);
    const delay = Math.max(0, flight.deadline - this.clock.now());
    const timer = setTimeout(() => {
      this.timers.delete(key);
      this.stream.tick(this.clock.now());
    }, delay);
    unrefTimer(timer);
    this.timers.set(key, timer);
  }

  private scheduleRetry(seq: number): void {
    const entry = this.retry.get(seq);
    if (!entry) {
      return;
    }
    const key = `retry:${seq}`;
    this.clearTimer(key);
    const timer = setTimeout(() => {
      this.timers.delete(key);
      this.stream.tick(this.clock.now());
    }, Math.max(0, entry.dueAt - this.clock.now()));
    unrefTimer(timer);
    this.timers.set(key, timer);
  }

  private clearTimer(key: string): void {
    const timer = this.timers.get(key);
    if (timer !== undefined) {
      clearTimeout(timer);
      this.timers.delete(key);
    }
  }

  private addEligible(seq: number): void {
    if (this.eligibleSet.has(seq)) {
      return;
    }
    this.eligibleSet.add(seq);
    this.eligible.push(seq);
    this.eligible.sort((left, right) => left - right);
  }

  private removeEligible(seq: number): void {
    if (!this.eligibleSet.has(seq)) {
      return;
    }
    this.eligibleSet.delete(seq);
    const index = this.eligible.indexOf(seq);
    if (index >= 0) {
      this.eligible.splice(index, 1);
    }
  }

  private dispatchPush(): void {
    if (
      this.dispatching ||
      !this.handler ||
      this.paused ||
      this.closed
    ) {
      return;
    }
    this.dispatching = true;
    try {
      let keepDispatching = true;
      while (keepDispatching && !this.paused && !this.closed) {
        if (!this.handler) {
          break;
        }
        const deliveries = this.takeDeliveries(
          Math.max(0, this.config.maxAckPending - this.inFlight.size),
          this.clock.now(),
        );
        keepDispatching = deliveries.length > 0;
        for (const delivery of deliveries) {
          const handler = this.handler;
          if (!handler || this.paused) {
            break;
          }
          try {
            const result = handler(delivery);
            if (result && typeof result.then === "function") {
              result.catch((error: unknown) => {
                this.emitter.emit(
                  "error",
                  error instanceof Error ? error : new Error(String(error)),
                );
              });
            }
          } catch (error) {
            this.emitter.emit(
              "error",
              error instanceof Error ? error : new Error(String(error)),
            );
          }
        }
      }
    } finally {
      this.dispatching = false;
    }
  }

  private addWaiter(waiter: PullWaiter, keepAlive = false): PullWaiter {
    if (
      this.config.maxWaiting > 0 &&
      this.waiters.filter((entry) => !entry.settled).length >=
        this.config.maxWaiting
    ) {
      throw new JetStreamError(
        "MAX_WAITING_EXCEEDED",
        `consumer ${this.name} has reached max waiting ${this.config.maxWaiting}`,
      );
    }
    if (waiter.deadline !== undefined) {
      waiter.timer = setTimeout(() => {
        this.settleWaiter(waiter);
      }, Math.max(0, waiter.deadline - this.clock.now()));
      if (!keepAlive) {
        unrefTimer(waiter.timer);
      }
    }
    this.waiters.push(waiter);
    this.drainWaiters();
    return waiter;
  }

  private drainWaiters(): void {
    if (this.closed) {
      return;
    }
    const now = this.clock.now();
    for (const waiter of this.waiters) {
      if (waiter.settled) {
        continue;
      }
      const needed = Math.max(0, waiter.batch - waiter.messages.length);
      if (needed > 0) {
        const deliveries = this.takeDeliveries(needed, now);
        waiter.messages.push(...deliveries);
      }
      if (
        waiter.messages.length >= waiter.batch ||
        (waiter.deadline !== undefined && now >= waiter.deadline)
      ) {
        this.settleWaiter(waiter);
      }
    }
    this.waiters.splice(
      0,
      this.waiters.length,
      ...this.waiters.filter((waiter) => !waiter.settled),
    );
  }

  private settleWaiter(waiter: PullWaiter, reject = false): void {
    if (waiter.settled) {
      return;
    }
    waiter.settled = true;
    if (waiter.timer !== undefined) {
      clearTimeout(waiter.timer);
    }
    if (reject) {
      waiter.reject(
        new JetStreamError(
          "CONSUMER_NOT_FOUND",
          `consumer ${this.name} is closed`,
          undefined,
          404,
        ),
      );
    } else {
      waiter.resolve([...waiter.messages]);
    }
  }

  private computePending(): number {
    if (this.closed) {
      return 0;
    }
    const pending = new Set<number>(this.eligible);
    for (const seq of this.retry.keys()) {
      pending.add(seq);
    }
    for (const message of this.stream.getStoredMessages()) {
      if (
        message.seq >= this.cursor &&
        this.matchesSubject(message.subject) &&
        !this.acknowledged.has(message.seq) &&
        !this.terminated.has(message.seq) &&
        !this.inFlight.has(message.seq)
      ) {
        pending.add(message.seq);
      }
    }
    return pending.size;
  }

  private stateSnapshot(): ConsumerState {
    return {
      numAckPending: this.inFlight.size,
      numPending: this.computePending(),
      numRedelivered: this.redeliveredCount,
      delivered: this.deliveredCount,
      ackFloor: this.ackFloorValue,
      active: this.active && !this.closed,
    };
  }

  private highestInFlight(): number | undefined {
    let highest: number | undefined;
    for (const seq of this.inFlight.keys()) {
      if (highest === undefined || seq > highest) {
        highest = seq;
      }
    }
    return highest;
  }

  private assertOpen(): void {
    if (this.closed || !this.active) {
      throw new JetStreamError(
        "CONSUMER_NOT_FOUND",
        `consumer ${this.name} is closed`,
        undefined,
        404,
      );
    }
  }
}
