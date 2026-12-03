/**
 * Strict SemVer 2.0.0 parsing, precedence comparison and range satisfaction
 * for the `sem_ver` JSONLogic extension operator.
 *
 * Zero dependencies. Numeric major/minor/patch and dot-separated
 * prerelease identifiers follow the SemVer 2.0 precedence rules (numeric
 * identifiers compare by value, numeric < alphanumeric, a version without a
 * prerelease has higher precedence than one with the same core). Build
 * metadata is ignored for comparison.
 */

export type SemVerOperator = '=' | '==' | '!=' | '<' | '<=' | '>' | '>=' | '^' | '~';

export interface SemVer {
  readonly major: number;
  readonly minor: number;
  readonly patch: number;
  /** Prerelease identifiers; numeric identifiers are stored as numbers. */
  readonly prerelease: readonly (string | number)[];
  /** Build metadata identifiers (ignored by precedence comparison). */
  readonly build: readonly string[];
  /** Original normalized input. */
  readonly raw: string;
  /** Number of core components explicitly supplied (1, 2 or 3). */
  readonly precision: 1 | 2 | 3;
}

export class SemVerError extends Error {
  constructor(message: string) {
    super(message);
    this.name = 'SemVerError';
  }
}

const STRICT_SEMVER_RE =
  /^[vV]?(\d+)(?:\.(\d+))?(?:\.(\d+))?(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?(?:\+([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?$/;

function parseIdentifierList(raw: string | undefined): string[] {
  if (raw === undefined) {
    return [];
  }
  return raw.split('.');
}

function parsePrerelease(raw: string | undefined): readonly (string | number)[] {
  return parseIdentifierList(raw).map((identifier) => {
    if (/^\d+$/.test(identifier)) {
      // SemVer forbids leading zeroes in numeric prerelease identifiers.
      if (identifier.length > 1 && identifier.startsWith('0')) {
        throw new SemVerError(`Invalid SemVer prerelease identifier (leading zero): ${identifier}`);
      }
      return Number(identifier);
    }
    return identifier;
  });
}

/**
 * Parse a SemVer string. Accepts the common `v1.2.3` client-version prefix and
 * partial core versions (`1`, `1.2`) for range bounds; missing components are
 * treated as zero and the supplied precision is retained for `^`/`~`
 * expansion.
 */
export function parseSemVer(input: string | number): SemVer {
  if (typeof input === 'number') {
    if (!Number.isFinite(input)) {
      throw new SemVerError(`Invalid SemVer: ${String(input)}`);
    }
    input = String(input);
  }
  if (typeof input !== 'string') {
    throw new SemVerError(`Invalid SemVer value: ${String(input)}`);
  }
  const raw = input.trim();
  const match = STRICT_SEMVER_RE.exec(raw);
  if (!match) {
    throw new SemVerError(`Invalid SemVer version: ${input!}`);
  }
  const [, majorRaw, minorRaw, patchRaw, prereleaseRaw, buildRaw] = match;
  const precision = (patchRaw !== undefined ? 3 : minorRaw !== undefined ? 2 : 1) as 1 | 2 | 3;

  const major = Number(majorRaw);
  const minor = minorRaw === undefined ? 0 : Number(minorRaw);
  const patch = patchRaw === undefined ? 0 : Number(patchRaw);

  for (const [component, value] of [
    ['major', major],
    ['minor', minor],
    ['patch', patch],
  ] as const) {
    if (!Number.isSafeInteger(value) || value < 0) {
      throw new SemVerError(`Invalid SemVer ${component} component in: ${input}`);
    }
  }

  return {
    major,
    minor,
    patch,
    prerelease: parsePrerelease(prereleaseRaw),
    build: parseIdentifierList(buildRaw),
    raw,
    precision,
  };
}

function comparePrerelease(
  left: readonly (string | number)[],
  right: readonly (string | number)[],
): -1 | 0 | 1 {
  // A version WITHOUT prerelease has higher precedence than one with.
  if (left.length === 0 && right.length === 0) {
    return 0;
  }
  if (left.length === 0) {
    return 1;
  }
  if (right.length === 0) {
    return -1;
  }

  const commonLength = Math.min(left.length, right.length);
  for (let index = 0; index < commonLength; index += 1) {
    const leftId = left[index];
    const rightId = right[index];
    const leftNumeric = typeof leftId === 'number';
    const rightNumeric = typeof rightId === 'number';

    if (leftNumeric && rightNumeric) {
      if (leftId !== rightId) {
        return (leftId as number) < (rightId as number) ? -1 : 1;
      }
    } else if (leftNumeric) {
      // Numeric identifiers always have lower precedence than alphanumeric.
      return -1;
    } else if (rightNumeric) {
      return 1;
    } else if (leftId !== rightId) {
      return String(leftId) < String(rightId) ? -1 : 1;
    }
  }

  // All common identifiers equal: the shorter list has lower precedence.
  if (left.length !== right.length) {
    return left.length < right.length ? -1 : 1;
  }
  return 0;
}

/**
 * Compare two SemVer versions per SemVer 2.0 precedence.
 *
 * @returns `-1` when `left < right`, `0` when equal (build metadata ignored),
 *          `1` when `left > right`
 */
export function compareSemVer(
  left: string | SemVer,
  right: string | SemVer,
): -1 | 0 | 1 {
  const a = typeof left === 'string' ? parseSemVer(left) : left;
  const b = typeof right === 'string' ? parseSemVer(right) : right;

  if (a.major !== b.major) {
    return a.major < b.major ? -1 : 1;
  }
  if (a.minor !== b.minor) {
    return a.minor < b.minor ? -1 : 1;
  }
  if (a.patch !== b.patch) {
    return a.patch < b.patch ? -1 : 1;
  }
  return comparePrerelease(a.prerelease, b.prerelease);
}

function compareBound(version: SemVer, bound: string): -1 | 0 | 1 {
  return compareSemVer(version, parseSemVer(bound));
}

/**
 * Expand a caret range (`^`) into its inclusive lower and exclusive upper
 * bounds following npm/SemVer caret semantics:
 *
 * - `^1.2.3` / `^1.2` / `^1`  -> `>=1.2.3(or .0) <2.0.0` (major > 0)
 * - `^0.2.3` / `^0.2`          -> `>=0.2.3(or .0) <0.3.0`
 * - `^0.0.3`                   -> `>=0.0.3 <0.0.4`
 * - `^0`                       -> `>=0.0.0 <1.0.0`
 */
export function caretBounds(range: string): { lower: string; upper: string } {
  const target = parseSemVer(range);
  const lower = `${target.major}.${target.minor}.${target.patch}`;
  let upper: string;
  if (target.major > 0) {
    upper = `${target.major + 1}.0.0`;
  } else if (target.minor > 0) {
    upper = `0.${target.minor + 1}.0`;
  } else {
    upper = `0.0.${target.patch + 1}`;
  }
  return { lower, upper };
}

/**
 * Expand a tilde range (`~`) into bounds:
 *
 * - `~1.2.3` / `~1.2` -> `>=1.2.3(or .0) <1.3.0`
 * - `~1`              -> `>=1.0.0 <2.0.0`
 */
export function tildeBounds(range: string): { lower: string; upper: string } {
  const target = parseSemVer(range);
  const lower = `${target.major}.${target.minor}.${target.patch}`;
  const upper =
    target.precision === 1
      ? `${target.major + 1}.0.0`
      : `${target.major}.${target.minor + 1}.0`;
  return { lower, upper };
}

function normalizeOperator(operator: string): SemVerOperator {
  const normalized = operator.trim();
  const allowed: readonly SemVerOperator[] = ['=', '==', '!=', '<', '<=', '>', '>=', '^', '~'];
  if (!allowed.includes(normalized as SemVerOperator)) {
    throw new SemVerError(`Unsupported sem_ver operator: ${String(operator)}`);
  }
  return normalized as SemVerOperator;
}

/**
 * Test whether `version` satisfies `operator range`.
 *
 * Supported operators: `=`, `==`, `!=`, `<`, `<=`, `>`, `>=`, `^` (caret),
 * `~` (tilde). Equality ignores build metadata; prerelease precedence is
 * applied throughout.
 */
export function satisfiesSemVer(
  version: string | SemVer,
  operator: SemVerOperator | string,
  range: string,
): boolean {
  const op = normalizeOperator(operator);
  const candidate = typeof version === 'string' ? parseSemVer(version) : version;

  switch (op) {
    case '=':
    case '==':
      return compareSemVer(candidate, range) === 0;
    case '!=':
      return compareSemVer(candidate, range) !== 0;
    case '<':
      return compareBound(candidate, range) < 0;
    case '<=':
      return compareBound(candidate, range) <= 0;
    case '>':
      return compareBound(candidate, range) > 0;
    case '>=':
      return compareBound(candidate, range) >= 0;
    case '^': {
      const { lower, upper } = caretBounds(range);
      return compareSemVer(candidate, lower) >= 0 && compareSemVer(candidate, upper) < 0;
    }
    case '~': {
      const { lower, upper } = tildeBounds(range);
      return compareSemVer(candidate, lower) >= 0 && compareSemVer(candidate, upper) < 0;
    }
  }
}

const EMBEDDED_OPERATOR_RE = /^\s*(\^|~|==|!=|<=|>=|=|<|>)\s*(.+?)\s*$/;

/**
 * Adapter for the JSONLogic `sem_ver` operator argument shapes:
 *
 * - `["1.2.3-beta.1", ">=", "1.2.0"]` (version, operator, range)
 * - `["1.2.3", ">=1.2.0"]` (operator and range embedded in one expression)
 */
export function semVerRule(args: readonly unknown[]): boolean {
  if (args.length === 3) {
    return satisfiesSemVer(String(args[0]), String(args[1]), String(args[2]));
  }
  if (args.length === 2) {
    const match = EMBEDDED_OPERATOR_RE.exec(String(args[1]));
    if (!match) {
      throw new SemVerError(
        `sem_ver: expected an operator+range expression, received ${JSON.stringify(args[1])}`,
      );
    }
    return satisfiesSemVer(String(args[0]), match[1], match[2]);
  }
  throw new SemVerError('sem_ver requires [version, operator, range] arguments');
}
