import { normalizeQuery, parseQuery, } from "./ast.js";
import { QueryPlanner } from "./planner.js";
export * from "./ast.js";
export * from "./errors.js";
export * from "./supergraph.js";
export * from "./planner.js";
export * from "./executor.js";
/**
 * Parses and validates a query. When a supergraph is supplied, reachability,
 * entity keys, and @requires cycles are validated by planning the operation.
 */
export function validateQuery(query, supergraph, operationName) {
    const normalized = typeof query === "string"
        ? normalizeQuery(parseQuery(query), operationName)
        : query.kind === "Document"
            ? normalizeQuery(query, operationName)
            : query;
    if (supergraph) {
        new QueryPlanner(supergraph).plan(normalized, { operationName });
    }
    return normalized;
}
//# sourceMappingURL=index.js.map