import { GateError, isPlainObject } from './errors.ts';
import type { VariableDefinition, VariableTypeNode } from './graphql.ts';

function typeToString(type: VariableTypeNode): string {
  switch (type.kind) {
    case 'NamedType':
      return type.name;
    case 'ListType':
      return `[${typeToString(type.ofType)}]`;
    case 'NonNullType':
      return `${typeToString(type.ofType)}!`;
  }
}

function matchesNamedType(name: string, value: unknown): boolean {
  switch (name) {
    case 'Int':
      return typeof value === 'number' && Number.isInteger(value);
    case 'Float':
      return typeof value === 'number' && Number.isFinite(value);
    case 'String':
    case 'ID':
      return typeof value === 'string';
    case 'Boolean':
      return typeof value === 'boolean';
    default:
      // 自定义标量/枚举：无 Schema 时无法进一步验证，保守放行。
      return true;
  }
}

function matchesType(type: VariableTypeNode, value: unknown): boolean {
  if (type.kind === 'NonNullType') {
    if (value === null || value === undefined) {
      return false;
    }
    return matchesType(type.ofType, value);
  }
  if (value === null || value === undefined) {
    return true;
  }
  if (type.kind === 'ListType') {
    if (!Array.isArray(value)) {
      return false;
    }
    return value.every((element) => matchesType(type.ofType, element));
  }
  if (type.kind === 'NamedType' && type.name === 'ID') {
    return typeof value === 'string' || Number.isInteger(value);
  }
  return type.kind === 'NamedType' && matchesNamedType(type.name, value);
}

/**
 * 强制变量与查询绑定：
 * 1. `variables` 中出现但操作未声明的变量一律拒绝（防多余变量注入）；
 * 2. 已提供的变量必须符合声明类型（Int/Float/String/ID/Boolean/List/NonNull）。
 */
export function validateVariables(
  definitions: VariableDefinition[],
  variables: unknown,
  entryIndex: number,
): Record<string, unknown> {
  if (variables === undefined || variables === null) {
    return {};
  }
  if (!isPlainObject(variables)) {
    throw new GateError('BAD_REQUEST', 'variables must be an object', { entryIndex });
  }

  const declared = new Map(definitions.map((definition) => [definition.name, definition]));

  for (const key of Object.keys(variables)) {
    const definition = declared.get(key);
    if (definition === undefined) {
      throw new GateError(
        'UNDEFINED_VARIABLE',
        `variable "$${key}" is not declared by the operation`,
        { entryIndex, details: { variable: key } },
      );
    }
    const value = variables[key];
    if (!matchesType(definition.type, value)) {
      throw new GateError(
        'VARIABLE_TYPE_MISMATCH',
        `variable "$${key}" does not match declared type ${typeToString(definition.type)}`,
        {
          entryIndex,
          details: { variable: key, expectedType: typeToString(definition.type) },
        },
      );
    }
  }

  return variables;
}
