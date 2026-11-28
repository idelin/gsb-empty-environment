import { Clock } from "./clock.js";
import { JetStreamError } from "./errors.js";
import { TinyEmitter } from "./info.js";
import { Stream, type StreamHost } from "./stream.js";
import type { Consumer } from "./consumer.js";
import type {
  Advisory,
  ConsumerConfig,
  ConsumerInfo,
  JetStreamEventMap,
  PublishAck,
  PublishOptions,
  StreamConfig,
  StreamInfo,
} from "./types.js";

export class JetStream implements StreamHost {
  readonly clock = new Clock();
  readonly advisories: Advisory[] = [];

  private readonly streamMap = new Map<string, Stream>();
  private readonly emitter = new TinyEmitter<JetStreamEventMap>();
  private closed = false;

  get streams(): Stream[] {
    return [...this.streamMap.values()];
  }

  addStream(
    config: StreamConfig | string,
    suppliedConfig?: StreamConfig,
  ): Stream {
    this.assertOpen();
    const stream = new Stream(config, suppliedConfig, this);
    if (this.streamMap.has(stream.name)) {
      throw new JetStreamError(
        "STREAM_EXISTS",
        `stream ${stream.name} already exists`,
      );
    }
    this.streamMap.set(stream.name, stream);
    this.streamCreated(stream.info());
    return stream;
  }

  createStream(
    config: StreamConfig | string,
    suppliedConfig?: StreamConfig,
  ): Stream {
    return this.addStream(config, suppliedConfig);
  }

  newStream(
    config: StreamConfig | string,
    suppliedConfig?: StreamConfig,
  ): Stream {
    return this.addStream(config, suppliedConfig);
  }

  getStream(name: string): Stream | undefined {
    return this.streamMap.get(name);
  }

  lookupStream(name: string): Stream | undefined {
    return this.getStream(name);
  }

  stream(name: string): Stream | undefined {
    return this.getStream(name);
  }

  requireStream(name: string): Stream {
    const stream = this.getStream(name);
    if (!stream) {
      throw new JetStreamError(
        "STREAM_NOT_FOUND",
        `stream ${name} was not found`,
        undefined,
        404,
      );
    }
    return stream;
  }

  listStreams(): Stream[] {
    return this.streams;
  }

  deleteStream(name: string): boolean {
    const stream = this.streamMap.get(name);
    if (!stream) {
      return false;
    }
    this.streamMap.delete(name);
    stream.close();
    this.streamDeleted(name);
    return true;
  }

  removeStream(name: string): boolean {
    return this.deleteStream(name);
  }

  addConsumer(
    streamName: string,
    config: ConsumerConfig | string,
    suppliedConfig?: ConsumerConfig,
  ): Consumer {
    return this.requireStream(streamName).addConsumer(
      config,
      suppliedConfig,
    );
  }

  createConsumer(
    streamName: string,
    config: ConsumerConfig | string,
    suppliedConfig?: ConsumerConfig,
  ): Consumer {
    return this.addConsumer(streamName, config, suppliedConfig);
  }

  getConsumer(streamName: string, consumerName: string): Consumer | undefined {
    return this.getStream(streamName)?.getConsumer(consumerName);
  }

  consumer(streamName: string, consumerName: string): Consumer | undefined {
    return this.getConsumer(streamName, consumerName);
  }

  publish(
    streamName: string,
    subjectOrMessage: string | Record<string, unknown>,
    dataOrOptions?: unknown,
    suppliedOptions?: PublishOptions,
  ): PublishAck {
    return this.requireStream(streamName).publish(
      subjectOrMessage,
      dataOrOptions,
      suppliedOptions,
    );
  }

  tick(now = this.clock.now()): void {
    for (const stream of this.streamMap.values()) {
      stream.tick(now);
    }
  }

  advanceTime(milliseconds: number): number {
    this.assertOpen();
    if (!Number.isFinite(milliseconds) || milliseconds < 0) {
      throw new RangeError("time advancement must be a non-negative number");
    }
    const target = this.clock.now() + milliseconds;
    let iterations = 0;
    while (true) {
      iterations += 1;
      if (iterations > 1_000_000) {
        throw new Error("time advancement exceeded deadline iteration limit");
      }
      let earliest: number | undefined;
      for (const stream of this.streamMap.values()) {
        const deadline = stream.nextDeadline();
        if (
          deadline !== undefined &&
          (earliest === undefined || deadline < earliest)
        ) {
          earliest = deadline;
        }
      }
      const current = this.clock.now();
      if (earliest !== undefined && earliest <= target) {
        if (earliest > current) {
          this.clock.advance(earliest - current);
        }
        this.tick(earliest);
        if (earliest <= current && this.clock.now() === current) {
          const after = this.nextDeadline();
          if (after !== undefined && after <= current) {
            this.forceExpire(current);
          }
        }
        continue;
      }
      if (target > current) {
        this.clock.advance(target - current);
      }
      this.tick(target);
      break;
    }
    return this.clock.now();
  }

  now(): number {
    return this.clock.now();
  }

  on<K extends keyof JetStreamEventMap>(
    event: K,
    listener: (value: JetStreamEventMap[K]) => void,
  ): () => void {
    return this.emitter.on(event, listener);
  }

  once<K extends keyof JetStreamEventMap>(
    event: K,
    listener: (value: JetStreamEventMap[K]) => void,
  ): () => void {
    return this.emitter.once(event, listener);
  }

  onAdvisory(listener: (advisory: Advisory) => void): () => void {
    return this.emitter.on("advisory", listener);
  }

  close(): void {
    for (const stream of [...this.streamMap.values()]) {
      stream.close();
    }
    this.streamMap.clear();
    this.closed = true;
    this.emitter.removeAllListeners();
  }

  advisory(advisory: Advisory): void {
    this.advisories.push(advisory);
    this.emitter.emit("advisory", advisory);
  }

  consumerCreated(info: ConsumerInfo): void {
    this.emitter.emit("consumerCreated", info);
  }

  consumerDeleted(info: ConsumerInfo): void {
    this.emitter.emit("consumerDeleted", info);
  }

  streamCreated(info: StreamInfo): void {
    this.emitter.emit("streamCreated", info);
  }

  streamDeleted(name: string): void {
    this.emitter.emit("streamDeleted", name);
  }

  private nextDeadline(): number | undefined {
    let earliest: number | undefined;
    for (const stream of this.streamMap.values()) {
      const deadline = stream.nextDeadline();
      if (
        deadline !== undefined &&
        (earliest === undefined || deadline < earliest)
      ) {
        earliest = deadline;
      }
    }
    return earliest;
  }

  private forceExpire(now: number): void {
    for (const stream of this.streamMap.values()) {
      for (const consumer of stream.consumers) {
        consumer.tick(now + 0.001);
      }
    }
  }

  private assertOpen(): void {
    if (this.closed) {
      throw new JetStreamError(
        "STREAM_NOT_FOUND",
        "JetStream engine is closed",
        undefined,
        404,
      );
    }
  }
}
