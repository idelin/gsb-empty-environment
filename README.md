# Gateway API Compile & Routing Engine

A dependency-free TypeScript engine that compiles Kubernetes Gateway API
objects (`Gateway` + `HTTPRoute` + `ReferenceGrant`, plus `Service` for
resolution) into deterministic routing tables and evaluates runtime requests
against them. Built for service-mesh control planes that need importable,
testable, spec-faithful attachment, authorization and conflict decisions.

## Build & Test

```bash
npm run build   # tsc -> dist/ (declarations + source maps)
npm test        # tsc, then node:test against the compiled output
node dist/examples/usage.js
```

The runtime is plain Node.js (no third-party packages). The environment Node
binary lacks built-in TypeScript support, so tests run against the `tsc`
output in `dist/`; the package entry points point at `dist/src/index.js`.

## Public API

```ts
import { compileSnapshot, decide } from "./dist/src/index.js";

const compiled = compileSnapshot(snapshot);
const decision = decide(compiled, {
  method: "GET",
  hostname: "api.example.com",
  path: "/v1/items",
  headers: { "x-env": "prod" },
  queryParams: { page: "2" },
});
```

`compileSnapshot` returns per-Gateway compiled rules plus status reports
(`GatewayStatus.listeners[].attachedRoutes`, `HTTPRouteStatus.parents`
`Accepted` conditions and route-level `ResolvedRefs` conditions).
`decide` returns one of:

- `{ outcome: "forward", statusCode: 200, backend, matched }`
- `{ outcome: "error", statusCode: 500, reason, matched }`
- `{ outcome: "no-match", statusCode: 404 }`

Pure helpers (`parseHostname`, `intersectHostnameLists`, `matchesSelector`,
`GrantRegistry`, `prefixMatches`, `fnv1a32`, ...) are also exported for
control-plane reuse.

## Implemented Spec Rules

### 1. Listener / HTTPRoute hostname intersection

- Exact names (`api.example.com`) and single-label left wildcards
  (`*.example.com`) on both listeners and routes.
- `*.example.com` covers `a.b.example.com` but never the bare apex
  `example.com`.
- A missing hostname list means "all hostnames"; the intersection takes the
  more specific side. Two wildcards intersect at the longer (more specific)
  suffix. Attachment requires both namespace permission and a non-empty
  hostname intersection.

### 2. Cross-namespace backends and ReferenceGrant

- A cross-namespace `backendRef` requires a `ReferenceGrant` living in the
  **target** namespace whose `from` matches `(group, kind, routeNamespace)`
  and whose `to` matches `(group, kind, name)`; an empty `to.name` wildcards
  every object of that group/kind.
- Missing authorization never drops the route: the backend is marked
  `RefNotPermitted`, keeps its weight slot, and requests hashing onto that
  shard get a deterministic `500`; authorized shards keep serving their
  weighted share. `BackendNotFound` is handled the same way.

### 3. Deterministic priority and conflict resolution

In strict order:

1. Exact hostname over wildcard; among wildcards, longer suffix wins.
2. Path `Exact` > longest segment-boundary `PathPrefix` (so `/v1` never
   matches `/v10`) > `RegularExpression`.
3. Highest count of exact header matches.
4. Highest count of exact query-param matches.
5. Explicit method match over no method.
6. Earliest `creationTimestamp`.
7. Then `namespace/name` lexicographic ascending, then in-route rule index.

### 4. Weighted traffic splitting and invalid-backend merging

- Non-negative integer weights, omitted weight defaults to `1`, weight `0`
  gets no traffic. A total weight of zero (or no backends) returns `500`
  with reason `AllWeightsZero`.
- The shard is chosen with FNV-1a over a stable request key, so the same
  request always lands on the same backend. Invalid shards remain in the
  ring and produce isolated `500` responses instead of shrinking traffic
  shares silently.

## Layout

- `src/types.ts` - resource model, status and decision types
- `src/hostname.ts` - wildcard terms, intersection, specificity ranking
- `src/selector.ts` - namespace label selector (`matchLabels` + expressions)
- `src/grants.ts` - `ReferenceGrant` registry and one-way authorization
- `src/matching.ts` - request matches, path boundaries, seven-level ranking
- `src/weights.ts` - FNV-1a hashing and weighted shard selection
- `src/compiler.ts` - snapshot compilation, attachment, backend resolution
- `src/router.ts` - runtime `decide` entry point
- `test/` - node:test acceptance suite (53 cases across 7 files)
- `examples/usage.ts` - runnable end-to-end example
