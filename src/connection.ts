import {
  bytesToText,
  concatBytes,
  toUint8Array,
  type BytesLike,
} from "./binary.ts";
import { DynamicTable, type DynamicTableEntry } from "./dynamic-table.ts";
import {
  QpackBlockedStreamsError,
  QpackDecoderStreamError,
  QpackDecompressionError,
  QpackEncoderStreamError,
  QpackNeedMoreDataError,
} from "./errors.ts";
import {
  decodeFieldLines,
  decodeFieldSectionPrefix,
  encodeFieldSectionPrefix,
  encodeIndexedFieldLine,
  encodeLiteralFieldLineWithLiteralName,
  encodeLiteralFieldLineWithNameReference,
  encodeLiteralFieldLineWithPostBaseNameReference,
  normalizeHeaderField,
  scanDynamicReferences,
  type FieldLineDetail,
  type FieldSectionPrefix,
  type HeaderField,
  type HeaderFieldInput,
  type NormalizedHeaderField,
} from "./field-section.ts";
import {
  DecoderInstructionStreamDecoder,
  EncoderInstructionStreamDecoder,
  applyEncoderInstruction,
  decodeDecoderInstructions,
  encodeInsertCountIncrement,
  encodeInsertWithLiteralName,
  encodeDuplicate,
  encodeSectionAcknowledgment,
  encodeSetDynamicTableCapacity,
  encodeStreamCancellation,
  type DecoderInstruction,
  type EncoderInstruction,
} from "./instructions.ts";
import {
  findStaticIndex,
  findStaticNameIndex,
  getStaticEntry,
} from "./static-table.ts";

export interface QpackDecoderOptions {
  maxTableCapacity?: number;
  maxBlockedStreams?: number;
  maxStringLength?: number;
}

export interface QpackEncoderOptions {
  maxTableCapacity?: number;
  maxBlockedStreams?: number;
  dynamicTableCapacity?: number;
  useDynamicTableByDefault?: boolean;
  huffman?: boolean | "auto";
}

export interface EncodeFieldSectionOptions {
  useDynamicTable?: boolean;
  insert?: boolean;
  base?: number;
  huffman?: boolean | "auto";
  allowBlocking?: boolean;
}

export interface DecodedFieldSection {
  status: "decoded";
  decoded: true;
  blocked: false;
  streamId: number;
  fields: HeaderField[];
  details: FieldLineDetail[];
  requiredInsertCount: number;
  base: number;
  encodedInsertCount: number;
  deltaBase: number;
  sectionAcknowledgment: Uint8Array;
  acknowledgment: Uint8Array;
  decoderInstructions: Uint8Array;
}

export interface BlockedFieldSection {
  status: "blocked";
  decoded: false;
  blocked: true;
  streamId: number;
  fields: [];
  requiredInsertCount: number;
  base: number;
  encodedInsertCount: number;
  deltaBase: number;
  knownInsertCount: number;
  blockedStreams: number;
}

export type FieldSectionDecodeResult =
  | DecodedFieldSection
  | BlockedFieldSection;

export interface EncoderStreamProcessResult {
  instructions: EncoderInstruction[];
  decodedSections: DecodedFieldSection[];
  decoderStream: Uint8Array;
}

interface BlockedSectionState {
  streamId: number;
  block: Uint8Array;
  prefix: FieldSectionPrefix;
  references: Set<number>;
  pinned: Set<number>;
}

interface EncoderSectionState {
  streamId: number;
  requiredInsertCount: number;
  references: Set<number>;
  pinned: Set<number>;
}

export interface EncodedFieldSection extends Uint8Array {
  readonly fieldSection: Uint8Array;
  readonly block: Uint8Array;
  readonly encoded: Uint8Array;
  readonly headerBlock: Uint8Array;
  readonly encoderStream: Uint8Array;
  readonly encoderInstructions: Uint8Array;
  readonly requiredInsertCount: number;
  readonly base: number;
}

function attachFieldSectionMetadata(
  fieldSection: Uint8Array,
  metadata: {
    encoderStream: Uint8Array;
    requiredInsertCount: number;
    base: number;
  },
): EncodedFieldSection {
  Object.defineProperties(fieldSection, {
    fieldSection: { value: fieldSection },
    block: { value: fieldSection },
    encoded: { value: fieldSection },
    headerBlock: { value: fieldSection },
    encoderStream: { value: metadata.encoderStream },
    encoderInstructions: { value: metadata.encoderStream },
    requiredInsertCount: { value: metadata.requiredInsertCount },
    base: { value: metadata.base },
  });
  return fieldSection as EncodedFieldSection;
}

function snapshotChunks(chunks: readonly Uint8Array[]): Uint8Array {
  return chunks.length === 0 ? new Uint8Array(0) : concatBytes(...chunks);
}

export class QpackDecoder {
  readonly table: DynamicTable;
  readonly maxTableCapacity: number;
  readonly maxBlockedStreams: number;
  readonly maxStringLength: number;
  private readonly encoderStream: EncoderInstructionStreamDecoder;
  private readonly blockedSections = new Map<number, BlockedSectionState>();
  private readonly decoderStreamChunks: Uint8Array[] = [];
  private readonly decodedQueue: DecodedFieldSection[] = [];
  private sentKnownReceivedCount = 0;

  constructor(options: QpackDecoderOptions = {}) {
    this.maxTableCapacity = options.maxTableCapacity ?? 4096;
    this.maxBlockedStreams = options.maxBlockedStreams ?? 0;
    this.maxStringLength = options.maxStringLength ?? 16 * 1024 * 1024;
    if (!Number.isInteger(this.maxTableCapacity) || this.maxTableCapacity < 0) {
      throw new RangeError("maxTableCapacity must be a non-negative integer");
    }
    if (!Number.isInteger(this.maxBlockedStreams) || this.maxBlockedStreams < 0) {
      throw new RangeError("maxBlockedStreams must be a non-negative integer");
    }
    this.table = new DynamicTable({
      maxCapacity: this.maxTableCapacity,
      initialCapacity: 0,
      knownReceivedCount: 0,
    });
    this.encoderStream = new EncoderInstructionStreamDecoder(
      this.table,
      this.maxStringLength,
    );
  }

  get insertCount(): number {
    return this.table.insertCount;
  }

  get knownInsertCount(): number {
    return this.table.insertCount;
  }

  get knownReceivedCount(): number {
    return this.sentKnownReceivedCount;
  }

  get blockedStreamCount(): number {
    return this.blockedSections.size;
  }

  get blockedCount(): number {
    return this.blockedSections.size;
  }

  get blockedStreamIds(): number[] {
    return [...this.blockedSections.keys()];
  }

  get blockedStreams(): number[] {
    return this.blockedStreamIds;
  }

  get isBlocked(): boolean {
    return this.blockedSections.size > 0;
  }

  decodeFieldSection(
    streamId: number,
    block: Uint8Array,
  ): FieldSectionDecodeResult {
    this.validateStreamId(streamId);
    if (!(block instanceof Uint8Array)) {
      throw new TypeError("encoded field section must be a Uint8Array");
    }
    if (this.blockedSections.has(streamId)) {
      throw new QpackDecompressionError(
        `stream ${streamId} already has a blocked field section`,
      );
    }

    const prefix = decodeFieldSectionPrefix(
      block,
      this.maxTableCapacity,
      this.table.insertCount,
    );

    if (prefix.requiredInsertCount > this.table.insertCount) {
      if (this.blockedSections.size >= this.maxBlockedStreams) {
        throw new QpackBlockedStreamsError(
          this.maxBlockedStreams,
          this.blockedSections.size + 1,
        );
      }
      const references = scanDynamicReferences(
        block,
        prefix.nextOffset,
        prefix.base,
        prefix.requiredInsertCount,
        this.maxStringLength,
      );
      const pinned = new Set<number>();
      this.pinReferences(references, pinned);
      this.blockedSections.set(streamId, {
        streamId,
        block: block.slice(),
        prefix,
        references,
        pinned,
      });
      return {
        status: "blocked",
        decoded: false,
        blocked: true,
        streamId,
        fields: [],
        requiredInsertCount: prefix.requiredInsertCount,
        base: prefix.base,
        encodedInsertCount: prefix.encodedInsertCount,
        deltaBase: prefix.deltaBase,
        knownInsertCount: this.table.insertCount,
        blockedStreams: this.blockedSections.size,
      };
    }

    return this.decodeImmediately(streamId, block, prefix);
  }

  decode(streamId: number, block: Uint8Array): FieldSectionDecodeResult {
    return this.decodeFieldSection(streamId, block);
  }

  decodeHeaders(
    streamId: number,
    block: Uint8Array,
  ): FieldSectionDecodeResult {
    return this.decodeFieldSection(streamId, block);
  }

  private decodeImmediately(
    streamId: number,
    block: Uint8Array,
    prefix: FieldSectionPrefix,
  ): DecodedFieldSection {
    const decoded = decodeFieldLines(
      block,
      prefix.nextOffset,
      this.table,
      prefix.base,
      prefix.requiredInsertCount,
      this.maxStringLength,
    );
    const acknowledgment =
      prefix.requiredInsertCount > 0
        ? encodeSectionAcknowledgment(streamId)
        : new Uint8Array(0);
    if (acknowledgment.length > 0) {
      this.decoderStreamChunks.push(acknowledgment);
      if (prefix.requiredInsertCount > this.sentKnownReceivedCount) {
        this.sentKnownReceivedCount = prefix.requiredInsertCount;
      }
    }
    const result: DecodedFieldSection = {
      status: "decoded",
      decoded: true,
      blocked: false,
      streamId,
      fields: decoded.fields,
      details: decoded.details,
      requiredInsertCount: prefix.requiredInsertCount,
      base: prefix.base,
      encodedInsertCount: prefix.encodedInsertCount,
      deltaBase: prefix.deltaBase,
      sectionAcknowledgment: acknowledgment,
      acknowledgment,
      decoderInstructions: acknowledgment,
    };
    this.decodedQueue.push(result);
    return result;
  }

  processEncoderStream(data: Uint8Array): EncoderStreamProcessResult {
    if (!(data instanceof Uint8Array)) {
      throw new TypeError("encoder stream data must be a Uint8Array");
    }
    const decodedBefore = this.decodedQueue.length;
    let instructions: EncoderInstruction[];
    try {
      instructions = this.encoderStream.push(data);
    } catch (error) {
      if (error instanceof QpackNeedMoreDataError) {
        throw new QpackEncoderStreamError(
          "truncated encoder stream instruction",
        );
      }
      throw error;
    }
    this.pinBlockedReferences();
    this.drainBlocked();
    return {
      instructions,
      decodedSections: this.decodedQueue.slice(decodedBefore),
      decoderStream: this.getDecoderStreamData(),
    };
  }

  processEncoderInstructions(
    data: Uint8Array,
  ): EncoderStreamProcessResult {
    return this.processEncoderStream(data);
  }

  feedEncoderStream(data: Uint8Array): EncoderStreamProcessResult {
    return this.processEncoderStream(data);
  }

  handleEncoderInstruction(
    instruction: EncoderInstruction,
  ): DecodedFieldSection[] {
    applyEncoderInstruction(this.table, instruction);
    if (instruction.type !== "set-dynamic-table-capacity") {
      this.table.setKnownReceivedCount(this.table.insertCount);
    }
    this.pinBlockedReferences();
    return this.drainBlocked();
  }

  drainBlocked(): DecodedFieldSection[] {
    const decoded: DecodedFieldSection[] = [];
    for (const [streamId, state] of [...this.blockedSections.entries()]) {
      if (state.prefix.requiredInsertCount > this.table.insertCount) {
        continue;
      }
      this.blockedSections.delete(streamId);
      try {
        const result = this.decodeImmediately(
          streamId,
          state.block,
          state.prefix,
        );
        decoded.push(result);
      } finally {
        this.unpinReferences(state.pinned);
      }
    }
    return decoded;
  }

  cancelStream(streamId: number): Uint8Array {
    this.validateStreamId(streamId);
    const state = this.blockedSections.get(streamId);
    if (state !== undefined) {
      this.blockedSections.delete(streamId);
      this.unpinReferences(state.pinned);
    }
    const cancellation = encodeStreamCancellation(streamId);
    this.decoderStreamChunks.push(cancellation);
    return cancellation;
  }

  onStreamCancelled(streamId: number): Uint8Array {
    return this.cancelStream(streamId);
  }

  cancel(streamId: number): Uint8Array {
    return this.cancelStream(streamId);
  }

  sendInsertCountIncrement(): Uint8Array {
    const increment = this.table.insertCount - this.sentKnownReceivedCount;
    if (increment <= 0) {
      return new Uint8Array(0);
    }
    const encoded = encodeInsertCountIncrement(increment);
    this.decoderStreamChunks.push(encoded);
    this.sentKnownReceivedCount = this.table.insertCount;
    return encoded;
  }

  takeDecodedSections(): DecodedFieldSection[] {
    return this.decodedQueue.splice(0);
  }

  takeDecoderStreamData(): Uint8Array {
    const data = snapshotChunks(this.decoderStreamChunks);
    this.decoderStreamChunks.length = 0;
    return data;
  }

  getDecoderStreamData(): Uint8Array {
    return snapshotChunks(this.decoderStreamChunks);
  }

  get decoderStreamBytes(): Uint8Array {
    return this.getDecoderStreamData();
  }

  private pinBlockedReferences(): void {
    for (const state of this.blockedSections.values()) {
      this.pinReferences(state.references, state.pinned);
    }
  }

  private pinReferences(references: Set<number>, pinned: Set<number>): void {
    for (const absoluteIndex of references) {
      if (pinned.has(absoluteIndex)) {
        continue;
      }
      if (this.table.pinAbsolute(absoluteIndex)) {
        pinned.add(absoluteIndex);
      }
    }
  }

  private unpinReferences(pinned: Set<number>): void {
    for (const absoluteIndex of pinned) {
      this.table.unpinAbsolute(absoluteIndex);
    }
    pinned.clear();
  }

  private validateStreamId(streamId: number): void {
    if (!Number.isInteger(streamId) || streamId < 0) {
      throw new RangeError("streamId must be a non-negative integer");
    }
  }
}

type PlannedFieldLine =
  | {
      kind: "indexed-static";
      field: NormalizedHeaderField;
      index: number;
    }
  | {
      kind: "indexed-dynamic";
      field: NormalizedHeaderField;
      absoluteIndex: number;
    }
  | {
      kind: "name-reference-static";
      field: NormalizedHeaderField;
      index: number;
    }
  | {
      kind: "name-reference-dynamic";
      field: NormalizedHeaderField;
      absoluteIndex: number;
    }
  | {
      kind: "literal-name";
      field: NormalizedHeaderField;
    };

export class QpackEncoder {
  readonly table: DynamicTable;
  readonly maxTableCapacity: number;
  readonly maxBlockedStreams: number;
  readonly useDynamicTableByDefault: boolean;
  readonly huffman: boolean | "auto";
  private socketCapacity: number;
  private capacityInstructionSent = false;
  private readonly encoderStreamChunks: Uint8Array[] = [];
  private readonly decoderStream = new DecoderInstructionStreamDecoder();
  private readonly sections = new Map<number, EncoderSectionState>();

  constructor(options: QpackEncoderOptions = {}) {
    this.maxTableCapacity = options.maxTableCapacity ?? 4096;
    this.maxBlockedStreams = options.maxBlockedStreams ?? 100;
    this.useDynamicTableByDefault =
      options.useDynamicTableByDefault ?? true;
    this.huffman = options.huffman ?? "auto";
    if (!Number.isInteger(this.maxTableCapacity) || this.maxTableCapacity < 0) {
      throw new RangeError("maxTableCapacity must be a non-negative integer");
    }
    if (!Number.isInteger(this.maxBlockedStreams) || this.maxBlockedStreams < 0) {
      throw new RangeError("maxBlockedStreams must be a non-negative integer");
    }
    this.socketCapacity =
      options.dynamicTableCapacity ?? this.maxTableCapacity;
    if (
      !Number.isInteger(this.socketCapacity) ||
      this.socketCapacity < 0 ||
      this.socketCapacity > this.maxTableCapacity
    ) {
      throw new RangeError(
        "dynamicTableCapacity must be in [0, maxTableCapacity]",
      );
    }
    this.table = new DynamicTable({
      maxCapacity: this.maxTableCapacity,
      initialCapacity: this.socketCapacity,
      knownReceivedCount: 0,
    });
  }

  get insertCount(): number {
    return this.table.insertCount;
  }

  get knownReceivedCount(): number {
    return this.table.knownReceivedCount;
  }

  get knownInsertCount(): number {
    return this.table.knownReceivedCount;
  }

  get unacknowledgedStreamCount(): number {
    return this.sections.size;
  }

  get encoderStreamBytes(): Uint8Array {
    return snapshotChunks(this.encoderStreamChunks);
  }

  setDynamicTableCapacity(capacity: number): Uint8Array {
    if (
      !Number.isInteger(capacity) ||
      capacity < 0 ||
      capacity > this.maxTableCapacity
    ) {
      throw new RangeError(
        "capacity must be in [0, maxTableCapacity]",
      );
    }
    this.table.setCapacity(capacity);
    this.socketCapacity = capacity;
    const instruction = encodeSetDynamicTableCapacity(capacity);
    this.encoderStreamChunks.push(instruction);
    this.capacityInstructionSent = true;
    return instruction;
  }

  insertEntry(
    name: BytesLike,
    value: BytesLike,
    huffman: boolean | "auto" = this.huffman,
  ): DynamicTableEntry {
    this.ensureCapacityInstruction();
    const entry = this.table.insert(name, value);
    this.encoderStreamChunks.push(
      encodeInsertWithLiteralName(name, value, { huffman }),
    );
    return entry;
  }

  duplicateEntry(index: number): DynamicTableEntry {
    const absoluteIndex = this.table.insertCount - index - 1;
    if (absoluteIndex < 0) {
      throw new QpackEncoderStreamError(
        `Duplicate relative index ${index} underflows insert count ` +
          `${this.table.insertCount}`,
      );
    }
    this.ensureCapacityInstruction();
    const entry = this.table.duplicate(absoluteIndex);
    this.encoderStreamChunks.push(encodeDuplicate(index));
    return entry;
  }

  encodeFieldSection(
    streamId: number,
    fields: readonly HeaderFieldInput[],
    options: EncodeFieldSectionOptions = {},
  ): EncodedFieldSection {
    if (!Number.isInteger(streamId) || streamId < 0) {
      throw new RangeError("streamId must be a non-negative integer");
    }
    if (this.sections.has(streamId)) {
      throw new QpackEncoderStreamError(
        `stream ${streamId} already has an unacknowledged field section`,
      );
    }
    if (!Array.isArray(fields)) {
      throw new TypeError("fields must be an array");
    }
    if (
      options.base !== undefined &&
      (!Number.isInteger(options.base) || options.base < 0)
    ) {
      throw new RangeError("base must be a non-negative integer");
    }

    const encoderStreamStart = this.encoderStreamChunks.length;
    const useDynamicTable =
      options.useDynamicTable ?? this.useDynamicTableByDefault;
    const insert = options.insert ?? true;
    const huffman = options.huffman ?? this.huffman;
    const normalized = fields.map((field) => normalizeHeaderField(field));
    const canBlock =
      options.allowBlocking === true ||
      this.sectionsBlockingCount() < this.maxBlockedStreams;
    const planned: PlannedFieldLine[] = [];
    const references = new Set<number>();

    for (const field of normalized) {
      if (!field.sensitive) {
        const staticExact = findStaticIndex(field.name, field.value);
        if (staticExact !== undefined) {
          planned.push({
            kind: "indexed-static",
            field,
            index: staticExact,
          });
          continue;
        }
      }

      let dynamicExact: DynamicTableEntry | undefined;
      let dynamicName: DynamicTableEntry | undefined;
      if (useDynamicTable && !field.sensitive) {
        dynamicExact = this.table.findExact(field.nameBytes, field.valueBytes);
        dynamicName = this.table.findName(field.nameBytes);
        if (
          dynamicExact !== undefined &&
          dynamicExact.absoluteIndex >= this.table.knownReceivedCount &&
          !canBlock
        ) {
          dynamicExact = undefined;
        }
        if (
          dynamicName !== undefined &&
          dynamicName.absoluteIndex >= this.table.knownReceivedCount &&
          !canBlock
        ) {
          dynamicName = undefined;
        }
      }

      if (dynamicExact !== undefined) {
        planned.push({
          kind: "indexed-dynamic",
          field,
          absoluteIndex: dynamicExact.absoluteIndex,
        });
        references.add(dynamicExact.absoluteIndex);
        continue;
      }

      if (
        useDynamicTable &&
        insert &&
        !field.sensitive &&
        canBlock &&
        this.socketCapacity > 0
      ) {
        try {
          this.ensureCapacityInstruction();
          const inserted = this.table.insert(
            field.nameBytes,
            field.valueBytes,
          );
          this.encoderStreamChunks.push(
            encodeInsertWithLiteralName(
              field.nameBytes,
              field.valueBytes,
              { huffman },
            ),
          );
          planned.push({
            kind: "indexed-dynamic",
            field,
            absoluteIndex: inserted.absoluteIndex,
          });
          references.add(inserted.absoluteIndex);
          continue;
        } catch {
        }
      }

      if (dynamicName !== undefined) {
        planned.push({
          kind: "name-reference-dynamic",
          field,
          absoluteIndex: dynamicName.absoluteIndex,
        });
        references.add(dynamicName.absoluteIndex);
        continue;
      }

      const staticName = findStaticNameIndex(field.name);
      if (staticName !== undefined) {
        planned.push({
          kind: "name-reference-static",
          field,
          index: staticName,
        });
        continue;
      }

      planned.push({ kind: "literal-name", field });
    }

    let requiredInsertCount = 0;
    for (const absoluteIndex of references) {
      requiredInsertCount = Math.max(
        requiredInsertCount,
        absoluteIndex + 1,
      );
    }
    const base = options.base ?? requiredInsertCount;
    const lines: Uint8Array[] = [];
    for (const line of planned) {
      lines.push(this.encodePlannedLine(line, base, huffman));
    }
    const prefix = encodeFieldSectionPrefix(
      requiredInsertCount,
      base,
      this.maxTableCapacity,
    );
    const fieldSection = concatBytes(prefix, ...lines);

    if (references.size > 0) {
      const pinned = new Set<number>();
      for (const absoluteIndex of references) {
        if (this.table.pinAbsolute(absoluteIndex)) {
          pinned.add(absoluteIndex);
        }
      }
      this.sections.set(streamId, {
        streamId,
        requiredInsertCount,
        references,
        pinned,
      });
    }

    const generatedEncoderStream = snapshotChunks(
      this.encoderStreamChunks.slice(encoderStreamStart),
    );
    return attachFieldSectionMetadata(fieldSection, {
      encoderStream: generatedEncoderStream,
      requiredInsertCount,
      base,
    });
  }

  encodeDynamicFieldSection(
    streamId: number,
    fields: readonly HeaderFieldInput[],
    options: Omit<EncodeFieldSectionOptions, "useDynamicTable"> = {},
  ): EncodedFieldSection {
    return this.encodeFieldSection(streamId, fields, {
      ...options,
      useDynamicTable: true,
      insert: options.insert ?? true,
    });
  }

  encodeStaticFieldSection(
    streamId: number,
    fields: readonly HeaderFieldInput[],
    options: Omit<EncodeFieldSectionOptions, "useDynamicTable"> = {},
  ): EncodedFieldSection {
    return this.encodeFieldSection(streamId, fields, {
      ...options,
      useDynamicTable: false,
    });
  }

  encode(
    streamId: number,
    fields: readonly HeaderFieldInput[],
    options: EncodeFieldSectionOptions = {},
  ): EncodedFieldSection {
    return this.encodeFieldSection(streamId, fields, options);
  }

  encodeHeaders(
    streamId: number,
    fields: readonly HeaderFieldInput[],
    options: EncodeFieldSectionOptions = {},
  ): EncodedFieldSection {
    return this.encodeFieldSection(streamId, fields, options);
  }

  processDecoderStream(data: Uint8Array): DecoderInstruction[] {
    if (!(data instanceof Uint8Array)) {
      throw new TypeError("decoder stream data must be a Uint8Array");
    }
    const instructions = this.decoderStream.push(data);
    for (const instruction of instructions) {
      this.handleDecoderInstruction(instruction);
    }
    return instructions;
  }

  feedDecoderStream(data: Uint8Array): DecoderInstruction[] {
    return this.processDecoderStream(data);
  }

  handleDecoderInstruction(instruction: DecoderInstruction): void {
    switch (instruction.type) {
      case "section-acknowledgment": {
        const state = this.sections.get(instruction.streamId);
        if (state === undefined) {
          throw new QpackDecoderStreamError(
            `Section Acknowledgment references unknown stream ` +
              `${instruction.streamId}`,
          );
        }
        this.releaseSection(state);
        if (state.requiredInsertCount > this.table.knownReceivedCount) {
          this.table.setKnownReceivedCount(state.requiredInsertCount);
        }
        break;
      }
      case "stream-cancellation": {
        const state = this.sections.get(instruction.streamId);
        if (state !== undefined) {
          this.releaseSection(state);
        }
        break;
      }
      case "insert-count-increment": {
        if (instruction.increment <= 0) {
          throw new QpackDecoderStreamError(
            "Insert Count Increment must be greater than zero",
          );
        }
        const next = this.table.knownReceivedCount + instruction.increment;
        if (next > this.table.insertCount) {
          throw new QpackDecoderStreamError(
            `Insert Count Increment advances Known Received Count to ${next}, ` +
              `beyond Insert Count ${this.table.insertCount}`,
          );
        }
        this.table.setKnownReceivedCount(next);
        break;
      }
    }
  }

  cancelStream(streamId: number): boolean {
    const state = this.sections.get(streamId);
    if (state === undefined) {
      return false;
    }
    this.releaseSection(state);
    return true;
  }

  onStreamCancelled(streamId: number): boolean {
    return this.cancelStream(streamId);
  }

  releaseStream(streamId: number): boolean {
    return this.cancelStream(streamId);
  }

  takeEncoderStreamData(): Uint8Array {
    const data = snapshotChunks(this.encoderStreamChunks);
    this.encoderStreamChunks.length = 0;
    return data;
  }

  getEncoderStreamData(): Uint8Array {
    return snapshotChunks(this.encoderStreamChunks);
  }

  private encodePlannedLine(
    line: PlannedFieldLine,
    base: number,
    huffman: boolean | "auto",
  ): Uint8Array {
    switch (line.kind) {
      case "indexed-static":
        return encodeIndexedFieldLine("static", line.index);
      case "indexed-dynamic":
        return line.absoluteIndex < base
          ? encodeIndexedFieldLine(
              "dynamic",
              base - line.absoluteIndex - 1,
            )
          : encodeIndexedFieldLine(
              "post-base",
              line.absoluteIndex - base,
            );
      case "name-reference-static":
        return encodeLiteralFieldLineWithNameReference(
          "static",
          line.index,
          line.field.valueBytes,
          {
            sensitive: line.field.sensitive,
            huffman,
          },
        );
      case "name-reference-dynamic":
        return line.absoluteIndex < base
          ? encodeLiteralFieldLineWithNameReference(
              "dynamic",
              base - line.absoluteIndex - 1,
              line.field.valueBytes,
              {
                sensitive: line.field.sensitive,
                huffman,
              },
            )
          : encodeLiteralFieldLineWithPostBaseNameReference(
              line.absoluteIndex - base,
              line.field.valueBytes,
              {
                sensitive: line.field.sensitive,
                huffman,
              },
            );
      case "literal-name":
        return encodeLiteralFieldLineWithLiteralName(
          line.field.nameBytes,
          line.field.valueBytes,
          {
            sensitive: line.field.sensitive,
            huffman,
          },
        );
    }
  }

  private ensureCapacityInstruction(): void {
    if (this.capacityInstructionSent) {
      return;
    }
    this.encoderStreamChunks.push(
      encodeSetDynamicTableCapacity(this.socketCapacity),
    );
    this.capacityInstructionSent = true;
  }

  private sectionsBlockingCount(): number {
    let count = 0;
    for (const state of this.sections.values()) {
      if (state.requiredInsertCount > this.table.knownReceivedCount) {
        count += 1;
      }
    }
    return count;
  }

  private releaseSection(state: EncoderSectionState): void {
    for (const absoluteIndex of state.pinned) {
      this.table.unpinAbsolute(absoluteIndex);
    }
    state.pinned.clear();
    this.sections.delete(state.streamId);
  }
}

export function encodeStaticHeaders(
  fields: readonly HeaderFieldInput[],
): Uint8Array {
  const encoder = new QpackEncoder({
    maxTableCapacity: 0,
    maxBlockedStreams: 0,
    useDynamicTableByDefault: false,
  });
  return encoder.encodeFieldSection(0, fields, {
    useDynamicTable: false,
  });
}

export function decodeStaticHeaders(
  block: Uint8Array,
  maxStringLength = 16 * 1024 * 1024,
): HeaderField[] {
  const decoder = new QpackDecoder({
    maxTableCapacity: 0,
    maxBlockedStreams: 0,
    maxStringLength,
  });
  const result = decoder.decodeFieldSection(0, block);
  if (result.status !== "decoded") {
    throw new QpackDecompressionError("field section unexpectedly blocked");
  }
  return result.fields;
}

export function decodeDecoderStream(
  data: Uint8Array,
): DecoderInstruction[] {
  return decodeDecoderInstructions(data);
}

export function decodeEncoderStream(
  data: Uint8Array,
  table?: DynamicTable,
): EncoderInstruction[] {
  const decoder = new EncoderInstructionStreamDecoder(table);
  const instructions = decoder.push(data);
  decoder.finish();
  return instructions;
}
