export type FederationErrorCode = "INVALID_SUPERGRAPH" | "INVALID_QUERY" | "UNREACHABLE_FIELD" | "REQUIRES_CYCLE" | "EXECUTION_ERROR";
export declare class FederationError extends Error {
    readonly code: FederationErrorCode;
    constructor(code: FederationErrorCode, message: string);
}
export declare class SupergraphValidationError extends FederationError {
    constructor(message: string);
}
export declare class QueryValidationError extends FederationError {
    constructor(message: string);
}
export declare class PlanningError extends FederationError {
    constructor(code: "UNREACHABLE_FIELD" | "REQUIRES_CYCLE", message: string);
}
export declare class ExecutionError extends FederationError {
    constructor(message: string);
}
//# sourceMappingURL=errors.d.ts.map