import { type FieldNode, type NormalizedQuery, type QueryDocument } from "./ast.ts";
import { Supergraph, type KeyDefinition } from "./supergraph.ts";
export interface FetchPlan {
    kind: "Fetch";
    id: number;
    subgraph: string;
    serviceName: string;
    path: string[];
    entity: boolean;
    typeName: string;
    selections: FieldNode[];
    representation: FieldNode[];
    keyFields: string[][];
    query: string;
    internalFieldPaths: string[][];
    clientSelections?: FieldNode[];
}
export interface SequencePlan {
    kind: "Sequence";
    nodes: PlanNode[];
    clientSelections?: FieldNode[];
}
export interface ParallelPlan {
    kind: "Parallel";
    nodes: PlanNode[];
    clientSelections?: FieldNode[];
}
export interface FlattenPlan {
    kind: "Flatten";
    path: string[];
    node: PlanNode;
    clientSelections?: FieldNode[];
}
export type PlanNode = FetchPlan | SequencePlan | ParallelPlan | FlattenPlan;
export interface PlanOptions {
    operationName?: string;
    variables?: Record<string, unknown>;
}
export type QueryInput = string | QueryDocument | NormalizedQuery;
export declare class QueryPlanner {
    readonly supergraph: Supergraph;
    private units;
    private unitMap;
    private nextUnitId;
    constructor(supergraph: Supergraph);
    plan(input: QueryInput, options?: PlanOptions): PlanNode;
    private chooseRootService;
    private planSelectionsAtScope;
    private chooseRemoteService;
    private nestedResolutionScore;
    private assertFieldSelection;
    private createScope;
    private createChildScope;
    private getRootUnit;
    private getEntityUnit;
    private registerFieldRequirements;
    private ensureRepresentationSelection;
    private selectionCoveredByEntityKey;
    private processRequirementsForSelection;
    private assertNoRequiresCycles;
    private assertNoUnitCycles;
    private scheduleUnits;
    private toPlanNode;
}
export declare function planQuery(supergraph: Supergraph, query: QueryInput, options?: PlanOptions): PlanNode;
export declare function walkPlan(node: PlanNode, visitor: (node: PlanNode) => void): void;
export declare function collectFetches(node: PlanNode): FetchPlan[];
export declare function planToJSON(node: PlanNode): Record<string, unknown>;
export declare function assertNoDuplicateFetches(plan: PlanNode): void;
export declare function fetchOutputPaths(fetch: FetchPlan): string[][];
export declare function hasField(fetch: FetchPlan, path: string[]): boolean;
export declare function canonicalSelection(field: FieldNode): string;
export declare function entityKeyFor(supergraph: Supergraph, service: string, typeName: string): KeyDefinition | undefined;
//# sourceMappingURL=planner.d.ts.map