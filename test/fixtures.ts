import type {
  BackendRef,
  Gateway,
  HTTPRoute,
  HTTPRouteMatch,
  HTTPRouteRule,
  ReferenceGrant,
  Service,
  Snapshot,
} from "../src/types.js";

let sequence = 0;

function uid(prefix: string): string {
  sequence += 1;
  return `${prefix}-${sequence}`;
}

export function service(namespace: string, name: string): Service {
  return {
    apiVersion: "v1",
    kind: "Service",
    metadata: { namespace, name },
    spec: { ports: [{ port: 80 }] },
  };
}

export function gateway(input: {
  namespace: string;
  name: string;
  listeners: Gateway["spec"]["listeners"];
}): Gateway {
  return {
    apiVersion: "gateway.networking.k8s.io/v1",
    kind: "Gateway",
    metadata: { namespace: input.namespace, name: input.name },
    spec: { listeners: input.listeners },
  };
}

export function route(input: {
  namespace: string;
  name: string;
  hostnames?: string[];
  creationTimestamp?: string;
  rules: HTTPRouteRule[];
}): HTTPRoute {
  return {
    apiVersion: "gateway.networking.k8s.io/v1",
    kind: "HTTPRoute",
    metadata: {
      namespace: input.namespace,
      name: input.name,
      creationTimestamp: input.creationTimestamp ?? "2026-01-01T00:00:00Z",
    },
    spec: {
      hostnames: input.hostnames,
      rules: input.rules,
    },
  };
}

export function rule(
  matches: HTTPRouteMatch[] | undefined,
  backendRefs: BackendRef[],
  name?: string,
): HTTPRouteRule {
  return { name, matches, backendRefs };
}

export function backend(
  namespace: string | undefined,
  name: string,
  weight?: number,
): BackendRef {
  return namespace === undefined
    ? { name, weight }
    : { namespace, name, weight };
}

export function grant(input: {
  namespace: string;
  fromNamespace: string;
  toName?: string;
  fromGroup?: string;
  fromKind?: string;
  toGroup?: string;
  toKind?: string;
}): ReferenceGrant {
  return {
    apiVersion: "gateway.networking.k8s.io/v1beta1",
    kind: "ReferenceGrant",
    metadata: { namespace: input.namespace, name: uid("grant") },
    spec: {
      from: [
        {
          group: input.fromGroup ?? "gateway.networking.k8s.io",
          kind: input.fromKind ?? "HTTPRoute",
          namespace: input.fromNamespace,
        },
      ],
      to: [
        {
          group: input.toGroup ?? "",
          kind: input.toKind ?? "Service",
          name: input.toName,
        },
      ],
    },
  };
}

export function snapshot(partial: Partial<Snapshot>): Snapshot {
  return {
    gateways: partial.gateways ?? [],
    httpRoutes: partial.httpRoutes ?? [],
    referenceGrants: partial.referenceGrants ?? [],
    services: partial.services ?? [],
    namespaceLabels: partial.namespaceLabels,
  };
}
