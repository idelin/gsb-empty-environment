import { normalizeQuery, parseQuery, resolveArguments, responseKey, } from "./ast.js";
import { ExecutionError } from "./errors.js";
import { collectFetches, planQuery, QueryPlanner, } from "./planner.js";
import { Supergraph, } from "./supergraph.js";
export class InMemoryExecutor {
    supergraph;
    data;
    constructor(supergraph, data) {
        this.supergraph = supergraph;
        this.data = { ...supergraph.data, ...(data ?? {}) };
    }
    async executeQuery(input, options = {}) {
        const plan = new QueryPlanner(this.supergraph).plan(input, {
            operationName: options.operationName,
            variables: options.variables,
        });
        return this.execute(plan, options);
    }
    async execute(plan, options = {}) {
        const variables = options.variables ?? {};
        const root = {};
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
    async executePlan(plan, options = {}) {
        return this.execute(plan, options);
    }
    async executeNode(node, root, context) {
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
    async executeRootFetch(fetch, root, context) {
        const data = this.getData(fetch.subgraph);
        let queryRoot;
        if (typeof data.Query === "function") {
            queryRoot = await data.Query({ variables: context.variables });
        }
        else if (data.Query && typeof data.Query === "object") {
            queryRoot = data.Query;
        }
        else {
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
    async executeEntityFetch(fetch, root, context) {
        const entities = collectObjectsAtPath(root, fetch.path);
        const records = new Map();
        for (const entity of entities) {
            const representation = buildRepresentation(entity, fetch.representation);
            const dedupeKey = representationKey(representation, fetch.keyFields);
            const existing = records.get(dedupeKey);
            if (existing) {
                existing.entities.push(entity);
            }
            else {
                records.set(dedupeKey, { representation, entities: [entity] });
            }
        }
        const representations = [...records.values()].map((entry) => entry.representation);
        const data = this.getData(fetch.subgraph);
        const resolved = await Promise.all([...records.values()].map(async (entry) => {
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
        }));
        let index = 0;
        for (const entry of records.values()) {
            const result = resolved[index++];
            for (const entity of entry.entities) {
                if (result === null) {
                    mergeNullSelection(entity, fetch.selections);
                }
                else {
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
    async lookupEntity(data, fetch, representation) {
        const table = data[fetch.typeName];
        if (table === undefined) {
            throw new ExecutionError(`Subgraph "${fetch.subgraph}" has no in-memory table for entity type "${fetch.typeName}".`);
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
    async resolveObject(parent, selections, context) {
        const result = {};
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
                    value = await Promise.all(value.map((entry) => isObject(entry)
                        ? this.resolveObject(entry, selection.selectionSet, {
                            ...context,
                            typeName: this.supergraph.getGlobalFieldType(context.typeName, selection.name)
                                ? nameOfType(this.supergraph.getGlobalFieldType(context.typeName, selection.name))
                                : context.typeName,
                            parent: entry,
                        })
                        : null));
                }
                else if (isObject(value)) {
                    const fieldType = this.supergraph.getGlobalFieldType(context.typeName, selection.name);
                    value = await this.resolveObject(value, selection.selectionSet, {
                        ...context,
                        typeName: fieldType ? nameOfType(fieldType) : context.typeName,
                        parent: value,
                    });
                }
                else {
                    value = null;
                }
            }
            result[key] = value === undefined ? null : value;
        }
        return result;
    }
    async resolveRawField(parent, field, context) {
        const args = resolveArguments(field.arguments, context.variables);
        const definition = this.supergraph.getFieldDefinition(context.subgraph, context.typeName, field.name);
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
        if (context.representation &&
            Object.prototype.hasOwnProperty.call(context.representation, field.name)) {
            return context.representation[field.name];
        }
        return undefined;
    }
    getData(service) {
        const data = this.data[service] ?? this.supergraph.getSubgraph(service)?.data;
        if (!data) {
            throw new ExecutionError(`No in-memory data registered for subgraph "${service}".`);
        }
        return data;
    }
}
function normalizeInput(input, operationName) {
    if (typeof input === "string") {
        return normalizeQuery(parseQuery(input), operationName);
    }
    if (input.kind === "Document") {
        return normalizeQuery(input, operationName);
    }
    return input;
}
function collectObjectsAtPath(root, path) {
    let values = [root];
    for (const segment of path) {
        const next = [];
        for (const value of values) {
            collectSegment(value, segment, next);
        }
        values = next;
    }
    return flattenObjects(values);
}
function collectSegment(value, segment, output) {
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
function flattenObjects(values) {
    const output = [];
    for (const value of values) {
        if (Array.isArray(value)) {
            output.push(...flattenObjects(value));
        }
        else if (isObject(value)) {
            output.push(value);
        }
    }
    return output;
}
function buildRepresentation(entity, selections) {
    const representation = {};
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
            representation[selection.name] = value.map((entry) => isObject(entry)
                ? buildRepresentation(entry, fieldChildren(selection.selectionSet))
                : entry);
        }
        else if (isObject(value)) {
            representation[selection.name] = buildRepresentation(value, fieldChildren(selection.selectionSet));
        }
    }
    return representation;
}
function fieldChildren(selections) {
    return selections.filter((selection) => selection.kind === "Field");
}
function representationKey(representation, keyFields) {
    if (keyFields.length === 0) {
        return JSON.stringify(representation);
    }
    return JSON.stringify(keyFields.map((path) => {
        const value = getPath(representation, path);
        return value === undefined ? "__missing__" : value;
    }));
}
function keysMatch(record, representation, keyFields) {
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
function getPath(value, path) {
    let current = value;
    for (const segment of path) {
        if (!isObject(current) || !Object.prototype.hasOwnProperty.call(current, segment)) {
            return undefined;
        }
        current = current[segment];
    }
    return current;
}
function deepEqual(left, right) {
    if (Object.is(left, right)) {
        return true;
    }
    if (Array.isArray(left) && Array.isArray(right)) {
        return left.length === right.length && left.every((value, index) => deepEqual(value, right[index]));
    }
    if (isObject(left) && isObject(right)) {
        const leftKeys = Object.keys(left);
        const rightKeys = Object.keys(right);
        return (leftKeys.length === rightKeys.length &&
            leftKeys.every((key) => Object.prototype.hasOwnProperty.call(right, key) && deepEqual(left[key], right[key])));
    }
    return false;
}
function mergeObject(target, source) {
    for (const [key, value] of Object.entries(source)) {
        if (isObject(value) && isObject(target[key])) {
            mergeObject(target[key], value);
        }
        else {
            target[key] = value;
        }
    }
}
function mergeNullSelection(target, selections) {
    for (const selection of selections) {
        if (selection.name === "__typename") {
            continue;
        }
        const key = responseKey(selection);
        if (selection.selectionSet.length > 0) {
            target[key] = null;
        }
        else {
            target[key] = null;
        }
    }
}
function projectValue(value, selections) {
    if (value === null || value === undefined) {
        return null;
    }
    if (Array.isArray(value)) {
        return value.map((entry) => projectValue(entry, selections));
    }
    if (!isObject(value)) {
        return value;
    }
    const output = {};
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
        }
        else {
            output[key] = value[key];
        }
    }
    return output;
}
function isObject(value) {
    return typeof value === "object" && value !== null && !Array.isArray(value);
}
function nameOfType(typeReference) {
    return typeReference.replace(/[\[\]!]/g, "");
}
export async function executeQuery(supergraph, data, query, options = {}) {
    return new InMemoryExecutor(supergraph, data).executeQuery(query, options);
}
export async function executePlan(supergraph, data, plan, options = {}) {
    return new InMemoryExecutor(supergraph, data).execute(plan, options);
}
export function countFetches(plan) {
    return collectFetches(plan).length;
}
export function planFetches(plan) {
    return collectFetches(plan);
}
export function defaultFieldResolver(resolver) {
    return async (parent, context) => resolver(parent, context);
}
export const execute = executeQuery;
//# sourceMappingURL=executor.js.map