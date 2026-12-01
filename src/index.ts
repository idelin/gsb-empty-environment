export { WasmValidationError } from "./errors.ts";
export {
  decodeSignedLeb12832,
  decodeSignedLeb12864,
  decodeUnsignedLeb12832,
  decodeUnsignedLeb12864,
  encodeSignedLeb12832,
  encodeSignedLeb12864,
  encodeUnsignedLeb12832,
  encodeUnsignedLeb12864,
  type LebDecodeResult,
} from "./leb128.ts";
export { ByteReader } from "./binary.ts";
export { parseWasm, type ParsedModule } from "./parser.ts";
export {
  isWasmModuleSafe,
  validateWasmModule,
  WasmAdmissionEngine,
} from "./engine.ts";
export type {
  FuncType,
  GlobalType,
  HostFunctionPolicy,
  MemoryLimits,
  SandboxPolicy,
  TableType,
  ValidationReport,
  ValidatedMemory,
  ValidatedTable,
  ValType,
} from "./model.ts";
