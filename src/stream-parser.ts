import { ProtocolError } from './errors.ts';
import { StreamBuffer, type ChunkInput } from './buffer.ts';
import { inspectFrame } from './frame.ts';
import type { FrameInfo } from './packet-types.ts';
import { decodePacket } from './packet-parser.ts';
import type { MqttPacket } from './packet.ts';

export type MqttPacketListener = (packet: MqttPacket) => void;

export interface MqttStreamParserOptions {
  onPacket?: MqttPacketListener;
}

const EMPTY_PACKETS: MqttPacket[] = [];

interface WaitingFrame {
  frame: FrameInfo;
  packetStartAbsolute: number;
  packetEndAbsolute: number;
}

export class MqttStreamParser {
  private readonly buffer = new StreamBuffer();
  private completed: MqttPacket[] = [];
  private readonly listeners = new Set<MqttPacketListener>();
  private ended = false;
  private waiting: WaitingFrame | null = null;

  constructor(options: MqttStreamParserOptions = {}) {
    if (options.onPacket) this.listeners.add(options.onPacket);
  }

  get pendingBytes(): number {
    return this.buffer.pendingLength;
  }

  push(chunk: ChunkInput): MqttPacket[] {
    if (this.ended) {
      throw new ProtocolError('Cannot push to an ended MQTT stream parser', {
        offset: this.buffer.absoluteBase + this.buffer.readIndex,
        code: 'stream-ended',
      });
    }

    this.buffer.append(chunk);
    this.process();
    if (this.completed.length === 0) return EMPTY_PACKETS;
    const packets = this.completed;
    this.completed = [];
    return packets;
  }

  feed(chunk: ChunkInput): MqttPacket[] {
    return this.push(chunk);
  }

  write(chunk: ChunkInput): MqttPacket[] {
    return this.push(chunk);
  }

  onPacket(listener: MqttPacketListener): () => void {
    this.listeners.add(listener);
    return () => {
      this.listeners.delete(listener);
    };
  }

  drain(): MqttPacket[] {
    const packets = this.completed;
    this.completed = [];
    return packets;
  }

  end(): MqttPacket[] {
    if (!this.ended) {
      this.process();
      this.buffer.ensureEnded();
      this.ended = true;
    }
    return this.drain();
  }

  reset(): void {
    this.buffer.reset();
    this.completed.length = 0;
    this.ended = false;
    this.waiting = null;
  }

  private emit(packet: MqttPacket): void {
    this.completed.push(packet);
    for (const listener of this.listeners) {
      listener(packet);
    }
  }

  private process(): void {
    while (this.buffer.pendingLength > 0) {
      if (this.waiting !== null) {
        const waiting = this.waiting;
        const bufferedEndAbsolute = this.buffer.absoluteBase + this.buffer.writeIndex;
        if (bufferedEndAbsolute < waiting.packetEndAbsolute) break;

        const packetStart = waiting.packetStartAbsolute - this.buffer.absoluteBase;
        const packetEnd = waiting.packetEndAbsolute - this.buffer.absoluteBase;
        this.waiting = null;
        const packet = decodePacket({
          data: this.buffer.data,
          packetStart,
          frame: waiting.frame,
          packetEnd,
          baseOffset: this.buffer.absoluteBase,
        });
        this.buffer.advanceTo(packetEnd);
        this.emit(packet);
        continue;
      }

      const packetStart = this.buffer.readIndex;
      const availableEnd = this.buffer.writeIndex;
      const frame = inspectFrame(
        this.buffer.data,
        packetStart,
        availableEnd,
        this.buffer.absoluteBase,
      );
      if (!frame) break;

      const packetEnd = packetStart + frame.headerLength + frame.remainingLength;
      if (packetEnd > availableEnd) {
        this.waiting = {
          frame,
          packetStartAbsolute: this.buffer.absoluteBase + packetStart,
          packetEndAbsolute: this.buffer.absoluteBase + packetEnd,
        };
        break;
      }

      const packet = decodePacket({
        data: this.buffer.data,
        packetStart,
        frame,
        packetEnd,
        baseOffset: this.buffer.absoluteBase,
      });

      this.buffer.advanceTo(packetEnd);
      this.emit(packet);
    }

    this.buffer.compact();
  }
}

export function createMqttStreamParser(options?: MqttStreamParserOptions): MqttStreamParser {
  return new MqttStreamParser(options);
}

export function parseMqttStream(
  input: ChunkInput,
  options?: MqttStreamParserOptions,
): MqttPacket[] {
  const parser = new MqttStreamParser(options);
  return parser.push(input);
}

export const parseStream = parseMqttStream;
export const parsePackets = parseMqttStream;
export const parseMessages = parseMqttStream;
export const parsePacketStream = parseMqttStream;
export const parseByteStream = parseMqttStream;

export type { MqttPacket, TopicSubscription } from './packet.ts';
export type { MqttProperty, MqttUserProperty } from './properties.ts';
export type { MqttProperty as Property } from './properties.ts';
