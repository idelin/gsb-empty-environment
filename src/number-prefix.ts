import type { CompiledNumberConstraint } from './schema-compiler.ts';
import type { NumberTokenState } from './runtime.ts';

interface IntegerRange {
  lower: bigint | null;
  upper: bigint | null;
}

export function getNumericBounds(constraint: CompiledNumberConstraint) {
  let minimum = constraint.minimum;
  let maximum = constraint.maximum;
  let exclusiveMinimum = false;
  let exclusiveMaximum = false;

  if (constraint.exclusiveMinimum) {
    if (constraint.exclusiveMinimumValue !== null) {
      minimum = constraint.exclusiveMinimumValue;
      exclusiveMinimum = true;
    } else if (minimum !== null) {
      exclusiveMinimum = true;
    }
  }
  if (constraint.exclusiveMaximum) {
    if (constraint.exclusiveMaximumValue !== null) {
      maximum = constraint.exclusiveMaximumValue;
      exclusiveMaximum = true;
    } else if (maximum !== null) {
      exclusiveMaximum = true;
    }
  }

  return { minimum, maximum, exclusiveMinimum, exclusiveMaximum };
}

function integerLowerBound(value: number | null, exclusive: boolean): bigint | null {
  if (value === null) return null;
  return exclusive ? BigInt(Math.floor(value)) + 1n : BigInt(Math.ceil(value));
}

function integerUpperBound(value: number | null, exclusive: boolean): bigint | null {
  if (value === null) return null;
  return exclusive ? BigInt(Math.ceil(value)) - 1n : BigInt(Math.floor(value));
}

function toIntegerRange(constraint: CompiledNumberConstraint): IntegerRange {
  const bounds = getNumericBounds(constraint);
  return {
    lower: integerLowerBound(bounds.minimum, bounds.exclusiveMinimum),
    upper: integerUpperBound(bounds.maximum, bounds.exclusiveMaximum),
  };
}

function intervalsIntersect(
  lowA: bigint,
  highA: bigint,
  range: IntegerRange,
): boolean {
  if (range.lower !== null && highA < range.lower) return false;
  if (range.upper !== null && lowA > range.upper) return false;
  return true;
}

/**
 * Projects the current integer digit prefix onto every integer that can be
 * formed by stopping now or appending zero or more digits. This is the
 * scheduler's early-binding rule: once that projected set cannot intersect
 * the schema interval, the byte that produced the prefix is fatal.
 */
export type IntegerDigitPrefixStatus =
  | { possible: true }
  | { possible: false; reason: 'maximum' | 'minimum' | 'interval' };

export function integerDigitPrefixStatus(
  token: NumberTokenState,
  constraint: CompiledNumberConstraint,
): IntegerDigitPrefixStatus {
  const digits = token.intDigits;
  if (digits.length === 0) return { possible: true };

  const range = toIntegerRange(constraint);
  if (range.lower === null && range.upper === null) return { possible: true };

  if (digits === '0') {
    if (intervalsIntersect(0n, 0n, range)) return { possible: true };
    if (range.upper !== null && 0n > range.upper) {
      return { possible: false, reason: 'maximum' };
    }
    if (range.lower !== null && 0n < range.lower) {
      return { possible: false, reason: 'minimum' };
    }
    return { possible: false, reason: 'interval' };
  }

  const prefix = BigInt(digits);
  let power = 1n;

  for (let appended = 0; ; appended += 1) {
    const absoluteLow = prefix * power;
    const absoluteHigh = (prefix + 1n) * power - 1n;
    const valueLow = token.sign === 1 ? absoluteLow : -absoluteHigh;
    const valueHigh = token.sign === 1 ? absoluteHigh : -absoluteLow;

    if (intervalsIntersect(valueLow, valueHigh, range)) return { possible: true };

    if (token.sign === 1 && range.upper !== null && absoluteLow > range.upper) {
      return { possible: false, reason: 'maximum' };
    }
    if (token.sign === -1 && range.lower !== null && -absoluteLow < range.lower) {
      return { possible: false, reason: 'minimum' };
    }

    power *= 10n;
    if (appended > 256) return { possible: false, reason: 'interval' };
  }
}

export function integerDigitPrefixCanComplete(
  token: NumberTokenState,
  constraint: CompiledNumberConstraint,
): boolean {
  return integerDigitPrefixStatus(token, constraint).possible;
}

/**
 * Stage-local early check for decimal and exponent digits. Appending more
 * digits inside the current component moves the value monotonically in the
 * direction described below; once that direction has already crossed a hard
 * bound, the current byte is fatal under the scheduler's prefix rule.
 */
export function numberStagePrefixStatus(
  token: NumberTokenState,
  constraint: CompiledNumberConstraint,
): IntegerDigitPrefixStatus {
  if (token.stage !== 'fraction' && token.stage !== 'expDigits') {
    return { possible: true };
  }

  const value = Number(token.raw);
  if (!Number.isFinite(value)) return { possible: true };
  const bounds = getNumericBounds(constraint);
  const aboveMaximum =
    bounds.maximum !== null &&
    (bounds.exclusiveMaximum ? value >= bounds.maximum : value > bounds.maximum);
  const belowMinimum =
    bounds.minimum !== null &&
    (bounds.exclusiveMinimum ? value <= bounds.minimum : value < bounds.minimum);

  if (token.stage === 'fraction') {
    if (token.sign === 1 && aboveMaximum) return { possible: false, reason: 'maximum' };
    if (token.sign === -1 && belowMinimum) return { possible: false, reason: 'minimum' };
  }

  if (token.stage === 'expDigits') {
    if (token.expSign === 1 && aboveMaximum) return { possible: false, reason: 'maximum' };
    if (token.expSign === -1 && belowMinimum) return { possible: false, reason: 'minimum' };
  }

  return { possible: true };
}

export function numericValueSatisfies(
  value: number,
  constraint: CompiledNumberConstraint,
): boolean {
  const bounds = getNumericBounds(constraint);
  if (bounds.minimum !== null) {
    if (bounds.exclusiveMinimum ? value <= bounds.minimum : value < bounds.minimum) {
      return false;
    }
  }
  if (bounds.maximum !== null) {
    if (bounds.exclusiveMaximum ? value >= bounds.maximum : value > bounds.maximum) {
      return false;
    }
  }
  if (constraint.integer && !Number.isInteger(value)) return false;
  if (
    constraint.multipleOf !== null &&
    constraint.multipleOf > 0 &&
    Math.abs(value / constraint.multipleOf - Math.round(value / constraint.multipleOf)) >
      1e-12
  ) {
    return false;
  }
  return true;
}
