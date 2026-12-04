import assert from "node:assert/strict";
import { test } from "node:test";
import { compileSnapshot } from "../src/compiler.js";
import { backend, gateway, route, rule, service, snapshot } from "./fixtures.js";

function baseRoute(namespace: string, name: string, hostnames?: string[]) {
  return route({
    namespace,
    name,
    hostnames,
    rules: [rule(undefined, [backend(undefined, "svc")])],
  });
}

test("Same namespace policy only attaches same-namespace routes", () => {
  const gw = gateway({
    namespace: "team-a",
    name: "gw",
    listeners: [
      {
        name: "http",
        protocol: "HTTP",
        port: 80,
        allowedRoutes: { from: "Same" },
      },
    ],
  });
  const compiled = compileSnapshot(
    snapshot({
      gateways: [gw],
      httpRoutes: [
        baseRoute("team-a", "local-route"),
        baseRoute("team-b", "foreign-route"),
      ],
      services: [service("team-a", "svc")],
    }),
  );

  const status = compiled.gateways[0].gatewayStatus.listeners[0];
  assert.equal(status.attachedRoutes, 1);

  const routeStatuses = compiled.gateways[0].routeStatuses;
  const local = routeStatuses.find((entry) => entry.name === "local-route")!;
  const foreign = routeStatuses.find((entry) => entry.name === "foreign-route")!;
  assert.equal(local.parents["team-a/gw"][0].status, "True");
  assert.equal(foreign.parents["team-a/gw"][0].reason, "NotAllowedByListeners");
  assert.equal(compiled.gateways[0].rules.length, 1);
});

test("All namespace policy attaches routes from every namespace", () => {
  const gw = gateway({
    namespace: "team-a",
    name: "gw",
    listeners: [
      {
        name: "http",
        protocol: "HTTP",
        port: 80,
        allowedRoutes: { from: "All" },
      },
    ],
  });
  const compiled = compileSnapshot(
    snapshot({
      gateways: [gw],
      httpRoutes: [
        baseRoute("team-a", "local-route"),
        baseRoute("team-b", "foreign-route"),
      ],
      services: [service("team-a", "svc")],
    }),
  );
  assert.equal(compiled.gateways[0].gatewayStatus.listeners[0].attachedRoutes, 2);
});

test("Selector policy attaches only namespaces matching labels", () => {
  const gw = gateway({
    namespace: "team-a",
    name: "gw",
    listeners: [
      {
        name: "http",
        protocol: "HTTP",
        port: 80,
        allowedRoutes: {
          from: "Selector",
          selector: {
            matchLabels: { tier: "trusted" },
            matchExpressions: [{ key: "env", operator: "In", values: ["prod"] }],
          },
        },
      },
    ],
  });
  const compiled = compileSnapshot(
    snapshot({
      gateways: [gw],
      httpRoutes: [
        baseRoute("trusted", "ok-route"),
        baseRoute("untrusted", "bad-route"),
      ],
      services: [service("team-a", "svc")],
      namespaceLabels: {
        trusted: { tier: "trusted", env: "prod" },
        untrusted: { tier: "other", env: "dev" },
      },
    }),
  );

  const statuses = compiled.gateways[0].routeStatuses;
  const ok = statuses.find((entry) => entry.name === "ok-route")!;
  const bad = statuses.find((entry) => entry.name === "bad-route")!;
  assert.equal(ok.parents["team-a/gw"][0].status, "True");
  assert.equal(bad.parents["team-a/gw"][0].reason, "NotAllowedByListeners");
});

test("hostname mismatch rejects attachment even when namespace is allowed", () => {
  const gw = gateway({
    namespace: "team-a",
    name: "gw",
    listeners: [
      {
        name: "http",
        protocol: "HTTP",
        port: 80,
        hostnames: ["*.example.com"],
        allowedRoutes: { from: "All" },
      },
    ],
  });
  const compiled = compileSnapshot(
    snapshot({
      gateways: [gw],
      httpRoutes: [
        baseRoute("team-b", "apex-route", ["example.com"]),
        baseRoute("team-b", "sub-route", ["api.example.com"]),
      ],
      services: [service("team-a", "svc")],
    }),
  );

  const [apex, sub] = compiled.gateways[0].routeStatuses;
  assert.equal(apex.parents["team-a/gw"][0].reason, "NoMatchingListenerHostname");
  assert.equal(sub.parents["team-a/gw"][0].status, "True");
  assert.equal(compiled.gateways[0].gatewayStatus.listeners[0].attachedRoutes, 1);
});

test("a route attached to multiple listeners is counted once per listener", () => {
  const gw = gateway({
    namespace: "team-a",
    name: "gw",
    listeners: [
      { name: "one", protocol: "HTTP", port: 80, allowedRoutes: { from: "All" } },
      { name: "two", protocol: "HTTP", port: 8080, allowedRoutes: { from: "All" } },
    ],
  });
  const compiled = compileSnapshot(
    snapshot({
      gateways: [gw],
      httpRoutes: [baseRoute("team-b", "shared-route")],
      services: [service("team-a", "svc")],
    }),
  );
  const [one, two] = compiled.gateways[0].gatewayStatus.listeners;
  assert.equal(one.attachedRoutes, 1);
  assert.equal(two.attachedRoutes, 1);
});
