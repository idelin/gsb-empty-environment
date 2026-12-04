/**
 * Hostname terms, wildcard semantics and list intersection per Gateway API.
 *
 * A term is either:
 *   - exact:    "api.example.com"
 *   - wildcard: "*.example.com" (single leading wildcard label)
 *
 * Gateway API wildcard semantics: "*.example.com" matches any name that ends
 * in ".example.com", INCLUDING multi-label names such as "a.b.example.com",
 * but NEVER the bare apex "example.com".
 */

export type HostnameTermType = "exact" | "wildcard";

export type HostnameTerm = {
  type: HostnameTermType;
  /** Lower-cased full term, e.g. "api.example.com" or "*.example.com". */
  value: string;
  /** For wildcards, the suffix after "*.", e.g. "example.com". */
  suffix: string;
  /** Number of DNS labels in the whole term (including the "*" label). */
  labelCount: number;
};

export function parseHostname(raw: string): HostnameTerm {
  const value = raw.toLowerCase();
  if (value.startsWith("*.")) {
    const suffix = value.slice(2);
    if (suffix.length === 0 || suffix.includes("*")) {
      throw new Error(`invalid wildcard hostname: ${raw}`);
    }
    return {
      type: "wildcard",
      value,
      suffix,
      labelCount: countLabels(value),
    };
  }
  if (value.includes("*")) {
    throw new Error(`wildcard is only allowed as the leading label: ${raw}`);
  }
  return { type: "exact", value, suffix: value, labelCount: countLabels(value) };
}

function countLabels(hostname: string): number {
  return hostname.split(".").filter((label) => label.length > 0).length;
}

/**
 * True when a concrete request hostname is covered by a configured term.
 * Wildcard terms require at least one leading label, so the apex never
 * matches "*.example.com".
 */
export function hostnameMatches(term: HostnameTerm, hostname: string): boolean {
  const host = hostname.toLowerCase();
  if (term.type === "exact") {
    return term.value === host;
  }
  if (host === term.suffix) {
    // Bare apex exclusion: "example.com" vs "*.example.com".
    return false;
  }
  return host.endsWith(`.${term.suffix}`);
}

/**
 * Intersection of two terms. Returns the term describing the set of concrete
 * hostnames covered by both, or undefined when the sets are disjoint.
 *
 * Rules (GATEWAY API):
 *   exact + exact      -> the shared exact name or undefined
 *   exact + wildcard   -> the exact name when the wildcard covers it
 *   wildcard+wildcard  -> the more specific (longer suffix) wildcard when
 *                         one suffix is a sub-domain of the other
 */
export function intersectTerms(a: HostnameTerm, b: HostnameTerm): HostnameTerm | undefined {
  if (a.type === "exact" && b.type === "exact") {
    return a.value === b.value ? a : undefined;
  }
  if (a.type === "exact") {
    return hostnameMatches(b, a.value) ? a : undefined;
  }
  if (b.type === "exact") {
    return hostnameMatches(a, b.value) ? b : undefined;
  }
  if (a.suffix === b.suffix) {
    return a;
  }
  if (b.suffix.endsWith(`.${a.suffix}`)) {
    // b is more specific: "*.a.example.com" n "*.example.com" -> b
    return b;
  }
  if (a.suffix.endsWith(`.${b.suffix}`)) {
    return a;
  }
  return undefined;
}

/**
 * Intersection of two configured hostname lists.
 *
 * An empty list means "all hostnames", in which case the intersection is the
 * other side (the more specific one). Two empty lists intersect as "all",
 * represented by the special term of type "any".
 */
export type HostnameIntersection =
  | { kind: "empty" }
  | { kind: "any" }
  | { kind: "terms"; terms: HostnameTerm[] };

export function intersectHostnameLists(
  listenerHostnames: string[] | undefined,
  routeHostnames: string[] | undefined,
): HostnameIntersection {
  const left = (listenerHostnames ?? []).map(parseHostname);
  const right = (routeHostnames ?? []).map(parseHostname);

  if (left.length === 0 && right.length === 0) {
    return { kind: "any" };
  }
  if (left.length === 0) {
    return { kind: "terms", terms: right };
  }
  if (right.length === 0) {
    return { kind: "terms", terms: left };
  }

  const terms: HostnameTerm[] = [];
  const seen = new Set<string>();
  for (const leftTerm of left) {
    for (const rightTerm of right) {
      const overlap = intersectTerms(leftTerm, rightTerm);
      if (overlap && !seen.has(overlap.value)) {
        seen.add(overlap.value);
        terms.push(overlap);
      }
    }
  }
  return terms.length === 0 ? { kind: "empty" } : { kind: "terms", terms };
}

/** True when a concrete hostname is covered by an intersection result. */
export function intersectionCovers(
  intersection: HostnameIntersection,
  hostname: string,
): boolean {
  if (intersection.kind === "empty") {
    return false;
  }
  if (intersection.kind === "any") {
    return true;
  }
  return intersection.terms.some((term) => hostnameMatches(term, hostname));
}

/**
 * Specificity score of a term against a concrete hostname.
 *
 * Exact matches always outrank wildcard matches; among wildcards the longer
 * (more specific) suffix wins. Returns undefined when the term does not
 * cover the hostname at all.
 */
export function hostnameSpecificity(
  term: HostnameTerm,
  hostname: string,
): number | undefined {
  if (!hostnameMatches(term, hostname)) {
    return undefined;
  }
  return term.type === "exact" ? 1_000_000 + term.labelCount : term.labelCount;
}

/**
 * Best (most specific) configured term for a concrete hostname.
 * Ties keep the first term, which is fine because identical specificity
 * implies identical host coverage.
 */
export function bestHostnameTerm(
  terms: HostnameTerm[],
  hostname: string,
): HostnameTerm | undefined {
  let best: HostnameTerm | undefined;
  let bestScore = -1;
  for (const term of terms) {
    const score = hostnameSpecificity(term, hostname);
    if (score !== undefined && score > bestScore) {
      bestScore = score;
      best = term;
    }
  }
  return best;
}
