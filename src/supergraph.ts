import {
  namedType,
  parseSelectionSet,
  type FieldNode,
  type SelectionNode,
  selectionPaths,
} from "./ast.ts";
import { SupergraphValidationError } from "./errors.ts";

export interface KeyDefinitionInput {
  fields: string;
  resolvable?: boolean;
}

export type KeyDeclaration =
  | string
  | KeyDefinitionInput
  | Array<string | KeyDefinitionInput>;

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

export type FieldResolver = (
  parent: Record<string, unknown>,
  context: {
    subgraph: string;
    field: string;
    typeName: string;
    representation?: Record<string, unknown>;
    variables: Record<string, unknown>;
  },
) => unknown;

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
export type EntityTable =
  | EntityRecord[]
  | ((representation: EntityRecord) => EntityRecord | null | Promise<EntityRecord | null>);

export interface SubgraphData {
  Query?: Record<string, unknown> | ((context: { variables: Record<string, unknown> }) => Record<string, unknown>);
  [typeName: string]: unknown;
}

const BUILTIN_SCALARS = new Set(["String", "ID", "Int", "Float", "Boolean"]);

export class Supergraph {
  readonly subgraphs: Map<string, Subgraph>;
  readonly data: Record<string, SubgraphData>;
  private readonly typeNames = new Set<string>(BUILTIN_SCALARS);

  constructor(input: SupergraphInput) {
    this.subgraphs = new Map();
    this.data = { ...(input.data ?? {}) };

    const definitions = Array.isArray(input.subgraphs)
      ? input.subgraphs
      : Object.entries(input.subgraphs).map(([name, definition]) => ({ ...definition, name }));

    if (definitions.length === 0) {
      throw new SupergraphValidationError("A supergraph must contain at least one subgraph.");
    }

    for (const definition of definitions) {
      if (!definition.name) {
        throw new SupergraphValidationError("Every subgraph must have a non-empty name.");
      }
      if (this.subgraphs.has(definition.name)) {
        throw new SupergraphValidationError(`Duplicate subgraph "${definition.name}".`);
      }
      const subgraph: Subgraph = {
        name: definition.name,
        types: normalizeTypes(definition.name, definition.types),
        data: definition.data ?? input.data?.[definition.name],
      };
      if (definition.data && input.data?.[definition.name]) {
        subgraph.data = { ...input.data[definition.name], ...definition.data };
      }
      this.subgraphs.set(subgraph.name, subgraph);
      for (const typeName of Object.keys(subgraph.types)) {
        this.typeNames.add(typeName);
      }
    }

    this.validateMetadata();
  }

  get subgraphNames(): string[] {
    return [...this.subgraphs.keys()];
  }

  getTypeNames(): string[] {
    return [...this.typeNames].sort();
  }

  getSubgraph(name: string): Subgraph | undefined {
    return this.subgraphs.get(name);
  }

  requireSubgraph(name: string): Subgraph {
    const subgraph = this.subgraphs.get(name);
    if (!subgraph) {
      throw new SupergraphValidationError(`Unknown subgraph "${name}".`);
    }
    return subgraph;
  }

  getTypeDefinition(subgraphName: string, typeName: string): TypeDefinition | undefined {
    return this.subgraphs.get(subgraphName)?.types[typeName];
  }

  getFieldDefinition(subgraphName: string, typeName: string, fieldName: string): FieldDefinition | undefined {
    return this.getTypeDefinition(subgraphName, typeName)?.fields[fieldName];
  }

  getFieldType(subgraphName: string, typeName: string, fieldName: string): string | undefined {
    return this.getFieldDefinition(subgraphName, typeName, fieldName)?.type;
  }

  getGlobalFieldType(typeName: string, fieldName: string): string | undefined {
    for (const subgraph of this.subgraphs.values()) {
      const field = subgraph.types[typeName]?.fields[fieldName];
      if (field && !field.external) {
        return field.type;
      }
    }
    for (const subgraph of this.subgraphs.values()) {
      const field = subgraph.types[typeName]?.fields[fieldName];
      if (field) {
        return field.type;
      }
    }
    return undefined;
  }

  candidatesForField(typeName: string, fieldName: string): string[] {
    const candidates: string[] = [];
    for (const subgraph of this.subgraphs.values()) {
      const field = subgraph.types[typeName]?.fields[fieldName];
      if (field && !field.external) {
        candidates.push(subgraph.name);
      }
    }
    return candidates;
  }

  canResolveField(subgraphName: string, typeName: string, fieldName: string): boolean {
    if (fieldName === "__typename") {
      return true;
    }
    const field = this.getFieldDefinition(subgraphName, typeName, fieldName);
    return field !== undefined && !field.external;
  }

  canResolveSelections(subgraphName: string, typeName: string, selections: readonly SelectionNode[]): boolean {
    for (const selection of selections) {
      if (selection.kind !== "Field") {
        return false;
      }
      if (selection.name === "__typename") {
        continue;
      }
      const field = this.getFieldDefinition(subgraphName, typeName, selection.name);
      if (!field || field.external) {
        return false;
      }
      if (selection.selectionSet.length > 0) {
        const childType = namedType(field.type);
        if (!this.canResolveSelections(subgraphName, childType, selection.selectionSet)) {
          return false;
        }
      }
    }
    return true;
  }

  findServiceForSelection(typeName: string, selections: readonly SelectionNode[]): string | undefined {
    const firstField = selections.find((selection): selection is FieldNode => selection.kind === "Field");
    if (!firstField) {
      return undefined;
    }
    for (const service of this.candidatesForField(typeName, firstField.name)) {
      if (this.canResolveSelections(service, typeName, selections)) {
        return service;
      }
    }
    return undefined;
  }

  /** Returns the first resolvable key, optionally constrained to a service. */
  getEntityKey(subgraphName: string, typeName: string): KeyDefinition | undefined {
    return this.getTypeDefinition(subgraphName, typeName)?.keys.find((key) => key.resolvable);
  }

  hasEntityKey(subgraphName: string, typeName: string): boolean {
    return this.getEntityKey(subgraphName, typeName) !== undefined;
  }

  /** Field names are returned as dotted paths; nested key fields remain distinct paths. */
  keyFieldPaths(subgraphName: string, typeName: string): string[][] {
    return this.getEntityKey(subgraphName, typeName)?.paths ?? [];
  }

  allTypeNames(): string[] {
    return [...this.typeNames];
  }

  typeFields(typeName: string): Map<string, string> {
    const fields = new Map<string, string>();
    for (const subgraph of this.subgraphs.values()) {
      const type = subgraph.types[typeName];
      if (!type) {
        continue;
      }
      for (const [fieldName, field] of Object.entries(type.fields)) {
        if (!fields.has(fieldName) || field.external === false) {
          fields.set(fieldName, field.type);
        }
      }
    }
    return fields;
  }

  private validateMetadata(): void {
    for (const subgraph of this.subgraphs.values()) {
      for (const [typeName, type] of Object.entries(subgraph.types)) {
        if (!typeName || !/^[_A-Za-z][_0-9A-Za-z]*$/.test(typeName)) {
          throw new SupergraphValidationError(`Invalid type name "${typeName}" in subgraph "${subgraph.name}".`);
        }
        for (const key of type.keys) {
          this.assertSelectionExists(subgraph.name, typeName, key.selections, `@key on ${typeName}`);
        }
        for (const [fieldName, field] of Object.entries(type.fields)) {
          if (!/^[_A-Za-z][_0-9A-Za-z]*$/.test(fieldName)) {
            throw new SupergraphValidationError(
              `Invalid field name "${fieldName}" on ${typeName} in subgraph "${subgraph.name}".`,
            );
          }
          if (!field.type) {
            throw new SupergraphValidationError(
              `Field ${typeName}.${fieldName} in subgraph "${subgraph.name}" has no type.`,
            );
          }
          const fieldTypeName = namedType(field.type);
          if (!this.typeNames.has(fieldTypeName)) {
            throw new SupergraphValidationError(
              `Field ${typeName}.${fieldName} in subgraph "${subgraph.name}" references unknown type "${fieldTypeName}".`,
            );
          }
          if (field.requiresSelections.length > 0) {
            this.assertSelectionExists(subgraph.name, typeName, field.requiresSelections, `@requires on ${typeName}.${fieldName}`);
          }
          if (field.providesSelections.length > 0) {
            this.assertSelectionExists(
              subgraph.name,
              fieldTypeName,
              field.providesSelections,
              `@provides on ${typeName}.${fieldName}`,
            );
          }
        }
      }
    }
  }

  private assertSelectionExists(
    subgraphName: string,
    parentTypeName: string,
    selections: readonly SelectionNode[],
    directiveLabel: string,
  ): void {
    let currentType = parentTypeName;
    for (const selection of selections) {
      if (selection.kind !== "Field" || selection.name === "__typename") {
        throw new SupergraphValidationError(`${directiveLabel} may only contain named fields.`);
      }
      if (selection.arguments.length > 0) {
        throw new SupergraphValidationError(`${directiveLabel} must not use field arguments.`);
      }
      const fieldParentType = currentType;
      const fieldType =
        this.getFieldDefinition(subgraphName, fieldParentType, selection.name)?.type ??
        this.getGlobalFieldType(fieldParentType, selection.name);
      if (!fieldType) {
        throw new SupergraphValidationError(
          `${directiveLabel} references unknown field "${currentType}.${selection.name}".`,
        );
      }
      const childType = namedType(fieldType);
      if (selection.selectionSet.length > 0) {
        this.assertSelectionExists(subgraphName, childType, selection.selectionSet, directiveLabel);
      }
    }
  }
}

function normalizeTypes(
  subgraphName: string,
  types: Record<string, TypeDefinitionInput>,
): Record<string, TypeDefinition> {
  const result: Record<string, TypeDefinition> = {};
  for (const [typeName, typeInput] of Object.entries(types)) {
    const keyDeclaration = typeInput.keys ?? typeInput.key;
    const keys = normalizeKeys(subgraphName, typeName, keyDeclaration);
    const fields: Record<string, FieldDefinition> = {};
    for (const [fieldName, fieldInput] of Object.entries(typeInput.fields)) {
      const field = normalizeField(subgraphName, typeName, fieldName, fieldInput);
      if (fields[fieldName]) {
        throw new SupergraphValidationError(
          `Duplicate field ${typeName}.${fieldName} in subgraph "${subgraphName}".`,
        );
      }
      fields[fieldName] = field;
    }
    result[typeName] = { name: typeName, keys, fields };
  }
  return result;
}

function normalizeKeys(
  subgraphName: string,
  typeName: string,
  declaration: KeyDeclaration | undefined,
): KeyDefinition[] {
  if (declaration === undefined) {
    return [];
  }
  const entries = Array.isArray(declaration) ? declaration : [declaration];
  return entries.map((entry, index) => {
    const normalized = typeof entry === "string" ? { fields: entry } : entry;
    if (!normalized.fields || normalized.fields.trim() === "") {
      throw new SupergraphValidationError(
        `Empty @key for ${typeName} in subgraph "${subgraphName}"${index > 0 ? ` at index ${index}` : ""}.`,
      );
    }
    const selections = parseSelectionSet(normalized.fields);
    return {
      fields: normalized.fields,
      resolvable: normalized.resolvable !== false,
      selections,
      paths: selectionPaths(selections),
    };
  });
}

function normalizeField(
  subgraphName: string,
  typeName: string,
  fieldName: string,
  input: FieldInput,
): FieldDefinition {
  const normalized = typeof input === "string" ? { type: input } : input;
  if (!normalized.type) {
    throw new SupergraphValidationError(
      `Field ${typeName}.${fieldName} in subgraph "${subgraphName}" must declare a type.`,
    );
  }
  const requiresSelections =
    normalized.requires !== undefined ? parseSelectionSet(normalized.requires) : [];
  const providesSelections =
    normalized.provides !== undefined ? parseSelectionSet(normalized.provides) : [];
  return {
    name: fieldName,
    type: normalized.type,
    external: normalized.external === true,
    requires: normalized.requires,
    provides: normalized.provides,
    shareable: normalized.shareable === true,
    requiresSelections,
    providesSelections,
    resolver: normalized.resolver,
  };
}

export function defineSupergraph(input: SupergraphInput): Supergraph {
  return new Supergraph(input);
}

export const createSupergraph = defineSupergraph;
