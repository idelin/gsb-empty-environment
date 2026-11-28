import type {
  ResourceInput,
  ResourceName,
  ResourceVector,
} from "./types.js";

export const CPU = "cpu";
export const MEMORY = "memory";
export const GPU = "gpu";
export const DEFAULT_RESOURCES: readonly ResourceName[] = [CPU, MEMORY, GPU];
export const EPSILON = 1e-9;

export function resourceName(name: string): ResourceName {
  const normalized = name.trim().toLowerCase();
  if (normalized === "mem" || normalized === "ram") return MEMORY;
  if (normalized === "nvidia.com/gpu" || normalized === "gpu.count") return GPU;
  return normalized;
}

export function parseQuantity(value: number | string, label: string): number {
  let parsed = Number.NaN;
  if (typeof value === "number") {
    parsed = value;
  } else {
    const match = value
      .trim()
      .match(/^((?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?)([a-zA-Z]*)$/i);
    if (match) {
      const base = Number(match[1]);
      const unit = match[2];
      const multipliers: Record<string, number> = {
        "": 1,
        m: 1e-3,
        k: 1e3,
        M: 1e6,
        G: 1e9,
        T: 1e12,
        P: 1e15,
        E: 1e18,
        Ki: 1024,
        Mi: 1024 ** 2,
        Gi: 1024 ** 3,
        Ti: 1024 ** 4,
        Pi: 1024 ** 5,
        Ei: 1024 ** 6,
      };
      const multiplier = multipliers[unit];
      parsed = multiplier === undefined ? Number.NaN : base * multiplier;
    }
  }
  if (!Number.isFinite(parsed) || parsed < 0) {
    throw new TypeError(
      `${label} must be a finite, non-negative number or quantity`,
    );
  }
  return parsed;
}

export function normalizeVector(
  input: ResourceInput | undefined,
  label = "resource vector",
): ResourceVector {
  const result: ResourceVector = {};
  if (input === undefined) return result;
  for (const [rawName, rawValue] of Object.entries(input)) {
    const name = resourceName(rawName);
    if (name === "") throw new TypeError(`${label} contains an empty resource name`);
    result[name] = parseQuantity(rawValue, `${label}.${name}`);
  }
  return result;
}

export function valueOf(vector: ResourceVector, resource: ResourceName): number {
  return vector[resource] ?? 0;
}

export function finiteOr(value: number | undefined, fallback: number): number {
  return value === undefined ? fallback : value;
}

export function addVectors(
  left: ResourceVector,
  right: ResourceVector,
): ResourceVector {
  const result: ResourceVector = { ...left };
  for (const [resource, value] of Object.entries(right)) {
    result[resource] = valueOf(result, resource) + value;
  }
  return result;
}

export function subtractVectors(
  left: ResourceVector,
  right: ResourceVector,
): ResourceVector {
  const result: ResourceVector = { ...left };
  for (const [resource, value] of Object.entries(right)) {
    result[resource] = valueOf(result, resource) - value;
  }
  return result;
}

export function maxVector(left: ResourceVector, right: ResourceVector): ResourceVector {
  const result: ResourceVector = {};
  const names = new Set([...Object.keys(left), ...Object.keys(right)]);
  for (const name of names) {
    result[name] = Math.max(valueOf(left, name), valueOf(right, name));
  }
  return result;
}

export function positiveVector(vector: ResourceVector): boolean {
  return Object.values(vector).some((value) => value > EPSILON);
}

export function zeroVector(names: Iterable<ResourceName>): ResourceVector {
  const result: ResourceVector = {};
  for (const name of names) result[name] = 0;
  return result;
}

export function resourceUnion(...vectors: Array<ResourceVector | undefined>): ResourceName[] {
  const names = new Set<ResourceName>(DEFAULT_RESOURCES);
  for (const vector of vectors) {
    if (!vector) continue;
    for (const name of Object.keys(vector)) names.add(name);
  }
  return [...names].sort((left, right) => {
    const leftIndex = DEFAULT_RESOURCES.indexOf(left);
    const rightIndex = DEFAULT_RESOURCES.indexOf(right);
    if (leftIndex !== -1 || rightIndex !== -1) {
      return (leftIndex === -1 ? Number.MAX_SAFE_INTEGER : leftIndex) -
        (rightIndex === -1 ? Number.MAX_SAFE_INTEGER : rightIndex);
    }
    return left.localeCompare(right);
  });
}

export function vectorsEqual(
  left: ResourceVector,
  right: ResourceVector,
  tolerance = EPSILON,
): boolean {
  const names = new Set([...Object.keys(left), ...Object.keys(right)]);
  for (const name of names) {
    if (Math.abs(valueOf(left, name) - valueOf(right, name)) > tolerance) return false;
  }
  return true;
}

export function cloneVector(vector: ResourceVector): ResourceVector {
  return { ...vector };
}

export function maxResourceValue(vector: ResourceVector): number {
  let result = 0;
  for (const value of Object.values(vector)) result = Math.max(result, value);
  return result;
}
