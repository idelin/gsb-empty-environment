/**
 * Nested JSONLogic-style rule tree evaluator for the feature governance
 * engine.
 *
 * Supported operators:
 *   - logic:  `if`, `and`, `or`, `!`
 *   - comparisons: `==`, `===`, `!=`, `!==`, `<`, `<=`, `>`, `>=`
 *   - membership / strings: `in`, `starts_with`, `ends_with`
 *   - data:   `var` (dot/bracket nested paths, optional default)
 *   - extensions: `sem_ver` (see ./semver.js) and `fractional` (see
 *     ./fractional.js), plus user-registered operators via
 *     {@link registerRuleOperator}
 *   - fragments: `{ "$ref": "fragment-id" }` resolved against a shared
 *     {@link RefRegistry} (the process-wide {@link globalRefRegistry} by
 *     default), with active-stack cycle detection.
 *
 * The evaluator is pure with respect to its inputs/registry and performs
 * lazy short-circuit evaluation for `if`/`and`/`or` so unchosen branches
 * (and cyclic fragments inside them) are never forced.
 */

import { fractionalOperator } from './fractional.js';
import { semVerRule } from './semver.js';

/**
 * A JSON-compatible rule node: an operator object (`{ "op": [args...] }`),
 * a literal primitive, an array of nodes, or a plain data object. `undefined`
 * values are permitted in object records so inferred nested literal unions
 * (e.g. test fixtures / programmatically built trees) assign cleanly.
 */
export type RuleNode =
  | string
  | number
  | boolean
  | null
  | RuleNode[]
  | { [operator: string]: RuleNode | undefined };

/** Arbitrary request evaluation context (Targeting Key, tenant, attributes). */
export type EvaluationContext = Record<string, unknown>;

/** A map of named reusable rule fragments. */
export type FragmentMap = Readonly<Record<string, RuleNode>>;

export class RuleEvaluationError extends Error {
  readonly code: string;

  constructor(code: string, message: string) {
    super(message);
    this.name = 'RuleEvaluationError';
    this.code = code;
  }
}

export class UnknownOperatorError extends RuleEvaluationError {
  constructor(operator: string) {
    super('UNKNOWN_OPERATOR', `Unknown rule operator: ${operator}`);
    this.name = 'UnknownOperatorError';
  }
}

export class RefNotFoundError extends RuleEvaluationError {
  readonly refId: string;

  constructor(refId: string) {
    super('REF_NOT_FOUND', `$ref fragment not registered: "${refId}"`);
    this.name = 'RefNotFoundError';
    this.refId = refId;
  }
}

export class RefCycleError extends RuleEvaluationError {
  /** The full ref chain including the repeated id, e.g. `["a", "b", "a"]`. */
  readonly cycle: readonly string[];

  constructor(cycle: readonly string[]) {
    super(
      'REF_CYCLE',
      `Cyclic $ref fragment reference detected: ${cycle.join(' -> ')}`,
    );
    this.name = 'RefCycleError';
    this.cycle = cycle;
  }
}

/**
 * Shared registry of named `$ref` fragments. A single global instance is
 * used by {@link evaluateRule} when no registry is supplied, giving the
 * control-plane/sidecar "shared global fragment" semantics.
 */
export class RefRegistry {
  private readonly fragments = new Map<string, RuleNode>();

  constructor(initial?: FragmentMap | RefRegistry) {
    if (initial instanceof RefRegistry) {
      for (const id of initial.ids()) {
        const fragment = initial.get(id);
        if (fragment !== undefined) {
          this.fragments.set(id, fragment);
        }
      }
    } else if (initial) {
      for (const [id, node] of Object.entries(initial)) {
        this.fragments.set(id, node);
      }
    }
  }

  /** Register (or replace) a fragment. Returns `this` for chaining. */
  register(id: string, fragment: RuleNode): this {
    if (typeof id !== 'string' || id.length === 0) {
      throw new RuleEvaluationError('INVALID_REF_ID', 'Fragment id must be a non-empty string');
    }
    this.fragments.set(id, fragment);
    return this;
  }

  get(id: string): RuleNode | undefined {
    return this.fragments.get(id);
  }

  has(id: string): boolean {
    return this.fragments.has(id);
  }

  delete(id: string): boolean {
    return this.fragments.delete(id);
  }

  ids(): string[] {
    return [...this.fragments.keys()];
  }

  get size(): number {
    return this.fragments.size;
  }
}

/** Process-wide shared fragment registry. */
export const globalRefRegistry = new RefRegistry();

export type RuleEvalFn = (node: RuleNode) => unknown;

/**
 * Custom operator handler. Receives the raw (unevaluated) argument node and
 * an `evaluate` callback for recursively evaluating sub-nodes, enabling
 * lazy operators if needed.
 */
export type RuleOperatorHandler = (
  argument: RuleNode,
  context: EvaluationContext,
  evaluate: RuleEvalFn,
) => unknown;

const customOperators = new Map<string, RuleOperatorHandler>();

/** Register a process-wide custom JSONLogic operator (standard library only). */
export function registerRuleOperator(name: string, handler: RuleOperatorHandler): void {
  customOperators.set(name, handler);
}

/** Remove a registered custom operator (mainly useful for tests). */
export function unregisterRuleOperator(name: string): boolean {
  return customOperators.delete(name);
}

interface EvalState {
  readonly registry: RefRegistry;
  readonly activeRefs: string[];
}

function isTruthy(value: unknown): boolean {
  return Boolean(value);
}

/** Resolve a dotted / bracketed path against a context object. */
export function getPath(context: unknown, path: string): unknown {
  if (path === '') {
    return context;
  }
  const segments = path
    .replace(/\[['"]([^'"]+)['"]\]/g, '.$1')
    .replace(/\[(\d+)\]/g, '.$1')
    .split('.')
    .filter((segment) => segment.length > 0);

  let current: unknown = context;
  for (const segment of segments) {
    if (current === null || current === undefined) {
      return undefined;
    }
    current = (current as Record<string | number, unknown>)[segment];
  }
  return current;
}

function strictEqual(left: unknown, right: unknown): boolean {
  return Object.is(left, right);
}

/**
 * JsonLogic-style loose equality for JSON primitives (e.g. `"42" == 42`).
 * Objects/arrays are compared by reference unless both are arrays with equal
 * contents; rule configuration values are normally JSON primitives.
 */
function looseEqual(left: unknown, right: unknown): boolean {
  if (Object.is(left, right)) {
    return true;
  }
  if (left === null || left === undefined || right === null || right === undefined) {
    return left == null && right == null;
  }
  if (
    (typeof left === 'number' || typeof left === 'string' || typeof left === 'boolean') &&
    (typeof right === 'number' || typeof right === 'string' || typeof right === 'boolean')
  ) {
    // Allow numeric/string/boolean cross-type comparison with JS coercion.
    return (left as string | number | boolean) == (right as string | number | boolean);
  }
  if (Array.isArray(left) && Array.isArray(right)) {
    return left.length === right.length && left.every((item, index) => looseEqual(item, right[index]));
  }
  return false;
}

/** JS-style relational ordering; returns NaN when the operands are unorderable. */
function compareOrdered(left: unknown, right: unknown): number {
  if (typeof left === 'number' && typeof right === 'number') {
    return left < right ? -1 : left > right ? 1 : 0;
  }
  if (typeof left === 'string' && typeof right === 'string') {
    return left < right ? -1 : left > right ? 1 : 0;
  }
  const leftNumber = Number(left);
  const rightNumber = Number(right);
  if (Number.isNaN(leftNumber) || Number.isNaN(rightNumber)) {
    return Number.NaN;
  }
  return leftNumber < rightNumber ? -1 : leftNumber > rightNumber ? 1 : 0;
}

function evalArgs(argument: RuleNode, context: EvaluationContext, state: EvalState): unknown[] {
  const list = Array.isArray(argument) ? argument : [argument];
  return list.map((node) => evaluateNode(node, context, state));
}

function applyVar(argument: RuleNode, context: EvaluationContext): unknown {
  let path: unknown;
  let defaultValue: unknown;
  if (Array.isArray(argument)) {
    path = argument[0];
    defaultValue = argument.length > 1 ? argument[1] : undefined;
  } else {
    path = argument;
  }
  if (path === undefined || path === null || path === '') {
    return context;
  }
  if (typeof path !== 'string' && typeof path !== 'number') {
    return defaultValue;
  }
  const resolved = getPath(context, String(path));
  return resolved === undefined ? defaultValue : resolved;
}

function applyRef(argument: RuleNode, context: EvaluationContext, state: EvalState): unknown {
  const refId = Array.isArray(argument) ? String(argument[0]) : String(argument);
  if (state.activeRefs.includes(refId)) {
    throw new RefCycleError([...state.activeRefs, refId]);
  }
  const fragment = state.registry.get(refId);
  if (fragment === undefined) {
    throw new RefNotFoundError(refId);
  }
  state.activeRefs.push(refId);
  try {
    return evaluateNode(fragment, context, state);
  } finally {
    state.activeRefs.pop();
  }
}

function applyIf(argument: RuleNode, context: EvaluationContext, state: EvalState): unknown {
  const args = Array.isArray(argument) ? argument : [argument];

  // Extended branch-table form: { "if": [ [condA, valueA], [condB, valueB], elseValue? ] }
  if (
    args.length > 0 &&
    Array.isArray(args[0]) &&
    args[0].length > 0 &&
    Array.isArray((args[0] as RuleNode[])[0])
  ) {
    const branches = args[0] as RuleNode[][];
    for (const branch of branches) {
      if (branch.length >= 2 && isTruthy(evaluateNode(branch[0], context, state))) {
        return evaluateNode(branch[1], context, state);
      }
    }
    return args.length > 1 ? evaluateNode(args[1], context, state) : undefined;
  }

  const condition = evaluateNode(args[0], context, state);
  if (isTruthy(condition)) {
    return args.length > 1 ? evaluateNode(args[1], context, state) : true;
  }
  return args.length > 2 ? evaluateNode(args[2], context, state) : undefined;
}

function applyAnd(argument: RuleNode, context: EvaluationContext, state: EvalState): unknown {
  const args = Array.isArray(argument) ? argument : [argument];
  let last: unknown = true;
  for (const node of args) {
    last = evaluateNode(node, context, state);
    if (!isTruthy(last)) {
      return last;
    }
  }
  return last;
}

function applyOr(argument: RuleNode, context: EvaluationContext, state: EvalState): unknown {
  const args = Array.isArray(argument) ? argument : [argument];
  let last: unknown = false;
  for (const node of args) {
    last = evaluateNode(node, context, state);
    if (isTruthy(last)) {
      return last;
    }
  }
  return last;
}

function applyIn(needle: unknown, haystack: unknown): boolean {
  if (Array.isArray(haystack)) {
    return haystack.some((item) => strictEqual(item, needle));
  }
  if (typeof haystack === 'string') {
    return haystack.includes(typeof needle === 'string' ? needle : String(needle));
  }
  if (haystack !== null && typeof haystack === 'object') {
    return Object.prototype.hasOwnProperty.call(haystack, needle as PropertyKey);
  }
  return false;
}

function applyStringPrefix(value: unknown, prefix: unknown, kind: 'starts' | 'ends'): boolean {
  if (value === null || value === undefined || prefix === null || prefix === undefined) {
    return false;
  }
  const text = typeof value === 'string' ? value : String(value);
  const needle = typeof prefix === 'string' ? prefix : String(prefix);
  return kind === 'starts' ? text.startsWith(needle) : text.endsWith(needle);
}

function applyOperator(
  operator: string,
  argument: RuleNode,
  context: EvaluationContext,
  state: EvalState,
): unknown {
  switch (operator) {
    case '$ref':
      return applyRef(argument, context, state);
    case 'var':
      return applyVar(argument, context);
    case 'if':
      return applyIf(argument, context, state);
    case 'and':
      return applyAnd(argument, context, state);
    case 'or':
      return applyOr(argument, context, state);
    case '!': {
      const args = evalArgs(argument, context, state);
      return !isTruthy(args[0]);
    }
    case '==': {
      const args = evalArgs(argument, context, state);
      return looseEqual(args[0], args[1]);
    }
    case '===': {
      const args = evalArgs(argument, context, state);
      return strictEqual(args[0], args[1]);
    }
    case '!=': {
      const args = evalArgs(argument, context, state);
      return !looseEqual(args[0], args[1]);
    }
    case '!==': {
      const args = evalArgs(argument, context, state);
      return !strictEqual(args[0], args[1]);
    }
    case '>': {
      const args = evalArgs(argument, context, state);
      return compareOrdered(args[0], args[1]) > 0;
    }
    case '>=': {
      const args = evalArgs(argument, context, state);
      return compareOrdered(args[0], args[1]) >= 0;
    }
    case '<': {
      const args = evalArgs(argument, context, state);
      return compareOrdered(args[0], args[1]) < 0;
    }
    case '<=': {
      const args = evalArgs(argument, context, state);
      return compareOrdered(args[0], args[1]) <= 0;
    }
    case 'in': {
      const args = evalArgs(argument, context, state);
      return applyIn(args[0], args[1]);
    }
    case 'starts_with': {
      const args = evalArgs(argument, context, state);
      return applyStringPrefix(args[0], args[1], 'starts');
    }
    case 'ends_with': {
      const args = evalArgs(argument, context, state);
      return applyStringPrefix(args[0], args[1], 'ends');
    }
    case 'sem_ver': {
      const args = evalArgs(argument, context, state);
      return semVerRule(args);
    }
    case 'fractional': {
      const args = evalArgs(argument, context, state);
      return fractionalOperator(args);
    }
    default: {
      const custom = customOperators.get(operator);
      if (custom) {
        return custom(argument, context, (node) => evaluateNode(node, context, state));
      }
      throw new UnknownOperatorError(operator);
    }
  }
}

function evaluateNode(
  node: RuleNode | undefined,
  context: EvaluationContext,
  state: EvalState,
): unknown {
  if (node === undefined || node === null || typeof node !== 'object') {
    return node;
  }
  if (Array.isArray(node)) {
    return node.map((item) => evaluateNode(item, context, state));
  }

  const entries = Object.entries(node as { [operator: string]: RuleNode });
  if (entries.length === 0) {
    return {};
  }

  // Operator / fragment nodes use a single reserved key.
  if (entries.length === 1) {
    const [operator, argument] = entries[0];
    return applyOperator(operator, argument ?? null, context, state);
  }

  // Plain object literal: recursively resolve any nested operator nodes.
  const result: Record<string, unknown> = {};
  for (const [key, value] of entries) {
    result[key] = evaluateNode(value, context, state);
  }
  return result;
}

/**
 * Evaluate a rule tree against a request context.
 *
 * @param node      the JsonLogic-style rule
 * @param context  request attributes (nested paths supported by `var`)
 * @param registry optional fragment registry / map; defaults to the shared
 *                 process-wide {@link globalRefRegistry}
 */
export function evaluateRule(
  node: RuleNode | undefined,
  context: EvaluationContext = {},
  registry?: RefRegistry | FragmentMap,
): unknown {
  const resolvedRegistry =
    registry === undefined
      ? globalRefRegistry
      : registry instanceof RefRegistry
        ? registry
        : new RefRegistry(registry);
  return evaluateNode(node, context, { registry: resolvedRegistry, activeRefs: [] });
}

/** Evaluate a rule and coerce the result to a boolean (predicate context). */
export function evaluateBoolean(
  node: RuleNode | undefined,
  context: EvaluationContext = {},
  registry?: RefRegistry | FragmentMap,
): boolean {
  return isTruthy(evaluateRule(node, context, registry));
}

/** Deep-check whether a rule tree contains a given operator key. */
export function treeContainsOperator(node: unknown, operator: string): boolean {
  if (node === null || typeof node !== 'object') {
    return false;
  }
  if (Array.isArray(node)) {
    return node.some((item) => treeContainsOperator(item, operator));
  }
  const record = node as Record<string, unknown>;
  if (Object.prototype.hasOwnProperty.call(record, operator)) {
    return true;
  }
  return Object.values(record).some((value) => treeContainsOperator(value, operator));
}
