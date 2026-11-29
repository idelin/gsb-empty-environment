export type FederationErrorCode =
  | "INVALID_SUPERGRAPH"
  | "INVALID_QUERY"
  | "UNREACHABLE_FIELD"
  | "REQUIRES_CYCLE"
  | "EXECUTION_ERROR";

export class FederationError extends Error {
  readonly code: FederationErrorCode;

  constructor(code: FederationErrorCode, message: string) {
    super(message);
    this.name = "FederationError";
    this.code = code;
  }
}

export class SupergraphValidationError extends FederationError {
  constructor(message: string) {
    super("INVALID_SUPERGRAPH", message);
    this.name = "SupergraphValidationError";
  }
}

export class QueryValidationError extends FederationError {
  constructor(message: string) {
    super("INVALID_QUERY", message);
    this.name = "QueryValidationError";
  }
}

export class PlanningError extends FederationError {
  constructor(code: "UNREACHABLE_FIELD" | "REQUIRES_CYCLE", message: string) {
    super(code, message);
    this.name = "PlanningError";
  }
}

export class ExecutionError extends FederationError {
  constructor(message: string) {
    super("EXECUTION_ERROR", message);
    this.name = "ExecutionError";
  }
}
