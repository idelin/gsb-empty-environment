import { ByteReader } from "./binary.ts";
import { fail } from "./errors.ts";
import type {
  FuncType,
  GlobalType,
  MemoryLimits,
  TableType,
  ValType,
} from "./model.ts";

const MAX_VECTOR_LENGTH = 1_000_000;

export type ConstExpr =
  | { readonly kind: "i32"; readonly value: number }
  | { readonly kind: "i64"; readonly value: bigint }
  | { readonly kind: "f32" }
  | { readonly kind: "f64" }
  | { readonly kind: "global"; readonly index: number };

export interface GlobalDefinition {
  readonly type: GlobalType;
  readonly init: ConstExpr;
}

export type ImportEntry =
  | {
      readonly kind: "func";
      readonly module: string;
      readonly name: string;
      readonly typeIndex: number;
    }
  | {
      readonly kind: "table";
      readonly module: string;
      readonly name: string;
      readonly type: TableType;
    }
  | {
      readonly kind: "memory";
      readonly module: string;
      readonly name: string;
      readonly limits: MemoryLimits;
    }
  | {
      readonly kind: "global";
      readonly module: string;
      readonly name: string;
      readonly type: GlobalType;
    };

export type ExportKind = "func" | "table" | "memory" | "global";

export interface ExportEntry {
  readonly name: string;
  readonly kind: ExportKind;
  readonly index: number;
}

export interface ElementSegment {
  readonly tableIndex: number;
  readonly offset: ConstExpr;
  readonly functionIndices: readonly number[];
}

export interface DataSegment {
  readonly memoryIndex: number;
  readonly offset: ConstExpr;
  readonly bytes: Uint8Array;
}

export interface ParsedModule {
  readonly types: readonly FuncType[];
  readonly imports: readonly ImportEntry[];
  readonly functions: readonly number[];
  readonly tables: readonly TableType[];
  readonly memories: readonly MemoryLimits[];
  readonly globals: readonly GlobalDefinition[];
  readonly exports: readonly ExportEntry[];
  readonly start: number | undefined;
  readonly elements: readonly ElementSegment[];
  readonly codeBodies: readonly Uint8Array[];
  readonly data: readonly DataSegment[];
  readonly dataCount: number | undefined;
  readonly sectionIds: readonly number[];
}

function readVector<T>(
  reader: ByteReader,
  readElement: (entry: ByteReader) => T,
  what: string,
): T[] {
  const count = reader.readU32(`${what} count`);
  if (count > MAX_VECTOR_LENGTH) {
    fail("VECTOR_TOO_LARGE", `${what} vector exceeds safety limit`, reader.position);
  }
  const values: T[] = [];
  for (let i = 0; i < count; i += 1) {
    values.push(readElement(reader));
  }
  return values;
}

function readByteVector(reader: ByteReader, what: string): Uint8Array {
  const length = reader.readU32(`${what} length`);
  return reader.readBytes(length, what);
}

function readValType(reader: ByteReader): ValType {
  const byte = reader.readU8("value type");
  switch (byte) {
    case 0x7f:
      return "i32";
    case 0x7e:
      return "i64";
    case 0x7d:
      return "f32";
    case 0x7c:
      return "f64";
    default:
      fail("INVALID_VALUE_TYPE", `unsupported value type 0x${byte.toString(16)}`, reader.position - 1);
  }
}

function readLimits(reader: ByteReader, what: string): MemoryLimits {
  const flags = reader.readU32(`${what} limits flags`);
  if (flags === 0) {
    return { min: reader.readU32(`${what} minimum`) };
  }
  if (flags === 1) {
    return {
      min: reader.readU32(`${what} minimum`),
      max: reader.readU32(`${what} maximum`),
    };
  }
  fail("INVALID_LIMITS_FLAGS", `${what} limits use unsupported flags ${flags}`, reader.position);
}

function readTableType(reader: ByteReader): TableType {
  const elementType = reader.readU8("table element type");
  if (elementType !== 0x70) {
    fail(
      "INVALID_TABLE_ELEMENT_TYPE",
      `unsupported table element type 0x${elementType.toString(16)}`,
      reader.position - 1,
    );
  }
  return { elementType: "funcref", limits: readLimits(reader, "table") };
}

function readGlobalType(reader: ByteReader): GlobalType {
  const valueType = readValType(reader);
  const mutability = reader.readU8("global mutability");
  if (mutability !== 0 && mutability !== 1) {
    fail("INVALID_GLOBAL_MUTABILITY", `invalid global mutability ${mutability}`, reader.position - 1);
  }
  return { valueType, mutable: mutability === 1 };
}

function readConstExpr(reader: ByteReader): ConstExpr {
  const opcodeOffset = reader.position;
  const opcode = reader.readU8("constant expression opcode");
  let expression: ConstExpr;

  switch (opcode) {
    case 0x41:
      expression = { kind: "i32", value: reader.readS32("i32.const") };
      break;
    case 0x42:
      expression = { kind: "i64", value: reader.readS64("i64.const") };
      break;
    case 0x43:
      reader.readBytes(4, "f32.const");
      expression = { kind: "f32" };
      break;
    case 0x44:
      reader.readBytes(8, "f64.const");
      expression = { kind: "f64" };
      break;
    case 0x23:
      expression = { kind: "global", index: reader.readU32("global.get index") };
      break;
    default:
      fail(
        "INVALID_CONST_EXPR",
        `opcode 0x${opcode.toString(16)} is not allowed in a constant expression`,
        opcodeOffset,
      );
  }

  const end = reader.readU8("constant expression terminator");
  if (end !== 0x0b) {
    fail("INVALID_CONST_EXPR", "constant expression must end with end", reader.position - 1);
  }
  return expression;
}

function parseTypeSection(reader: ByteReader): readonly FuncType[] {
  return readVector(
    reader,
    (entry) => {
      const formOffset = entry.position;
      const form = entry.readU8("function type form");
      if (form !== 0x60) {
        fail("INVALID_FUNCTION_TYPE", `unsupported function type form 0x${form.toString(16)}`, formOffset);
      }
      const params = readVector(entry, readValType, "function parameter");
      const results = readVector(entry, readValType, "function result");
      if (results.length > 1) {
        fail("MULTI_VALUE_UNSUPPORTED", "WebAssembly 1.0 allows at most one result type", entry.position);
      }
      return { params, results };
    },
    "type",
  );
}

function parseImportSection(reader: ByteReader): readonly ImportEntry[] {
  return readVector(
    reader,
    (entry) => {
      const module = entry.readName("import module");
      const name = entry.readName("import name");
      const kindOffset = entry.position;
      const kind = entry.readU8("import kind");
      switch (kind) {
        case 0x00:
          return { kind: "func" as const, module, name, typeIndex: entry.readU32("import type index") };
        case 0x01:
          return { kind: "table" as const, module, name, type: readTableType(entry) };
        case 0x02:
          return { kind: "memory" as const, module, name, limits: readLimits(entry, "imported memory") };
        case 0x03:
          return { kind: "global" as const, module, name, type: readGlobalType(entry) };
        default:
          fail("INVALID_IMPORT_KIND", `invalid import kind ${kind}`, kindOffset);
      }
    },
    "import",
  );
}

function parseFunctionSection(reader: ByteReader): readonly number[] {
  return readVector(reader, (entry) => entry.readU32("function type index"), "function");
}

function parseTableSection(reader: ByteReader): readonly TableType[] {
  return readVector(reader, readTableType, "table");
}

function parseMemorySection(reader: ByteReader): readonly MemoryLimits[] {
  return readVector(reader, (entry) => readLimits(entry, "memory"), "memory");
}

function parseGlobalSection(reader: ByteReader): readonly GlobalDefinition[] {
  return readVector(
    reader,
    (entry) => ({
      type: readGlobalType(entry),
      init: readConstExpr(entry),
    }),
    "global",
  );
}

function parseExportSection(reader: ByteReader): readonly ExportEntry[] {
  return readVector(
    reader,
    (entry) => {
      const name = entry.readName("export name");
      const kindOffset = entry.position;
      const kindByte = entry.readU8("export kind");
      let kind: ExportKind;
      switch (kindByte) {
        case 0:
          kind = "func";
          break;
        case 1:
          kind = "table";
          break;
        case 2:
          kind = "memory";
          break;
        case 3:
          kind = "global";
          break;
        default:
          fail("INVALID_EXPORT_KIND", `invalid export kind ${kindByte}`, kindOffset);
      }
      return { name, kind, index: entry.readU32("export index") };
    },
    "export",
  );
}

function parseElementSection(reader: ByteReader): readonly ElementSegment[] {
  return readVector(
    reader,
    (entry) => ({
      tableIndex: entry.readU32("element table index"),
      offset: readConstExpr(entry),
      functionIndices: readVector(
        entry,
        (indexReader) => indexReader.readU32("element function index"),
        "element function",
      ),
    }),
    "element",
  );
}

function parseCodeSection(reader: ByteReader): readonly Uint8Array[] {
  return readVector(
    reader,
    (entry) => {
      const bodySize = entry.readU32("function body size");
      if (bodySize === 0) {
        fail("EMPTY_FUNCTION_BODY", "function body cannot be empty", entry.position);
      }
      return entry.readBytes(bodySize, "function body");
    },
    "code body",
  );
}

function parseDataSection(reader: ByteReader): readonly DataSegment[] {
  return readVector(
    reader,
    (entry) => ({
      memoryIndex: entry.readU32("data memory index"),
      offset: readConstExpr(entry),
      bytes: readByteVector(entry, "data bytes"),
    }),
    "data",
  );
}

function sectionRank(id: number): number {
  switch (id) {
    case 1:
      return 1;
    case 2:
      return 2;
    case 3:
      return 3;
    case 4:
      return 4;
    case 5:
      return 5;
    case 6:
      return 6;
    case 7:
      return 7;
    case 8:
      return 8;
    case 9:
      return 9;
    case 12:
      return 10;
    case 10:
      return 11;
    case 11:
      return 12;
    default:
      return -1;
  }
}

export function parseWasm(bytes: Uint8Array): ParsedModule {
  if (bytes.length < 8) {
    fail("TRUNCATED_HEADER", "WebAssembly module is shorter than its 8-byte header", bytes.length);
  }
  if (bytes[0] !== 0x00 || bytes[1] !== 0x61 || bytes[2] !== 0x73 || bytes[3] !== 0x6d) {
    fail("BAD_MAGIC", "invalid WebAssembly magic; expected \\0asm", 0);
  }
  if (bytes[4] !== 0x01 || bytes[5] !== 0x00 || bytes[6] !== 0x00 || bytes[7] !== 0x00) {
    fail("BAD_VERSION", "unsupported WebAssembly version; expected 1", 4);
  }

  const reader = new ByteReader(bytes, 8);
  const types: FuncType[] = [];
  const imports: ImportEntry[] = [];
  const functions: number[] = [];
  const tables: TableType[] = [];
  const memories: MemoryLimits[] = [];
  const globals: GlobalDefinition[] = [];
  const exports: ExportEntry[] = [];
  const elements: ElementSegment[] = [];
  const codeBodies: Uint8Array[] = [];
  const data: DataSegment[] = [];
  const sectionIds: number[] = [];
  const seen = new Set<number>();
  let start: number | undefined;
  let dataCount: number | undefined;
  let lastRank = 0;

  while (reader.hasRemaining()) {
    const sectionOffset = reader.position;
    const id = reader.readU8("section id");
    if (id < 0 || id > 12) {
      fail("INVALID_SECTION_ID", `invalid section id ${id}`, sectionOffset);
    }
    const size = reader.readU32("section size");
    const section = reader.readSubReader(size, `section ${id}`);
    sectionIds.push(id);

    if (id === 0) {
      section.readName("custom section name");
      section.skipRemaining();
      continue;
    }

    if (seen.has(id)) {
      fail("DUPLICATE_SECTION", `duplicate non-custom section id ${id}`, sectionOffset);
    }
    seen.add(id);
    const rank = sectionRank(id);
    if (rank <= lastRank) {
      fail("SECTION_ORDER", `section id ${id} is out of canonical order`, sectionOffset);
    }
    lastRank = rank;

    switch (id) {
      case 1:
        types.push(...parseTypeSection(section));
        break;
      case 2:
        imports.push(...parseImportSection(section));
        break;
      case 3:
        functions.push(...parseFunctionSection(section));
        break;
      case 4:
        tables.push(...parseTableSection(section));
        break;
      case 5:
        memories.push(...parseMemorySection(section));
        break;
      case 6:
        globals.push(...parseGlobalSection(section));
        break;
      case 7:
        exports.push(...parseExportSection(section));
        break;
      case 8:
        start = section.readU32("start function index");
        break;
      case 9:
        elements.push(...parseElementSection(section));
        break;
      case 10:
        codeBodies.push(...parseCodeSection(section));
        break;
      case 11:
        data.push(...parseDataSection(section));
        break;
      case 12:
        dataCount = section.readU32("data segment count");
        break;
      default:
        fail("INVALID_SECTION_ID", `invalid section id ${id}`, sectionOffset);
    }

    section.finish(`section ${id}`);
  }

  return {
    types,
    imports,
    functions,
    tables,
    memories,
    globals,
    exports,
    start,
    elements,
    codeBodies,
    data,
    dataCount,
    sectionIds,
  };
}
