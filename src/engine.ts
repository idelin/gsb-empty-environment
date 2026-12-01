import { WasmValidationError } from "./errors.ts";
import type { SandboxPolicy, ValidationReport } from "./model.ts";
import { validateParsedModule } from "./validator.ts";
import { parseWasm } from "./parser.ts";

export class WasmAdmissionEngine {
  readonly policy: SandboxPolicy;

  constructor(policy: SandboxPolicy) {
    this.policy = policy;
  }

  validate(bytes: Uint8Array): ValidationReport {
    return validateParsedModule(parseWasm(bytes), this.policy);
  }
}

export function validateWasmModule(bytes: Uint8Array, policy: SandboxPolicy): ValidationReport {
  return new WasmAdmissionEngine(policy).validate(bytes);
}

export function isWasmModuleSafe(bytes: Uint8Array, policy: SandboxPolicy): boolean {
  try {
    validateWasmModule(bytes, policy);
    return true;
  } catch (error) {
    if (error instanceof WasmValidationError) {
      return false;
    }
    throw error;
  }
}
