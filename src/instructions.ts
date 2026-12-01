import { ByteReader } from "./binary.ts";
import { fail } from "./errors.ts";
import type { FuncType, GlobalType, ValType } from "./model.ts";

const UNKNOWN = "@unknown" as const;
type StackType = ValType | typeof UNKNOWN;

const MAX_LOCALS = 100_000;
const MAX_CONTROL_DEPTH = 10_000;
const MAX_OPERAND_STACK = 100_000;
const MAX_BR_TABLE_TARGETS = 100_000;

export interface InstructionContext {
  readonly functionTypes: readonly FuncType[];
  readonly globals: readonly GlobalType[];
  readonly hasMemory: boolean;
  readonly hasTable: boolean;
}

type ControlKind = "func" | "block" | "loop" | "if";

interface ControlFrame {
  readonly kind: ControlKind;
  readonly resultTypes: readonly ValType[];
  readonly labelTypes: readonly ValType[];
  readonly height: number;
  unreachable: boolean;
  hasElse: boolean;
}

interface MemoryAccess {
  readonly type: ValType;
  readonly alignment: number;
  readonly store: boolean;
}

const MEMORY_ACCESS = new Map<number, MemoryAccess>([
  [0x28, { type: "i32", alignment: 2, store: false }],
  [0x29, { type: "i64", alignment: 3, store: false }],
  [0x2a, { type: "f32", alignment: 2, store: false }],
  [0x2b, { type: "f64", alignment: 3, store: false }],
  [0x2c, { type: "i32", alignment: 0, store: false }],
  [0x2d, { type: "i32", alignment: 0, store: false }],
  [0x2e, { type: "i32", alignment: 1, store: false }],
  [0x2f, { type: "i32", alignment: 1, store: false }],
  [0x30, { type: "i64", alignment: 0, store: false }],
  [0x31, { type: "i64", alignment: 0, store: false }],
  [0x32, { type: "i64", alignment: 1, store: false }],
  [0x33, { type: "i64", alignment: 1, store: false }],
  [0x34, { type: "i64", alignment: 2, store: false }],
  [0x35, { type: "i64", alignment: 2, store: false }],
  [0x36, { type: "i32", alignment: 2, store: true }],
  [0x37, { type: "i64", alignment: 3, store: true }],
  [0x38, { type: "f32", alignment: 2, store: true }],
  [0x39, { type: "f64", alignment: 3, store: true }],
  [0x3a, { type: "i32", alignment: 0, store: true }],
  [0x3b, { type: "i32", alignment: 1, store: true }],
  [0x3c, { type: "i64", alignment: 0, store: true }],
  [0x3d, { type: "i64", alignment: 1, store: true }],
  [0x3e, { type: "i64", alignment: 2, store: true }],
]);

const CONVERSIONS = new Map<number, readonly [ValType, ValType]>([
  [0xa7, ["i64", "i32"]],
  [0xa8, ["f32", "i32"]],
  [0xa9, ["f32", "i32"]],
  [0xaa, ["f64", "i32"]],
  [0xab, ["f64", "i32"]],
  [0xac, ["i32", "i64"]],
  [0xad, ["i32", "i64"]],
  [0xae, ["f32", "i64"]],
  [0xaf, ["f32", "i64"]],
  [0xb0, ["f64", "i64"]],
  [0xb1, ["f64", "i64"]],
  [0xb2, ["i32", "f32"]],
  [0xb3, ["i32", "f32"]],
  [0xb4, ["i64", "f32"]],
  [0xb5, ["i64", "f32"]],
  [0xb6, ["f64", "f32"]],
  [0xb7, ["i32", "f64"]],
  [0xb8, ["i32", "f64"]],
  [0xb9, ["i64", "f64"]],
  [0xba, ["i64", "f64"]],
  [0xbb, ["f32", "f64"]],
  [0xbc, ["f32", "i32"]],
  [0xbd, ["f64", "i64"]],
  [0xbe, ["i32", "f32"]],
  [0xbf, ["i64", "f64"]],
]);

function readBlockType(reader: ByteReader): readonly ValType[] {
  const offset = reader.position;
  const byte = reader.readU8("block type");
  switch (byte) {
    case 0x40:
      return [];
    case 0x7f:
      return ["i32"];
    case 0x7e:
      return ["i64"];
    case 0x7d:
      return ["f32"];
    case 0x7c:
      return ["f64"];
    default:
      fail("INVALID_BLOCK_TYPE", `unsupported block type 0x${byte.toString(16)}`, offset);
  }
}

function readLocalTypes(reader: ByteReader, params: readonly ValType[]): ValType[] {
  const locals: ValType[] = [...params];
  const groups = reader.readU32("local group count");
  if (groups > MAX_LOCALS) {
    fail("TOO_MANY_LOCALS", "local group count exceeds safety limit", reader.position);
  }

  for (let i = 0; i < groups; i += 1) {
    const count = reader.readU32("local count");
    const typeOffset = reader.position;
    const typeByte = reader.readU8("local type");
    let type: ValType;
    switch (typeByte) {
      case 0x7f:
        type = "i32";
        break;
      case 0x7e:
        type = "i64";
        break;
      case 0x7d:
        type = "f32";
        break;
      case 0x7c:
        type = "f64";
        break;
      default:
        fail("INVALID_VALUE_TYPE", `unsupported local type 0x${typeByte.toString(16)}`, typeOffset);
    }

    if (count > MAX_LOCALS - locals.length) {
      fail("TOO_MANY_LOCALS", "function declares too many locals", typeOffset);
    }
    for (let local = 0; local < count; local += 1) {
      locals.push(type);
    }
  }
  return locals;
}

function formatType(type: StackType): string {
  return type === UNKNOWN ? "unknown" : type;
}

function sameTypes(left: readonly ValType[], right: readonly ValType[]): boolean {
  if (left.length !== right.length) {
    return false;
  }
  for (let i = 0; i < left.length; i += 1) {
    if (left[i] !== right[i]) {
      return false;
    }
  }
  return true;
}

export function validateFunctionBody(
  reader: ByteReader,
  functionType: FuncType,
  context: InstructionContext,
): void {
  const locals = readLocalTypes(reader, functionType.params);
  const values: StackType[] = [];
  const controls: ControlFrame[] = [
    {
      kind: "func",
      resultTypes: functionType.results,
      labelTypes: functionType.results,
      height: 0,
      unreachable: false,
      hasElse: false,
    },
  ];
  let ended = false;

  const currentFrame = (): ControlFrame => {
    const frame = controls[controls.length - 1];
    if (frame === undefined) {
      fail("INVALID_CONTROL_FLOW", "instruction appears outside any control frame", reader.position);
    }
    return frame;
  };

  const pushVal = (type: StackType): void => {
    if (values.length >= MAX_OPERAND_STACK) {
      fail("OPERAND_STACK_LIMIT", "operand stack exceeds safety limit", reader.position);
    }
    values.push(type);
  };

  const pushVals = (types: readonly ValType[]): void => {
    for (const type of types) {
      pushVal(type);
    }
  };

  const popVal = (expected?: ValType): StackType => {
    const frame = currentFrame();
    if (values.length < frame.height) {
      fail("OPERAND_STACK_UNDERFLOW", "operand stack fell below control frame height", reader.position);
    }
    if (values.length === frame.height) {
      if (frame.unreachable) {
        return UNKNOWN;
      }
      fail("OPERAND_STACK_UNDERFLOW", "operand stack underflow", reader.position);
    }
    const actual = values.pop()!;
    if (expected !== undefined && actual !== UNKNOWN && actual !== expected) {
      fail(
        "OPERAND_TYPE_MISMATCH",
        `expected ${expected} on operand stack but found ${formatType(actual)}`,
        reader.position,
      );
    }
    return actual;
  };

  const popVals = (types: readonly ValType[]): void => {
    for (let i = types.length - 1; i >= 0; i -= 1) {
      popVal(types[i]);
    }
  };

  const markUnreachable = (): void => {
    const frame = currentFrame();
    values.length = frame.height;
    frame.unreachable = true;
  };

  const checkFrameResult = (frame: ControlFrame): void => {
    popVals(frame.resultTypes);
    if (values.length !== frame.height) {
      fail(
        "STACK_HEIGHT_MISMATCH",
        `control frame ended with ${values.length - frame.height} unexpected value(s)`,
        reader.position,
      );
    }
  };

  const pushControl = (
    kind: ControlKind,
    resultTypes: readonly ValType[],
    labelTypes: readonly ValType[],
  ): void => {
    if (controls.length >= MAX_CONTROL_DEPTH) {
      fail("CONTROL_DEPTH_LIMIT", "control nesting exceeds safety limit", reader.position);
    }
    controls.push({
      kind,
      resultTypes,
      labelTypes,
      height: values.length,
      unreachable: false,
      hasElse: false,
    });
  };

  const closeControl = (): void => {
    const frame = currentFrame();
    if (frame.kind === "if" && !frame.hasElse && frame.resultTypes.length > 0) {
      fail("IF_WITHOUT_ELSE", "if with a result type requires an else branch", reader.position);
    }
    checkFrameResult(frame);
    controls.pop();
    pushVals(frame.resultTypes);
  };

  const finishFunction = (): void => {
    const frame = currentFrame();
    if (frame.kind !== "func" || controls.length !== 1) {
      fail("INVALID_CONTROL_FLOW", "function ended with unclosed control frames", reader.position);
    }
    checkFrameResult(frame);
    controls.pop();
  };

  const labelAt = (depth: number): ControlFrame => {
    if (depth >= controls.length) {
      fail("BRANCH_DEPTH_OUT_OF_RANGE", `branch depth ${depth} exceeds control stack`, reader.position);
    }
    return controls[controls.length - 1 - depth]!;
  };

  const validateCall = (functionIndex: number): void => {
    const signature = context.functionTypes[functionIndex];
    if (signature === undefined) {
      fail("FUNCTION_INDEX_OUT_OF_RANGE", `function index ${functionIndex} is out of range`, reader.position);
    }
    popVals(signature.params);
    pushVals(signature.results);
  };

  const validateLocal = (index: number): ValType => {
    const type = locals[index];
    if (type === undefined) {
      fail("LOCAL_INDEX_OUT_OF_RANGE", `local index ${index} is out of range`, reader.position);
    }
    return type;
  };

  const validateGlobal = (index: number): GlobalType => {
    const type = context.globals[index];
    if (type === undefined) {
      fail("GLOBAL_INDEX_OUT_OF_RANGE", `global index ${index} is out of range`, reader.position);
    }
    return type;
  };

  const unary = (input: ValType, output: ValType): void => {
    popVal(input);
    pushVal(output);
  };

  const binary = (input: ValType, output: ValType): void => {
    popVal(input);
    popVal(input);
    pushVal(output);
  };

  const validateNumeric = (opcode: number): boolean => {
    if (opcode === 0x45) {
      unary("i32", "i32");
      return true;
    }
    if (opcode >= 0x46 && opcode <= 0x4f) {
      binary("i32", "i32");
      return true;
    }
    if (opcode === 0x50) {
      unary("i64", "i32");
      return true;
    }
    if (opcode >= 0x51 && opcode <= 0x5a) {
      binary("i64", "i32");
      return true;
    }
    if (opcode >= 0x5b && opcode <= 0x60) {
      binary("f32", "i32");
      return true;
    }
    if (opcode >= 0x61 && opcode <= 0x66) {
      binary("f64", "i32");
      return true;
    }
    if (opcode >= 0x67 && opcode <= 0x69) {
      unary("i32", "i32");
      return true;
    }
    if (opcode >= 0x6a && opcode <= 0x78) {
      binary("i32", "i32");
      return true;
    }
    if (opcode >= 0x79 && opcode <= 0x7b) {
      unary("i64", "i64");
      return true;
    }
    if (opcode >= 0x7c && opcode <= 0x8a) {
      binary("i64", "i64");
      return true;
    }
    if (opcode >= 0x8b && opcode <= 0x91) {
      unary("f32", "f32");
      return true;
    }
    if (opcode >= 0x92 && opcode <= 0x98) {
      binary("f32", "f32");
      return true;
    }
    if (opcode >= 0x99 && opcode <= 0x9f) {
      unary("f64", "f64");
      return true;
    }
    if (opcode >= 0xa0 && opcode <= 0xa6) {
      binary("f64", "f64");
      return true;
    }
    const conversion = CONVERSIONS.get(opcode);
    if (conversion !== undefined) {
      unary(conversion[0], conversion[1]);
      return true;
    }
    return false;
  };

  while (!ended) {
    if (!reader.hasRemaining()) {
      fail("MISSING_END", "function body is missing its terminating end opcode", reader.position);
    }
    const opcodeOffset = reader.position;
    const opcode = reader.readU8("opcode");

    switch (opcode) {
      case 0x00:
        markUnreachable();
        break;
      case 0x01:
        break;
      case 0x02: {
        const resultTypes = readBlockType(reader);
        pushControl("block", resultTypes, resultTypes);
        break;
      }
      case 0x03: {
        const resultTypes = readBlockType(reader);
        pushControl("loop", resultTypes, []);
        break;
      }
      case 0x04: {
        popVal("i32");
        const resultTypes = readBlockType(reader);
        pushControl("if", resultTypes, resultTypes);
        break;
      }
      case 0x05: {
        const frame = currentFrame();
        if (frame.kind !== "if" || frame.hasElse) {
          fail("UNEXPECTED_ELSE", "else does not match an open if frame", opcodeOffset);
        }
        checkFrameResult(frame);
        frame.unreachable = false;
        frame.hasElse = true;
        break;
      }
      case 0x0b:
        if (controls.length === 1) {
          finishFunction();
          ended = true;
        } else {
          closeControl();
        }
        break;
      case 0x0c: {
        const target = labelAt(reader.readU32("br depth"));
        popVals(target.labelTypes);
        markUnreachable();
        break;
      }
      case 0x0d: {
        const target = labelAt(reader.readU32("br_if depth"));
        popVal("i32");
        popVals(target.labelTypes);
        pushVals(target.labelTypes);
        break;
      }
      case 0x0e: {
        const count = reader.readU32("br_table target count");
        if (count > MAX_BR_TABLE_TARGETS) {
          fail("BR_TABLE_TOO_LARGE", "br_table target count exceeds safety limit", reader.position);
        }
        const targets: ControlFrame[] = [];
        for (let i = 0; i < count; i += 1) {
          targets.push(labelAt(reader.readU32("br_table target depth")));
        }
        const defaultTarget = labelAt(reader.readU32("br_table default depth"));
        for (const target of targets) {
          if (!sameTypes(target.labelTypes, defaultTarget.labelTypes)) {
            fail(
              "BR_TABLE_TYPE_MISMATCH",
              "br_table targets do not have identical label types",
              opcodeOffset,
            );
          }
        }
        popVal("i32");
        popVals(defaultTarget.labelTypes);
        markUnreachable();
        break;
      }
      case 0x0f: {
        const target = controls[0]!;
        popVals(target.labelTypes);
        markUnreachable();
        break;
      }
      case 0x10:
        validateCall(reader.readU32("call function index"));
        break;
      case 0x11: {
        const typeIndex = reader.readU32("call_indirect type index");
        const tableIndex = reader.readU32("call_indirect table index");
        if (tableIndex !== 0 || !context.hasTable) {
          fail("CALL_INDIRECT_TABLE_INVALID", `invalid call_indirect table ${tableIndex}`, opcodeOffset);
        }
        const signature = context.functionTypes[typeIndex];
        if (typeIndex >= context.functionTypes.length || signature === undefined) {
          fail(
            "CALL_INDIRECT_TYPE_OUT_OF_RANGE",
            `call_indirect type index ${typeIndex} is out of range`,
            opcodeOffset,
          );
        }
        popVal("i32");
        popVals(signature.params);
        pushVals(signature.results);
        break;
      }
      case 0x1a:
        popVal();
        break;
      case 0x1b: {
        popVal("i32");
        const right = popVal();
        const left = popVal();
        if (left !== UNKNOWN && right !== UNKNOWN && left !== right) {
          fail(
            "SELECT_TYPE_MISMATCH",
            `select operands have different types: ${left} and ${right}`,
            opcodeOffset,
          );
        }
        pushVal(left === UNKNOWN ? right : left);
        break;
      }
      case 0x20: {
        const type = validateLocal(reader.readU32("local.get index"));
        pushVal(type);
        break;
      }
      case 0x21: {
        const type = validateLocal(reader.readU32("local.set index"));
        popVal(type);
        break;
      }
      case 0x22: {
        const type = validateLocal(reader.readU32("local.tee index"));
        popVal(type);
        pushVal(type);
        break;
      }
      case 0x23: {
        const type = validateGlobal(reader.readU32("global.get index"));
        pushVal(type.valueType);
        break;
      }
      case 0x24: {
        const type = validateGlobal(reader.readU32("global.set index"));
        if (!type.mutable) {
          fail("IMMUTABLE_GLOBAL_WRITE", "global.set targets an immutable global", opcodeOffset);
        }
        popVal(type.valueType);
        break;
      }
      case 0x3f:
      case 0x40: {
        const memoryIndex = reader.readU32("memory instruction memory index");
        if (memoryIndex !== 0 || !context.hasMemory) {
          fail("MEMORY_INDEX_INVALID", `invalid memory index ${memoryIndex}`, opcodeOffset);
        }
        if (opcode === 0x3f) {
          pushVal("i32");
        } else {
          popVal("i32");
          pushVal("i32");
        }
        break;
      }
      case 0x41:
        reader.readS32("i32.const");
        pushVal("i32");
        break;
      case 0x42:
        reader.readS64("i64.const");
        pushVal("i64");
        break;
      case 0x43:
        reader.readBytes(4, "f32.const");
        pushVal("f32");
        break;
      case 0x44:
        reader.readBytes(8, "f64.const");
        pushVal("f64");
        break;
      default: {
        const access = MEMORY_ACCESS.get(opcode);
        if (access !== undefined) {
          if (!context.hasMemory) {
            fail("MEMORY_REQUIRED", "memory instruction requires a memory", opcodeOffset);
          }
          const alignment = reader.readU32("memory alignment");
          reader.readU32("memory offset");
          if (alignment > access.alignment) {
            fail(
              "MEMORY_ALIGNMENT_INVALID",
              `alignment ${alignment} exceeds natural alignment ${access.alignment}`,
              opcodeOffset,
            );
          }
          if (access.store) {
            popVal(access.type);
            popVal("i32");
          } else {
            popVal("i32");
            pushVal(access.type);
          }
          break;
        }
        if (validateNumeric(opcode)) {
          break;
        }
        fail("UNSUPPORTED_OPCODE", `unsupported WebAssembly 1.0 opcode 0x${opcode.toString(16)}`, opcodeOffset);
      }
    }
  }

  reader.finish("function body");
}
