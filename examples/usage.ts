/**
 * End-to-end usage example for the Gateway API engine.
 * Run after building: node dist/examples/usage.js
 */
import { compileSnapshot, decide } from "../src/index.js";
import type { Snapshot } from "../src/index.js";

const snapshot: Snapshot = {
  gateways: [
    {
      kind: "Gateway",
      metadata: { namespace: "mesh", name: "edge" },
      spec: {
        listeners: [
          {
            name: "http",
            protocol: "HTTP",
            port: 80,
            hostnames: ["*.example.com"],
            allowedRoutes: { from: "All" },
          },
        ],
      },
    },
  ],
  httpRoutes: [
    {
      kind: "HTTPRoute",
      metadata: {
        namespace: "shop",
        name: "catalog",
        creationTimestamp: "2026-01-01T00:00:00Z",
      },
      spec: {
        hostnames: ["shop.example.com"],
        rules: [
          {
            matches: [{ path: { type: "PathPrefix", value: "/v1" } }],
            backendRefs: [
              { namespace: "shop", name: "catalog-v2", weight: 90 },
              { namespace: "shop", name: "catalog-v1", weight: 10 },
            ],
          },
        ],
      },
    },
  ],
  referenceGrants: [
    {
      kind: "ReferenceGrant",
      metadata: { namespace: "shop", name: "from-mesh" },
      spec: {
        from: [
          {
            group: "gateway.networking.k8s.io",
            kind: "HTTPRoute",
            namespace: "shop",
          },
        ],
        to: [{ group: "", kind: "Service" }],
      },
    },
  ],
  services: [
    { kind: "Service", metadata: { namespace: "shop", name: "catalog-v1" } },
    { kind: "Service", metadata: { namespace: "shop", name: "catalog-v2" } },
  ],
};

const compiled = compileSnapshot(snapshot);

console.log(JSON.stringify(compiled.gateways[0].gatewayStatus, null, 2));

for (let index = 0; index < 5; index += 1) {
  const decision = decide(compiled, {
    method: "GET",
    hostname: "shop.example.com",
    path: `/v1/items/${index}`,
  });
  console.log(decision);
}

const apex = decide(compiled, {
  method: "GET",
  hostname: "example.com",
  path: "/v1/items",
});
console.log("apex decision:", apex);
