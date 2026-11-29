import {
  normalizeQuery,
  parseQuery,
  type NormalizedQuery,
  type QueryDocument,
} from "./ast.ts";
import { QueryPlanner, type PlanOptions, type QueryInput } from "./planner.ts";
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
export function validateQuery(
  query: QueryInput,
  supergraph?: Supergraph,
  operationName?: string,
): NormalizedQuery {
  const normalized =
    typeof query === "string"
      ? normalizeQuery(parseQuery(query), operationName)
      : (query as QueryDocument).kind === "Document"
        ? normalizeQuery(query as QueryDocument, operationName)
        : (query as NormalizedQuery);

  if (supergraph) {
    new QueryPlanner(supergraph).plan(normalized, { operationName } satisfies PlanOptions);
  }
  return normalized;
}
