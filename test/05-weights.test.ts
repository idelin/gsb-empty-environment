import assert from "node:assert/strict";
import { test } from "node:test";
import { compileSnapshot } from "../src/compiler.js";
import { decide } from "../src/router.js";
import { fnv1a32 } from "../src/weights.js";
import { backend, gateway, route, rule, service, snapshot } from "./fixtures.js";
import type { HTTPRequest } from "../src/types.js";

const gatewayInput = gateway({
  namespace: "mesh",
  name: "gw",
  listeners: [
    { name: "http", protocol: "HTTP", port: 80, allowedRoutes: { from: "All" } },
  ],
});

const request: HTTPRequest = {
  method: "GET",
  hostname: "app.example.com",
  path: "/split",
};

test("weight normalization splits traffic proportionally and deterministically", () => {
  const compiled = compileSnapshot(
    snapshot({
      gateways: [gatewayInput],
      httpRoutes: [
        route({
          namespace: "mesh",
          name: "split-route",
          hostnames: ["app.example.com"],
          rules: [
            rule(
              [{ path: { type: "PathPrefix", value: "/split" } }],
              [
                backend("mesh", "svc-a", 70),
                backend("mesh", "svc-b", 30),
              ],
            ),
          ],
        }),
      ],
      services: [service("mesh", "svc-a"), service("mesh", "svc-b")],
    }),
  );

  const counts = new Map<string, number>();
  const seen = new Map<string, string>();
  for (let index = 0; index < 1000; index += 1) {
    const probe = { ...request, path: `/split/${index}` };
    const decision = decide(compiled, probe);
    assert.equal(decision.outcome, "forward");
    if (decision.outcome !== "forward") {
      throw new Error("unreachable");
    }
    counts.set(
      decision.backend.name,
      (counts.get(decision.backend.name) ?? 0) + 1,
    );
    const key = probe.path;
    const previous = seen.get(key);
    if (previous) {
      assert.equal(previous, decision.backend.name);
    } else {
      seen.set(key, decision.backend.name);
    }
  }

  const shareA = counts.get("svc-a")! / 1000;
  assert.ok(shareA > 0.6 && shareA < 0.8, `unexpected share ${shareA}`);

  // The exact same request key must resolve identically on every call.
  const first = decide(compiled, request);
  const second = decide(compiled, request);
  assert.deepEqual(first, second);
});

test("zero-weight backends receive no traffic", () => {
  const compiled = compileSnapshot(
    snapshot({
      gateways: [gatewayInput],
      httpRoutes: [
        route({
          namespace: "mesh",
          name: "zero-route",
          hostnames: ["app.example.com"],
          rules: [
            rule(
              [{ path: { type: "PathPrefix", value: "/split" } }],
              [
                backend("mesh", "svc-a", 0),
                backend("mesh", "svc-b", 10),
              ],
            ),
          ],
        }),
      ],
      services: [service("mesh", "svc-a"), service("mesh", "svc-b")],
    }),
  );

  for (let index = 0; index < 100; index += 1) {
    const decision = decide(compiled, { ...request, path: `/split/${index}` });
    assert.equal(decision.outcome, "forward");
    if (decision.outcome === "forward") {
      assert.equal(decision.backend.name, "svc-b");
    }
  }
});

test("all weights zero returns a deterministic 500", () => {
  const compiled = compileSnapshot(
    snapshot({
      gateways: [gatewayInput],
      httpRoutes: [
        route({
          namespace: "mesh",
          name: "all-zero-route",
          hostnames: ["app.example.com"],
          rules: [
            rule(
              [{ path: { type: "PathPrefix", value: "/split" } }],
              [
                backend("mesh", "svc-a", 0),
                backend("mesh", "svc-b", 0),
              ],
            ),
          ],
        }),
      ],
      services: [service("mesh", "svc-a"), service("mesh", "svc-b")],
    }),
  );

  const decision = decide(compiled, request);
  assert.equal(decision.outcome, "error");
  if (decision.outcome === "error") {
    assert.equal(decision.statusCode, 500);
    assert.equal(decision.reason, "AllWeightsZero");
  }
  assert.deepEqual(decide(compiled, request), decision);

  const routeStatus = compiled.gateways[0].routeStatuses[0];
  assert.ok(
    routeStatus.conditions.some(
      (condition) =>
        condition.type === "ResolvedRefs" && condition.reason === "AllWeightsZero",
    ),
  );
});

test("invalid backend weight is flagged and isolated", () => {
  const compiled = compileSnapshot(
    snapshot({
      gateways: [gatewayInput],
      httpRoutes: [
        route({
          namespace: "mesh",
          name: "bad-weight-route",
          hostnames: ["app.example.com"],
          rules: [
            rule(
              [{ path: { type: "PathPrefix", value: "/split" } }],
              [
                backend("mesh", "svc-a", -5),
                backend("mesh", "svc-b", 10),
              ],
            ),
          ],
        }),
      ],
      services: [service("mesh", "svc-a"), service("mesh", "svc-b")],
    }),
  );

  const [bad, good] = compiled.gateways[0].rules[0].backends;
  assert.equal(bad.valid, false);
  assert.equal(bad.invalidReason, "InvalidWeight");
  assert.equal(good.valid, true);

  const outcomes = new Set<string>();
  for (let index = 0; index < 50; index += 1) {
    const decision = decide(compiled, { ...request, path: `/split/${index}` });
    outcomes.add(decisionKey(decision));
  }
  assert.ok(outcomes.has("forward:svc-b"));
  assert.ok(!outcomes.has("forward:svc-a"));
});

test("missing backend ref still participates as a 500 shard at its weight", () => {
  const compiled = compileSnapshot(
    snapshot({
      gateways: [gatewayInput],
      httpRoutes: [
        route({
          namespace: "mesh",
          name: "ghost-route",
          hostnames: ["app.example.com"],
          rules: [
            rule(
              [{ path: { type: "PathPrefix", value: "/split" } }],
              [
                backend("mesh", "ghost-svc", 5),
                backend("mesh", "svc-b", 5),
              ],
            ),
          ],
        }),
      ],
      services: [service("mesh", "svc-b")],
    }),
  );

  const outcomes = new Set<string>();
  for (let index = 0; index < 40; index += 1) {
    const decision = decide(compiled, { ...request, path: `/split/${index}` });
    outcomes.add(decisionKey(decision));
  }
  assert.ok(outcomes.has("error:BackendNotFound"));
  assert.ok(outcomes.has("forward:svc-b"));
});

function decisionKey(decision: ReturnType<typeof decide>): string {
  if (decision.outcome === "forward") {
    return `forward:${decision.backend.name}`;
  }
  if (decision.outcome === "error") {
    return `error:${decision.reason}`;
  }
  return "no-match";
}

test("FNV-1a hash is stable across invocations", () => {
  assert.equal(fnv1a32("GET app.example.com/split"), fnv1a32("GET app.example.com/split"));
  assert.notEqual(fnv1a32("a"), fnv1a32("b"));
});
