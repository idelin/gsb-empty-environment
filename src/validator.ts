import { ByteReader } from "./binary.ts";
import { fail } from "./errors.ts";
import { validateFunctionBody } from "./instructions.ts";
import {
  WASM_PAGE_SIZE,
  type FuncType,
  type GlobalType,
  type HostFunctionPolicy,
  type MemoryLimits,
  type SandboxPolicy,
  type TableType,
  type ValidationReport,
  type ValType,
  type ValidatedMemory,
  type ValidatedTable,
} from "./model.ts";
import {
  parseWasm,
  type ConstExpr,
  type DataSegment,
  type ElementSegment,
  type ParsedModule,
} from "./parser.ts";

const DEFAULT_MAX_TABLE_ENTRIES = 10_000;
const MAX_MEMORY_PAGES = 65_536;

interface NormalizedPolicy {
  readonly maxMemoryPages: number;
  readonly allowedHostFunctions: readonly HostFunctionPolicy[];
  readonly maxTableEntries: number;
}

function normalizePolicy(policy: SandboxPolicy): NormalizedPolicy {
  if (policy === undefined || policy === null || typeof policy !== "object") {
    fail("INVALID_POLICY", "a sandbox policy is required");
  }
  if (
    !Number.isInteger(policy.maxMemoryPages) ||
    policy.maxMemoryPages < 0 ||
    policy.maxMemoryPages > MAX_MEMORY_PAGES
  ) {
    fail(
      "INVALID_POLICY",
      `maxMemoryPages must be an integer in [0, ${MAX_MEMORY_PAGES}]`,
    );
  }
  const maxTableEntries = policy.maxTableEntries ?? DEFAULT_MAX_TABLE_ENTRIES;
  if (!Number.isInteger(maxTableEntries) || maxTableEntries < 0) {
    fail("INVALID_POLICY", "maxTableEntries must be a non-negative integer");
  }
  return {
    maxMemoryPages: policy.maxMemoryPages,
    allowedHostFunctions: policy.allowedHostFunctions ?? [],
    maxTableEntries,
  };
}

function sameSignature(actual: FuncType, allowed: HostFunctionPolicy): boolean {
  if (actual.params.length !== allowed.params.length || actual.results.length !== allowed.results.length) {
    return false;
  }
  for (let i = 0; i < actual.params.length; i += 1) {
    if (actual.params[i] !== allowed.params[i]) {
      return false;
    }
  }
  for (let i = 0; i < actual.results.length; i += 1) {
    if (actual.results[i] !== allowed.results[i]) {
      return false;
    }
  }
  return true;
}

function validateHostImport(
  module: string,
  name: string,
  signature: FuncType,
  policy: NormalizedPolicy,
): void {
  const named = policy.allowedHostFunctions.filter(
    (candidate) => candidate.module === module && candidate.name === name,
  );
  if (named.length === 0) {
    fail("IMPORT_NOT_ALLOWED", `host function ${JSON.stringify(module)}.${JSON.stringify(name)} is not allowed`);
  }
  if (!named.some((candidate) => sameSignature(signature, candidate))) {
    fail(
      "IMPORT_SIGNATURE_MISMATCH",
      `host function ${JSON.stringify(module)}.${JSON.stringify(name)} does not match the allowed signature`,
    );
  }
}

function validateMemoryLimits(
  limits: MemoryLimits,
  policy: NormalizedPolicy,
  imported: boolean,
): ValidatedMemory {
  if (limits.min > policy.maxMemoryPages) {
    fail(
      "MEMORY_MIN_EXCEEDS_SANDBOX",
      `memory minimum ${limits.min} exceeds sandbox limit ${policy.maxMemoryPages} pages`,
    );
  }
  if (limits.max === undefined) {
    fail("MEMORY_UNBOUNDED", "memory must declare an explicit maximum for the sandbox");
  }
  if (limits.min > limits.max) {
    fail("MEMORY_LIMITS_INVALID", `memory minimum ${limits.min} exceeds maximum ${limits.max}`);
  }
  if (limits.max > policy.maxMemoryPages) {
    fail(
      "MEMORY_MAX_EXCEEDS_SANDBOX",
      `memory maximum ${limits.max} exceeds sandbox limit ${policy.maxMemoryPages} pages`,
    );
  }
  return {
    imported,
    minPages: limits.min,
    maxPages: limits.max,
    initialBytes: limits.min * WASM_PAGE_SIZE,
  };
}

function validateTableType(
  type: TableType,
  policy: NormalizedPolicy,
  imported: boolean,
): ValidatedTable {
  const { min, max } = type.limits;
  if (max !== undefined && min > max) {
    fail("TABLE_LIMITS_INVALID", `table minimum ${min} exceeds maximum ${max}`);
  }
  if (min > policy.maxTableEntries) {
    fail(
      "TABLE_MIN_EXCEEDS_SANDBOX",
      `table minimum ${min} exceeds sandbox limit ${policy.maxTableEntries}`,
    );
  }
  if (max !== undefined && max > policy.maxTableEntries) {
    fail(
      "TABLE_MAX_EXCEEDS_SANDBOX",
      `table maximum ${max} exceeds sandbox limit ${policy.maxTableEntries}`,
    );
  }
  return { imported, minEntries: min, maxEntries: max };
}

function exprType(expression: ConstExpr): ValType {
  switch (expression.kind) {
    case "i32":
      return "i32";
    case "i64":
      return "i64";
    case "f32":
      return "f32";
    case "f64":
      return "f64";
    case "global":
      return fail("INVALID_CONST_EXPR", "global reference cannot be used as a literal type");
  }
}

function validateConstExpr(
  expression: ConstExpr,
  expected: ValType,
  importedGlobals: readonly GlobalType[],
  code: string,
): void {
  if (expression.kind === "global") {
    const referenced = importedGlobals[expression.index];
    if (referenced === undefined) {
      fail(code, "constant expression references a global that is not an imported global");
    }
    if (referenced.mutable) {
      fail(code, "constant expression cannot reference a mutable global");
    }
    if (referenced.valueType !== expected) {
      fail(code, `constant expression yields ${referenced.valueType}, expected ${expected}`);
    }
    return;
  }
  const actual = exprType(expression);
  if (actual !== expected) {
    fail(code, `constant expression yields ${actual}, expected ${expected}`);
  }
}

function requireI32Constant(expression: ConstExpr, code: string): number {
  if (expression.kind !== "i32") {
    fail(code, "active segment offset must be an i32.const for static bounds checking");
  }
  return expression.value >>> 0;
}

function checkSegmentRange(
  offset: number,
  length: number,
  limit: number,
  code: string,
  what: string,
): void {
  if (length > 0 && offset > 0xffffffff - (length - 1)) {
    fail(code, `${what} offset plus length wraps the 32-bit address space`);
  }
  const end = offset + length;
  if (end > limit) {
    fail(code, `${what} range [${offset}, ${end}) exceeds its initial container size ${limit}`);
  }
}

function validateDataSegments(
  segments: readonly DataSegment[],
  memory: ValidatedMemory | undefined,
): void {
  for (const segment of segments) {
    if (memory === undefined) {
      fail("DATA_MEMORY_MISSING", "data segment requires a memory");
    }
    if (segment.memoryIndex !== 0) {
      fail("DATA_MEMORY_INDEX_INVALID", `invalid data memory index ${segment.memoryIndex}`);
    }
    const offset = requireI32Constant(segment.offset, "DATA_OFFSET_NOT_CONSTANT");
    checkSegmentRange(
      offset,
      segment.bytes.length,
      memory.initialBytes,
      "DATA_SEGMENT_OUT_OF_BOUNDS",
      "data segment",
    );
  }
}

function validateElementSegments(
  segments: readonly ElementSegment[],
  table: ValidatedTable | undefined,
  functionCount: number,
): void {
  for (const segment of segments) {
    if (table === undefined) {
      fail("ELEMENT_TABLE_MISSING", "element segment requires a table");
    }
    if (segment.tableIndex !== 0) {
      fail("ELEMENT_TABLE_INDEX_INVALID", `invalid element table index ${segment.tableIndex}`);
    }
    for (const functionIndex of segment.functionIndices) {
      if (functionIndex >= functionCount) {
        fail(
          "ELEMENT_FUNCTION_INDEX_OUT_OF_RANGE",
          `element function index ${functionIndex} is out of range`,
        );
      }
    }
    const offset = requireI32Constant(segment.offset, "ELEMENT_OFFSET_NOT_CONSTANT");
    checkSegmentRange(
      offset,
      segment.functionIndices.length,
      table.minEntries,
      "ELEMENT_SEGMENT_OUT_OF_BOUNDS",
      "element segment",
    );
  }
}

function validateFunctionIndices(module: ParsedModule): void {
  for (const typeIndex of module.functions) {
    if (typeIndex >= module.types.length) {
      fail("FUNCTION_TYPE_OUT_OF_RANGE", `function type index ${typeIndex} is out of range`);
    }
  }
}

export function validateParsedModule(
  module: ParsedModule,
  inputPolicy: SandboxPolicy,
): ValidationReport {
  const policy = normalizePolicy(inputPolicy);
  validateFunctionIndices(module);

  const functionTypes: FuncType[] = [];
  const importedGlobalTypes: GlobalType[] = [];
  const globals: GlobalType[] = [];
  const importedTables: ValidatedTable[] = [];
  const definedTables: ValidatedTable[] = [];
  const importedMemories: ValidatedMemory[] = [];
  const definedMemories: ValidatedMemory[] = [];
  let importedFunctionCount = 0;

  for (const entry of module.imports) {
    switch (entry.kind) {
      case "func": {
        const signature = module.types[entry.typeIndex];
        if (signature === undefined) {
          fail("IMPORT_TYPE_OUT_OF_RANGE", `import type index ${entry.typeIndex} is out of range`);
        }
        validateHostImport(entry.module, entry.name, signature, policy);
        functionTypes.push(signature);
        importedFunctionCount += 1;
        break;
      }
      case "table":
        importedTables.push(validateTableType(entry.type, policy, true));
        break;
      case "memory":
        importedMemories.push(validateMemoryLimits(entry.limits, policy, true));
        break;
      case "global":
        importedGlobalTypes.push(entry.type);
        globals.push(entry.type);
        break;
    }
  }

  for (const table of module.tables) {
    definedTables.push(validateTableType(table, policy, false));
  }
  for (const memory of module.memories) {
    definedMemories.push(validateMemoryLimits(memory, policy, false));
  }

  const allTables = [...importedTables, ...definedTables];
  const allMemories = [...importedMemories, ...definedMemories];
  if (allTables.length > 1) {
    fail("MULTIPLE_TABLES", "WebAssembly 1.0 modules may define or import at most one table");
  }
  if (allMemories.length > 1) {
    fail("MULTIPLE_MEMORIES", "WebAssembly 1.0 modules may define or import at most one memory");
  }

  for (const typeIndex of module.functions) {
    functionTypes.push(module.types[typeIndex]!);
  }

  for (const definition of module.globals) {
    validateConstExpr(
      definition.init,
      definition.type.valueType,
      importedGlobalTypes,
      "GLOBAL_INIT_TYPE_MISMATCH",
    );
    globals.push(definition.type);
  }

  const exportNames = new Set<string>();
  for (const entry of module.exports) {
    if (exportNames.has(entry.name)) {
      fail("DUPLICATE_EXPORT", `duplicate export name ${JSON.stringify(entry.name)}`);
    }
    exportNames.add(entry.name);
    const limit =
      entry.kind === "func"
        ? functionTypes.length
        : entry.kind === "table"
          ? allTables.length
          : entry.kind === "memory"
            ? allMemories.length
            : globals.length;
    if (entry.index >= limit) {
      fail("EXPORT_INDEX_OUT_OF_RANGE", `export ${entry.name} index ${entry.index} is out of range`);
    }
  }

  if (module.start !== undefined) {
    const startType = functionTypes[module.start];
    if (startType === undefined) {
      fail("START_FUNCTION_OUT_OF_RANGE", `start function index ${module.start} is out of range`);
    }
    if (startType.params.length !== 0 || startType.results.length !== 0) {
      fail("START_SIGNATURE_INVALID", "start function must have type [] -> []");
    }
  }

  const memory = allMemories[0];
  const table = allTables[0];
  validateElementSegments(module.elements, table, functionTypes.length);
  validateDataSegments(module.data, memory);

  if (module.dataCount !== undefined && module.dataCount !== module.data.length) {
    fail(
      "DATA_COUNT_MISMATCH",
      `data count section declares ${module.dataCount} segment(s), data section contains ${module.data.length}`,
    );
  }

  if (module.functions.length !== module.codeBodies.length) {
    fail(
      "FUNCTION_CODE_COUNT_MISMATCH",
      `function section declares ${module.functions.length} body/bodies, code section contains ${module.codeBodies.length}`,
    );
  }

  for (let index = 0; index < module.codeBodies.length; index += 1) {
    const functionType = functionTypes[importedFunctionCount + index];
    if (functionType === undefined) {
      fail("FUNCTION_TYPE_OUT_OF_RANGE", `missing type for function body ${index}`);
    }
    const body = new ByteReader(module.codeBodies[index]!);
    validateFunctionBody(body, functionType, {
      functionTypes,
      globals,
      hasMemory: memory !== undefined,
      hasTable: table !== undefined,
    });
  }

  return {
    functionCount: functionTypes.length,
    importedFunctionCount,
    memory,
    table,
    dataSegmentCount: module.data.length,
    elementSegmentCount: module.elements.length,
  };
}

export function validateWasmBytes(bytes: Uint8Array, policy: SandboxPolicy): ValidationReport {
  return validateParsedModule(parseWasm(bytes), policy);
}
