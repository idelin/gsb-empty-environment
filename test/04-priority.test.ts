import assert from "node:assert/strict";
import { test } from "node:test";
import { compileSnapshot } from "../src/compiler.js";
import { decide } from "../src/router.js";
import { backend, gateway, route, rule, service, snapshot } from "./fixtures.js";
import type {
  HTTPMethodMatch,
  HTTPRequest,
  HTTPRoute,
  Snapshot,
} from "../src/types.js";

const baseRequest: HTTPRequest = {
  method: "GET",
  hostname: "api.example.com",
  path: "/v1/items",
  headers: {},
  queryParams: {},
};

function singleRouteSnapshot(routes: HTTPRoute[]): Snapshot {
  const gw = gateway({
    namespace: "mesh",
    name: "gw",
    listeners: [
      { name: "http", protocol: "HTTP", port: 80, allowedRoutes: { from: "All" } },
    ],
  });
  return snapshot({
    gateways: [gw],
    httpRoutes: routes,
    services: [
      service("mesh", "exact-svc"),
      service("mesh", "prefix-svc"),
      service("mesh", "regex-svc"),
      service("mesh", "header-svc"),
      service("mesh", "query-svc"),
      service("mesh", "method-svc"),
      service("mesh", "wild-svc"),
      service("mesh", "fallback-svc"),
    ],
    referenceGrants: ["mesh", "alpha", "zoo"].map((fromNamespace) => ({
      apiVersion: "gateway.networking.k8s.io/v1beta1",
      kind: "ReferenceGrant" as const,
      metadata: { namespace: "mesh", name: `grant-from-${fromNamespace}` },
      spec: {
        from: [
          {
            group: "gateway.networking.k8s.io",
            kind: "HTTPRoute",
            namespace: fromNamespace,
          },
        ],
        to: [{ group: "", kind: "Service" }],
      },
    })),
  });
}

function priorityRoute(input: {
  namespace?: string;
  name: string;
  hostnames?: string[];
  timestamp: string;
  path?: { type: "Exact" | "PathPrefix" | "RegularExpression"; value: string };
  headers?: Array<{ type: "Exact"; name: string; value: string }>;
  queryParams?: Array<{ type: "Exact"; name: string; value: string }>;
  method?: string;
  backendName?: string;
}): HTTPRoute {
  const backendNamespace = input.namespace ?? "mesh";
  return route({
    namespace: backendNamespace,
    name: input.name,
    hostnames: input.hostnames,
    creationTimestamp: input.timestamp,
    rules: [
      rule(
        [
          {
            path: input.path,
            headers: input.headers,
            queryParams: input.queryParams,
            method: input.method as HTTPMethodMatch | undefined,
          },
        ],
        [backend("mesh", input.backendName ?? "fallback-svc")],
      ),
    ],
  });
}

function chosenBackend(snapshotInput: Snapshot, request: HTTPRequest): string {
  const compiled = compileSnapshot(snapshotInput);
  const decision = decide(compiled, request);
  assert.equal(decision.outcome, "forward", JSON.stringify(decision));
  if (decision.outcome !== "forward") {
    throw new Error("unreachable");
  }
  return decision.backend.name;
}

test("level 1: exact hostname beats wildcard hostname", () => {
  const input = singleRouteSnapshot([
    priorityRoute({
      name: "wild-route",
      hostnames: ["*.example.com"],
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "wild-svc",
    }),
    priorityRoute({
      name: "exact-host-route",
      hostnames: ["api.example.com"],
      timestamp: "2026-02-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "exact-svc",
    }),
  ]);
  assert.equal(chosenBackend(input, baseRequest), "exact-svc");
});

test("level 1: among wildcards the longer suffix wins", () => {
  const input = singleRouteSnapshot([
    priorityRoute({
      name: "broad-wildcard",
      hostnames: ["*.example.com"],
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "fallback-svc",
    }),
    priorityRoute({
      name: "narrow-wildcard",
      hostnames: ["*.api.example.com"],
      timestamp: "2026-02-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "wild-svc",
    }),
  ]);
  const request: HTTPRequest = {
    ...baseRequest,
    hostname: "edge.api.example.com",
  };
  assert.equal(chosenBackend(input, request), "wild-svc");
});

test("level 2: Exact path beats PathPrefix", () => {
  const input = singleRouteSnapshot([
    priorityRoute({
      name: "prefix-route",
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "prefix-svc",
    }),
    priorityRoute({
      name: "exact-route",
      timestamp: "2026-02-01T00:00:00Z",
      path: { type: "Exact", value: "/v1/items" },
      backendName: "exact-svc",
    }),
  ]);
  assert.equal(chosenBackend(input, baseRequest), "exact-svc");
});

test("level 2: PathPrefix respects segment boundaries (/v1 vs /v10)", () => {
  const input = singleRouteSnapshot([
    priorityRoute({
      name: "v1-prefix",
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "prefix-svc",
    }),
  ]);
  const compiled = compileSnapshot(input);

  assert.equal(
    chosenBackend(input, { ...baseRequest, path: "/v1/items" }),
    "prefix-svc",
  );
  assert.equal(
    chosenBackend(input, { ...baseRequest, path: "/v1" }),
    "prefix-svc",
  );
  const decision = decide(compiled, { ...baseRequest, path: "/v10/items" });
  assert.equal(decision.outcome, "no-match");
});

test("level 2: longest PathPrefix wins among prefixes", () => {
  const input = singleRouteSnapshot([
    priorityRoute({
      name: "short-prefix",
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "prefix-svc",
    }),
    priorityRoute({
      name: "long-prefix",
      timestamp: "2026-02-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1/items" },
      backendName: "exact-svc",
    }),
  ]);
  assert.equal(chosenBackend(input, baseRequest), "exact-svc");
});

test("level 3: PathPrefix beats RegularExpression", () => {
  const input = singleRouteSnapshot([
    priorityRoute({
      name: "regex-route",
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "RegularExpression", value: "/v1/.*" },
      backendName: "regex-svc",
    }),
    priorityRoute({
      name: "prefix-route",
      timestamp: "2026-02-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "prefix-svc",
    }),
  ]);
  assert.equal(chosenBackend(input, baseRequest), "prefix-svc");
});

test("level 4: more exact header matches win", () => {
  const input = singleRouteSnapshot([
    priorityRoute({
      name: "one-header",
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      headers: [{ type: "Exact", name: "x-env", value: "prod" }],
      backendName: "prefix-svc",
    }),
    priorityRoute({
      name: "two-headers",
      timestamp: "2026-02-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      headers: [
        { type: "Exact", name: "x-env", value: "prod" },
        { type: "Exact", name: "x-region", value: "cn" },
      ],
      backendName: "header-svc",
    }),
  ]);
  const request: HTTPRequest = {
    ...baseRequest,
    headers: { "x-env": "prod", "x-region": "cn" },
  };
  assert.equal(chosenBackend(input, request), "header-svc");
});

test("level 5: more exact query param matches win", () => {
  const input = singleRouteSnapshot([
    priorityRoute({
      name: "one-query",
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      queryParams: [{ type: "Exact", name: "a", value: "1" }],
      backendName: "prefix-svc",
    }),
    priorityRoute({
      name: "two-query",
      timestamp: "2026-02-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      queryParams: [
        { type: "Exact", name: "a", value: "1" },
        { type: "Exact", name: "b", value: "2" },
      ],
      backendName: "query-svc",
    }),
  ]);
  const request: HTTPRequest = {
    ...baseRequest,
    queryParams: { a: "1", b: "2" },
  };
  assert.equal(chosenBackend(input, request), "query-svc");
});

test("level 6: explicit method match wins over no method", () => {
  const input = singleRouteSnapshot([
    priorityRoute({
      name: "no-method",
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "prefix-svc",
    }),
    priorityRoute({
      name: "with-method",
      timestamp: "2026-02-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      method: "GET",
      backendName: "method-svc",
    }),
  ]);
  assert.equal(chosenBackend(input, baseRequest), "method-svc");
});

test("tie break: earliest creationTimestamp wins", () => {
  const input = singleRouteSnapshot([
    priorityRoute({
      name: "newer-route",
      timestamp: "2026-03-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "header-svc",
    }),
    priorityRoute({
      name: "older-route",
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "prefix-svc",
    }),
  ]);
  assert.equal(chosenBackend(input, baseRequest), "prefix-svc");
});

test("tie break: identical timestamps resolve by namespace/name lexicographic order", () => {
  const input = singleRouteSnapshot([
    priorityRoute({
      namespace: "zoo",
      name: "route",
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "header-svc",
    }),
    priorityRoute({
      namespace: "alpha",
      name: "route",
      timestamp: "2026-01-01T00:00:00Z",
      path: { type: "PathPrefix", value: "/v1" },
      backendName: "prefix-svc",
    }),
  ]);
  assert.equal(chosenBackend(input, baseRequest), "prefix-svc");
});
