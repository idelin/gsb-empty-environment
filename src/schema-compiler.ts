import type {
  JsonScalar,
  SchemaDefinition,
  SchemaTypeName,
} from './types.ts';

export interface CompiledObjectConstraint {
  properties: Readonly<Record<string, number>>;
  required: readonly string[];
  additional:
    | { kind: 'forbid' }
    | { kind: 'allow'; schemaId: number }
    | { kind: 'wildcard' };
  allowedKeys: ReadonlySet<string> | null;
  forbiddenKeys: ReadonlySet<string>;
}

export interface CompiledArrayConstraint {
  tuple: readonly number[];
  itemSchemaId: number | null;
  additional:
    | { kind: 'forbid' }
    | { kind: 'allow'; schemaId: number }
    | { kind: 'wildcard' };
  minItems: number | null;
  maxItems: number | null;
}

export interface CompiledNumberConstraint {
  integer: boolean;
  minimum: number | null;
  maximum: number | null;
  exclusiveMinimum: boolean;
  exclusiveMaximum: boolean;
  exclusiveMinimumValue: number | null;
  exclusiveMaximumValue: number | null;
  multipleOf: number | null;
}

export interface CompiledStringConstraint {
  minLength: number | null;
  maxLength: number | null;
}

export interface CompiledUnionConstraint {
  kind: 'oneOf' | 'anyOf';
  branches: readonly number[];
}

export interface CompiledSchema {
  id: number;
  schema: SchemaDefinition;
  types: readonly SchemaTypeName[] | null;
  constValue: JsonScalar | undefined;
  enumValues: readonly JsonScalar[] | null;
  object: CompiledObjectConstraint | null;
  array: CompiledArrayConstraint | null;
  number: CompiledNumberConstraint | null;
  string: CompiledStringConstraint | null;
  union: CompiledUnionConstraint | null;
  allOf: readonly number[];
}

function asStringArray(value: unknown): readonly string[] {
  return Array.isArray(value)
    ? value.filter((item): item is string => typeof item === 'string')
    : [];
}

function finiteNumber(value: unknown): number | null {
  return typeof value === 'number' && Number.isFinite(value) ? value : null;
}

export function jsonKind(value: JsonScalar): SchemaTypeName {
  if (value === null) return 'null';
  if (typeof value === 'number') return 'number';
  if (typeof value === 'boolean') return 'boolean';
  return 'string';
}

export class SchemaCompiler {
  readonly nodes: CompiledSchema[] = [];
  private readonly cache = new Map<SchemaDefinition, number>();
  private nextId = 0;

  compile(root: SchemaDefinition): number {
    return this.visit(root);
  }

  get(id: number): CompiledSchema {
    const node = this.nodes[id];
    if (!node) throw new Error(`Unknown compiled schema id: ${id}`);
    return node;
  }

  private visit(schema: SchemaDefinition): number {
    if (schema === null || typeof schema !== 'object' || Array.isArray(schema)) {
      throw new TypeError('Schema must be a plain object');
    }
    const cached = this.cache.get(schema);
    if (cached !== undefined) return cached;

    const id = this.nextId++;
    this.cache.set(schema, id);

    const explicitTypes = Array.isArray(schema.type)
      ? schema.type.filter((type): type is SchemaTypeName => typeof type === 'string')
      : typeof schema.type === 'string'
        ? [schema.type]
        : [];

    const inferredTypes: SchemaTypeName[] = [...explicitTypes];
    const hasObjectKeywords =
      schema.properties !== undefined ||
      schema.required !== undefined ||
      schema.additionalProperties !== undefined ||
      schema.allowedProperties !== undefined ||
      schema.forbiddenProperties !== undefined;
    const hasArrayKeywords =
      schema.items !== undefined ||
      schema.prefixItems !== undefined ||
      schema.minItems !== undefined ||
      schema.maxItems !== undefined ||
      schema.additionalItems !== undefined;
    const hasNumberKeywords =
      schema.minimum !== undefined ||
      schema.maximum !== undefined ||
      schema.exclusiveMinimum !== undefined ||
      schema.exclusiveMaximum !== undefined ||
      schema.multipleOf !== undefined;
    const hasStringKeywords =
      schema.minLength !== undefined || schema.maxLength !== undefined;

    if (explicitTypes.length === 0) {
      if (hasObjectKeywords) inferredTypes.push('object');
      if (hasArrayKeywords) inferredTypes.push('array');
      if (hasNumberKeywords) inferredTypes.push('number');
      if (hasStringKeywords) inferredTypes.push('string');
    }

    const properties: Record<string, number> = {};
    if (schema.properties && typeof schema.properties === 'object') {
      for (const [key, child] of Object.entries(schema.properties)) {
        properties[key] = this.visit(child);
      }
    }

    let additional: CompiledObjectConstraint['additional'] = { kind: 'wildcard' };
    if (schema.additionalProperties === false) {
      additional = { kind: 'forbid' };
    } else if (schema.additionalProperties && typeof schema.additionalProperties === 'object') {
      additional = { kind: 'allow', schemaId: this.visit(schema.additionalProperties) };
    }

    const allowedKeys =
      Array.isArray(schema.allowedProperties) && schema.allowedProperties.length > 0
        ? new Set(asStringArray(schema.allowedProperties))
        : null;
    const forbiddenKeys = new Set(asStringArray(schema.forbiddenProperties));

    const objectConstraint: CompiledObjectConstraint | null =
      hasObjectKeywords || explicitTypes.includes('object')
        ? {
            properties,
            required: asStringArray(schema.required),
            additional,
            allowedKeys,
            forbiddenKeys,
          }
        : null;

    const tuple: number[] = [];
    if (Array.isArray(schema.prefixItems)) {
      for (const item of schema.prefixItems) tuple.push(this.visit(item));
    }
    let itemSchemaId: number | null = null;
    if (Array.isArray(schema.items)) {
      for (const item of schema.items) tuple.push(this.visit(item));
    } else if (schema.items && typeof schema.items === 'object') {
      itemSchemaId = this.visit(schema.items);
    }

    let arrayAdditional: CompiledArrayConstraint['additional'] = { kind: 'wildcard' };
    if (schema.additionalItems === false) {
      arrayAdditional = { kind: 'forbid' };
    } else if (schema.additionalItems && typeof schema.additionalItems === 'object') {
      arrayAdditional = { kind: 'allow', schemaId: this.visit(schema.additionalItems) };
    } else if (Array.isArray(schema.items) && schema.additionalItems === undefined) {
      // Draft-07 tuple forms allow extra items by default.
      arrayAdditional = { kind: 'wildcard' };
    }

    const arrayConstraint: CompiledArrayConstraint | null =
      hasArrayKeywords || explicitTypes.includes('array')
        ? {
            tuple,
            itemSchemaId,
            additional: arrayAdditional,
            minItems: finiteNumber(schema.minItems),
            maxItems: finiteNumber(schema.maxItems),
          }
        : null;

    const exclusiveMinimum =
      typeof schema.exclusiveMinimum === 'number'
        ? { value: schema.exclusiveMinimum, asBoolean: true }
        : schema.exclusiveMinimum === true
          ? { value: schema.minimum, asBoolean: false }
          : null;
    const exclusiveMaximum =
      typeof schema.exclusiveMaximum === 'number'
        ? { value: schema.exclusiveMaximum, asBoolean: true }
        : schema.exclusiveMaximum === true
          ? { value: schema.maximum, asBoolean: false }
          : null;

    const numberConstraint: CompiledNumberConstraint | null =
      hasNumberKeywords || explicitTypes.includes('number') || explicitTypes.includes('integer')
        ? {
            integer: explicitTypes.includes('integer'),
            minimum: finiteNumber(schema.minimum),
            maximum: finiteNumber(schema.maximum),
            exclusiveMinimum: exclusiveMinimum !== null,
            exclusiveMaximum: exclusiveMaximum !== null,
            exclusiveMinimumValue: exclusiveMinimum?.value ?? null,
            exclusiveMaximumValue: exclusiveMaximum?.value ?? null,
            multipleOf: finiteNumber(schema.multipleOf),
          }
        : null;

    const stringConstraint: CompiledStringConstraint | null =
      hasStringKeywords || explicitTypes.includes('string')
        ? {
            minLength: finiteNumber(schema.minLength),
            maxLength: finiteNumber(schema.maxLength),
          }
        : null;

    let union: CompiledUnionConstraint | null = null;
    if (Array.isArray(schema.oneOf) && schema.oneOf.length > 0) {
      union = {
        kind: 'oneOf',
        branches: schema.oneOf.map((branch) => this.visit(branch)),
      };
    } else if (Array.isArray(schema.anyOf) && schema.anyOf.length > 0) {
      union = {
        kind: 'anyOf',
        branches: schema.anyOf.map((branch) => this.visit(branch)),
      };
    }

    const allOf = Array.isArray(schema.allOf)
      ? schema.allOf.map((branch) => this.visit(branch))
      : [];

    const node: CompiledSchema = {
      id,
      schema,
      types: inferredTypes.length > 0 ? [...new Set(inferredTypes)] : null,
      constValue:
        schema.const === undefined ? undefined : (schema.const as JsonScalar),
      enumValues: Array.isArray(schema.enum)
        ? (schema.enum.filter(
            (value): value is JsonScalar =>
              value === null ||
              typeof value === 'string' ||
              typeof value === 'number' ||
              typeof value === 'boolean',
          ) as readonly JsonScalar[])
        : null,
      object: objectConstraint,
      array: arrayConstraint,
      number: numberConstraint,
      string: stringConstraint,
      union,
      allOf,
    };
    this.nodes[id] = node;
    return id;
  }
}

export function schemaAllowsJsonKind(node: CompiledSchema, kind: SchemaTypeName): boolean {
  if (node.types) {
    if (node.types.includes(kind)) return true;
    if (kind === 'number' && node.types.includes('integer')) return true;
    return false;
  }
  if (node.constValue !== undefined) return jsonKind(node.constValue) === kind;
  if (node.enumValues) return node.enumValues.some((value) => jsonKind(value) === kind);
  return true;
}

export function jsonLiteralPrefix(value: JsonScalar): string {
  if (value === null) return 'null';
  if (typeof value === 'boolean') return value ? 'true' : 'false';
  if (typeof value === 'number') return String(value);
  return JSON.stringify(value);
}
