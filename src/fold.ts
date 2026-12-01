/**
 * Scope-free constant folding used to reconstruct obfuscated property keys.
 *
 * Covers cooked string literals (Unicode escapes are already decoded by the
 * lexer), `+` concatenation, template literals with constant substitutions,
 * array literals, `Array#join`, and simple unary/arithmetic folds.
 *
 * Returns `undefined` when the expression cannot be fully constant-folded.
 */

import type { ExpressionNode } from './ast.ts';

export type ConstValue = string | number | boolean | null | ConstValue[];

function isPrimitive(value: ConstValue): value is string | number | boolean | null {
  return value === null || typeof value === 'string' ||
    typeof value === 'number' || typeof value === 'boolean';
}

function toDisplayString(value: ConstValue): string {
  if (Array.isArray(value)) return value.map(toDisplayString).join(',');
  if (value === null) return 'null';
  if (typeof value === 'boolean') return value ? 'true' : 'false';
  return String(value);
}

function looseAdd(left: ConstValue, right: ConstValue): ConstValue {
  if (Array.isArray(left) || Array.isArray(right)) {
    return toDisplayString(left) + toDisplayString(right);
  }
  if (typeof left === 'string' || typeof right === 'string') {
    return toDisplayString(left) + toDisplayString(right);
  }
  const ln = left === null ? 0 : Number(left);
  const rn = right === null ? 0 : Number(right);
  return ln + rn;
}

/**
 * Fold an expression to a compile-time constant. Arrays are supported so that
 * `['__pro', 'to__'].join('')` can be evaluated.
 */
export function constantFold(node: ExpressionNode): ConstValue | undefined {
  switch (node.type) {
    case 'Literal': {
      if (node.literalKind === 'string' || node.literalKind === 'number' ||
          node.literalKind === 'boolean' || node.literalKind === 'null') {
        return node.value as string | number | boolean | null;
      }
      return undefined;
    }
    case 'TemplateLiteral': {
      let result = '';
      for (let i = 0; i < node.quasis.length; i += 1) {
        result += node.quasis[i];
        if (i < node.expressions.length) {
          const sub = constantFold(node.expressions[i]);
          if (sub === undefined) return undefined;
          result += toDisplayString(sub);
        }
      }
      return result;
    }
    case 'BinaryExpression': {
      const left = constantFold(node.left);
      const right = constantFold(node.right);
      if (left === undefined || right === undefined) return undefined;
      switch (node.operator) {
        case '+': return looseAdd(left, right);
        case '-': return Number(left) - Number(right);
        case '*': return Number(left) * Number(right);
        case '/': return Number(left) / Number(right);
        case '%': return Number(left) % Number(right);
        case '**': return Number(left) ** Number(right);
        case '==': return Number(left) == Number(right) || toDisplayString(left) == toDisplayString(right);
        case '===': return left === right || (Number.isNaN(Number(left)) && Number.isNaN(Number(right)));
        case '!==': return !(left === right);
        case '!=': return !((Number(left) == Number(right)) || toDisplayString(left) == toDisplayString(right));
        case '<': return Number(left) < Number(right);
        case '>': return Number(left) > Number(right);
        case '<=': return Number(left) <= Number(right);
        case '>=': return Number(left) >= Number(right);
        case '&': return Number(left) & Number(right);
        case '|': return Number(left) | Number(right);
        case '^': return Number(left) ^ Number(right);
        case '<<': return Number(left) << Number(right);
        case '>>': return Number(left) >> Number(right);
        case '>>>': return Number(left) >>> Number(right);
        default: return undefined;
      }
    }
    case 'LogicalExpression': {
      const left = constantFold(node.left);
      if (left === undefined) return undefined;
      if (node.operator === '&&') {
        if (!left) return left;
        return constantFold(node.right);
      }
      if (node.operator === '||') {
        if (left) return left;
        return constantFold(node.right);
      }
      if (left !== null && left !== undefined && left !== false && left !== 0 && left !== '') {
        return left;
      }
      return constantFold(node.right);
    }
    case 'ConditionalExpression': {
      const test = constantFold(node.test);
      if (typeof test !== 'boolean') return undefined;
      return constantFold(test ? node.consequent : node.alternate);
    }
    case 'UnaryExpression': {
      const argument = constantFold(node.argument);
      if (argument === undefined) return undefined;
      switch (node.operator) {
        case '-': return -Number(argument);
        case '+': return Number(argument);
        case '!': return !argument;
        case '~': return ~Number(argument);
        case 'typeof': return typeof argument;
        case 'void': return undefined;
        default: return undefined;
      }
    }
    case 'ArrayExpression': {
      const items: ConstValue[] = [];
      for (const element of node.elements) {
        if (element === null) return undefined;
        const folded = constantFold(element);
        if (folded === undefined) return undefined;
        items.push(folded);
      }
      return items;
    }
    case 'CallExpression':
      return foldCall(node);
    case 'Identifier': {
      if (node.name === 'undefined') return undefined;
      return undefined;
    }
    default:
      return undefined;
  }
}

function foldCall(node: Extract<ExpressionNode, { type: 'CallExpression' }>): ConstValue | undefined {
  // Array#join on a constant array.
  if (node.callee.type === 'MemberExpression' &&
      !node.callee.computed &&
      node.callee.property.type === 'Identifier' &&
      node.callee.property.name === 'join') {
    const receiver = constantFold(node.callee.object);
    if (!Array.isArray(receiver)) return undefined;
    let separator = ',';
    if (node.args.length > 0) {
      const sep = constantFold(node.args[0]);
      if (typeof sep !== 'string') return undefined;
      separator = sep;
    }
    return receiver.map((item) => (typeof item === 'string' ? item : toDisplayString(item))).join(separator);
  }
  // String(value) / Number(value) / Boolean(value) on constants.
  if (node.callee.type === 'Identifier' && node.args.length === 1) {
    const arg = constantFold(node.args[0]);
    if (arg === undefined) return undefined;
    if (node.callee.name === 'String') return toDisplayString(arg);
    if (node.callee.name === 'Number') return Number(arg);
    if (node.callee.name === 'Boolean') return Boolean(arg);
  }
  // String.fromCharCode(...codes)
  if (node.callee.type === 'MemberExpression' &&
      !node.callee.computed &&
      node.callee.object.type === 'Identifier' &&
      node.callee.object.name === 'String' &&
      node.callee.property.type === 'Identifier' &&
      node.callee.property.name === 'fromCharCode') {
    let result = '';
    for (const arg of node.args) {
      const code = constantFold(arg);
      if (typeof code !== 'number') return undefined;
      result += String.fromCharCode(code);
    }
    return result;
  }
  return undefined;
}

/** Fold only when the result is a string; returns undefined otherwise. */
export function foldString(node: ExpressionNode): string | undefined {
  const value = constantFold(node);
  if (value === undefined) return undefined;
  if (typeof value === 'string') return value;
  if (typeof value === 'number' || typeof value === 'boolean') {
    // Numeric keys such as `a[1]` are valid property keys too.
    return String(value);
  }
  if (value === null) return 'null';
  if (Array.isArray(value)) {
    return value.map((item) => (typeof item === 'string' ? item : toDisplayString(item))).join(',');
  }
  return undefined;
}
