export class FederationError extends Error {
    code;
    constructor(code, message) {
        super(message);
        this.name = "FederationError";
        this.code = code;
    }
}
export class SupergraphValidationError extends FederationError {
    constructor(message) {
        super("INVALID_SUPERGRAPH", message);
        this.name = "SupergraphValidationError";
    }
}
export class QueryValidationError extends FederationError {
    constructor(message) {
        super("INVALID_QUERY", message);
        this.name = "QueryValidationError";
    }
}
export class PlanningError extends FederationError {
    constructor(code, message) {
        super(code, message);
        this.name = "PlanningError";
    }
}
export class ExecutionError extends FederationError {
    constructor(message) {
        super("EXECUTION_ERROR", message);
        this.name = "ExecutionError";
    }
}
//# sourceMappingURL=errors.js.map