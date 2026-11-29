export type OperationType = "query" | "mutation" | "subscription";
export type ValueNode = {
    kind: "Variable";
    name: string;
} | {
    kind: "IntValue";
    value: string;
} | {
    kind: "FloatValue";
    value: string;
} | {
    kind: "StringValue";
    value: string;
} | {
    kind: "BooleanValue";
    value: boolean;
} | {
    kind: "NullValue";
} | {
    kind: "EnumValue";
    value: string;
} | {
    kind: "ListValue";
    values: ValueNode[];
} | {
    kind: "ObjectValue";
    fields: Array<{
        name: string;
        value: ValueNode;
    }>;
};
export interface ArgumentNode {
    kind: "Argument";
    name: string;
    value: ValueNode;
}
export interface DirectiveNode {
    kind: "Directive";
    name: string;
    arguments: ArgumentNode[];
}
export interface FieldNode {
    kind: "Field";
    name: string;
    alias?: string;
    arguments: ArgumentNode[];
    directives: DirectiveNode[];
    selectionSet: SelectionNode[];
}
export interface FragmentSpreadNode {
    kind: "FragmentSpread";
    name: string;
    directives: DirectiveNode[];
}
export interface InlineFragmentNode {
    kind: "InlineFragment";
    typeCondition?: string;
    directives: DirectiveNode[];
    selectionSet: SelectionNode[];
}
export type SelectionNode = FieldNode | FragmentSpreadNode | InlineFragmentNode;
export interface VariableDefinitionNode {
    kind: "VariableDefinition";
    name: string;
    type: string;
    defaultValue?: ValueNode;
    directives: DirectiveNode[];
}
export interface OperationDefinitionNode {
    kind: "OperationDefinition";
    operation: OperationType;
    name?: string;
    variableDefinitions: VariableDefinitionNode[];
    directives: DirectiveNode[];
    selectionSet: SelectionNode[];
}
export interface FragmentDefinitionNode {
    kind: "FragmentDefinition";
    name: string;
    typeCondition: string;
    directives: DirectiveNode[];
    selectionSet: SelectionNode[];
}
export interface QueryDocument {
    kind: "Document";
    definitions: Array<OperationDefinitionNode | FragmentDefinitionNode>;
}
export interface NormalizedQuery {
    operation: OperationType;
    name?: string;
    variableDefinitions: VariableDefinitionNode[];
    selections: FieldNode[];
}
export declare function parse<T extends QueryDocument | FieldNode[]>(source: string): T;
export declare function parseQuery(source: string): QueryDocument;
export declare function parseSelectionSet(source: string): FieldNode[];
export declare function responseKey(field: FieldNode): string;
export declare function cloneField(field: FieldNode, selectionSet?: SelectionNode[]): FieldNode;
export declare function cloneSelections(selections: readonly SelectionNode[]): SelectionNode[];
export declare function fieldIdentity(field: FieldNode): string;
export declare function mergeFieldSelections(fields: readonly FieldNode[]): FieldNode[];
export declare function mergeSelections(selections: readonly SelectionNode[]): FieldNode[];
export declare function mergeFieldIntoList(target: FieldNode[], field: FieldNode): FieldNode;
export declare function expandSelections(selections: readonly SelectionNode[], fragments: ReadonlyMap<string, FragmentDefinitionNode>, stack?: string[]): FieldNode[];
export declare function normalizeQuery(document: QueryDocument, operationName?: string): NormalizedQuery;
export declare function renderValue(value: ValueNode): string;
export declare function renderArguments(argumentsList: readonly ArgumentNode[]): string;
export declare function renderDirectives(directives: readonly DirectiveNode[]): string;
export declare function renderField(field: FieldNode): string;
export declare function renderSelectionSet(selections: readonly SelectionNode[]): string;
export declare function resolveValue(value: ValueNode, variables: Readonly<Record<string, unknown>>): unknown;
export declare function resolveArguments(argumentsList: readonly ArgumentNode[], variables: Readonly<Record<string, unknown>>): Record<string, unknown>;
export declare function namedType(typeReference: string): string;
export declare function isListType(typeReference: string): boolean;
export declare function selectionPaths(selections: readonly SelectionNode[], prefix?: string[]): string[][];
export declare function selectionLeaves(selections: readonly FieldNode[], prefix?: string[]): Array<{
    path: string[];
    field: FieldNode;
}>;
//# sourceMappingURL=ast.d.ts.map