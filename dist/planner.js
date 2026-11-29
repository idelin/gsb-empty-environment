import { cloneField, cloneSelections, fieldIdentity, mergeFieldIntoList, namedType, normalizeQuery, parseQuery, renderSelectionSet, responseKey, selectionPaths, } from "./ast.js";
import { PlanningError, QueryValidationError } from "./errors.js";
import { Supergraph } from "./supergraph.js";
export class QueryPlanner {
    supergraph;
    units = [];
    unitMap = new Map();
    nextUnitId = 1;
    constructor(supergraph) {
        this.supergraph = supergraph;
    }
    plan(input, options = {}) {
        const query = normalizeInput(input, options.operationName);
        this.units = [];
        this.unitMap = new Map();
        this.nextUnitId = 1;
        this.assertNoRequiresCycles();
        const rootGroups = new Map();
        for (const field of query.selections) {
            const service = this.chooseRootService(field);
            const group = rootGroups.get(service);
            if (group) {
                group.push(field);
            }
            else {
                rootGroups.set(service, [field]);
            }
        }
        for (const [service, fields] of rootGroups) {
            const unit = this.getRootUnit(service);
            const scope = this.createScope(unit, "Query", []);
            this.planSelectionsAtScope(scope, fields);
        }
        this.assertNoUnitCycles();
        const plan = this.scheduleUnits();
        plan.clientSelections = query.selections;
        return plan;
    }
    chooseRootService(field) {
        if (field.name === "__typename") {
            const first = this.supergraph.subgraphNames[0];
            if (!first) {
                throw new PlanningError("UNREACHABLE_FIELD", "No subgraph is available for __typename.");
            }
            return first;
        }
        const candidates = this.supergraph.candidatesForField("Query", field.name);
        if (candidates.length === 0) {
            throw new PlanningError("UNREACHABLE_FIELD", `Root field "Query.${field.name}" has no resolving subgraph.`);
        }
        return candidates[0];
    }
    planSelectionsAtScope(scope, selections, provided) {
        const remoteGroups = new Map();
        for (const originalField of selections) {
            const field = cloneField(originalField, cloneSelections(originalField.selectionSet));
            if (field.name === "__typename") {
                mergeFieldIntoList(scope.selections, field);
                continue;
            }
            const providedNode = provided?.get(field.name);
            const localDefinition = this.supergraph.getFieldDefinition(scope.service, scope.typeName, field.name);
            const isLocal = providedNode !== undefined || (localDefinition !== undefined && !localDefinition.external);
            if (isLocal) {
                const localType = localDefinition?.type ?? this.supergraph.getGlobalFieldType(scope.typeName, field.name);
                if (!localType) {
                    throw new PlanningError("UNREACHABLE_FIELD", `Field "${scope.typeName}.${field.name}" does not exist in the supergraph.`);
                }
                this.assertFieldSelection(scope.typeName, field, localType);
                const merged = mergeFieldIntoList(scope.selections, cloneField(field, []));
                if (localDefinition?.requiresSelections.length) {
                    this.registerFieldRequirements(scope, scope.service, scope.typeName, localDefinition, scope.unit, []);
                }
                if (field.selectionSet.length > 0) {
                    const childType = namedType(localType);
                    let childProvided = providedNode?.children;
                    if (!childProvided && localDefinition?.providesSelections.length) {
                        childProvided = buildProvidedTree(localDefinition.providesSelections);
                    }
                    const childScope = this.createChildScope(scope, childType, responseKey(field), merged.selectionSet);
                    const directChildren = field.selectionSet.filter((selection) => selection.kind === "Field");
                    this.planSelectionsAtScope(childScope, directChildren, childProvided);
                }
                continue;
            }
            const target = this.chooseRemoteService(scope, field);
            const group = remoteGroups.get(target);
            if (group) {
                group.push(field);
            }
            else {
                remoteGroups.set(target, [field]);
            }
        }
        for (const [target, fields] of remoteGroups) {
            const targetUnit = this.getEntityUnit(scope, target, scope.typeName, []);
            const targetScope = this.createScope(targetUnit, scope.typeName, scope.path);
            this.planSelectionsAtScope(targetScope, fields);
        }
    }
    chooseRemoteService(scope, field) {
        const candidates = this.supergraph
            .candidatesForField(scope.typeName, field.name)
            .filter((service) => this.supergraph.hasEntityKey(service, scope.typeName));
        if (candidates.length === 0) {
            throw new PlanningError("UNREACHABLE_FIELD", `Field "${scope.typeName}.${field.name}" requested at "${scope.path.join(".") || "<root>"}" ` +
                `has no reachable subgraph with a resolvable @key.`);
        }
        if (candidates.length > 1) {
            candidates.sort((left, right) => {
                const leftScore = this.nestedResolutionScore(left, scope.typeName, field);
                const rightScore = this.nestedResolutionScore(right, scope.typeName, field);
                return rightScore - leftScore;
            });
        }
        return candidates[0];
    }
    nestedResolutionScore(service, typeName, field) {
        if (field.selectionSet.length === 0) {
            return 0;
        }
        const fieldType = this.supergraph.getFieldType(service, typeName, field.name);
        if (!fieldType) {
            return -1;
        }
        let score = 0;
        for (const child of field.selectionSet) {
            if (child.kind !== "Field") {
                continue;
            }
            if (this.supergraph.canResolveField(service, namedType(fieldType), child.name)) {
                score += 1;
            }
        }
        return score;
    }
    assertFieldSelection(typeName, field, fieldType) {
        const targetType = namedType(fieldType);
        const builtin = new Set(["String", "ID", "Int", "Float", "Boolean"]);
        if (field.selectionSet.length === 0 && !builtin.has(targetType)) {
            throw new QueryValidationError(`Field "${typeName}.${field.name}" returns object type "${targetType}" and requires a selection set.`);
        }
        if (field.selectionSet.length > 0 && builtin.has(targetType)) {
            throw new QueryValidationError(`Scalar field "${typeName}.${field.name}" must not have a selection set.`);
        }
    }
    createScope(unit, typeName, path) {
        return {
            unit,
            service: unit.subgraph,
            typeName,
            path,
            selections: unit.selections,
        };
    }
    createChildScope(parent, typeName, key, selections) {
        return {
            unit: parent.unit,
            service: parent.service,
            typeName,
            path: [...parent.path, key],
            selections,
        };
    }
    getRootUnit(service) {
        const key = `${service}|${pathKey([])}|Query|root`;
        const existing = this.unitMap.get(key);
        if (existing) {
            return existing;
        }
        const unit = {
            id: this.nextUnitId++,
            subgraph: service,
            path: [],
            typeName: "Query",
            entity: false,
            selections: [],
            representation: [],
            keyFields: [],
            dependencies: new Set(),
            order: this.units.length,
        };
        this.units.push(unit);
        this.unitMap.set(key, unit);
        return unit;
    }
    getEntityUnit(parentScope, targetService, typeName, stack) {
        const key = `${targetService}|${pathKey(parentScope.path)}|${typeName}|entity`;
        const existing = this.unitMap.get(key);
        if (existing) {
            if (existing !== parentScope.unit) {
                existing.dependencies.add(parentScope.unit);
            }
            return existing;
        }
        const entityKey = this.supergraph.getEntityKey(targetService, typeName);
        if (!entityKey) {
            throw new PlanningError("UNREACHABLE_FIELD", `Cannot enter subgraph "${targetService}" for type "${typeName}" at "${parentScope.path.join(".") || "<root>"}": no resolvable @key.`);
        }
        const unit = {
            id: this.nextUnitId++,
            subgraph: targetService,
            path: [...parentScope.path],
            typeName,
            entity: true,
            selections: [],
            representation: [],
            keyFields: entityKey.paths,
            dependencies: new Set([parentScope.unit]),
            order: this.units.length,
            sourceScope: parentScope,
        };
        this.units.push(unit);
        this.unitMap.set(key, unit);
        const stackKey = `${targetService}.${typeName}`;
        if (stack.includes(stackKey)) {
            throw new PlanningError("REQUIRES_CYCLE", `Cyclic @requires dependency while entering "${targetService}.${typeName}": ${[...stack, stackKey].join(" -> ")}.`);
        }
        const nextStack = [...stack, stackKey];
        for (const keySelection of entityKey.selections) {
            this.ensureRepresentationSelection(parentScope, keySelection, unit, nextStack, {
                allowExternalEntityKey: true,
            });
        }
        return unit;
    }
    registerFieldRequirements(scope, service, typeName, field, owningUnit, stack) {
        if (field.requiresSelections.length === 0) {
            return;
        }
        const identity = `${service}.${typeName}.${field.name}`;
        if (stack.includes(identity)) {
            throw new PlanningError("REQUIRES_CYCLE", `Cyclic @requires dependency: ${[...stack, identity].join(" -> ")}.`);
        }
        const requirementScope = samePath(scope.path, owningUnit.path) && owningUnit.sourceScope
            ? owningUnit.sourceScope
            : scope;
        const nextStack = [...stack, identity];
        for (const requirement of field.requiresSelections) {
            this.ensureRepresentationSelection(requirementScope, requirement, owningUnit, nextStack);
        }
    }
    ensureRepresentationSelection(scope, selection, requester, stack, options = {}) {
        if (requester.entity) {
            mergeFieldIntoList(requester.representation, selection);
        }
        const canResolve = this.supergraph.canResolveSelections(scope.service, scope.typeName, [selection]);
        const isEntityReferenceKey = options.allowExternalEntityKey === true &&
            this.selectionCoveredByEntityKey(scope.service, scope.typeName, selection);
        if (canResolve || isEntityReferenceKey) {
            mergeFieldIntoList(scope.selections, selection);
            if (canResolve) {
                this.processRequirementsForSelection(scope, [selection], scope.service, scope.unit, stack);
            }
            return;
        }
        const owner = this.supergraph.findServiceForSelection(scope.typeName, [selection]);
        if (!owner) {
            const leafPaths = selectionPaths([selection]);
            throw new PlanningError("UNREACHABLE_FIELD", `Required field path "${leafPaths.map((path) => `${scope.typeName}.${path.join(".")}`).join(", ")}" ` +
                `has no resolving subgraph.`);
        }
        const ownerUnit = this.getEntityUnit(scope, owner, scope.typeName, stack);
        if (ownerUnit === requester) {
            throw new PlanningError("UNREACHABLE_FIELD", `Required field "${scope.typeName}.${selection.name}" must be resolved before entering "${requester.subgraph}".`);
        }
        requester.dependencies.add(ownerUnit);
        mergeFieldIntoList(ownerUnit.selections, selection);
        this.processRequirementsForSelection(scope, [selection], owner, ownerUnit, stack);
    }
    selectionCoveredByEntityKey(service, typeName, selection) {
        const key = this.supergraph.getEntityKey(service, typeName);
        if (!key) {
            return false;
        }
        const selectedPaths = selectionPaths([selection]);
        return selectedPaths.every((path) => key.paths.some((keyPath) => keyPath.length === path.length &&
            keyPath.every((segment, index) => segment === path[index])));
    }
    processRequirementsForSelection(scope, selections, service, owningUnit, stack) {
        for (const selection of selections) {
            if (selection.name === "__typename") {
                continue;
            }
            const definition = this.supergraph.getFieldDefinition(service, scope.typeName, selection.name);
            if (!definition) {
                continue;
            }
            this.registerFieldRequirements(scope, service, scope.typeName, definition, owningUnit, stack);
        }
    }
    assertNoRequiresCycles() {
        const visiting = new Set();
        const visited = new Set();
        const stack = [];
        const visit = (service, typeName, fieldName) => {
            const identity = `${service}.${typeName}.${fieldName}`;
            if (visiting.has(identity)) {
                const start = stack.indexOf(identity);
                throw new PlanningError("REQUIRES_CYCLE", `Cyclic @requires dependency: ${[...stack.slice(start), identity].join(" -> ")}.`);
            }
            if (visited.has(identity)) {
                return;
            }
            const definition = this.supergraph.getFieldDefinition(service, typeName, fieldName);
            if (!definition || definition.requiresSelections.length === 0) {
                visited.add(identity);
                return;
            }
            visiting.add(identity);
            stack.push(identity);
            for (const requirement of definition.requiresSelections) {
                const owner = this.supergraph.findServiceForSelection(typeName, [requirement]);
                if (owner) {
                    visit(owner, typeName, requirement.name);
                }
            }
            stack.pop();
            visiting.delete(identity);
            visited.add(identity);
        };
        for (const subgraph of this.supergraph.subgraphs.values()) {
            for (const [typeName, type] of Object.entries(subgraph.types)) {
                for (const field of Object.values(type.fields)) {
                    if (field.requiresSelections.length > 0) {
                        visit(subgraph.name, typeName, field.name);
                    }
                }
            }
        }
    }
    assertNoUnitCycles() {
        const state = new Map();
        const stack = [];
        const visit = (unit) => {
            const current = state.get(unit);
            if (current === "done") {
                return;
            }
            if (current === "visiting") {
                const start = stack.indexOf(unit);
                const cycle = [...stack.slice(start), unit].map((entry) => `${entry.subgraph}@${entry.path.join(".") || "<root>"}`);
                throw new PlanningError("REQUIRES_CYCLE", `Cyclic plan dependency caused by @requires: ${cycle.join(" -> ")}.`);
            }
            state.set(unit, "visiting");
            stack.push(unit);
            for (const dependency of unit.dependencies) {
                visit(dependency);
            }
            stack.pop();
            state.set(unit, "done");
        };
        for (const unit of this.units) {
            visit(unit);
        }
    }
    scheduleUnits() {
        const emitted = new Set();
        const levels = [];
        let remaining = [...this.units];
        while (remaining.length > 0) {
            const ready = remaining.filter((unit) => [...unit.dependencies].every((dependency) => emitted.has(dependency)));
            if (ready.length === 0) {
                throw new PlanningError("REQUIRES_CYCLE", `Cyclic fetch dependency: ${remaining.map((unit) => `${unit.subgraph}@${unit.path.join(".") || "<root>"}`).join(", ")}.`);
            }
            ready.sort((left, right) => left.order - right.order);
            levels.push(ready);
            for (const unit of ready) {
                emitted.add(unit);
            }
            remaining = remaining.filter((unit) => !emitted.has(unit));
        }
        const levelNodes = levels.map((level) => {
            const nodes = level.map((unit) => this.toPlanNode(unit));
            return nodes.length === 1 ? nodes[0] : { kind: "Parallel", nodes };
        });
        if (levelNodes.length === 0) {
            return { kind: "Sequence", nodes: [] };
        }
        if (levelNodes.length === 1) {
            return levelNodes[0];
        }
        return { kind: "Sequence", nodes: levelNodes };
    }
    toPlanNode(unit) {
        const selections = ensureNonEmptySelection(unit.selections);
        const fetch = {
            kind: "Fetch",
            id: unit.id,
            subgraph: unit.subgraph,
            serviceName: unit.subgraph,
            path: [...unit.path],
            entity: unit.entity,
            typeName: unit.typeName,
            selections,
            representation: unit.representation.map((selection) => cloneField(selection)),
            keyFields: unit.keyFields,
            query: unit.entity ? renderEntityQuery(unit.typeName, selections) : renderRootQuery(selections),
            internalFieldPaths: selectionPaths(unit.representation),
        };
        if (!unit.entity) {
            return fetch;
        }
        return {
            kind: "Flatten",
            path: [...unit.path],
            node: fetch,
        };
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
function pathKey(path) {
    return path.length === 0 ? "." : path.join(".");
}
function samePath(left, right) {
    return left.length === right.length && left.every((segment, index) => segment === right[index]);
}
function buildProvidedTree(selections) {
    const tree = new Map();
    for (const selection of selections) {
        tree.set(selection.name, {
            field: selection,
            children: buildProvidedTree(selection.selectionSet.filter((child) => child.kind === "Field")),
        });
    }
    return tree;
}
function ensureNonEmptySelection(selections) {
    if (selections.length > 0) {
        return selections;
    }
    return [
        {
            kind: "Field",
            name: "__typename",
            arguments: [],
            directives: [],
            selectionSet: [],
        },
    ];
}
function renderRootQuery(selections) {
    return `query { ${renderSelectionSet(selections)} }`;
}
function renderEntityQuery(typeName, selections) {
    return `query($representations: [_Any!]!) { _entities(representations: $representations) { ... on ${typeName} { ${renderSelectionSet(selections)} } } }`;
}
export function planQuery(supergraph, query, options) {
    return new QueryPlanner(supergraph).plan(query, options);
}
export function walkPlan(node, visitor) {
    visitor(node);
    if (node.kind === "Sequence" || node.kind === "Parallel") {
        for (const child of node.nodes) {
            walkPlan(child, visitor);
        }
    }
    else if (node.kind === "Flatten") {
        walkPlan(node.node, visitor);
    }
}
export function collectFetches(node) {
    const fetches = [];
    walkPlan(node, (candidate) => {
        if (candidate.kind === "Fetch") {
            fetches.push(candidate);
        }
    });
    return fetches;
}
export function planToJSON(node) {
    if (node.kind === "Fetch") {
        return {
            kind: node.kind,
            id: node.id,
            subgraph: node.subgraph,
            path: node.path,
            entity: node.entity,
            typeName: node.typeName,
            query: node.query,
            selections: node.selections,
            representation: node.representation,
            keyFields: node.keyFields,
            internalFieldPaths: node.internalFieldPaths,
        };
    }
    if (node.kind === "Flatten") {
        return { kind: node.kind, path: node.path, node: planToJSON(node.node) };
    }
    return { kind: node.kind, nodes: node.nodes.map(planToJSON) };
}
export function assertNoDuplicateFetches(plan) {
    const seen = new Set();
    for (const fetch of collectFetches(plan)) {
        const key = `${fetch.subgraph}|${fetch.path.join(".")}|${fetch.typeName}`;
        if (seen.has(key)) {
            throw new Error(`Duplicate fetch for ${key}.`);
        }
        seen.add(key);
    }
}
export function fetchOutputPaths(fetch) {
    return selectionPaths(fetch.selections);
}
export function hasField(fetch, path) {
    return fetch.selections.some((selection) => {
        if (selection.name !== path[0] && responseKey(selection) !== path[0]) {
            return false;
        }
        if (path.length === 1) {
            return true;
        }
        const child = selection.selectionSet.find((candidate) => candidate.kind === "Field" && (candidate.name === path[1] || responseKey(candidate) === path[1]));
        return child !== undefined;
    });
}
export function canonicalSelection(field) {
    return fieldIdentity(field);
}
export function entityKeyFor(supergraph, service, typeName) {
    return supergraph.getEntityKey(service, typeName);
}
//# sourceMappingURL=planner.js.map