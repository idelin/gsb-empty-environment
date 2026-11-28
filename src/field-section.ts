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
  getMaxEntries,
  type DynamicTableEntry,
} from "./dynamic-table.ts";
import { QpackDecompressionError } from "./errors.ts";
import { getStaticEntry, STATIC_TABLE } from "./static-table.ts";

export interface HeaderField {
  name: string;
  value: string;
  sensitive?: boolean;
}

export interface HeaderFieldInput {
  name: BytesLike;
  value: BytesLike;
  sensitive?: boolean;
  neverIndex?: boolean;
}

export interface NormalizedHeaderField {
  name: string;
  value: string;
  nameBytes: Uint8Array;
  valueBytes: Uint8Array;
  sensitive: boolean;
}

export interface FieldSectionPrefix {
  encodedInsertCount: number;
  requiredInsertCount: number;
  deltaBase: number;
  sign: boolean;
  base: number;
  nextOffset: number;
}

export type DynamicTableKind = "static" | "dynamic" | "post-base";

export interface FieldLineDetail {
  field: HeaderField;
  representation:
    | "indexed"
    | "literal-name-reference"
    | "literal-literal-name"
    | "post-base-indexed"
    | "post-base-name-reference";
  table?: "static" | "dynamic";
  absoluteIndex?: number;
  index?: number;
}

export interface DecodedFieldLines {
  fields: HeaderField[];
  details: FieldLineDetail[];
  nextOffset: number;
}

export interface EncodedFieldLineOptions {
  sensitive?: boolean;
  neverIndex?: boolean;
  huffman?: boolean | "auto";
}

export function normalizeHeaderField(input: HeaderFieldInput): NormalizedHeaderField {
  const nameBytes = toUint8Array(input.name);
  const valueBytes = toUint8Array(input.value);
  return {
    name: bytesToText(nameBytes),
    value: bytesToText(valueBytes),
    nameBytes,
    valueBytes,
    sensitive: input.sensitive ?? input.neverIndex ?? false,
  };
}

export function encodeRequiredInsertCount(
  requiredInsertCount: number,
  maxTableCapacity: number,
): number {
  if (
    !Number.isInteger(requiredInsertCount) ||
    requiredInsertCount < 0
  ) {
    throw new RangeError("requiredInsertCount must be a non-negative integer");
  }
  if (requiredInsertCount === 0) {
    return 0;
  }
  const maxEntries = getMaxEntries(maxTableCapacity);
  if (maxEntries === 0) {
    throw new RangeError(
      "a non-zero Required Insert Count needs MaxTableCapacity >= 32",
    );
  }
  return (requiredInsertCount % (2 * maxEntries)) + 1;
}

export function decodeRequiredInsertCount(
  encodedInsertCount: number,
  maxTableCapacity: number,
  totalNumberOfInserts: number,
): number {
  if (
    !Number.isInteger(encodedInsertCount) ||
    encodedInsertCount < 0
  ) {
    throw new QpackDecompressionError(
      `invalid EncodedInsertCount: ${encodedInsertCount}`,
    );
  }
  if (
    !Number.isInteger(totalNumberOfInserts) ||
    totalNumberOfInserts < 0
  ) {
    throw new RangeError(
      "totalNumberOfInserts must be a non-negative integer",
    );
  }
  if (encodedInsertCount === 0) {
    return 0;
  }

  const maxEntries = getMaxEntries(maxTableCapacity);
  const fullRange = 2 * maxEntries;
  if (maxEntries === 0 || encodedInsertCount > fullRange) {
    throw new QpackDecompressionError(
      `EncodedInsertCount ${encodedInsertCount} exceeds FullRange ${fullRange} ` +
        `for MaxTableCapacity ${maxTableCapacity}`,
    );
  }

  const maxValue = totalNumberOfInserts + maxEntries;
  const maxWrapped = Math.floor(maxValue / fullRange) * fullRange;
  let requiredInsertCount =
    maxWrapped + encodedInsertCount - 1;

  if (requiredInsertCount > maxValue) {
    if (requiredInsertCount <= fullRange) {
      throw new QpackDecompressionError(
        `EncodedInsertCount ${encodedInsertCount} cannot be decoded near ` +
          `TotalNumberOfInserts ${totalNumberOfInserts}`,
      );
    }
    requiredInsertCount -= fullRange;
  }

  if (requiredInsertCount < 0) {
    throw new QpackDecompressionError(
      "Required Insert Count underflowed during decode",
    );
  }
  return requiredInsertCount;
}

export function encodeFieldSectionPrefix(
  requiredInsertCount: number,
  base: number,
  maxTableCapacity: number,
): Uint8Array {
  if (!Number.isInteger(base) || base < 0) {
    throw new RangeError("base must be a non-negative integer");
  }
  const encodedInsertCount = encodeRequiredInsertCount(
    requiredInsertCount,
    maxTableCapacity,
  );
  const sign = base < requiredInsertCount;
  const deltaBase = sign
    ? requiredInsertCount - base - 1
    : base - requiredInsertCount;
  return concatBytes(
    encodePrefixedInteger(encodedInsertCount, 8, 0),
    encodePrefixedInteger(deltaBase, 7, sign ? 0x80 : 0),
  );
}

export function decodeFieldSectionPrefix(
  bytes: Uint8Array,
  maxTableCapacity: number,
  totalNumberOfInserts: number,
  offset = 0,
): FieldSectionPrefix {
  try {
    const reader = new ByteReader(bytes, offset);
    const encoded = reader.readPrefixedInteger(8);
    const encodedInsertCount = encoded.value;
    const delta = reader.readPrefixedInteger(7);
    const sign = (delta.firstByte & 0x80) !== 0;
    const requiredInsertCount = decodeRequiredInsertCount(
      encodedInsertCount,
      maxTableCapacity,
      totalNumberOfInserts,
    );
    const base = sign
      ? requiredInsertCount - delta.value - 1
      : requiredInsertCount + delta.value;
    if (base < 0) {
      throw new QpackDecompressionError(
        `Delta Base produces negative Base ${base}`,
      );
    }
    return {
      encodedInsertCount,
      requiredInsertCount,
      deltaBase: delta.value,
      sign,
      base,
      nextOffset: reader.offset,
    };
  } catch (error) {
    if (error instanceof QpackDecompressionError) {
      throw error;
    }
    throw new QpackDecompressionError(
      `invalid field section prefix: ${(error as Error).message}`,
    );
  }
}

export function encodeIndexedFieldLine(
  table: DynamicTableKind,
  index: number,
): Uint8Array {
  if (!Number.isInteger(index) || index < 0) {
    throw new RangeError("index must be a non-negative integer");
  }
  if (table === "static") {
    if (index >= STATIC_TABLE.length) {
      throw new RangeError(`static table index out of range: ${index}`);
    }
    return encodePrefixedInteger(index, 6, 0xc0);
  }
  if (table === "dynamic") {
    return encodePrefixedInteger(index, 6, 0x80);
  }
  if (table === "post-base") {
    return encodePrefixedInteger(index, 4, 0x10);
  }
  throw new RangeError(`unknown field line table: ${table satisfies never}`);
}

export function encodeLiteralFieldLineWithNameReference(
  table: "static" | "dynamic",
  nameIndex: number,
  value: BytesLike,
  options: EncodedFieldLineOptions = {},
): Uint8Array {
  if (!Number.isInteger(nameIndex) || nameIndex < 0) {
    throw new RangeError("nameIndex must be a non-negative integer");
  }
  if (table === "static" && nameIndex >= STATIC_TABLE.length) {
    throw new RangeError(`static table index out of range: ${nameIndex}`);
  }
  const sensitive = options.sensitive ?? options.neverIndex ?? false;
  const firstByte =
    0x40 | (sensitive ? 0x20 : 0) | (table === "static" ? 0x10 : 0);
  return concatBytes(
    encodePrefixedInteger(nameIndex, 4, firstByte),
    encodeString(value, { huffman: options.huffman ?? "auto" }),
  );
}

export function encodeLiteralFieldLineWithPostBaseNameReference(
  nameIndex: number,
  value: BytesLike,
  options: EncodedFieldLineOptions = {},
): Uint8Array {
  if (!Number.isInteger(nameIndex) || nameIndex < 0) {
    throw new RangeError("nameIndex must be a non-negative integer");
  }
  const sensitive = options.sensitive ?? options.neverIndex ?? false;
  return concatBytes(
    encodePrefixedInteger(nameIndex, 3, sensitive ? 0x08 : 0),
    encodeString(value, { huffman: options.huffman ?? "auto" }),
  );
}

export function encodeLiteralFieldLineWithLiteralName(
  name: BytesLike,
  value: BytesLike,
  options: EncodedFieldLineOptions = {},
): Uint8Array {
  const sensitive = options.sensitive ?? options.neverIndex ?? false;
  const content = encodeStringContent(
    name,
    options.huffman ?? "auto",
  );
  const firstByte =
    0x20 | (sensitive ? 0x10 : 0) | (content.huffman ? 0x08 : 0);
  const writer = new ByteWriter();
  writer.writePrefixedInteger(content.bytes.length, 3, firstByte);
  writer.writeBytes(content.bytes);
  writer.writeBytes(
    encodeString(value, { huffman: options.huffman ?? "auto" }),
  );
  return writer.toUint8Array();
}

function getDynamicEntry(
  table: DynamicTable,
  absoluteIndex: number,
  requiredInsertCount: number,
): DynamicTableEntry {
  if (absoluteIndex < 0) {
    throw new QpackDecompressionError(
      `dynamic table reference underflows to negative index ${absoluteIndex}`,
    );
  }
  if (absoluteIndex >= requiredInsertCount) {
    throw new QpackDecompressionError(
      `dynamic table absolute index ${absoluteIndex} is not below ` +
        `Required Insert Count ${requiredInsertCount}`,
    );
  }
  try {
    return table.getByAbsoluteIndex(absoluteIndex);
  } catch (error) {
    throw new QpackDecompressionError(
      `dynamic table reference ${absoluteIndex} is unavailable: ` +
        `${(error as Error).message}`,
    );
  }
}

function toHeaderField(
  name: string,
  value: string,
  sensitive: boolean,
): HeaderField {
  return sensitive ? { name, value, sensitive: true } : { name, value };
}

export function decodeFieldLines(
  bytes: Uint8Array,
  offset: number,
  table: DynamicTable,
  base: number,
  requiredInsertCount: number,
  maxStringLength = 16 * 1024 * 1024,
): DecodedFieldLines {
  const reader = new ByteReader(bytes, offset, maxStringLength);
  const fields: HeaderField[] = [];
  const details: FieldLineDetail[] = [];

  try {
    while (!reader.eof) {
      const firstByte = reader.readByte();

      if ((firstByte & 0x80) !== 0) {
        const index = reader.readPrefixedIntegerFromFirstByte(firstByte, 6).value;
        if ((firstByte & 0x40) !== 0) {
          let entry;
          try {
            entry = getStaticEntry(index);
          } catch {
            throw new QpackDecompressionError(
              `static table index ${index} is out of range`,
            );
          }
          const field: HeaderField = { name: entry.name, value: entry.value };
          fields.push(field);
          details.push({
            field,
            representation: "indexed",
            table: "static",
            index,
          });
        } else {
          const absoluteIndex = base - index - 1;
          const entry = getDynamicEntry(
            table,
            absoluteIndex,
            requiredInsertCount,
          );
          const field: HeaderField = { name: entry.name, value: entry.value };
          fields.push(field);
          details.push({
            field,
            representation: "indexed",
            table: "dynamic",
            absoluteIndex,
            index,
          });
        }
        continue;
      }

      if ((firstByte & 0xc0) === 0x40) {
        const index = reader.readPrefixedIntegerFromFirstByte(firstByte, 4).value;
        const sensitive = (firstByte & 0x20) !== 0;
        const staticName = (firstByte & 0x10) !== 0;
        let name: string;
        let absoluteIndex: number | undefined;
        if (staticName) {
          try {
            name = getStaticEntry(index).name;
          } catch {
            throw new QpackDecompressionError(
              `static table name index ${index} is out of range`,
            );
          }
        } else {
          absoluteIndex = base - index - 1;
          name = getDynamicEntry(
            table,
            absoluteIndex,
            requiredInsertCount,
          ).name;
        }
        const value = bytesToText(reader.readString(7).value);
        const field = toHeaderField(name, value, sensitive);
        fields.push(field);
        details.push({
          field,
          representation: "literal-name-reference",
          table: staticName ? "static" : "dynamic",
          absoluteIndex,
          index,
        });
        continue;
      }

      if ((firstByte & 0xe0) === 0x20) {
        const sensitive = (firstByte & 0x10) !== 0;
        const name = bytesToText(
          reader.readStringFromFirstByte(firstByte, 3).value,
        );
        const value = bytesToText(reader.readString(7).value);
        const field = toHeaderField(name, value, sensitive);
        fields.push(field);
        details.push({
          field,
          representation: "literal-literal-name",
        });
        continue;
      }

      if ((firstByte & 0xf0) === 0x10) {
        const index = reader.readPrefixedIntegerFromFirstByte(firstByte, 4).value;
        const absoluteIndex = base + index;
        const entry = getDynamicEntry(
          table,
          absoluteIndex,
          requiredInsertCount,
        );
        const field: HeaderField = { name: entry.name, value: entry.value };
        fields.push(field);
        details.push({
          field,
          representation: "post-base-indexed",
          table: "dynamic",
          absoluteIndex,
          index,
        });
        continue;
      }

      if ((firstByte & 0xf0) === 0x00) {
        const index = reader.readPrefixedIntegerFromFirstByte(firstByte, 3).value;
        const sensitive = (firstByte & 0x08) !== 0;
        const absoluteIndex = base + index;
        const name = getDynamicEntry(
          table,
          absoluteIndex,
          requiredInsertCount,
        ).name;
        const value = bytesToText(reader.readString(7).value);
        const field = toHeaderField(name, value, sensitive);
        fields.push(field);
        details.push({
          field,
          representation: "post-base-name-reference",
          table: "dynamic",
          absoluteIndex,
          index,
        });
        continue;
      }

      throw new QpackDecompressionError(
        `unknown field line representation 0x${firstByte.toString(16)}`,
      );
    }
  } catch (error) {
    if (error instanceof QpackDecompressionError) {
      throw error;
    }
    throw new QpackDecompressionError(
      `invalid encoded field section: ${(error as Error).message}`,
    );
  }

  return { fields, details, nextOffset: reader.offset };
}

export function scanDynamicReferences(
  bytes: Uint8Array,
  offset: number,
  base: number,
  requiredInsertCount: number,
  maxStringLength = 16 * 1024 * 1024,
): Set<number> {
  const reader = new ByteReader(bytes, offset, maxStringLength);
  const references = new Set<number>();

  const addReference = (absoluteIndex: number): void => {
    if (absoluteIndex < 0 || absoluteIndex >= requiredInsertCount) {
      throw new QpackDecompressionError(
        `dynamic table reference ${absoluteIndex} is outside ` +
          `Required Insert Count ${requiredInsertCount}`,
      );
    }
    references.add(absoluteIndex);
  };

  try {
    while (!reader.eof) {
      const firstByte = reader.readByte();
      if ((firstByte & 0x80) !== 0) {
        const index = reader.readPrefixedIntegerFromFirstByte(firstByte, 6).value;
        if ((firstByte & 0x40) === 0) {
          addReference(base - index - 1);
        }
        continue;
      }
      if ((firstByte & 0xc0) === 0x40) {
        const index = reader.readPrefixedIntegerFromFirstByte(firstByte, 4).value;
        if ((firstByte & 0x10) === 0) {
          addReference(base - index - 1);
        }
        reader.skipString(7);
        continue;
      }
      if ((firstByte & 0xe0) === 0x20) {
        reader.skipStringFromFirstByte(firstByte, 3);
        reader.skipString(7);
        continue;
      }
      if ((firstByte & 0xf0) === 0x10) {
        const index = reader.readPrefixedIntegerFromFirstByte(firstByte, 4).value;
        addReference(base + index);
        continue;
      }
      if ((firstByte & 0xf0) === 0x00) {
        const index = reader.readPrefixedIntegerFromFirstByte(firstByte, 3).value;
        addReference(base + index);
        reader.skipString(7);
        continue;
      }
      throw new QpackDecompressionError(
        `unknown field line representation 0x${firstByte.toString(16)}`,
      );
    }
  } catch (error) {
    if (error instanceof QpackDecompressionError) {
      throw error;
    }
    throw new QpackDecompressionError(
      `invalid field section reference scan: ${(error as Error).message}`,
    );
  }

  return references;
}
