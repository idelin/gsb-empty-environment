import { type FetchPlan, type PlanNode, type QueryInput } from "./planner.ts";
import { Supergraph, type EntityRecord, type FieldResolver, type SubgraphData } from "./supergraph.ts";
export interface FetchTrace {
    fetchId: number;
    subgraph: string;
    path: string[];
    typeName: string;
    entity: boolean;
    representationCount: number;
    uniqueRepresentationCount: number;
    representations: EntityRecord[];
}
export interface ExecutionOptions {
    variables?: Record<string, unknown>;
    operationName?: string;
    onFetch?: (trace: FetchTrace) => void | Promise<void>;
    query?: QueryInput;
}
export declare class InMemoryExecutor {
    readonly supergraph: Supergraph;
    readonly data: Record<string, SubgraphData>;
    constructor(supergraph: Supergraph, data?: Record<string, SubgraphData>);
    executeQuery(input: QueryInput, options?: ExecutionOptions): Promise<unknown>;
    execute(plan: PlanNode, options?: ExecutionOptions): Promise<unknown>;
    executePlan(plan: PlanNode, options?: ExecutionOptions): Promise<unknown>;
    private executeNode;
    private executeRootFetch;
    private executeEntityFetch;
    private lookupEntity;
    private resolveObject;
    private resolveRawField;
    private getData;
}
export declare function executeQuery(supergraph: Supergraph, data: Record<string, SubgraphData>, query: QueryInput, options?: ExecutionOptions): Promise<unknown>;
export declare function executePlan(supergraph: Supergraph, data: Record<string, SubgraphData>, plan: PlanNode, options?: ExecutionOptions): Promise<unknown>;
export declare function countFetches(plan: PlanNode): number;
export declare function planFetches(plan: PlanNode): FetchPlan[];
export declare function defaultFieldResolver(resolver: FieldResolver): (parent: Record<string, unknown>, context: Parameters<FieldResolver>[1]) => Promise<unknown>;
export declare const execute: typeof executeQuery;
//# sourceMappingURL=executor.d.ts.map