import {
  cloneField,
  cloneSelections,
  fieldIdentity,
  mergeFieldIntoList,
  namedType,
  normalizeQuery,
  parseQuery,
  renderSelectionSet,
  responseKey,
  selectionPaths,
  type FieldNode,
  type NormalizedQuery,
  type QueryDocument,
  type SelectionNode,
} from "./ast.ts";
import { PlanningError, QueryValidationError } from "./errors.ts";
import { Supergraph, type FieldDefinition, type KeyDefinition } from "./supergraph.ts";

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

interface FetchUnit {
  id: number;
  subgraph: string;
  path: string[];
  typeName: string;
  entity: boolean;
  selections: FieldNode[];
  representation: FieldNode[];
  keyFields: string[][];
  dependencies: Set<FetchUnit>;
  order: number;
  sourceScope?: Scope;
}

interface Scope {
  unit: FetchUnit;
  service: string;
  typeName: string;
  path: string[];
  selections: FieldNode[];
}

interface ProvidedNode {
  field: FieldNode;
  children: Map<string, ProvidedNode>;
}

export class QueryPlanner {
  readonly supergraph: Supergraph;
  private units: FetchUnit[] = [];
  private unitMap = new Map<string, FetchUnit>();
  private nextUnitId = 1;

  constructor(supergraph: Supergraph) {
    this.supergraph = supergraph;
  }

  plan(input: QueryInput, options: PlanOptions = {}): PlanNode {
    const query = normalizeInput(input, options.operationName);
    this.units = [];
    this.unitMap = new Map();
    this.nextUnitId = 1;

    this.assertNoRequiresCycles();

    const rootGroups = new Map<string, FieldNode[]>();
    for (const field of query.selections) {
      const service = this.chooseRootService(field);
      const group = rootGroups.get(service);
      if (group) {
        group.push(field);
      } else {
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

  private chooseRootService(field: FieldNode): string {
    if (field.name === "__typename") {
      const first = this.supergraph.subgraphNames[0];
      if (!first) {
        throw new PlanningError("UNREACHABLE_FIELD", "No subgraph is available for __typename.");
      }
      return first;
    }
    const candidates = this.supergraph.candidatesForField("Query", field.name);
    if (candidates.length === 0) {
      throw new PlanningError(
        "UNREACHABLE_FIELD",
        `Root field "Query.${field.name}" has no resolving subgraph.`,
      );
    }
    return candidates[0];
  }

  private planSelectionsAtScope(
    scope: Scope,
    selections: readonly FieldNode[],
    provided?: Map<string, ProvidedNode>,
  ): void {
    const remoteGroups = new Map<string, FieldNode[]>();

    for (const originalField of selections) {
      const field = cloneField(originalField, cloneSelections(originalField.selectionSet));
      if (field.name === "__typename") {
        mergeFieldIntoList(scope.selections, field);
        continue;
      }

      const providedNode = provided?.get(field.name);
      const localDefinition = this.supergraph.getFieldDefinition(
        scope.service,
        scope.typeName,
        field.name,
      );
      const isLocal = providedNode !== undefined || (localDefinition !== undefined && !localDefinition.external);

      if (isLocal) {
        const localType = localDefinition?.type ?? this.supergraph.getGlobalFieldType(scope.typeName, field.name);
        if (!localType) {
          throw new PlanningError(
            "UNREACHABLE_FIELD",
            `Field "${scope.typeName}.${field.name}" does not exist in the supergraph.`,
          );
        }
        this.assertFieldSelection(scope.typeName, field, localType);
        const merged = mergeFieldIntoList(scope.selections, cloneField(field, []));

        if (localDefinition?.requiresSelections.length) {
          this.registerFieldRequirements(
            scope,
            scope.service,
            scope.typeName,
            localDefinition,
            scope.unit,
            [],
          );
        }

        if (field.selectionSet.length > 0) {
          const childType = namedType(localType);
          let childProvided = providedNode?.children;
          if (!childProvided && localDefinition?.providesSelections.length) {
            childProvided = buildProvidedTree(localDefinition.providesSelections);
          }
          const childScope = this.createChildScope(
            scope,
            childType,
            responseKey(field),
            merged.selectionSet as FieldNode[],
          );
          const directChildren = field.selectionSet.filter(
            (selection): selection is FieldNode => selection.kind === "Field",
          );
          this.planSelectionsAtScope(childScope, directChildren, childProvided);
        }
        continue;
      }

      const target = this.chooseRemoteService(scope, field);
      const group = remoteGroups.get(target);
      if (group) {
        group.push(field);
      } else {
        remoteGroups.set(target, [field]);
      }
    }

    for (const [target, fields] of remoteGroups) {
      const targetUnit = this.getEntityUnit(scope, target, scope.typeName, []);
      const targetScope = this.createScope(targetUnit, scope.typeName, scope.path);
      this.planSelectionsAtScope(targetScope, fields);
    }
  }

  private chooseRemoteService(scope: Scope, field: FieldNode): string {
    const candidates = this.supergraph
      .candidatesForField(scope.typeName, field.name)
      .filter((service) => this.supergraph.hasEntityKey(service, scope.typeName));

    if (candidates.length === 0) {
      throw new PlanningError(
        "UNREACHABLE_FIELD",
        `Field "${scope.typeName}.${field.name}" requested at "${scope.path.join(".") || "<root>"}" ` +
          `has no reachable subgraph with a resolvable @key.`,
      );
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

  private nestedResolutionScore(service: string, typeName: string, field: FieldNode): number {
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

  private assertFieldSelection(typeName: string, field: FieldNode, fieldType: string): void {
    const targetType = namedType(fieldType);
    const builtin = new Set(["String", "ID", "Int", "Float", "Boolean"]);
    if (field.selectionSet.length === 0 && !builtin.has(targetType)) {
      throw new QueryValidationError(
        `Field "${typeName}.${field.name}" returns object type "${targetType}" and requires a selection set.`,
      );
    }
    if (field.selectionSet.length > 0 && builtin.has(targetType)) {
      throw new QueryValidationError(
        `Scalar field "${typeName}.${field.name}" must not have a selection set.`,
      );
    }
  }

  private createScope(unit: FetchUnit, typeName: string, path: string[]): Scope {
    return {
      unit,
      service: unit.subgraph,
      typeName,
      path,
      selections: unit.selections,
    };
  }

  private createChildScope(parent: Scope, typeName: string, key: string, selections: FieldNode[]): Scope {
    return {
      unit: parent.unit,
      service: parent.service,
      typeName,
      path: [...parent.path, key],
      selections,
    };
  }

  private getRootUnit(service: string): FetchUnit {
    const key = `${service}|${pathKey([])}|Query|root`;
    const existing = this.unitMap.get(key);
    if (existing) {
      return existing;
    }
    const unit: FetchUnit = {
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

  private getEntityUnit(
    parentScope: Scope,
    targetService: string,
    typeName: string,
    stack: string[],
  ): FetchUnit {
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
      throw new PlanningError(
        "UNREACHABLE_FIELD",
        `Cannot enter subgraph "${targetService}" for type "${typeName}" at "${parentScope.path.join(".") || "<root>"}": no resolvable @key.`,
      );
    }

    const unit: FetchUnit = {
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
      throw new PlanningError(
        "REQUIRES_CYCLE",
        `Cyclic @requires dependency while entering "${targetService}.${typeName}": ${[...stack, stackKey].join(" -> ")}.`,
      );
    }
    const nextStack = [...stack, stackKey];
    for (const keySelection of entityKey.selections) {
      this.ensureRepresentationSelection(parentScope, keySelection, unit, nextStack, {
        allowExternalEntityKey: true,
      });
    }
    return unit;
  }

  private registerFieldRequirements(
    scope: Scope,
    service: string,
    typeName: string,
    field: FieldDefinition,
    owningUnit: FetchUnit,
    stack: string[],
  ): void {
    if (field.requiresSelections.length === 0) {
      return;
    }
    const identity = `${service}.${typeName}.${field.name}`;
    if (stack.includes(identity)) {
      throw new PlanningError(
        "REQUIRES_CYCLE",
        `Cyclic @requires dependency: ${[...stack, identity].join(" -> ")}.`,
      );
    }
    const requirementScope =
      samePath(scope.path, owningUnit.path) && owningUnit.sourceScope
        ? owningUnit.sourceScope
        : scope;
    const nextStack = [...stack, identity];
    for (const requirement of field.requiresSelections) {
      this.ensureRepresentationSelection(requirementScope, requirement, owningUnit, nextStack);
    }
  }

  private ensureRepresentationSelection(
    scope: Scope,
    selection: FieldNode,
    requester: FetchUnit,
    stack: string[],
    options: { allowExternalEntityKey?: boolean } = {},
  ): void {
    if (requester.entity) {
      mergeFieldIntoList(requester.representation, selection);
    }

    const canResolve = this.supergraph.canResolveSelections(
      scope.service,
      scope.typeName,
      [selection],
    );
    const isEntityReferenceKey =
      options.allowExternalEntityKey === true &&
      this.selectionCoveredByEntityKey(scope.service, scope.typeName, selection);

    if (canResolve || isEntityReferenceKey) {
      mergeFieldIntoList(scope.selections, selection);
      if (canResolve) {
        this.processRequirementsForSelection(
          scope,
          [selection],
          scope.service,
          scope.unit,
          stack,
        );
      }
      return;
    }

    const owner = this.supergraph.findServiceForSelection(scope.typeName, [selection]);
    if (!owner) {
      const leafPaths = selectionPaths([selection]);
      throw new PlanningError(
        "UNREACHABLE_FIELD",
        `Required field path "${leafPaths.map((path) => `${scope.typeName}.${path.join(".")}`).join(", ")}" ` +
          `has no resolving subgraph.`,
      );
    }

    const ownerUnit = this.getEntityUnit(scope, owner, scope.typeName, stack);
    if (ownerUnit === requester) {
      throw new PlanningError(
        "UNREACHABLE_FIELD",
        `Required field "${scope.typeName}.${selection.name}" must be resolved before entering "${requester.subgraph}".`,
      );
    }
    requester.dependencies.add(ownerUnit);
    mergeFieldIntoList(ownerUnit.selections, selection);
    this.processRequirementsForSelection(scope, [selection], owner, ownerUnit, stack);
  }

  private selectionCoveredByEntityKey(
    service: string,
    typeName: string,
    selection: FieldNode,
  ): boolean {
    const key = this.supergraph.getEntityKey(service, typeName);
    if (!key) {
      return false;
    }
    const selectedPaths = selectionPaths([selection]);
    return selectedPaths.every((path) =>
      key.paths.some(
        (keyPath) =>
          keyPath.length === path.length &&
          keyPath.every((segment, index) => segment === path[index]),
      ),
    );
  }

  private processRequirementsForSelection(
    scope: Scope,
    selections: readonly FieldNode[],
    service: string,
    owningUnit: FetchUnit,
    stack: string[],
  ): void {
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

  private assertNoRequiresCycles(): void {
    const visiting = new Set<string>();
    const visited = new Set<string>();
    const stack: string[] = [];

    const visit = (service: string, typeName: string, fieldName: string): void => {
      const identity = `${service}.${typeName}.${fieldName}`;
      if (visiting.has(identity)) {
        const start = stack.indexOf(identity);
        throw new PlanningError(
          "REQUIRES_CYCLE",
          `Cyclic @requires dependency: ${[...stack.slice(start), identity].join(" -> ")}.`,
        );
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

  private assertNoUnitCycles(): void {
    const state = new Map<FetchUnit, "visiting" | "done">();
    const stack: FetchUnit[] = [];

    const visit = (unit: FetchUnit): void => {
      const current = state.get(unit);
      if (current === "done") {
        return;
      }
      if (current === "visiting") {
        const start = stack.indexOf(unit);
        const cycle = [...stack.slice(start), unit].map(
          (entry) => `${entry.subgraph}@${entry.path.join(".") || "<root>"}`,
        );
        throw new PlanningError(
          "REQUIRES_CYCLE",
          `Cyclic plan dependency caused by @requires: ${cycle.join(" -> ")}.`,
        );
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

  private scheduleUnits(): PlanNode {
    const emitted = new Set<FetchUnit>();
    const levels: FetchUnit[][] = [];
    let remaining = [...this.units];

    while (remaining.length > 0) {
      const ready = remaining.filter((unit) =>
        [...unit.dependencies].every((dependency) => emitted.has(dependency)),
      );
      if (ready.length === 0) {
        throw new PlanningError(
          "REQUIRES_CYCLE",
          `Cyclic fetch dependency: ${remaining.map((unit) => `${unit.subgraph}@${unit.path.join(".") || "<root>"}`).join(", ")}.`,
        );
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
      return nodes.length === 1 ? nodes[0] : { kind: "Parallel", nodes } satisfies ParallelPlan;
    });

    if (levelNodes.length === 0) {
      return { kind: "Sequence", nodes: [] };
    }
    if (levelNodes.length === 1) {
      return levelNodes[0];
    }
    return { kind: "Sequence", nodes: levelNodes };
  }

  private toPlanNode(unit: FetchUnit): PlanNode {
    const selections = ensureNonEmptySelection(unit.selections);
    const fetch: FetchPlan = {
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

function normalizeInput(input: QueryInput, operationName?: string): NormalizedQuery {
  if (typeof input === "string") {
    return normalizeQuery(parseQuery(input), operationName);
  }
  if ((input as QueryDocument).kind === "Document") {
    return normalizeQuery(input as QueryDocument, operationName);
  }
  return input as NormalizedQuery;
}

function pathKey(path: readonly string[]): string {
  return path.length === 0 ? "." : path.join(".");
}

function samePath(left: readonly string[], right: readonly string[]): boolean {
  return left.length === right.length && left.every((segment, index) => segment === right[index]);
}

function buildProvidedTree(selections: readonly FieldNode[]): Map<string, ProvidedNode> {
  const tree = new Map<string, ProvidedNode>();
  for (const selection of selections) {
    tree.set(selection.name, {
      field: selection,
      children: buildProvidedTree(
        selection.selectionSet.filter((child): child is FieldNode => child.kind === "Field"),
      ),
    });
  }
  return tree;
}

function ensureNonEmptySelection(selections: FieldNode[]): FieldNode[] {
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

function renderRootQuery(selections: readonly FieldNode[]): string {
  return `query { ${renderSelectionSet(selections)} }`;
}

function renderEntityQuery(typeName: string, selections: readonly FieldNode[]): string {
  return `query($representations: [_Any!]!) { _entities(representations: $representations) { ... on ${typeName} { ${renderSelectionSet(selections)} } } }`;
}

export function planQuery(
  supergraph: Supergraph,
  query: QueryInput,
  options?: PlanOptions,
): PlanNode {
  return new QueryPlanner(supergraph).plan(query, options);
}

export function walkPlan(node: PlanNode, visitor: (node: PlanNode) => void): void {
  visitor(node);
  if (node.kind === "Sequence" || node.kind === "Parallel") {
    for (const child of node.nodes) {
      walkPlan(child, visitor);
    }
  } else if (node.kind === "Flatten") {
    walkPlan(node.node, visitor);
  }
}

export function collectFetches(node: PlanNode): FetchPlan[] {
  const fetches: FetchPlan[] = [];
  walkPlan(node, (candidate) => {
    if (candidate.kind === "Fetch") {
      fetches.push(candidate);
    }
  });
  return fetches;
}

export function planToJSON(node: PlanNode): Record<string, unknown> {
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

export function assertNoDuplicateFetches(plan: PlanNode): void {
  const seen = new Set<string>();
  for (const fetch of collectFetches(plan)) {
    const key = `${fetch.subgraph}|${fetch.path.join(".")}|${fetch.typeName}`;
    if (seen.has(key)) {
      throw new Error(`Duplicate fetch for ${key}.`);
    }
    seen.add(key);
  }
}

export function fetchOutputPaths(fetch: FetchPlan): string[][] {
  return selectionPaths(fetch.selections);
}

export function hasField(fetch: FetchPlan, path: string[]): boolean {
  return fetch.selections.some((selection) => {
    if (selection.name !== path[0] && responseKey(selection) !== path[0]) {
      return false;
    }
    if (path.length === 1) {
      return true;
    }
    const child = selection.selectionSet.find(
      (candidate): candidate is FieldNode =>
        candidate.kind === "Field" && (candidate.name === path[1] || responseKey(candidate) === path[1]),
    );
    return child !== undefined;
  });
}

export function canonicalSelection(field: FieldNode): string {
  return fieldIdentity(field);
}

export function entityKeyFor(
  supergraph: Supergraph,
  service: string,
  typeName: string,
): KeyDefinition | undefined {
  return supergraph.getEntityKey(service, typeName);
}
