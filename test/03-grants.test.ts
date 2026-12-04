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
import type { HTTPRequest, Snapshot } from "../src/types.js";

const request: HTTPRequest = {
  method: "GET",
  hostname: "app.example.com",
  path: "/data",
};

/** Scan request keys until one hashes onto the wanted weighted shard. */
function findRequestForShard(
  compiled: ReturnType<typeof compileSnapshot>,
  predicate: (decision: ReturnType<typeof decide>) => boolean,
): HTTPRequest {
  for (let index = 0; index < 1000; index += 1) {
    const probe: HTTPRequest = { ...request, path: `/data/${index}` };
    const decision = decide(compiled, probe);
    if (predicate(decision)) {
      return probe;
    }
  }
  throw new Error("no request key landed on the expected shard");
}

function crossNamespaceSnapshot(withGrant: boolean, grantName?: string): Snapshot {
  const gw = gateway({
    namespace: "mesh",
    name: "gw",
    listeners: [
      { name: "http", protocol: "HTTP", port: 80, allowedRoutes: { from: "All" } },
    ],
  });
  const httpRoute = route({
    namespace: "app",
    name: "data-route",
    hostnames: ["app.example.com"],
    rules: [
      rule(
        [{ path: { type: "PathPrefix", value: "/data" } }],
        [
          backend("app", "local-svc", 1),
          backend("payments", "billing-svc", 1),
        ],
      ),
    ],
  });
  return snapshot({
    gateways: [gw],
    httpRoutes: [httpRoute],
    services: [
      service("app", "local-svc"),
      service("payments", "billing-svc"),
    ],
    referenceGrants: withGrant
      ? [
          grant({
            namespace: "payments",
            fromNamespace: "app",
            toName: grantName,
          }),
        ]
      : [],
  });
}

test("cross-namespace backend without a grant is marked RefNotPermitted", () => {
  const compiled = compileSnapshot(crossNamespaceSnapshot(false));
  const compiledRule = compiled.gateways[0].rules[0];
  const [local, remote] = compiledRule.backends;

  assert.equal(local.valid, true);
  assert.equal(remote.valid, false);
  assert.equal(remote.invalidReason, "RefNotPermitted");

  const routeStatus = compiled.gateways[0].routeStatuses[0];
  const resolved = routeStatus.conditions.find(
    (condition) => condition.type === "ResolvedRefs",
  )!;
  assert.equal(resolved.status, "False");
  assert.equal(resolved.reason, "RefNotPermitted");
});

test("the route is not dropped: local shard still forwards traffic", () => {
  const compiled = compileSnapshot(crossNamespaceSnapshot(false));
  const decisions = new Set<string>();
  for (let index = 0; index < 40; index += 1) {
    const decision = decide(compiled, {
      ...request,
      path: `/data/${index}`,
    });
    if (decision.outcome === "forward") {
      decisions.add(`${decision.backend.namespace}/${decision.backend.name}`);
    } else if (decision.outcome === "error") {
      decisions.add(`error:${decision.reason}`);
    }
  }
  assert.ok(decisions.has("app/local-svc"));
  assert.ok(decisions.has("error:RefNotPermitted"));
});

test("hitting an unauthorized shard deterministically returns 500", () => {
  const compiled = compileSnapshot(crossNamespaceSnapshot(false));
  const probe = findRequestForShard(
    compiled,
    (decision) => decision.outcome === "error" && decision.reason === "RefNotPermitted",
  );
  const first = decide(compiled, probe);
  const second = decide(compiled, probe);
  assert.deepEqual(first, second);
  if (first.outcome !== "error") {
    assert.fail("expected deterministic 500 for the unauthorized-weight shard");
  }
  assert.equal(first.statusCode, 500);
  assert.equal(first.reason, "RefNotPermitted");
  assert.equal(first.matched.routeName, "data-route");
});

test("a matching ReferenceGrant authorizes the backend", () => {
  const compiled = compileSnapshot(crossNamespaceSnapshot(true, "billing-svc"));
  const remote = compiled.gateways[0].rules[0].backends[1];
  assert.equal(remote.valid, true);
  const probe = findRequestForShard(
    compiled,
    (decision) =>
      decision.outcome === "forward" && decision.backend.namespace === "payments",
  );
  const decision = decide(compiled, probe);
  assert.equal(decision.outcome, "forward");
  if (decision.outcome === "forward") {
    assert.equal(decision.backend.namespace, "payments");
  }
});

test("a grant with an empty to name wildcards every service", () => {
  const compiled = compileSnapshot(crossNamespaceSnapshot(true, undefined));
  const remote = compiled.gateways[0].rules[0].backends[1];
  assert.equal(remote.valid, true);
});

test("a grant in the wrong namespace does not authorize", () => {
  const bad = crossNamespaceSnapshot(false);
  bad.referenceGrants = [
    grant({ namespace: "app", fromNamespace: "app", toName: "billing-svc" }),
  ];
  const compiled = compileSnapshot(bad);
  const remote = compiled.gateways[0].rules[0].backends[1];
  assert.equal(remote.invalidReason, "RefNotPermitted");
});

test("a grant with a mismatched from namespace does not authorize", () => {
  const bad = crossNamespaceSnapshot(false);
  bad.referenceGrants = [
    grant({ namespace: "payments", fromNamespace: "someone-else", toName: "billing-svc" }),
  ];
  const compiled = compileSnapshot(bad);
  const remote = compiled.gateways[0].rules[0].backends[1];
  assert.equal(remote.invalidReason, "RefNotPermitted");
});

test("a grant naming another service does not authorize", () => {
  const compiled = compileSnapshot(crossNamespaceSnapshot(true, "other-svc"));
  const remote = compiled.gateways[0].rules[0].backends[1];
  assert.equal(remote.invalidReason, "RefNotPermitted");
});

test("a missing service reports BackendNotFound independently of grants", () => {
  const input = crossNamespaceSnapshot(true, "billing-svc");
  input.services = input.services.filter((entry) => entry.metadata.name !== "billing-svc");
  const compiled = compileSnapshot(input);
  const remote = compiled.gateways[0].rules[0].backends[1];
  assert.equal(remote.invalidReason, "BackendNotFound");
});
