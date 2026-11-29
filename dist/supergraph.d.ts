import { type FieldNode, type SelectionNode } from "./ast.ts";
export interface KeyDefinitionInput {
    fields: string;
    resolvable?: boolean;
}
export type KeyDeclaration = string | KeyDefinitionInput | Array<string | KeyDefinitionInput>;
export interface FieldDefinitionInput {
    type: string;
    external?: boolean;
    requires?: string;
    provides?: string;
    shareable?: boolean;
    resolver?: FieldResolver;
}
export type FieldInput = string | FieldDefinitionInput;
export interface TypeDefinitionInput {
    key?: KeyDeclaration;
    keys?: KeyDeclaration;
    fields: Record<string, FieldInput>;
}
export interface SubgraphDefinitionInput {
    name: string;
    types: Record<string, TypeDefinitionInput>;
    data?: SubgraphData;
}
export type SubgraphInputMap = Record<string, Omit<SubgraphDefinitionInput, "name">>;
export interface SupergraphInput {
    subgraphs: SubgraphDefinitionInput[] | SubgraphInputMap;
    data?: Record<string, SubgraphData>;
}
export interface KeyDefinition {
    fields: string;
    resolvable: boolean;
    selections: FieldNode[];
    paths: string[][];
}
export type FieldResolver = (parent: Record<string, unknown>, context: {
    subgraph: string;
    field: string;
    typeName: string;
    representation?: Record<string, unknown>;
    variables: Record<string, unknown>;
}) => unknown;
export interface FieldDefinition {
    name: string;
    type: string;
    external: boolean;
    requires?: string;
    provides?: string;
    shareable: boolean;
    requiresSelections: FieldNode[];
    providesSelections: FieldNode[];
    resolver?: FieldResolver;
}
export interface TypeDefinition {
    name: string;
    keys: KeyDefinition[];
    fields: Record<string, FieldDefinition>;
}
export interface Subgraph {
    name: string;
    types: Record<string, TypeDefinition>;
    data?: SubgraphData;
}
export type EntityRecord = Record<string, unknown>;
export type EntityTable = EntityRecord[] | ((representation: EntityRecord) => EntityRecord | null | Promise<EntityRecord | null>);
export interface SubgraphData {
    Query?: Record<string, unknown> | ((context: {
        variables: Record<string, unknown>;
    }) => Record<string, unknown>);
    [typeName: string]: unknown;
}
export declare class Supergraph {
    readonly subgraphs: Map<string, Subgraph>;
    readonly data: Record<string, SubgraphData>;
    private readonly typeNames;
    constructor(input: SupergraphInput);
    get subgraphNames(): string[];
    getTypeNames(): string[];
    getSubgraph(name: string): Subgraph | undefined;
    requireSubgraph(name: string): Subgraph;
    getTypeDefinition(subgraphName: string, typeName: string): TypeDefinition | undefined;
    getFieldDefinition(subgraphName: string, typeName: string, fieldName: string): FieldDefinition | undefined;
    getFieldType(subgraphName: string, typeName: string, fieldName: string): string | undefined;
    getGlobalFieldType(typeName: string, fieldName: string): string | undefined;
    candidatesForField(typeName: string, fieldName: string): string[];
    canResolveField(subgraphName: string, typeName: string, fieldName: string): boolean;
    canResolveSelections(subgraphName: string, typeName: string, selections: readonly SelectionNode[]): boolean;
    findServiceForSelection(typeName: string, selections: readonly SelectionNode[]): string | undefined;
    /** Returns the first resolvable key, optionally constrained to a service. */
    getEntityKey(subgraphName: string, typeName: string): KeyDefinition | undefined;
    hasEntityKey(subgraphName: string, typeName: string): boolean;
    /** Field names are returned as dotted paths; nested key fields remain distinct paths. */
    keyFieldPaths(subgraphName: string, typeName: string): string[][];
    allTypeNames(): string[];
    typeFields(typeName: string): Map<string, string>;
    private validateMetadata;
    private assertSelectionExists;
}
export declare function defineSupergraph(input: SupergraphInput): Supergraph;
export declare const createSupergraph: typeof defineSupergraph;
//# sourceMappingURL=supergraph.d.ts.map