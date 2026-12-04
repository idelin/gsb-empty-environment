import type {
  CompiledRule,
  HTTPHeaderMatch,
  HTTPQueryParamMatch,
  HTTPRequest,
  HTTPRouteMatch,
} from "./types.js";

/**
 * Split a path into segments on the "/" boundary.
 * "/v1"      -> ["v1"]
 * "/v10"     -> ["v10"]
 * "/a/b/"    -> ["a", "b"]
 */
export function splitPath(path: string): string[] {
  return path.split("/").filter((segment) => segment.length > 0);
}

function normalizePath(path: string): string {
  if (path === "") {
    return "/";
  }
  return path;
}

export function pathMatches(
  match: HTTPRouteMatch["path"],
  requestPath: string,
): boolean {
  if (!match) {
    return true;
  }
  const path = normalizePath(requestPath);
  switch (match.type) {
    case "Exact":
      return path === match.value;
    case "PathPrefix":
      return prefixMatches(match.value, path);
    case "RegularExpression":
      return regexMatches(match.value, path);
    default:
      return false;
  }
}

/**
 * Segment-boundary prefix matching.
 *
 * Prefix "/v1" matches "/v1" and "/v1/anything" but never "/v10",
 * because "v10" is a different first path segment.
 */
export function prefixMatches(prefix: string, path: string): boolean {
  if (prefix === "/" || prefix === "") {
    return true;
  }
  if (path === prefix) {
    return true;
  }
  if (path.startsWith(`${prefix}/`)) {
    return true;
  }
  // Segment boundary guard: reject cases like prefix "/v1" vs path "/v10".
  const prefixSegments = splitPath(prefix);
  const pathSegments = splitPath(path);
  if (pathSegments.length < prefixSegments.length) {
    return false;
  }
  return prefixSegments.every((segment, index) => segment === pathSegments[index]);
}

function regexMatches(pattern: string, path: string): boolean {
  // Anchor the pattern so it describes the whole path, matching the
  // RegularExpression path match semantics rather than substring search.
  const source = pattern.startsWith("^") || pattern.endsWith("$")
    ? pattern
    : `^(?:${pattern})$`;
  return new RegExp(source).test(path);
}

function headerMatches(
  headers: HTTPHeaderMatch[] | undefined,
  requestHeaders: Record<string, string> | undefined,
): { matched: boolean; count: number } {
  if (!headers || headers.length === 0) {
    return { matched: true, count: 0 };
  }
  const actual = requestHeaders ?? {};
  const lookup = buildCaseInsensitiveLookup(actual);
  let count = 0;
  for (const header of headers) {
    if (lookup.get(header.name.toLowerCase()) !== header.value) {
      return { matched: false, count };
    }
    count += 1;
  }
  return { matched: true, count };
}

function queryParamMatches(
  params: HTTPQueryParamMatch[] | undefined,
  requestParams: Record<string, string> | undefined,
): { matched: boolean; count: number } {
  if (!params || params.length === 0) {
    return { matched: true, count: 0 };
  }
  const actual = requestParams ?? {};
  let count = 0;
  for (const param of params) {
    if (actual[param.name] !== param.value) {
      return { matched: false, count };
    }
    count += 1;
  }
  return { matched: true, count };
}

function buildCaseInsensitiveLookup(
  headers: Record<string, string>,
): Map<string, string> {
  const lookup = new Map<string, string>();
  for (const [name, value] of Object.entries(headers)) {
    lookup.set(name.toLowerCase(), value);
  }
  return lookup;
}

/** Path match rank: Exact (2) > PathPrefix (1) > RegularExpression / none (0). */
export function pathTypeRank(match: HTTPRouteMatch["path"]): number {
  if (!match) {
    return 0;
  }
  switch (match.type) {
    case "Exact":
      return 2;
    case "PathPrefix":
      return 1;
    case "RegularExpression":
      return 0;
    default:
      return 0;
  }
}

export type MatchRank = {
  /** 1 exact hostname, 0 wildcard hostname (no hostname terms means 0). */
  hostnameRank: number;
  /** Wildcard suffix label count; longer suffix -> more specific. */
  wildcardSuffixLabels: number;
  pathRank: number;
  /** Number of segments in a PathPrefix value (0 for other types). */
  prefixSegmentCount: number;
  headerCount: number;
  queryParamCount: number;
  methodRank: number;
};

export type RuleCandidate = {
  rule: CompiledRule;
  matchIndex: number;
  rank: MatchRank;
  /** Hostname term that matched, used for the exact-vs-wildcard decision. */
  hostnameTermType: "exact" | "wildcard" | "any";
  hostnameSuffixLabels: number;
};

/**
 * Evaluate every match entry of a compiled rule against a request.
 * A rule with no matches behaves like a single catch-all match.
 * Returns every candidate that fully matches; the caller ranks and picks.
 */
export function evaluateRule(
  rule: CompiledRule,
  request: HTTPRequest,
  hostnameContext: {
    termType: "exact" | "wildcard" | "any";
    suffixLabels: number;
  },
): RuleCandidate[] {
  const matches = rule.matches.length === 0 ? [{}] : rule.matches;
  const candidates: RuleCandidate[] = [];

  matches.forEach((match, matchIndex) => {
    if (!pathMatches(match.path, request.path)) {
      return;
    }
    const headerResult = headerMatches(match.headers, request.headers);
    if (!headerResult.matched) {
      return;
    }
    const queryResult = queryParamMatches(match.queryParams, request.queryParams);
    if (!queryResult.matched) {
      return;
    }
    if (match.method && match.method !== request.method.toUpperCase()) {
      return;
    }

    const rank: MatchRank = {
      hostnameRank: hostnameContext.termType === "exact" ? 1 : 0,
      wildcardSuffixLabels:
        hostnameContext.termType === "wildcard" ? hostnameContext.suffixLabels : 0,
      pathRank: pathTypeRank(match.path),
      prefixSegmentCount:
        match.path?.type === "PathPrefix" ? splitPath(match.path.value).length : 0,
      headerCount: headerResult.count,
      queryParamCount: queryResult.count,
      methodRank: match.method ? 1 : 0,
    };

    candidates.push({
      rule,
      matchIndex,
      rank,
      hostnameTermType: hostnameContext.termType,
      hostnameSuffixLabels: hostnameContext.suffixLabels,
    });
  });

  return candidates;
}

/**
 * Deterministic conflict resolution between two equally-specific candidates.
 * Earliest creationTimestamp wins; ties break by namespace/name ascending;
 * any remaining tie falls back to the in-route rule index.
 */
export function compareCandidates(a: RuleCandidate, b: RuleCandidate): number {
  const rankKeys: Array<keyof MatchRank> = [
    "hostnameRank",
    "wildcardSuffixLabels",
    "pathRank",
    "prefixSegmentCount",
    "headerCount",
    "queryParamCount",
    "methodRank",
  ];
  for (const key of rankKeys) {
    if (a.rank[key] !== b.rank[key]) {
      return b.rank[key] - a.rank[key];
    }
  }

  const timeA = Date.parse(a.rule.creationTimestamp || "1970-01-01T00:00:00Z");
  const timeB = Date.parse(b.rule.creationTimestamp || "1970-01-01T00:00:00Z");
  if (timeA !== timeB) {
    return timeA - timeB;
  }

  const objectIdA = `${a.rule.routeNamespace}/${a.rule.routeName}`;
  const objectIdB = `${b.rule.routeNamespace}/${b.rule.routeName}`;
  if (objectIdA !== objectIdB) {
    return objectIdA < objectIdB ? -1 : 1;
  }
  return a.rule.ruleIndex - b.rule.ruleIndex;
}

export function selectBestCandidate(
  candidates: RuleCandidate[],
): RuleCandidate | undefined {
  if (candidates.length === 0) {
    return undefined;
  }
  return [...candidates].sort(compareCandidates)[0];
}
