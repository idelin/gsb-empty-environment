import type { CompiledBackend, CompiledRule } from "./types.js";

/**
 * 32-bit FNV-1a hash. Pure and deterministic across runtimes, so the same
 * request key always lands on the same weighted backend shard.
 */
export function fnv1a32(input: string): number {
  let hash = 0x811c9dc5;
  for (let index = 0; index < input.length; index += 1) {
    hash ^= input.charCodeAt(index);
    // 32-bit FNV prime multiplication, kept in unsigned range with Math.imul.
    hash = Math.imul(hash, 0x01000193);
  }
  return hash >>> 0;
}

export type WeightedSelection =
  | { kind: "backend"; backend: CompiledBackend }
  | {
      kind: "error";
      reason: "RefNotPermitted" | "BackendNotFound" | "InvalidWeight" | "AllWeightsZero";
    };

/**
 * Pick a backend shard for a request key.
 *
 * Only valid backends with a positive weight participate in the weighted
 * ring. Invalid backends keep their configured weight slot: when the hash
 * lands on such a slot the engine deterministically returns a 500 instead of
 * silently dropping the route, while the remaining healthy shards keep
 * serving their share of traffic.
 */
export function selectWeightedBackend(
  rule: CompiledRule,
  requestKey: string,
): WeightedSelection {
  const totalWeight = rule.backends.reduce((sum, backend) => {
    return sum + Math.max(0, backend.weight);
  }, 0);

  if (totalWeight === 0) {
    return { kind: "error", reason: "AllWeightsZero" };
  }

  const point = fnv1a32(requestKey) % totalWeight;
  let cursor = 0;
  for (const backend of rule.backends) {
    const weight = Math.max(0, backend.weight);
    if (weight === 0) {
      continue;
    }
    if (point < cursor + weight) {
      if (!backend.valid) {
        return { kind: "error", reason: backend.invalidReason ?? "BackendNotFound" };
      }
      return { kind: "backend", backend };
    }
    cursor += weight;
  }

  // Unreachable while the arithmetic above is consistent; fail closed.
  return { kind: "error", reason: "AllWeightsZero" };
}

/** Build a stable request key spanning host, path and method. */
export function buildRequestKey(input: {
  hostname: string;
  path: string;
  method: string;
}): string {
  return `${input.method} ${input.hostname}${input.path}`;
}
