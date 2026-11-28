import {
  ByteReader,
  ByteWriter,
  bytesToText,
  concatBytes,
  encodePrefixedInteger,
  encodeString,
  encodeStringContent,
  toUint8Array,
  type BytesLike,
} from "./binary.ts";
import {
  DynamicTable,
  type DynamicTableEntry,
} from "./dynamic-table.ts";
import {
  QpackDecoderStreamError,
  QpackEncoderStreamError,
  QpackNeedMoreDataError,
} from "./errors.ts";
import { huffmanDecode } from "./huffman.ts";
import { getStaticEntry, STATIC_TABLE } from "./static-table.ts";

export interface SetDynamicTableCapacityInstruction {
  type: "set-dynamic-table-capacity";
  capacity: number;
}

export interface InsertWithNameReferenceInstruction {
  type: "insert-with-name-reference";
  table: "static" | "dynamic";
  nameIndex: number;
  absoluteIndex?: number;
  name?: string;
  nameBytes?: Uint8Array;
  value: string;
  valueBytes: Uint8Array;
  huffman: boolean;
}

export interface InsertWithLiteralNameInstruction {
  type: "insert-with-literal-name";
  name: string;
  nameBytes: Uint8Array;
  value: string;
  valueBytes: Uint8Array;
  huffman: boolean;
}

export interface DuplicateInstruction {
  type: "duplicate";
  index: number;
  absoluteIndex?: number;
}

export type EncoderInstruction =
  | SetDynamicTableCapacityInstruction
  | InsertWithNameReferenceInstruction
  | InsertWithLiteralNameInstruction
  | DuplicateInstruction;

export interface DecodedEncoderInstruction {
  instruction: EncoderInstruction;
  nextOffset: number;
}

export interface SectionAcknowledgmentInstruction {
  type: "section-acknowledgment";
  streamId: number;
}

export interface StreamCancellationInstruction {
  type: "stream-cancellation";
  streamId: number;
}

export interface InsertCountIncrementInstruction {
  type: "insert-count-increment";
  increment: number;
}

export type DecoderInstruction =
  | SectionAcknowledgmentInstruction
  | StreamCancellationInstruction
  | InsertCountIncrementInstruction;

export interface DecodedDecoderInstruction {
  instruction: DecoderInstruction;
  nextOffset: number;
}

export interface EncoderInstructionOptions {
  huffman?: boolean | "auto";
  maxStringLength?: number;
}

export function encodeSetDynamicTableCapacity(
  capacity: number,
): Uint8Array {
  return encodePrefixedInteger(capacity, 5, 0x20);
}

export function encodeInsertWithNameReference(
  table: "static" | "dynamic",
  nameIndex: number,
  value: BytesLike,
  options: EncoderInstructionOptions = {},
): Uint8Array {
  if (!Number.isInteger(nameIndex) || nameIndex < 0) {
    throw new RangeError("nameIndex must be a non-negative integer");
  }
  if (table === "static" && nameIndex >= STATIC_TABLE.length) {
    throw new RangeError(`static table index out of range: ${nameIndex}`);
  }
  return concatBytes(
    encodePrefixedInteger(nameIndex, 6, table === "static" ? 0xc0 : 0x80),
    encodeString(value, { huffman: options.huffman ?? "auto" }),
  );
}

export function encodeInsertWithLiteralName(
  name: BytesLike,
  value: BytesLike,
  options: EncoderInstructionOptions = {},
): Uint8Array {
  const content = encodeStringContent(name, options.huffman ?? "auto");
  const writer = new ByteWriter();
  writer.writePrefixedInteger(
    content.bytes.length,
    5,
    0x40 | (content.huffman ? 0x20 : 0),
  );
  writer.writeBytes(content.bytes);
  writer.writeBytes(
    encodeString(value, { huffman: options.huffman ?? "auto" }),
  );
  return writer.toUint8Array();
}

export function encodeDuplicate(index: number): Uint8Array {
  return encodePrefixedInteger(index, 5, 0x00);
}

export function encodeEncoderInstruction(
  instruction: EncoderInstruction,
  options: EncoderInstructionOptions = {},
): Uint8Array {
  switch (instruction.type) {
    case "set-dynamic-table-capacity":
      return encodeSetDynamicTableCapacity(instruction.capacity);
    case "insert-with-name-reference":
      return encodeInsertWithNameReference(
        instruction.table,
        instruction.nameIndex,
        instruction.valueBytes ?? instruction.value,
        options,
      );
    case "insert-with-literal-name":
      return encodeInsertWithLiteralName(
        instruction.nameBytes ?? instruction.name,
        instruction.valueBytes ?? instruction.value,
        options,
      );
    case "duplicate":
      return encodeDuplicate(instruction.index);
  }
}

export function encodeEncoderInstructions(
  instructions: readonly EncoderInstruction[],
  options: EncoderInstructionOptions = {},
): Uint8Array {
  return concatBytes(
    ...instructions.map((instruction) =>
      encodeEncoderInstruction(instruction, options),
    ),
  );
}

function readNameReference(
  reader: ByteReader,
  firstByte: number,
  table: DynamicTable | undefined,
): Pick<
  InsertWithNameReferenceInstruction,
  "table" | "nameIndex" | "absoluteIndex" | "name" | "nameBytes"
> {
  const nameIndex = reader.readPrefixedIntegerFromFirstByte(firstByte, 6).value;
  const tableKind = (firstByte & 0x40) !== 0 ? "static" : "dynamic";
  if (tableKind === "static") {
    let entry;
    try {
      entry = getStaticEntry(nameIndex);
    } catch {
      throw new QpackEncoderStreamError(
        `static table name index ${nameIndex} is out of range`,
      );
    }
    return {
      table: "static",
      nameIndex,
      name: entry.name,
      nameBytes: toUint8Array(entry.name),
    };
  }

  let absoluteIndex: number | undefined;
  let name: string | undefined;
  let nameBytes: Uint8Array | undefined;
  if (table !== undefined) {
    absoluteIndex = table.insertCount - nameIndex - 1;
    if (absoluteIndex < 0) {
      throw new QpackEncoderStreamError(
        `dynamic table relative index ${nameIndex} underflows insert count ` +
          `${table.insertCount}`,
      );
    }
    const entry = table.getByAbsoluteIndex(absoluteIndex);
    name = entry.name;
    nameBytes = entry.nameBytes;
  }
  return { table: "dynamic", nameIndex, absoluteIndex, name, nameBytes };
}

export function decodeEncoderInstruction(
  bytes: Uint8Array,
  offset = 0,
  table?: DynamicTable,
  maxStringLength = 16 * 1024 * 1024,
): DecodedEncoderInstruction {
  const reader = new ByteReader(bytes, offset, maxStringLength);
  const firstByte = reader.readByte();

  try {
    if ((firstByte & 0x80) !== 0) {
      const reference = readNameReference(reader, firstByte, table);
      const value = reader.readString(7);
      return {
        instruction: {
          type: "insert-with-name-reference",
          ...reference,
          value: bytesToText(value.value),
          valueBytes: value.value,
          huffman: value.huffman,
        },
        nextOffset: reader.offset,
      };
    }

    if ((firstByte & 0xc0) === 0x40) {
      const isHuffman = (firstByte & 0x20) !== 0;
      const nameLength = reader.readPrefixedIntegerFromFirstByte(firstByte, 5);
      if (nameLength.value > maxStringLength) {
        throw new QpackEncoderStreamError(
          "Insert With Literal Name name exceeds maximum string length",
        );
      }
      const rawName = reader.readBytes(nameLength.value);
      const nameBytes = isHuffman ? huffmanDecode(rawName) : rawName;
      const value = reader.readString(7);
      return {
        instruction: {
          type: "insert-with-literal-name",
          name: bytesToText(nameBytes),
          nameBytes,
          value: bytesToText(value.value),
          valueBytes: value.value,
          huffman: value.huffman,
        },
        nextOffset: reader.offset,
      };
    }

    if ((firstByte & 0xe0) === 0x20) {
      return {
        instruction: {
          type: "set-dynamic-table-capacity",
          capacity: reader.readPrefixedIntegerFromFirstByte(firstByte, 5).value,
        },
        nextOffset: reader.offset,
      };
    }

    if ((firstByte & 0xe0) === 0x00) {
      const index = reader.readPrefixedIntegerFromFirstByte(firstByte, 5).value;
      let absoluteIndex: number | undefined;
      if (table !== undefined) {
        absoluteIndex = table.insertCount - index - 1;
        if (absoluteIndex < 0) {
          throw new QpackEncoderStreamError(
            `Duplicate relative index ${index} underflows insert count ` +
              `${table.insertCount}`,
          );
        }
        table.getByAbsoluteIndex(absoluteIndex);
      }
      return {
        instruction: { type: "duplicate", index, absoluteIndex },
        nextOffset: reader.offset,
      };
    }
  } catch (error) {
    if (
      error instanceof QpackEncoderStreamError ||
      error instanceof QpackNeedMoreDataError
    ) {
      throw error;
    }
    throw new QpackEncoderStreamError(
      `invalid encoder stream instruction: ${(error as Error).message}`,
    );
  }

  throw new QpackEncoderStreamError(
    `unknown encoder stream instruction 0x${firstByte.toString(16)}`,
  );
}

export function applyEncoderInstruction(
  table: DynamicTable,
  instruction: EncoderInstruction,
): DynamicTableEntry | undefined {
  switch (instruction.type) {
    case "set-dynamic-table-capacity":
      table.setCapacity(instruction.capacity);
      return undefined;
    case "insert-with-name-reference": {
      let nameBytes: Uint8Array;
      if (instruction.table === "static") {
        nameBytes = toUint8Array(
          getStaticEntry(instruction.nameIndex).name,
        );
      } else {
        const absoluteIndex =
          table.insertCount - instruction.nameIndex - 1;
        if (absoluteIndex < 0) {
          throw new QpackEncoderStreamError(
            `dynamic table relative name index ${instruction.nameIndex} ` +
              "underflows the current insert count",
          );
        }
        nameBytes = table.getByAbsoluteIndex(absoluteIndex).nameBytes;
      }
      return table.insert(
        nameBytes,
        instruction.valueBytes ?? instruction.value,
      );
    }
    case "insert-with-literal-name":
      return table.insert(
        instruction.nameBytes ?? instruction.name,
        instruction.valueBytes ?? instruction.value,
      );
    case "duplicate": {
      const absoluteIndex = table.insertCount - instruction.index - 1;
      if (absoluteIndex < 0) {
        throw new QpackEncoderStreamError(
          `Duplicate relative index ${instruction.index} underflows the ` +
            "current insert count",
        );
      }
      return table.duplicate(absoluteIndex);
    }
  }
}

export function decodeEncoderInstructions(
  bytes: Uint8Array,
  table?: DynamicTable,
  maxStringLength = 16 * 1024 * 1024,
): EncoderInstruction[] {
  const instructions: EncoderInstruction[] = [];
  let offset = 0;
  while (offset < bytes.length) {
    try {
      const decoded = decodeEncoderInstruction(
        bytes,
        offset,
        table,
        maxStringLength,
      );
      if (table !== undefined && decoded.instruction.type !== "set-dynamic-table-capacity") {
        table.setKnownReceivedCount(table.insertCount);
      }
      if (table !== undefined) {
        applyEncoderInstruction(table, decoded.instruction);
        table.setKnownReceivedCount(table.insertCount);
      }
      instructions.push(decoded.instruction);
      offset = decoded.nextOffset;
    } catch (error) {
      if (error instanceof QpackNeedMoreDataError) {
        throw new QpackEncoderStreamError(
          "truncated encoder stream instruction",
        );
      }
      throw error;
    }
  }
  return instructions;
}

export class EncoderInstructionStreamDecoder {
  readonly table?: DynamicTable;
  readonly maxStringLength: number;
  private buffer: Uint8Array = new Uint8Array(0);

  constructor(
    table?: DynamicTable,
    maxStringLength = 16 * 1024 * 1024,
  ) {
    this.table = table;
    this.maxStringLength = maxStringLength;
  }

  push(chunk: Uint8Array): EncoderInstruction[] {
    this.buffer = concatBytes(this.buffer, chunk);
    const instructions: EncoderInstruction[] = [];
    let offset = 0;

    while (offset < this.buffer.length) {
      let decoded;
      try {
        decoded = decodeEncoderInstruction(
          this.buffer,
          offset,
          this.table,
          this.maxStringLength,
        );
      } catch (error) {
        if (error instanceof QpackNeedMoreDataError) {
          break;
        }
        throw error;
      }

      if (this.table !== undefined) {
        applyEncoderInstruction(this.table, decoded.instruction);
        if (decoded.instruction.type !== "set-dynamic-table-capacity") {
          this.table.setKnownReceivedCount(this.table.insertCount);
        }
      }
      instructions.push(decoded.instruction);
      offset = decoded.nextOffset;
    }

    this.buffer = this.buffer.slice(offset);
    return instructions;
  }

  finish(): void {
    if (this.buffer.length !== 0) {
      throw new QpackEncoderStreamError(
        "encoder stream ended with a partial instruction",
      );
    }
  }

  get pendingBytes(): Uint8Array {
    return this.buffer;
  }
}

export function encodeSectionAcknowledgment(streamId: number): Uint8Array {
  return encodePrefixedInteger(streamId, 7, 0x80);
}

export function encodeStreamCancellation(streamId: number): Uint8Array {
  return encodePrefixedInteger(streamId, 6, 0x40);
}

export function encodeInsertCountIncrement(increment: number): Uint8Array {
  return encodePrefixedInteger(increment, 6, 0x00);
}

export function encodeDecoderInstruction(
  instruction: DecoderInstruction,
): Uint8Array {
  switch (instruction.type) {
    case "section-acknowledgment":
      return encodeSectionAcknowledgment(instruction.streamId);
    case "stream-cancellation":
      return encodeStreamCancellation(instruction.streamId);
    case "insert-count-increment":
      return encodeInsertCountIncrement(instruction.increment);
  }
}

export function encodeDecoderInstructions(
  instructions: readonly DecoderInstruction[],
): Uint8Array {
  return concatBytes(
    ...instructions.map((instruction) =>
      encodeDecoderInstruction(instruction),
    ),
  );
}

export function decodeDecoderInstruction(
  bytes: Uint8Array,
  offset = 0,
): DecodedDecoderInstruction {
  const reader = new ByteReader(bytes, offset);
  const firstByte = reader.readByte();

  if ((firstByte & 0x80) !== 0) {
    return {
      instruction: {
        type: "section-acknowledgment",
        streamId: reader
          .readPrefixedIntegerFromFirstByte(firstByte, 7)
          .value,
      },
      nextOffset: reader.offset,
    };
  }
  if ((firstByte & 0xc0) === 0x40) {
    return {
      instruction: {
        type: "stream-cancellation",
        streamId: reader
          .readPrefixedIntegerFromFirstByte(firstByte, 6)
          .value,
      },
      nextOffset: reader.offset,
    };
  }
  if ((firstByte & 0xc0) === 0x00) {
    return {
      instruction: {
        type: "insert-count-increment",
        increment: reader
          .readPrefixedIntegerFromFirstByte(firstByte, 6)
          .value,
      },
      nextOffset: reader.offset,
    };
  }
  throw new QpackDecoderStreamError(
    `unknown decoder stream instruction 0x${firstByte.toString(16)}`,
  );
}

export function decodeDecoderInstructions(
  bytes: Uint8Array,
): DecoderInstruction[] {
  const instructions: DecoderInstruction[] = [];
  let offset = 0;
  while (offset < bytes.length) {
    try {
      const decoded = decodeDecoderInstruction(bytes, offset);
      instructions.push(decoded.instruction);
      offset = decoded.nextOffset;
    } catch (error) {
      if (error instanceof QpackNeedMoreDataError) {
        throw new QpackDecoderStreamError(
          "truncated decoder stream instruction",
        );
      }
      throw error;
    }
  }
  return instructions;
}

export class DecoderInstructionStreamDecoder {
  private buffer: Uint8Array = new Uint8Array(0);

  push(chunk: Uint8Array): DecoderInstruction[] {
    this.buffer = concatBytes(this.buffer, chunk);
    const instructions: DecoderInstruction[] = [];
    let offset = 0;
    while (offset < this.buffer.length) {
      try {
        const decoded = decodeDecoderInstruction(this.buffer, offset);
        instructions.push(decoded.instruction);
        offset = decoded.nextOffset;
      } catch (error) {
        if (error instanceof QpackNeedMoreDataError) {
          break;
        }
        throw error;
      }
    }
    this.buffer = this.buffer.slice(offset);
    return instructions;
  }

  finish(): void {
    if (this.buffer.length !== 0) {
      throw new QpackDecoderStreamError(
        "decoder stream ended with a partial instruction",
      );
    }
  }

  get pendingBytes(): Uint8Array {
    return this.buffer;
  }
}
