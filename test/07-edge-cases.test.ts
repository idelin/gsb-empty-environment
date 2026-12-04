import assert from "node:assert/strict";
import { test } from "node:test";
import { compileSnapshot } from "../src/compiler.js";
import { decide } from "../src/router.js";
import { matchesSelector } from "../src/selector.js";
import { prefixMatches } from "../src/matching.js";
import { backend, gateway, route, rule, service, snapshot } from "./fixtures.js";

test("label selector supports all four expression operators", () => {
  const labels = { tier: "edge", env: "prod" };
  assert.equal(
    matchesSelector({ matchExpressions: [{ key: "tier", operator: "Exists" }] }, labels),
    true,
  );
  assert.equal(
    matchesSelector(
      { matchExpressions: [{ key: "missing", operator: "DoesNotExist" }] },
      labels,
    ),
    true,
  );
  assert.equal(
    matchesSelector(
      { matchExpressions: [{ key: "env", operator: "In", values: ["prod"] }] },
      labels,
    ),
    true,
  );
  assert.equal(
    matchesSelector(
      { matchExpressions: [{ key: "env", operator: "NotIn", values: ["dev"] }] },
      labels,
    ),
    true,
  );
  assert.equal(
    matchesSelector(
      { matchExpressions: [{ key: "env", operator: "In", values: ["dev"] }] },
      labels,
    ),
    false,
  );
});

test("PathPrefix boundary table", () => {
  assert.equal(prefixMatches("/v1", "/v1"), true);
  assert.equal(prefixMatches("/v1", "/v1/items"), true);
  assert.equal(prefixMatches("/v1", "/v10"), false);
  assert.equal(prefixMatches("/v1", "/v10/items"), false);
  assert.equal(prefixMatches("/", "/anything"), true);
  assert.equal(prefixMatches("/a/b", "/a/b/c"), true);
  assert.equal(prefixMatches("/a/b", "/a/bc"), false);
});

test("a rule without backendRefs resolves to AllWeightsZero 500", () => {
  const compiled = compileSnapshot(
    snapshot({
      gateways: [
        gateway({
          namespace: "mesh",
          name: "gw",
          listeners: [
            { name: "http", protocol: "HTTP", port: 80, allowedRoutes: { from: "All" } },
          ],
        }),
      ],
      httpRoutes: [
        route({
          namespace: "mesh",
          name: "empty-rule",
          rules: [rule([{ path: { type: "PathPrefix", value: "/empty" } }], [])],
        }),
      ],
      services: [],
    }),
  );
  const decision = decide(compiled, {
    method: "GET",
    hostname: "anything.local",
    path: "/empty/x",
  });
  assert.equal(decision.outcome, "error");
  if (decision.outcome === "error") {
    assert.equal(decision.reason, "AllWeightsZero");
  }
});

test("omitted weight defaults to 1", () => {
  const compiled = compileSnapshot(
    snapshot({
      gateways: [
        gateway({
          namespace: "mesh",
          name: "gw",
          listeners: [
            { name: "http", protocol: "HTTP", port: 80, allowedRoutes: { from: "All" } },
          ],
        }),
      ],
      httpRoutes: [
        route({
          namespace: "mesh",
          name: "default-weight",
          rules: [
            rule(undefined, [
              { name: "svc-a" },
              { name: "svc-b", weight: 3 },
            ]),
          ],
        }),
      ],
      services: [service("mesh", "svc-a"), service("mesh", "svc-b")],
    }),
  );
  const [first, second] = compiled.gateways[0].rules[0].backends;
  assert.equal(first.weight, 1);
  assert.equal(second.weight, 3);
  assert.equal(compiled.gateways[0].rules[0].effectiveWeightSum, 4);
});

test("multiple matches inside one rule are OR-combined", () => {
  const compiled = compileSnapshot(
    snapshot({
      gateways: [
        gateway({
          namespace: "mesh",
          name: "gw",
          listeners: [
            { name: "http", protocol: "HTTP", port: 80, allowedRoutes: { from: "All" } },
          ],
        }),
      ],
      httpRoutes: [
        route({
          namespace: "mesh",
          name: "or-route",
          rules: [
            rule(
              [
                { path: { type: "Exact", value: "/a" } },
                { path: { type: "Exact", value: "/b" } },
              ],
              [backend(undefined, "svc-a")],
            ),
          ],
        }),
      ],
      services: [service("mesh", "svc-a")],
    }),
  );
  for (const path of ["/a", "/b"]) {
    const decision = decide(compiled, {
      method: "GET",
      hostname: "x.local",
      path,
    });
    assert.equal(decision.outcome, "forward");
  }
  assert.equal(
    decide(compiled, { method: "GET", hostname: "x.local", path: "/c" }).outcome,
    "no-match",
  );
});

test("a route with no hostnames matches every request hostname", () => {
  const compiled = compileSnapshot(
    snapshot({
      gateways: [
        gateway({
          namespace: "mesh",
          name: "gw",
          listeners: [
            { name: "http", protocol: "HTTP", port: 80, allowedRoutes: { from: "All" } },
          ],
        }),
      ],
      httpRoutes: [
        route({
          namespace: "mesh",
          name: "any-host",
          rules: [rule(undefined, [backend(undefined, "svc-a")])],
        }),
      ],
      services: [service("mesh", "svc-a")],
    }),
  );
  const decision = decide(compiled, {
    method: "GET",
    hostname: "totally.unrelated.example",
    path: "/",
  });
  assert.equal(decision.outcome, "forward");
});
