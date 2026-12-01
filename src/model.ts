export type ValType = "i32" | "i64" | "f32" | "f64";

export const WASM_PAGE_SIZE = 65536;

export interface FuncType {
  readonly params: readonly ValType[];
  readonly results: readonly ValType[];
}

export interface MemoryLimits {
  readonly min: number;
  readonly max?: number;
}

export interface TableType {
  readonly elementType: "funcref";
  readonly limits: MemoryLimits;
}

export interface GlobalType {
  readonly valueType: ValType;
  readonly mutable: boolean;
}

export interface HostFunctionPolicy {
  readonly module: string;
  readonly name: string;
  readonly params: readonly ValType[];
  readonly results: readonly ValType[];
}

export interface SandboxPolicy {
  readonly maxMemoryPages: number;
  readonly allowedHostFunctions?: readonly HostFunctionPolicy[];
  readonly maxTableEntries?: number;
}

export interface ValidatedMemory {
  readonly imported: boolean;
  readonly minPages: number;
  readonly maxPages: number;
  readonly initialBytes: number;
}

export interface ValidatedTable {
  readonly imported: boolean;
  readonly minEntries: number;
  readonly maxEntries: number | undefined;
}

export interface ValidationReport {
  readonly functionCount: number;
  readonly importedFunctionCount: number;
  readonly memory: ValidatedMemory | undefined;
  readonly table: ValidatedTable | undefined;
  readonly dataSegmentCount: number;
  readonly elementSegmentCount: number;
}
