/**
 * Feature flag adjudication: evaluates a targeting rule tree / ordered
 * targeting rules / explicit fractional distribution against a request
 * context, maps the chosen variant name to its configured value, enforces
 * strict variant type validation, and always returns a structured decision
 * with an accurate machine-readable `reason`.
 *
 * Type mismatches, unknown variants, missing Targeting Keys, invalid weight
 * sums and cyclic `$ref` fragments all safely fall back to the configured
 * default variant instead of throwing into the request path.
 */

import {
  fractionalPick,
  type FractionalMode,
  type WeightedBucketInput,
} from './fractional.js';
import {
  RefCycleError,
  RefRegistry,
  RefNotFoundError,
  evaluateBoolean,
  evaluateRule,
  globalRefRegistry,
  treeContainsOperator,
  type EvaluationContext,
  type FragmentMap,
  type RuleNode,
} from './rules.js';
import { FractionalConfigError } from './fractional.js';

export type FlagValueType = 'boolean' | 'string' | 'number' | 'object';

/**
 * Precise engine reason codes. Fallback codes carry `ok: false` plus an
 * `errorCode`; the OpenFeature-aligned vocabulary is exposed separately as
 * `openFeatureReason`.
 */
export type DecisionReason =
  | 'STATIC'
  | 'DEFAULT'
  | 'TARGETING_MATCH'
  | 'SPLIT'
  | 'TYPE_MISMATCH_FALLBACK'
  | 'UNKNOWN_VARIANT_FALLBACK'
  | 'MISSING_TARGETING_KEY_FALLBACK'
  | 'INVALID_WEIGHTS_FALLBACK'
  | 'REF_CYCLE_FALLBACK'
  | 'REF_NOT_FOUND_FALLBACK'
  | 'EVALUATION_ERROR';

export type OpenFeatureReason =
  | 'STATIC'
  | 'DEFAULT'
  | 'TARGETING_MATCH'
  | 'SPLIT'
  | 'ERROR'
  | 'UNKNOWN';

export interface TargetingRule {
  /** Predicate rule tree (evaluated as boolean). */
  readonly when: RuleNode;
  /** Variant name to select when the predicate matches. */
  readonly variant: string;
  /** Optional human-readable rule identifier for diagnostics. */
  readonly name?: string;
}

export interface FractionalSpec {
  /**
   * Bucketing key: a literal scalar or a rule node (e.g.
   * `{ "var": "targetingKey" }`). Defaults to `context.targetingKey`.
   */
  readonly key?: unknown;
  /** `[variantName, weight]` pairs or `{ variant, weight }` buckets. */
  readonly buckets: readonly WeightedBucketInput<string>[];
  readonly seed?: number;
  readonly mode?: FractionalMode;
}

export interface FlagConfig {
  /** Optional flag key (used for diagnostics / future salt composition). */
  readonly key?: string;
  /** Declared value type; when set, selected variant values are strict-checked. */
  readonly type?: FlagValueType;
  /** Name of the safe default variant. */
  readonly defaultVariant: string;
  /** Variant name -> configured value. */
  readonly variants: Readonly<Record<string, unknown>>;
  /**
   * JsonLogic targeting tree whose evaluation yields a variant name
   * (typically an nested `if` chain ending in `fractional`).
   */
  readonly targeting?: RuleNode;
  /** Ordered predicate rules; first match wins. */
  readonly targetingRules?: readonly TargetingRule[];
  /** Explicit fractional distribution (alternative to an embedded operator). */
  readonly fractional?: FractionalSpec;
  /** Fragment registry / map for `$ref` resolution. */
  readonly refs?: RefRegistry | FragmentMap;
  /** Default Murmur seed for explicit fractional specs. */
  readonly seed?: number;
}

export interface FlagDecision<T = unknown> {
  /** Resolved variant value (type-checked against `flag.type` when declared). */
  readonly value: T;
  /** Selected variant name. */
  readonly variant: string;
  /** Precise engine reason code. */
  readonly reason: DecisionReason;
  /** OpenFeature-compatible reason vocabulary. */
  readonly openFeatureReason: OpenFeatureReason;
  /** Whether the decision is a normal (non-fallback) resolution. */
  readonly ok: boolean;
  /** Matched targeting rule name/index or operator source. */
  readonly matched?: string;
  /** Stable machine error code when `ok` is false. */
  readonly errorCode?: string;
  /** Human-readable diagnostic message. */
  readonly message?: string;
  /** Murmur hash of the bucketing key (fractional decisions). */
  readonly hash?: number;
  /** Hash hex digest. */
  readonly hashHex?: string;
  /** Percentage coordinate in `[0, 100)`. */
  readonly coordinate?: number;
  /** Integer percent bucket. */
  readonly bucket?: number;
  /** Selected bucket index within the weight list. */
  readonly bucketIndex?: number;
  /** Cycle chain when a `$ref` cycle was intercepted. */
  readonly cycle?: readonly string[];
}

/** Strict runtime type check for variant values against the declared flag type. */
export function matchesFlagType(value: unknown, type: FlagValueType): boolean {
  switch (type) {
    case 'boolean':
      return typeof value === 'boolean';
    case 'string':
      return typeof value === 'string';
    case 'number':
      return typeof value === 'number' && Number.isFinite(value);
    case 'object':
      return typeof value === 'object' && value !== null;
  }
}

export function describeActualType(value: unknown): string {
  if (value === null) {
    return 'null';
  }
  if (Array.isArray(value)) {
    return 'array';
  }
  return typeof value;
}

function openFeatureReasonFor(reason: DecisionReason): OpenFeatureReason {
  switch (reason) {
    case 'STATIC':
      return 'STATIC';
    case 'DEFAULT':
      return 'DEFAULT';
    case 'TARGETING_MATCH':
      return 'TARGETING_MATCH';
    case 'SPLIT':
      return 'SPLIT';
    default:
      return 'ERROR';
  }
}

function decision(init: FlagDecision): FlagDecision {
  return init;
}

/**
 * Resolve a variant name to its configured value with strict type checking.
 * On any mismatch/unknown name, safely resolve the default variant and tag
 * the decision with the precise fallback reason.
 */
function resolveNamedVariant(
  flag: FlagConfig,
  variantName: unknown,
  normalReason: DecisionReason,
  extra: Partial<FlagDecision> = {},
): FlagDecision {
  const variants = flag.variants ?? {};
  const name = typeof variantName === 'string' ? variantName : String(variantName);

  if (Object.prototype.hasOwnProperty.call(variants, name)) {
    const value = variants[name];
    if (flag.type !== undefined && !matchesFlagType(value, flag.type)) {
      return fallbackToDefault(flag, 'TYPE_MISMATCH_FALLBACK', 'VARIANT_TYPE_MISMATCH', {
        message:
          `variant "${name}" value has type ${describeActualType(value)} but flag "${flag.key ?? '<flag>'}" declares ${flag.type}; ` +
          `safe fallback to default variant "${flag.defaultVariant}"`,
        ...extra,
      });
    }
    return decision({
      value: value as never,
      variant: name,
      reason: normalReason,
      openFeatureReason: openFeatureReasonFor(normalReason),
      ok: true,
      ...extra,
    });
  }

  return fallbackToDefault(flag, 'UNKNOWN_VARIANT_FALLBACK', 'UNKNOWN_VARIANT', {
    message: `rule selected unknown variant "${name}"; safe fallback to default variant "${flag.defaultVariant}"`,
    ...extra,
  });
}

function fallbackToDefault(
  flag: FlagConfig,
  reason: DecisionReason,
  errorCode: string,
  extra: Partial<FlagDecision> = {},
): FlagDecision {
  const variants = flag.variants ?? {};
  const defaultName = flag.defaultVariant;

  if (Object.prototype.hasOwnProperty.call(variants, defaultName)) {
    const defaultValue = variants[defaultName];
    if (flag.type !== undefined && !matchesFlagType(defaultValue, flag.type)) {
      return decision({
        value: defaultValue as never,
        variant: defaultName,
        reason: 'EVALUATION_ERROR',
        openFeatureReason: 'ERROR',
        ok: false,
        errorCode: 'DEFAULT_VARIANT_TYPE_MISMATCH',
        message:
          `default variant "${defaultName}" itself has type ${describeActualType(defaultValue)} ` +
          `but flag declares ${flag.type}; returning configured default anyway`,
        ...extra,
      });
    }
    return decision({
      value: defaultValue as never,
      variant: defaultName,
      reason,
      openFeatureReason: 'ERROR',
      ok: false,
      errorCode,
      ...extra,
    });
  }

  return decision({
    value: undefined as never,
    variant: defaultName,
    reason: 'EVALUATION_ERROR',
    openFeatureReason: 'ERROR',
    ok: false,
    errorCode: 'DEFAULT_VARIANT_MISSING',
    message: `default variant "${defaultName}" is not defined in variants`,
    ...extra,
  });
}

function resolveRegistry(flag: FlagConfig): RefRegistry {
  if (flag.refs === undefined) {
    return globalRefRegistry;
  }
  return flag.refs instanceof RefRegistry ? flag.refs : new RefRegistry(flag.refs);
}

function resolveFractionalKey(spec: FractionalSpec, context: EvaluationContext, registry: RefRegistry): unknown {
  if (spec.key === undefined) {
    return context.targetingKey;
  }
  if (typeof spec.key === 'object' && spec.key !== null && !Array.isArray(spec.key)) {
    return evaluateRule(spec.key as RuleNode, context, registry);
  }
  return spec.key;
}

function decideExplicitFractional(
  flag: FlagConfig,
  context: EvaluationContext,
  registry: RefRegistry,
): FlagDecision {
  const spec = flag.fractional as FractionalSpec;
  const key = resolveFractionalKey(spec, context, registry);
  const result = fractionalPick<string>(key, spec.buckets, {
    seed: spec.seed ?? flag.seed ?? 0,
    mode: spec.mode ?? 'ratio',
  });

  if (!result.ok) {
    const reason: DecisionReason =
      result.code === 'MISSING_TARGETING_KEY'
        ? 'MISSING_TARGETING_KEY_FALLBACK'
        : result.code === 'INVALID_WEIGHT_SUM' || result.code === 'INVALID_WEIGHT'
          ? 'INVALID_WEIGHTS_FALLBACK'
          : 'EVALUATION_ERROR';
    return fallbackToDefault(flag, reason, result.code, { message: result.message });
  }

  return resolveNamedVariant(flag, result.variant, 'SPLIT', {
    matched: 'fractional',
    hash: result.hash,
    hashHex: result.hashHex,
    coordinate: result.coordinate,
    bucket: result.bucket,
    bucketIndex: result.index,
  });
}

/**
 * Evaluate a feature flag configuration against a request context and return
 * the adjudicated decision. This is the main entry point for the control
 * plane / sidecar request path and never throws for rule/config problems:
 * every failure degrades to the default variant with a precise reason.
 */
export function evaluateFlag(flag: FlagConfig, context: EvaluationContext = {}): FlagDecision {
  const registry = resolveRegistry(flag);

  try {
    // 1. Ordered explicit targeting rules (first match wins).
    if (flag.targetingRules && flag.targetingRules.length > 0) {
      for (let index = 0; index < flag.targetingRules.length; index += 1) {
        const rule = flag.targetingRules[index];
        if (evaluateBoolean(rule.when, context, registry)) {
          return resolveNamedVariant(flag, rule.variant, 'TARGETING_MATCH', {
            matched: rule.name ?? `targetingRules[${index}]`,
          });
        }
      }
      return resolveNamedVariant(flag, flag.defaultVariant, 'DEFAULT', {
        matched: 'default-after-no-rule-match',
      });
    }

    // 2. JsonLogic targeting tree (nested if / fractional / $ref ...).
    if (flag.targeting !== undefined) {
      const result = evaluateRule(flag.targeting, context, registry);
      const reason: DecisionReason = treeContainsOperator(flag.targeting, 'fractional')
        ? 'SPLIT'
        : 'TARGETING_MATCH';
      return resolveNamedVariant(flag, result, reason, {
        matched: reason === 'SPLIT' ? 'targeting.fractional' : 'targeting',
      });
    }

    // 3. Explicit fractional distribution.
    if (flag.fractional !== undefined) {
      return decideExplicitFractional(flag, context, registry);
    }

    // 4. Static configuration: the default variant is the static value.
    return resolveNamedVariant(flag, flag.defaultVariant, 'STATIC', { matched: 'static-default' });
  } catch (error) {
    if (error instanceof RefCycleError) {
      return fallbackToDefault(flag, 'REF_CYCLE_FALLBACK', 'REF_CYCLE', {
        message: error.message,
        cycle: error.cycle,
      });
    }
    if (error instanceof RefNotFoundError) {
      return fallbackToDefault(flag, 'REF_NOT_FOUND_FALLBACK', 'REF_NOT_FOUND', {
        message: error.message,
        cycle: [],
      });
    }
    if (error instanceof FractionalConfigError) {
      const reason: DecisionReason =
        error.code === 'MISSING_TARGETING_KEY'
          ? 'MISSING_TARGETING_KEY_FALLBACK'
          : error.code === 'INVALID_WEIGHT_SUM' || error.code === 'INVALID_WEIGHT'
            ? 'INVALID_WEIGHTS_FALLBACK'
            : 'EVALUATION_ERROR';
      return fallbackToDefault(flag, reason, error.code, { message: error.message });
    }
    return fallbackToDefault(flag, 'EVALUATION_ERROR', 'RULE_EVALUATION_ERROR', {
      message: error instanceof Error ? error.message : String(error),
    });
  }
}

/** Alias for the adjudication entry point. */
export const evaluate = evaluateFlag;
