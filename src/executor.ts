import {
  normalizeQuery,
  parseQuery,
  resolveArguments,
  responseKey,
  type FieldNode,
  type NormalizedQuery,
  type QueryDocument,
  type SelectionNode,
} from "./ast.ts";
import { ExecutionError } from "./errors.ts";
import {
  collectFetches,
  planQuery,
  QueryPlanner,
  type FetchPlan,
  type PlanNode,
  type QueryInput,
} from "./planner.ts";
import {
  Supergraph,
  type EntityRecord,
  type FieldResolver,
  type SubgraphData,
} from "./supergraph.ts";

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

interface ResolutionContext {
  subgraph: string;
  typeName: string;
  variables: Record<string, unknown>;
  representation?: EntityRecord;
  parent: Record<string, unknown>;
  field: string;
}

export class InMemoryExecutor {
  readonly supergraph: Supergraph;
  readonly data: Record<string, SubgraphData>;

  constructor(
    supergraph: Supergraph,
    data?: Record<string, SubgraphData>,
  ) {
    this.supergraph = supergraph;
    this.data = { ...supergraph.data, ...(data ?? {}) };
  }

  async executeQuery(input: QueryInput, options: ExecutionOptions = {}): Promise<unknown> {
    const plan = new QueryPlanner(this.supergraph).plan(input, {
      operationName: options.operationName,
      variables: options.variables,
    });
    return this.execute(plan, options);
  }

  async execute(plan: PlanNode, options: ExecutionOptions = {}): Promise<unknown> {
    const variables = options.variables ?? {};
    const root: Record<string, unknown> = {};

    await this.executeNode(plan, root, {
      variables,
      onFetch: options.onFetch,
    });

    let clientSelections = plan.clientSelections;
    if (options.query !== undefined) {
      clientSelections = normalizeInput(options.query, options.operationName).selections;
    }
    if (!clientSelections) {
      return root;
    }
    return projectValue(root, clientSelections);
  }

  async executePlan(plan: PlanNode, options: ExecutionOptions = {}): Promise<unknown> {
    return this.execute(plan, options);
  }

  private async executeNode(
    node: PlanNode,
    root: Record<string, unknown>,
    context: {
      variables: Record<string, unknown>;
      onFetch?: (trace: FetchTrace) => void | Promise<void>;
    },
  ): Promise<void> {
    if (node.kind === "Sequence") {
      for (const child of node.nodes) {
        await this.executeNode(child, root, context);
      }
      return;
    }
    if (node.kind === "Parallel") {
      await Promise.all(node.nodes.map((child) => this.executeNode(child, root, context)));
      return;
    }
    if (node.kind === "Flatten") {
      await this.executeNode(node.node, root, context);
      return;
    }
    if (node.entity) {
      await this.executeEntityFetch(node, root, context);
      return;
    }
    await this.executeRootFetch(node, root, context);
  }

  private async executeRootFetch(
    fetch: FetchPlan,
    root: Record<string, unknown>,
    context: {
      variables: Record<string, unknown>;
      onFetch?: (trace: FetchTrace) => void | Promise<void>;
    },
  ): Promise<void> {
    const data = this.getData(fetch.subgraph);
    let queryRoot: Record<string, unknown>;
    if (typeof data.Query === "function") {
      queryRoot = await data.Query({ variables: context.variables });
    } else if (data.Query && typeof data.Query === "object") {
      queryRoot = data.Query as Record<string, unknown>;
    } else {
      queryRoot = {};
    }
    const result = await this.resolveObject(queryRoot, fetch.selections, {
      subgraph: fetch.subgraph,
      typeName: "Query",
      variables: context.variables,
      parent: queryRoot,
    });
    mergeObject(root, result);
    await context.onFetch?.({
      fetchId: fetch.id,
      subgraph: fetch.subgraph,
      path: fetch.path,
      typeName: fetch.typeName,
      entity: false,
      representationCount: 0,
      uniqueRepresentationCount: 0,
      representations: [],
    });
  }

  private async executeEntityFetch(
    fetch: FetchPlan,
    root: Record<string, unknown>,
    context: {
      variables: Record<string, unknown>;
      onFetch?: (trace: FetchTrace) => void | Promise<void>;
    },
  ): Promise<void> {
    const entities = collectObjectsAtPath(root, fetch.path);
    const records = new Map<string, { representation: EntityRecord; entities: EntityRecord[] }>();

    for (const entity of entities) {
      const representation = buildRepresentation(entity, fetch.representation);
      const dedupeKey = representationKey(representation, fetch.keyFields);
      const existing = records.get(dedupeKey);
      if (existing) {
        existing.entities.push(entity);
      } else {
        records.set(dedupeKey, { representation, entities: [entity] });
      }
    }

    const representations = [...records.values()].map((entry) => entry.representation);
    const data = this.getData(fetch.subgraph);
    const resolved = await Promise.all(
      [...records.values()].map(async (entry) => {
        const record = await this.lookupEntity(data, fetch, entry.representation);
        if (record === null) {
          return null;
        }
        const parent = { ...entry.representation, ...record };
        return this.resolveObject(parent, fetch.selections, {
          subgraph: fetch.subgraph,
          typeName: fetch.typeName,
          variables: context.variables,
          representation: entry.representation,
          parent,
        });
      }),
    );

    let index = 0;
    for (const entry of records.values()) {
      const result = resolved[index++];
      for (const entity of entry.entities) {
        if (result === null) {
          mergeNullSelection(entity, fetch.selections);
        } else {
          mergeObject(entity, result);
        }
      }
    }

    await context.onFetch?.({
      fetchId: fetch.id,
      subgraph: fetch.subgraph,
      path: fetch.path,
      typeName: fetch.typeName,
      entity: true,
      representationCount: entities.length,
      uniqueRepresentationCount: representations.length,
      representations,
    });
  }

  private async lookupEntity(
    data: SubgraphData,
    fetch: FetchPlan,
    representation: EntityRecord,
  ): Promise<EntityRecord | null> {
    const table = data[fetch.typeName];
    if (table === undefined) {
      throw new ExecutionError(
        `Subgraph "${fetch.subgraph}" has no in-memory table for entity type "${fetch.typeName}".`,
      );
    }
    if (typeof table === "function") {
      return (await table(representation)) ?? null;
    }
    if (Array.isArray(table)) {
      for (const record of table) {
        if (!isObject(record)) {
          continue;
        }
        if (keysMatch(record, representation, fetch.keyFields)) {
          return record;
        }
      }
      return null;
    }
    if (isObject(table)) {
      if (keysMatch(table, representation, fetch.keyFields)) {
        return table;
      }
      for (const candidate of Object.values(table)) {
        if (isObject(candidate) && keysMatch(candidate, representation, fetch.keyFields)) {
          return candidate;
        }
      }
    }
    return null;
  }

  private async resolveObject(
    parent: Record<string, unknown>,
    selections: readonly SelectionNode[],
    context: Omit<ResolutionContext, "field">,
  ): Promise<Record<string, unknown>> {
    const result: Record<string, unknown> = {};
    for (const selection of selections) {
      if (selection.kind !== "Field") {
        continue;
      }
      const key = responseKey(selection);
      if (selection.name === "__typename") {
        result[key] = context.typeName;
        continue;
      }

      let value = await this.resolveRawField(parent, selection, context);
      if (selection.selectionSet.length > 0) {
        if (Array.isArray(value)) {
          value = await Promise.all(
            value.map((entry) =>
              isObject(entry)
                ? this.resolveObject(
                    entry,
                    selection.selectionSet,
                    {
                      ...context,
                      typeName: this.supergraph.getGlobalFieldType(context.typeName, selection.name)
                        ? nameOfType(this.supergraph.getGlobalFieldType(context.typeName, selection.name)!)
                        : context.typeName,
                      parent: entry,
                    },
                  )
                : null,
            ),
          );
        } else if (isObject(value)) {
          const fieldType = this.supergraph.getGlobalFieldType(context.typeName, selection.name);
          value = await this.resolveObject(value, selection.selectionSet, {
            ...context,
            typeName: fieldType ? nameOfType(fieldType) : context.typeName,
            parent: value,
          });
        } else {
          value = null;
        }
      }
      result[key] = value === undefined ? null : value;
    }
    return result;
  }

  private async resolveRawField(
    parent: Record<string, unknown>,
    field: FieldNode,
    context: Omit<ResolutionContext, "field">,
  ): Promise<unknown> {
    const args = resolveArguments(field.arguments, context.variables);
    const definition = this.supergraph.getFieldDefinition(
      context.subgraph,
      context.typeName,
      field.name,
    );

    if (Object.prototype.hasOwnProperty.call(parent, field.name)) {
      const raw = parent[field.name];
      if (typeof raw === "function") {
        return await raw(args, {
          ...context,
          field: field.name,
          parent,
        });
      }
      return raw;
    }

    if (definition?.resolver) {
      return await definition.resolver(parent, {
        subgraph: context.subgraph,
        field: field.name,
        typeName: context.typeName,
        representation: context.representation,
        variables: context.variables,
      });
    }

    if (
      context.representation &&
      Object.prototype.hasOwnProperty.call(context.representation, field.name)
    ) {
      return context.representation[field.name];
    }
    return undefined;
  }

  private getData(service: string): SubgraphData {
    const data = this.data[service] ?? this.supergraph.getSubgraph(service)?.data;
    if (!data) {
      throw new ExecutionError(`No in-memory data registered for subgraph "${service}".`);
    }
    return data;
  }
}

function normalizeInput(input: QueryInput, operationName?: string): NormalizedQuery {
  if (typeof input === "string") {
    return normalizeQuery(parseQuery(input), operationName);
  }
  if ((input as QueryDocument).kind === "Document") {
    return normalizeQuery(input as QueryDocument, operationName);
  }
  return input as NormalizedQuery;
}

function collectObjectsAtPath(root: Record<string, unknown>, path: readonly string[]): EntityRecord[] {
  let values: unknown[] = [root];
  for (const segment of path) {
    const next: unknown[] = [];
    for (const value of values) {
      collectSegment(value, segment, next);
    }
    values = next;
  }
  return flattenObjects(values);
}

function collectSegment(value: unknown, segment: string, output: unknown[]): void {
  if (Array.isArray(value)) {
    for (const item of value) {
      collectSegment(item, segment, output);
    }
    return;
  }
  if (isObject(value) && Object.prototype.hasOwnProperty.call(value, segment)) {
    output.push(value[segment]);
  }
}

function flattenObjects(values: readonly unknown[]): EntityRecord[] {
  const output: EntityRecord[] = [];
  for (const value of values) {
    if (Array.isArray(value)) {
      output.push(...flattenObjects(value));
    } else if (isObject(value)) {
      output.push(value);
    }
  }
  return output;
}

function buildRepresentation(
  entity: Record<string, unknown>,
  selections: readonly FieldNode[],
): EntityRecord {
  const representation: EntityRecord = {};
  for (const selection of selections) {
    if (selection.name === "__typename") {
      continue;
    }
    const value = entity[selection.name];
    if (selection.selectionSet.length === 0) {
      if (value !== undefined) {
        representation[selection.name] = value;
      }
      continue;
    }
    if (Array.isArray(value)) {
      representation[selection.name] = value.map((entry) =>
        isObject(entry)
          ? buildRepresentation(entry, fieldChildren(selection.selectionSet))
          : entry,
      );
    } else if (isObject(value)) {
      representation[selection.name] = buildRepresentation(
        value,
        fieldChildren(selection.selectionSet),
      );
    }
  }
  return representation;
}

function fieldChildren(selections: readonly SelectionNode[]): FieldNode[] {
  return selections.filter((selection): selection is FieldNode => selection.kind === "Field");
}

function representationKey(representation: EntityRecord, keyFields: readonly string[][]): string {
  if (keyFields.length === 0) {
    return JSON.stringify(representation);
  }
  return JSON.stringify(
    keyFields.map((path) => {
      const value = getPath(representation, path);
      return value === undefined ? "__missing__" : value;
    }),
  );
}

function keysMatch(
  record: Record<string, unknown>,
  representation: EntityRecord,
  keyFields: readonly string[][],
): boolean {
  for (const path of keyFields) {
    const expected = getPath(representation, path);
    if (expected === undefined) {
      return false;
    }
    const actual = getPath(record, path);
    if (!deepEqual(actual, expected)) {
      return false;
    }
  }
  return true;
}

function getPath(value: unknown, path: readonly string[]): unknown {
  let current = value;
  for (const segment of path) {
    if (!isObject(current) || !Object.prototype.hasOwnProperty.call(current, segment)) {
      return undefined;
    }
    current = current[segment];
  }
  return current;
}

function deepEqual(left: unknown, right: unknown): boolean {
  if (Object.is(left, right)) {
    return true;
  }
  if (Array.isArray(left) && Array.isArray(right)) {
    return left.length === right.length && left.every((value, index) => deepEqual(value, right[index]));
  }
  if (isObject(left) && isObject(right)) {
    const leftKeys = Object.keys(left);
    const rightKeys = Object.keys(right);
    return (
      leftKeys.length === rightKeys.length &&
      leftKeys.every((key) => Object.prototype.hasOwnProperty.call(right, key) && deepEqual(left[key], right[key]))
    );
  }
  return false;
}

function mergeObject(target: Record<string, unknown>, source: Record<string, unknown>): void {
  for (const [key, value] of Object.entries(source)) {
    if (isObject(value) && isObject(target[key])) {
      mergeObject(target[key] as Record<string, unknown>, value);
    } else {
      target[key] = value;
    }
  }
}

function mergeNullSelection(target: Record<string, unknown>, selections: readonly FieldNode[]): void {
  for (const selection of selections) {
    if (selection.name === "__typename") {
      continue;
    }
    const key = responseKey(selection);
    if (selection.selectionSet.length > 0) {
      target[key] = null;
    } else {
      target[key] = null;
    }
  }
}

function projectValue(value: unknown, selections: readonly SelectionNode[]): unknown {
  if (value === null || value === undefined) {
    return null;
  }
  if (Array.isArray(value)) {
    return value.map((entry) => projectValue(entry, selections));
  }
  if (!isObject(value)) {
    return value;
  }
  const output: Record<string, unknown> = {};
  for (const selection of selections) {
    if (selection.kind !== "Field") {
      continue;
    }
    const key = responseKey(selection);
    if (!Object.prototype.hasOwnProperty.call(value, key)) {
      output[key] = null;
      continue;
    }
    if (selection.selectionSet.length > 0) {
      output[key] = projectValue(value[key], selection.selectionSet);
    } else {
      output[key] = value[key];
    }
  }
  return output;
}

function isObject(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

function nameOfType(typeReference: string): string {
  return typeReference.replace(/[\[\]!]/g, "");
}

export async function executeQuery(
  supergraph: Supergraph,
  data: Record<string, SubgraphData>,
  query: QueryInput,
  options: ExecutionOptions = {},
): Promise<unknown> {
  return new InMemoryExecutor(supergraph, data).executeQuery(query, options);
}

export async function executePlan(
  supergraph: Supergraph,
  data: Record<string, SubgraphData>,
  plan: PlanNode,
  options: ExecutionOptions = {},
): Promise<unknown> {
  return new InMemoryExecutor(supergraph, data).execute(plan, options);
}

export function countFetches(plan: PlanNode): number {
  return collectFetches(plan).length;
}

export function planFetches(plan: PlanNode): FetchPlan[] {
  return collectFetches(plan);
}

export function defaultFieldResolver(
  resolver: FieldResolver,
): (parent: Record<string, unknown>, context: Parameters<FieldResolver>[1]) => Promise<unknown> {
  return async (parent, context) => resolver(parent, context);
}

export const execute = executeQuery;
