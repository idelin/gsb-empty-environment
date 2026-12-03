/**
 * Deterministic `fractional` weight-percentage bucketing.
 *
 * The bucketing coordinate is the standard MurmurHash3 x86 32-bit digest of
 * the UTF-8 encoded Targeting Key (seed 0 by default), interpreted as a fixed
 * point in `[0, 1)` and scaled to the `[0, 100)` percentage interval. Variant
 * slices are the weights normalized by their sum, in configuration order.
 *
 * Selection in the default `ratio` mode uses exact integer cross
 * multiplication for integral weights (`hash * total < cumulative * 2^32`),
 * which is the same pure-integer cut a Go/Rust sidecar performs and is free
 * of floating-point boundary disagreement. A classic `mod100` mode
 * (`hash % 100` with cumulative `floor(weight*100/sum)` thresholds, matching
 * the original flagd ADR) is provided for compatibility.
 */

import {
  MURMUR3_DEFAULT_SEED,
  hashToPercent,
  murmur3Hex,
  murmur3X86_32,
} from './murmur3.js';

export type FractionalMode = 'ratio' | 'mod100';

export interface WeightedBucket<V = unknown> {
  readonly variant: V;
  readonly weight: number;
}

export type WeightedBucketInput<V = unknown> =
  | readonly [variant: V, weight: number]
  | WeightedBucket<V>;

export type FractionalErrorCode =
  | 'MISSING_TARGETING_KEY'
  | 'INVALID_TARGETING_KEY'
  | 'INVALID_BUCKET_SHAPE'
  | 'INVALID_WEIGHT'
  | 'INVALID_WEIGHT_SUM'
  | 'TOO_FEW_BUCKETS';

export class FractionalConfigError extends Error {
  readonly code: FractionalErrorCode | 'FRACTIONAL_ARGUMENTS';

  constructor(code: FractionalErrorCode | 'FRACTIONAL_ARGUMENTS', message: string) {
    super(message);
    this.name = 'FractionalConfigError';
    this.code = code;
  }
}

export interface FractionalPickSuccess<V> {
  readonly ok: true;
  readonly variant: V;
  readonly index: number;
  readonly hash: number;
  readonly hashHex: string;
  /** Percentage coordinate in `[0, 100)`. */
  readonly coordinate: number;
  /** Integer percent bucket (`hash % 100` in mod100 mode, else floor(coordinate)). */
  readonly bucket: number;
  readonly mode: FractionalMode;
  readonly seed: number;
  readonly totalWeight: number;
  readonly buckets: readonly WeightedBucket<V>[];
}

export interface FractionalPickFailure {
  readonly ok: false;
  readonly code: FractionalErrorCode;
  readonly message: string;
}

export type FractionalPickResult<V> = FractionalPickSuccess<V> | FractionalPickFailure;

export interface FractionalPickOptions {
  /** MurmurHash3 seed (default: the canonical 0). */
  readonly seed?: number;
  /**
   * `ratio` (default): full 32-bit resolution normalized slices over `[0,100)`.
   * `mod100`: classic integer percent buckets (`hash % 100`).
   */
  readonly mode?: FractionalMode;
}

function validateWeight(weight: unknown, position: number): number {
  if (typeof weight !== 'number' || !Number.isFinite(weight)) {
    throw new FractionalConfigError(
      'INVALID_WEIGHT',
      `fractional: weight at bucket #${position} must be a finite number, got ${String(weight)}`,
    );
  }
  if (weight < 0) {
    throw new FractionalConfigError(
      'INVALID_WEIGHT',
      `fractional: weight at bucket #${position} must be non-negative, got ${weight}`,
    );
  }
  return weight;
}

/** Normalize `[variant, weight]` tuples / `{variant, weight}` objects. */
export function normalizeWeightedBuckets<V>(
  input: readonly WeightedBucketInput<V>[],
): WeightedBucket<V>[] {
  if (!Array.isArray(input)) {
    throw new FractionalConfigError(
      'INVALID_BUCKET_SHAPE',
      'fractional: buckets must be an array of [variant, weight] pairs',
    );
  }
  return input.map((entry, index) => {
    if (Array.isArray(entry) && entry.length === 2) {
      return { variant: entry[0] as V, weight: validateWeight(entry[1], index) };
    }
    if (entry !== null && typeof entry === 'object' && 'variant' in entry && 'weight' in entry) {
      const bucket = entry as WeightedBucket<V>;
      return { variant: bucket.variant, weight: validateWeight(bucket.weight, index) };
    }
    throw new FractionalConfigError(
      'INVALID_BUCKET_SHAPE',
      `fractional: bucket #${index} must be a [variant, weight] pair or { variant, weight }`,
    );
  });
}

/**
 * Parse evaluated `fractional` operator arguments in both supported shapes:
 *
 * - flagd current pair form: `[key, [variantA, wA], [variantB, wB], ...]`
 * - legacy flat form:        `[key, variantA, wA, variantB, wB, ...]`
 */
export function parseFractionalArgs(args: readonly unknown[]): {
  key: unknown;
  buckets: WeightedBucket[];
} {
  if (!Array.isArray(args) || args.length < 2) {
    throw new FractionalConfigError(
      'FRACTIONAL_ARGUMENTS',
      'fractional: expected [bucketingKey, [variant, weight], ...]',
    );
  }
  const key = args[0];
  const rest = args.slice(1);

  if (rest.length > 0 && Array.isArray(rest[0])) {
    return { key, buckets: normalizeWeightedBuckets(rest as WeightedBucketInput[]) };
  }

  if (rest.length % 2 !== 0) {
    throw new FractionalConfigError(
      'FRACTIONAL_ARGUMENTS',
      'fractional: flat arguments must alternate variant, weight pairs',
    );
  }
  const buckets: WeightedBucket[] = [];
  for (let index = 0; index < rest.length; index += 2) {
    buckets.push({
      variant: rest[index],
      weight: validateWeight(rest[index + 1], index / 2),
    });
  }
  return { key, buckets };
}

function keyToHashString(key: unknown): string {
  if (typeof key === 'string') {
    return key;
  }
  if (typeof key === 'number' && Number.isFinite(key)) {
    return String(key);
  }
  if (typeof key === 'boolean') {
    return key ? 'true' : 'false';
  }
  throw new FractionalConfigError(
    'INVALID_TARGETING_KEY',
    `fractional: bucketing key must be a string (or finite number/boolean), got ${typeof key}`,
  );
}

function failure(code: FractionalErrorCode, message: string): FractionalPickFailure {
  return { ok: false, code, message };
}

function selectRatioInteger(
  hash: number,
  buckets: readonly WeightedBucket[],
): number {
  const scale = 1n << 32n;
  let cumulative = 0n;
  const total = buckets.reduce((sum, bucket) => sum + BigInt(Math.trunc(bucket.weight)), 0n);
  const hashBig = BigInt(hash >>> 0);
  for (let index = 0; index < buckets.length; index += 1) {
    cumulative += BigInt(Math.trunc(buckets[index].weight));
    // interval for bucket i: [cumPrev/total*2^32, cum/total*2^32)
    if (hashBig * total < cumulative * scale) {
      return index;
    }
  }
  return buckets.length - 1;
}

function selectRatioFloat(
  coordinate: number,
  buckets: readonly WeightedBucket[],
  totalWeight: number,
): number {
  let cumulative = 0;
  for (let index = 0; index < buckets.length; index += 1) {
    cumulative += buckets[index].weight;
    const boundary = (cumulative / totalWeight) * 100;
    if (coordinate < boundary) {
      return index;
    }
  }
  return buckets.length - 1;
}

function selectMod100(
  hash: number,
  buckets: readonly WeightedBucket[],
  totalWeight: number,
): number {
  const bucket = hash % 100;
  const allInteger = buckets.every((bucketItem) => Number.isInteger(bucketItem.weight));
  let cumulative = 0;
  for (let index = 0; index < buckets.length; index += 1) {
    cumulative += buckets[index].weight;
    const threshold = allInteger
      ? Math.floor((cumulative * 100) / totalWeight)
      : (cumulative / totalWeight) * 100;
    if (bucket < threshold) {
      return index;
    }
  }
  return buckets.length - 1;
}

/**
 * Deterministically select a weighted variant for a bucketing key.
 *
 * Never throws for expected validation problems: it returns a discriminated
 * `FractionalPickResult` so the flag adjudication layer can apply the required
 * safe default fallback with an accurate reason code.
 */
export function fractionalPick<V = unknown>(
  key: unknown,
  bucketsInput: readonly WeightedBucketInput<V>[],
  options: FractionalPickOptions = {},
): FractionalPickResult<V> {
  if (key === undefined || key === null) {
    return failure(
      'MISSING_TARGETING_KEY',
      'fractional: missing Targeting Key (context.targetingKey is absent or null); falling back',
    );
  }

  let keyString: string;
  try {
    keyString = keyToHashString(key);
  } catch (error) {
    return failure('INVALID_TARGETING_KEY', (error as Error).message);
  }

  let buckets: WeightedBucket<V>[];
  try {
    buckets = normalizeWeightedBuckets(bucketsInput);
  } catch (error) {
    const configError = error as FractionalConfigError;
    const code: FractionalErrorCode =
      configError.code === 'INVALID_WEIGHT' ? 'INVALID_WEIGHT' : 'INVALID_BUCKET_SHAPE';
    return failure(code, configError.message);
  }

  if (buckets.length === 0) {
    return failure('TOO_FEW_BUCKETS', 'fractional: at least one weighted bucket is required');
  }

  const totalWeight = buckets.reduce((sum, bucket) => sum + bucket.weight, 0);
  if (!Number.isFinite(totalWeight) || totalWeight <= 0) {
    return failure(
      'INVALID_WEIGHT_SUM',
      `fractional: invalid weight sum ${String(totalWeight)}; weights must be non-negative and sum to a positive finite number`,
    );
  }

  const seed = (options.seed ?? MURMUR3_DEFAULT_SEED) >>> 0;
  const mode: FractionalMode = options.mode ?? 'ratio';
  const hash = murmur3X86_32(keyString, seed) >>> 0;
  const coordinate = hashToPercent(hash);

  let index: number;
  let bucketCoordinate: number;
  if (mode === 'mod100') {
    index = selectMod100(hash, buckets, totalWeight);
    bucketCoordinate = hash % 100;
  } else {
    const allSafeIntegers = buckets.every(
      (bucketItem) => Number.isSafeInteger(bucketItem.weight) && bucketItem.weight >= 0,
    );
    index = allSafeIntegers
      ? selectRatioInteger(hash, buckets)
      : selectRatioFloat(coordinate, buckets, totalWeight);
    bucketCoordinate = Math.floor(coordinate);
  }

  const selected = buckets[index];
  return {
    ok: true,
    variant: selected.variant,
    index,
    hash,
    hashHex: murmur3Hex(hash),
    coordinate,
    bucket: bucketCoordinate,
    mode,
    seed,
    totalWeight,
    buckets,
  };
}

/**
 * JsonLogic operator entry point: evaluates already-evaluated arguments and
 * returns the selected variant value (conventionally the variant name).
 * Throws {@link FractionalConfigError} on invalid configuration so the
 * surrounding flag evaluator can turn it into a safe default fallback.
 */
export function fractionalOperator(args: readonly unknown[]): unknown {
  const { key, buckets } = parseFractionalArgs(args);
  const result = fractionalPick(key, buckets);
  if (!result.ok) {
    throw new FractionalConfigError(result.code, result.message);
  }
  return result.variant;
}

/** Convenience one-shot selector returning just the chosen variant. */
export function selectFractionalVariant<V = string>(
  key: unknown,
  bucketsInput: readonly WeightedBucketInput<V>[],
  options?: FractionalPickOptions,
): V {
  const result = fractionalPick<V>(key, bucketsInput, options);
  if (!result.ok) {
    throw new FractionalConfigError(result.code, result.message);
  }
  return result.variant;
}
