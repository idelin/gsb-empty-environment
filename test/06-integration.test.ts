import assert from "node:assert/strict";
import { test } from "node:test";
import { compileSnapshot } from "../src/compiler.js";
import { decide } from "../src/router.js";
import {
  backend,
  gateway,
  grant,
  route,
  rule,
  service,
  snapshot,
} from "./fixtures.js";

function fullSnapshot() {
  const gw = gateway({
    namespace: "mesh",
    name: "edge-gw",
    listeners: [
      {
        name: "wildcard-listener",
        protocol: "HTTP",
        port: 80,
        hostnames: ["*.example.com"],
        allowedRoutes: { from: "All" },
      },
      {
        name: "exact-listener",
        protocol: "HTTPS",
        port: 443,
        hostnames: ["api.example.com"],
        allowedRoutes: { from: "Same" },
      },
    ],
  });

  const publicRoute = route({
    namespace: "shop",
    name: "catalog",
    hostnames: ["shop.example.com"],
    creationTimestamp: "2026-01-01T00:00:00Z",
    rules: [
      rule(
        [{ path: { type: "PathPrefix", value: "/catalog" } }],
        [
          backend("shop", "catalog-v2", 90),
          backend("shop", "catalog-v1", 10),
        ],
      ),
    ],
  });

  const apiRoute = route({
    namespace: "mesh",
    name: "api",
    hostnames: ["api.example.com"],
    creationTimestamp: "2026-02-01T00:00:00Z",
    rules: [
      rule(
        [{ path: { type: "Exact", value: "/v1/charge" }, method: "POST" }],
        [backend("payments", "charge-svc", 1)],
      ),
    ],
  });

  return snapshot({
    gateways: [gw],
    httpRoutes: [publicRoute, apiRoute],
    services: [
      service("shop", "catalog-v1"),
      service("shop", "catalog-v2"),
      service("payments", "charge-svc"),
    ],
    referenceGrants: [
      grant({
        namespace: "payments",
        fromNamespace: "mesh",
        toName: "charge-svc",
      }),
    ],
  });
}

test("end-to-end: attachment counts and status conditions", () => {
  const compiled = compileSnapshot(fullSnapshot());
  const gatewayStatus = compiled.gateways[0].gatewayStatus;

  const [wildcard, exact] = gatewayStatus.listeners;
  // *.example.com covers both shop.example.com and api.example.com.
  assert.equal(wildcard.attachedRoutes, 2);
  assert.equal(exact.attachedRoutes, 1);

  const statuses = compiled.gateways[0].routeStatuses;
  const catalog = statuses.find((entry) => entry.name === "catalog")!;
  const api = statuses.find((entry) => entry.name === "api")!;
  assert.equal(catalog.parents["mesh/edge-gw"][0].status, "True");
  assert.equal(api.parents["mesh/edge-gw"][0].status, "True");
  assert.equal(
    api.conditions.find((condition) => condition.type === "ResolvedRefs")?.status,
    "True",
  );
});

test("end-to-end: weighted routing reaches both catalog backends", () => {
  const compiled = compileSnapshot(fullSnapshot());
  const backends = new Set<string>();
  for (let index = 0; index < 200; index += 1) {
    const decision = decide(compiled, {
      method: "GET",
      hostname: "shop.example.com",
      path: `/catalog/item/${index}`,
    });
    assert.equal(decision.outcome, "forward");
    if (decision.outcome === "forward") {
      backends.add(decision.backend.name);
    }
  }
  assert.deepEqual([...backends].sort(), ["catalog-v1", "catalog-v2"]);
});

test("end-to-end: exact path + method route reaches granted cross-ns service", () => {
  const compiled = compileSnapshot(fullSnapshot());
  const decision = decide(compiled, {
    method: "POST",
    hostname: "api.example.com",
    path: "/v1/charge",
  });
  assert.equal(decision.outcome, "forward");
  if (decision.outcome === "forward") {
    assert.deepEqual(decision.backend, {
      namespace: "payments",
      name: "charge-svc",
      port: undefined,
    });
  }
});

test("end-to-end: method mismatch falls through to 404", () => {
  const compiled = compileSnapshot(fullSnapshot());
  const decision = decide(compiled, {
    method: "GET",
    hostname: "api.example.com",
    path: "/v1/charge",
  });
  assert.equal(decision.outcome, "no-match");
  assert.equal(decision.statusCode, 404);
});

test("end-to-end: bare apex against wildcard listener is 404", () => {
  const compiled = compileSnapshot(fullSnapshot());
  const decision = decide(compiled, {
    method: "GET",
    hostname: "example.com",
    path: "/catalog",
  });
  assert.equal(decision.outcome, "no-match");
});

test("end-to-end: removing the grant turns the charge backend into 500 shards", () => {
  const input = fullSnapshot();
  input.referenceGrants = [];
  const compiled = compileSnapshot(input);
  const decision = decide(compiled, {
    method: "POST",
    hostname: "api.example.com",
    path: "/v1/charge",
  });
  assert.equal(decision.outcome, "error");
  if (decision.outcome === "error") {
    assert.equal(decision.statusCode, 500);
    assert.equal(decision.reason, "RefNotPermitted");
  }
  const api = compiled.gateways[0].routeStatuses.find(
    (entry) => entry.name === "api",
  )!;
  assert.equal(
    api.conditions.find((condition) => condition.type === "ResolvedRefs")?.reason,
    "RefNotPermitted",
  );
});
