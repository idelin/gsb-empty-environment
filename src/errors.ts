export class WasmValidationError extends Error {
  readonly code: string;
  readonly offset: number | undefined;

  constructor(code: string, message: string, offset?: number) {
    super(message);
    this.name = "WasmValidationError";
    this.code = code;
    this.offset = offset;
  }
}

export function fail(code: string, message: string, offset?: number): never {
  throw new WasmValidationError(code, message, offset);
}
