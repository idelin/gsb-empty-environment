import assert from "node:assert/strict";
import test from "node:test";
import {
  decodeSignedLeb12832,
  decodeSignedLeb12864,
  decodeUnsignedLeb12832,
  decodeUnsignedLeb12864,
  validateWasmModule,
  WasmValidationError,
  type SandboxPolicy,
} from "../src/index.ts";
import {
  codeSection,
  dataSection,
  dataSegment,
  elementSection,
  elementSegment,
  exportFunction,
  exportSection,
  functionBody,
  functionSection,
  functionType,
  I32,
  I64,
  importFunction,
  importSection,
  memorySection,
  moduleBytes,
  s32,
  s64,
  tableSection,
  typeSection,
} from "../test-support/wasm-builder.ts";

const POLICY: SandboxPolicy = {
  maxMemoryPages: 8,
  maxTableEntries: 16,
  allowedHostFunctions: [
    {
      module: "env",
      name: "scale",
      params: ["i32"],
      results: ["i32"],
    },
  ],
};

function expectCode(action: () => unknown, code: string): void {
  assert.throws(action, (error: unknown) => {
    assert.ok(error instanceof WasmValidationError);
    assert.equal(error.code, code);
    return true;
  });
}

function compliantModule(): Uint8Array {
  const types = typeSection([
    functionType([I32], [I32]),
    functionType([], [I32]),
  ]);
  const imports = importSection([importFunction("env", "scale", 0)]);
  const functions = functionSection([1]);
  const memory = memorySection(1, 2);
  const exports = exportSection([exportFunction("run", 1)]);
  const code = codeSection([
    functionBody([], [
      0x41,
      0x00,
      0x41,
      0x07,
      0x36,
      0x02,
      0x00,
      0x41,
      0x01,
      0x04,
      0x7f,
      0x41,
      0x29,
      0x10,
      0x00,
      0x05,
      0x41,
      0x00,
      0x0b,
      0x41,
      0x02,
      0x6a,
    ]),
  ]);
  const data = dataSection([dataSegment(0, 0, [1, 2, 3])]);
  return moduleBytes([types, imports, functions, memory, exports, code, data]);
}

test("accepts a compliant module with a whitelisted host import", () => {
  const bytes = compliantModule();
  assert.equal(WebAssembly.validate(bytes), true);
  const report = validateWasmModule(bytes, POLICY);
  assert.equal(report.functionCount, 2);
  assert.equal(report.importedFunctionCount, 1);
  assert.equal(report.memory?.minPages, 1);
  assert.equal(report.memory?.maxPages, 2);
  assert.equal(report.dataSegmentCount, 1);
});

test("accepts valid branch and call_indirect control flow", () => {
  const branchModule = moduleBytes([
    typeSection([functionType([], [I32])]),
    functionSection([0]),
    codeSection([
      functionBody([], [0x02, 0x7f, 0x41, 0x07, 0x0c, 0x00, 0x0b]),
    ]),
  ]);
  assert.equal(WebAssembly.validate(branchModule), true);
  assert.equal(validateWasmModule(branchModule, POLICY).functionCount, 1);

  const indirectModule = moduleBytes([
    typeSection([functionType([], [])]),
    functionSection([0]),
    tableSection(1, 1),
    elementSection([elementSegment(0, 0, [0])]),
    codeSection([
      functionBody([], [0x41, 0x00, 0x11, 0x00, 0x00]),
    ]),
  ]);
  assert.equal(WebAssembly.validate(indirectModule), true);
  assert.equal(validateWasmModule(indirectModule, POLICY).elementSegmentCount, 1);
});

test("rejects out-of-order and duplicate non-custom sections", () => {
  const typed = typeSection([functionType([], [])]);
  const memory = memorySection(1, 1);
  const outOfOrder = moduleBytes([typed, memory, importSection([])]);
  expectCode(() => validateWasmModule(outOfOrder, POLICY), "SECTION_ORDER");

  const duplicate = moduleBytes([typed, typed]);
  expectCode(() => validateWasmModule(duplicate, POLICY), "DUPLICATE_SECTION");
});

test("rejects overlong LEB128 encodings", () => {
  const overlongSectionCount = Uint8Array.from([
    0x00,
    0x61,
    0x73,
    0x6d,
    0x01,
    0x00,
    0x00,
    0x00,
    0x01,
    0x02,
    0x80,
    0x00,
  ]);
  expectCode(
    () => validateWasmModule(overlongSectionCount, POLICY),
    "LEB_NON_CANONICAL",
  );

  assert.throws(
    () => decodeSignedLeb12832(Uint8Array.from([0xff, 0x7f])),
    (error: unknown) =>
      error instanceof WasmValidationError && error.code === "LEB_NON_CANONICAL",
  );
  expectCode(
    () => decodeUnsignedLeb12864(Uint8Array.from([0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02])),
    "LEB_OVERFLOW",
  );
  expectCode(
    () => decodeUnsignedLeb12832(Uint8Array.from([0x80])),
    "LEB_TRUNCATED",
  );
});

test("decodes signed 64-bit LEB128 boundaries", () => {
  const min = decodeSignedLeb12864(
    Uint8Array.from([0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x7f]),
  );
  assert.equal(min.value, -9223372036854775808n);
});

test("rejects active data segments that wrap or exceed initial memory", () => {
  const wrapping = moduleBytes([
    memorySection(1, 1),
    dataSection([dataSegment(0, 0xfffffff0 | 0, Array.from({ length: 32 }, () => 0xaa))]),
  ]);
  expectCode(
    () => validateWasmModule(wrapping, POLICY),
    "DATA_SEGMENT_OUT_OF_BOUNDS",
  );

  const outOfBounds = moduleBytes([
    memorySection(1, 1),
    dataSection([dataSegment(0, 65_534, [1, 2, 3])]),
  ]);
  expectCode(
    () => validateWasmModule(outOfBounds, POLICY),
    "DATA_SEGMENT_OUT_OF_BOUNDS",
  );
});

test("rejects br_table depths outside the control stack", () => {
  const badBrTable = moduleBytes([
    typeSection([functionType([], [])]),
    functionSection([0]),
    codeSection([
      functionBody([], [
        0x02,
        0x40,
        0x41,
        0x00,
        0x0e,
        0x01,
        0x00,
        0x02,
        0x0b,
      ]),
    ]),
  ]);
  expectCode(
    () => validateWasmModule(badBrTable, POLICY),
    "BRANCH_DEPTH_OUT_OF_RANGE",
  );
});

test("rejects operand stack type confusion", () => {
  const badTypes = moduleBytes([
    typeSection([functionType([], [I32])]),
    functionSection([0]),
    codeSection([
      functionBody([], [0x41, 0x01, 0x42, ...s64(2n), 0x6a]),
    ]),
  ]);
  expectCode(
    () => validateWasmModule(badTypes, POLICY),
    "OPERAND_TYPE_MISMATCH",
  );
});

test("rejects stack underflow and function result mismatches", () => {
  const underflow = moduleBytes([
    typeSection([functionType([], [])]),
    functionSection([0]),
    codeSection([functionBody([], [0x6a])]),
  ]);
  expectCode(
    () => validateWasmModule(underflow, POLICY),
    "OPERAND_STACK_UNDERFLOW",
  );

  const wrongResult = moduleBytes([
    typeSection([functionType([], [I64])]),
    functionSection([0]),
    codeSection([functionBody([], [0x41, 0x01])]),
  ]);
  expectCode(
    () => validateWasmModule(wrongResult, POLICY),
    "OPERAND_TYPE_MISMATCH",
  );
});

test("rejects br_table targets with inconsistent label types", () => {
  const mismatch = moduleBytes([
    typeSection([functionType([], [])]),
    functionSection([0]),
    codeSection([
      functionBody([], [
        0x02,
        0x7f,
        0x02,
        0x40,
        0x41,
        0x00,
        0x0e,
        0x01,
        0x00,
        0x01,
        0x0b,
        0x41,
        0x00,
        0x0b,
        0x1a,
      ]),
    ]),
  ]);
  expectCode(
    () => validateWasmModule(mismatch, POLICY),
    "BR_TABLE_TYPE_MISMATCH",
  );
});

test("rejects call_indirect type and table indices outside their tables", () => {
  const badTypeIndex = moduleBytes([
    typeSection([functionType([], [])]),
    functionSection([0]),
    tableSection(1, 1),
    codeSection([
      functionBody([], [0x41, 0x00, 0x11, 0x01, 0x00]),
    ]),
  ]);
  expectCode(
    () => validateWasmModule(badTypeIndex, POLICY),
    "CALL_INDIRECT_TYPE_OUT_OF_RANGE",
  );

  const badTableIndex = moduleBytes([
    typeSection([functionType([], [])]),
    functionSection([0]),
    tableSection(1, 1),
    codeSection([
      functionBody([], [0x41, 0x00, 0x11, 0x00, 0x01]),
    ]),
  ]);
  expectCode(
    () => validateWasmModule(badTableIndex, POLICY),
    "CALL_INDIRECT_TABLE_INVALID",
  );
});

test("rejects host imports with a mismatched signature", () => {
  const mismatch = moduleBytes([
    typeSection([functionType([I64], [I32])]),
    importSection([importFunction("env", "scale", 0)]),
  ]);
  expectCode(
    () => validateWasmModule(mismatch, POLICY),
    "IMPORT_SIGNATURE_MISMATCH",
  );
});

test("rejects unbounded or oversized memories", () => {
  const unbounded = moduleBytes([memorySection(1, undefined)]);
  expectCode(() => validateWasmModule(unbounded, POLICY), "MEMORY_UNBOUNDED");

  const oversized = moduleBytes([memorySection(1, 64)]);
  expectCode(
    () => validateWasmModule(oversized, POLICY),
    "MEMORY_MAX_EXCEEDS_SANDBOX",
  );
});

test("accepts a correctly encoded i32 data offset", () => {
  const valid = moduleBytes([
    memorySection(1, 1),
    dataSection([dataSegment(0, 65_533, [1, 2, 3])]),
  ]);
  const report = validateWasmModule(valid, POLICY);
  assert.equal(report.dataSegmentCount, 1);
  assert.deepEqual(s32(1), [1]);
});
