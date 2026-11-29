import { type NormalizedQuery } from "./ast.ts";
import { type QueryInput } from "./planner.ts";
import type { Supergraph } from "./supergraph.ts";
export * from "./ast.ts";
export * from "./errors.ts";
export * from "./supergraph.ts";
export * from "./planner.ts";
export * from "./executor.ts";
/**
 * Parses and validates a query. When a supergraph is supplied, reachability,
 * entity keys, and @requires cycles are validated by planning the operation.
 */
export declare function validateQuery(query: QueryInput, supergraph?: Supergraph, operationName?: string): NormalizedQuery;
//# sourceMappingURL=index.d.ts.map