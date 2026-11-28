import {
  bytesEqual,
  bytesToText,
  toUint8Array,
  type BytesLike,
} from "./binary.ts";
import { QpackDynamicTableError } from "./errors.ts";

export const DYNAMIC_ENTRY_OVERHEAD = 32;

export interface DynamicTableEntry {
  readonly absoluteIndex: number;
  readonly name: string;
  readonly value: string;
  readonly nameBytes: Uint8Array;
  readonly valueBytes: Uint8Array;
  readonly size: number;
  referenceCount: number;
}

export interface DynamicTableOptions {
  maxCapacity: number;
  initialCapacity?: number;
  knownReceivedCount?: number;
}

export function dynamicEntrySize(
  name: BytesLike,
  value: BytesLike,
): number {
  return (
    toUint8Array(name).length +
    toUint8Array(value).length +
    DYNAMIC_ENTRY_OVERHEAD
  );
}

export function getMaxEntries(maxTableCapacity: number): number {
  if (!Number.isInteger(maxTableCapacity) || maxTableCapacity < 0) {
    throw new RangeError("maxTableCapacity must be a non-negative integer");
  }
  return Math.floor(maxTableCapacity / DYNAMIC_ENTRY_OVERHEAD);
}

export class DynamicTable {
  readonly maxCapacity: number;
  capacity: number;
  insertCount = 0;
  knownReceivedCount: number;
  private tableEntries: DynamicTableEntry[] = [];

  constructor(options: number | DynamicTableOptions) {
    const normalized =
      typeof options === "number" ? { maxCapacity: options } : options;
    if (!Number.isInteger(normalized.maxCapacity) || normalized.maxCapacity < 0) {
      throw new RangeError("maxCapacity must be a non-negative integer");
    }
    const initialCapacity = normalized.initialCapacity ??
      normalized.maxCapacity;
    if (initialCapacity < 0 || initialCapacity > normalized.maxCapacity) {
      throw new RangeError("initialCapacity must be in [0, maxCapacity]");
    }
    this.maxCapacity = normalized.maxCapacity;
    this.capacity = initialCapacity;
    this.knownReceivedCount =
      normalized.knownReceivedCount ?? Number.MAX_SAFE_INTEGER;
  }

  get maxEntries(): number {
    return getMaxEntries(this.maxCapacity);
  }

  get knownInsertCount(): number {
    return this.insertCount;
  }

  get usedCapacity(): number {
    let used = 0;
    for (const entry of this.tableEntries) {
      used += entry.size;
    }
    return used;
  }

  get size(): number {
    return this.tableEntries.length;
  }

  get entries(): readonly DynamicTableEntry[] {
    return this.tableEntries;
  }

  get firstAbsoluteIndex(): number {
    return this.tableEntries.length === 0
      ? this.insertCount
      : this.tableEntries[0].absoluteIndex;
  }

  get evictedCount(): number {
    return this.firstAbsoluteIndex;
  }

  setCapacity(newCapacity: number): void {
    if (
      !Number.isInteger(newCapacity) ||
      newCapacity < 0 ||
      newCapacity > this.maxCapacity
    ) {
      throw new QpackDynamicTableError(
        `dynamic table capacity ${newCapacity} is outside [0, ${this.maxCapacity}]`,
      );
    }
    const previousCapacity = this.capacity;
    this.capacity = newCapacity;
    try {
      this.evictToFit(0);
    } catch (error) {
      this.capacity = previousCapacity;
      throw error;
    }
  }

  setKnownReceivedCount(count: number): void {
    if (!Number.isInteger(count) || count < 0) {
      throw new RangeError("knownReceivedCount must be a non-negative integer");
    }
    if (count > this.insertCount) {
      throw new QpackDynamicTableError(
        `known received count ${count} exceeds insert count ${this.insertCount}`,
      );
    }
    this.knownReceivedCount = count;
  }

  insert(name: BytesLike, value: BytesLike): DynamicTableEntry {
    const nameBytes = toUint8Array(name);
    const valueBytes = toUint8Array(value);
    const size = nameBytes.length + valueBytes.length + DYNAMIC_ENTRY_OVERHEAD;
    if (size > this.capacity) {
      throw new QpackDynamicTableError(
        `entry size ${size} exceeds dynamic table capacity ${this.capacity}`,
      );
    }

    this.evictToFit(size);
    const entry: DynamicTableEntry = {
      absoluteIndex: this.insertCount,
      name: bytesToText(nameBytes),
      value: bytesToText(valueBytes),
      nameBytes: nameBytes.slice(),
      valueBytes: valueBytes.slice(),
      size,
      referenceCount: 0,
    };
    this.insertCount += 1;
    this.tableEntries.push(entry);
    return entry;
  }

  insertText(name: string, value: string): DynamicTableEntry {
    return this.insert(name, value);
  }

  duplicate(absoluteIndex: number): DynamicTableEntry {
    const entry = this.getByAbsoluteIndex(absoluteIndex);
    return this.insert(entry.nameBytes, entry.valueBytes);
  }

  getByAbsoluteIndex(absoluteIndex: number): DynamicTableEntry {
    if (!Number.isInteger(absoluteIndex) || absoluteIndex < 0) {
      throw new QpackDynamicTableError(
        `invalid absolute dynamic table index: ${absoluteIndex}`,
      );
    }
    if (this.tableEntries.length === 0) {
      throw new QpackDynamicTableError(
        `dynamic table entry ${absoluteIndex} is not available`,
      );
    }
    const offset = absoluteIndex - this.tableEntries[0].absoluteIndex;
    if (offset < 0 || offset >= this.tableEntries.length) {
      throw new QpackDynamicTableError(
        `dynamic table entry ${absoluteIndex} has been evicted or does not exist`,
      );
    }
    return this.tableEntries[offset];
  }

  getEntry(absoluteIndex: number): DynamicTableEntry {
    return this.getByAbsoluteIndex(absoluteIndex);
  }

  getByAbsolute(absoluteIndex: number): DynamicTableEntry {
    return this.getByAbsoluteIndex(absoluteIndex);
  }

  hasAbsoluteIndex(absoluteIndex: number): boolean {
    if (!Number.isInteger(absoluteIndex) || absoluteIndex < 0) {
      return false;
    }
    if (this.tableEntries.length === 0) {
      return false;
    }
    const offset = absoluteIndex - this.tableEntries[0].absoluteIndex;
    return offset >= 0 && offset < this.tableEntries.length;
  }

  relativeToAbsolute(relativeIndex: number, base = this.insertCount): number {
    if (!Number.isInteger(relativeIndex) || relativeIndex < 0) {
      throw new QpackDynamicTableError(
        `invalid relative dynamic table index: ${relativeIndex}`,
      );
    }
    const absoluteIndex = base - relativeIndex - 1;
    if (absoluteIndex < 0) {
      throw new QpackDynamicTableError(
        `relative index ${relativeIndex} underflows base ${base}`,
      );
    }
    return absoluteIndex;
  }

  postBaseToAbsolute(postBaseIndex: number, base: number): number {
    if (!Number.isInteger(postBaseIndex) || postBaseIndex < 0) {
      throw new QpackDynamicTableError(
        `invalid post-base dynamic table index: ${postBaseIndex}`,
      );
    }
    return base + postBaseIndex;
  }

  absoluteToRelative(absoluteIndex: number, base = this.insertCount): number {
    if (!Number.isInteger(absoluteIndex) || absoluteIndex < 0) {
      throw new QpackDynamicTableError(
        `invalid absolute dynamic table index: ${absoluteIndex}`,
      );
    }
    if (absoluteIndex >= base) {
      throw new QpackDynamicTableError(
        `absolute index ${absoluteIndex} is not below base ${base}`,
      );
    }
    return base - absoluteIndex - 1;
  }

  absoluteToPostBase(absoluteIndex: number, base: number): number {
    if (!Number.isInteger(absoluteIndex) || absoluteIndex < 0) {
      throw new QpackDynamicTableError(
        `invalid absolute dynamic table index: ${absoluteIndex}`,
      );
    }
    if (!Number.isInteger(base) || base < 0) {
      throw new QpackDynamicTableError(`invalid Base ${base}`);
    }
    if (absoluteIndex < base) {
      throw new QpackDynamicTableError(
        `absolute index ${absoluteIndex} is not at or above base ${base}`,
      );
    }
    return absoluteIndex - base;
  }

  getByRelativeIndex(
    relativeIndex: number,
    base = this.insertCount,
  ): DynamicTableEntry {
    return this.getByAbsoluteIndex(this.relativeToAbsolute(relativeIndex, base));
  }

  getByRelative(
    relativeIndex: number,
    base = this.insertCount,
  ): DynamicTableEntry {
    return this.getByRelativeIndex(relativeIndex, base);
  }

  getByPostBaseIndex(
    postBaseIndex: number,
    base: number,
  ): DynamicTableEntry {
    return this.getByAbsoluteIndex(
      this.postBaseToAbsolute(postBaseIndex, base),
    );
  }

  getByPostBase(postBaseIndex: number, base: number): DynamicTableEntry {
    return this.getByPostBaseIndex(postBaseIndex, base);
  }

  relativeIndexToAbsolute(
    relativeIndex: number,
    base = this.insertCount,
  ): number {
    return this.relativeToAbsolute(relativeIndex, base);
  }

  postBaseIndexToAbsolute(postBaseIndex: number, base: number): number {
    return this.postBaseToAbsolute(postBaseIndex, base);
  }

  absoluteIndexToRelative(
    absoluteIndex: number,
    base = this.insertCount,
  ): number {
    return this.absoluteToRelative(absoluteIndex, base);
  }

  absoluteIndexToPostBase(absoluteIndex: number, base: number): number {
    return this.absoluteToPostBase(absoluteIndex, base);
  }

  findExact(name: BytesLike, value: BytesLike): DynamicTableEntry | undefined {
    const nameBytes = toUint8Array(name);
    const valueBytes = toUint8Array(value);
    for (let index = this.tableEntries.length - 1; index >= 0; index -= 1) {
      const entry = this.tableEntries[index];
      if (
        bytesEqual(entry.nameBytes, nameBytes) &&
        bytesEqual(entry.valueBytes, valueBytes)
      ) {
        return entry;
      }
    }
    return undefined;
  }

  findName(name: BytesLike): DynamicTableEntry | undefined {
    const nameBytes = toUint8Array(name);
    for (let index = this.tableEntries.length - 1; index >= 0; index -= 1) {
      const entry = this.tableEntries[index];
      if (bytesEqual(entry.nameBytes, nameBytes)) {
        return entry;
      }
    }
    return undefined;
  }

  pinAbsolute(absoluteIndex: number): boolean {
    if (!this.hasAbsoluteIndex(absoluteIndex)) {
      return false;
    }
    this.getByAbsoluteIndex(absoluteIndex).referenceCount += 1;
    return true;
  }

  unpinAbsolute(absoluteIndex: number): boolean {
    if (!this.hasAbsoluteIndex(absoluteIndex)) {
      return false;
    }
    const entry = this.getByAbsoluteIndex(absoluteIndex);
    if (entry.referenceCount <= 0) {
      throw new QpackDynamicTableError(
        `dynamic table entry ${absoluteIndex} is not referenced`,
      );
    }
    entry.referenceCount -= 1;
    return true;
  }

  isEvictable(entry: DynamicTableEntry): boolean {
    return (
      entry.absoluteIndex < this.knownReceivedCount &&
      entry.referenceCount === 0
    );
  }

  clear(): void {
    this.evict(this.tableEntries.length);
  }

  evict(count: number): void {
    if (!Number.isInteger(count) || count < 0 || count > this.tableEntries.length) {
      throw new RangeError("evict count is out of range");
    }
    for (let index = 0; index < count; index += 1) {
      const entry = this.tableEntries[index];
      if (!this.isEvictable(entry)) {
        throw new QpackDynamicTableError(
          `cannot evict dynamic table entry ${entry.absoluteIndex}: ` +
            `knownReceivedCount=${this.knownReceivedCount}, ` +
            `referenceCount=${entry.referenceCount}`,
        );
      }
    }
    this.tableEntries.splice(0, count);
  }

  private evictToFit(requiredCapacity: number): void {
    let usedCapacity = this.usedCapacity;
    let evictionCount = 0;
    while (usedCapacity + requiredCapacity > this.capacity) {
      if (evictionCount >= this.tableEntries.length) {
        throw new QpackDynamicTableError(
          `entry size ${requiredCapacity} cannot fit in dynamic table ` +
            `capacity ${this.capacity}`,
        );
      }
      const oldest = this.tableEntries[evictionCount];
      if (!this.isEvictable(oldest)) {
        throw new QpackDynamicTableError(
          `not enough evictable capacity in dynamic table: ` +
            `entry ${oldest.absoluteIndex} has ` +
            `referenceCount=${oldest.referenceCount}, ` +
            `knownReceivedCount=${this.knownReceivedCount}`,
        );
      }
      usedCapacity -= oldest.size;
      evictionCount += 1;
    }
    if (evictionCount > 0) {
      this.tableEntries.splice(0, evictionCount);
    }
  }
}
