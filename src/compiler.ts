import { GrantRegistry, HTTP_ROUTE_GROUP_KIND, SERVICE_GROUP_KIND } from "./grants.js";
import {
  type HostnameTerm,
  intersectHostnameLists,
  parseHostname,
} from "./hostname.js";
import { matchesSelector } from "./selector.js";
import type {
  BackendRef,
  CompiledBackend,
  CompiledGateway,
  CompiledRule,
  CompiledSnapshot,
  Condition,
  Gateway,
  GatewayStatus,
  HTTPRoute,
  HTTPRouteStatus,
  Listener,
  ListenerStatus,
  Service,
  Snapshot,
} from "./types.js";

type ServiceIndex = Map<string, Service>;

export function serviceKey(namespace: string, name: string): string {
  return `${namespace}/${name}`;
}

function condition(
  type: Condition["type"],
  status: Condition["status"],
  reason: Condition["reason"],
  message: string,
): Condition {
  return { type, status, reason, message };
}

/** Whether a listener allows routes from the given namespace. */
export function namespaceAllowed(
  gatewayNamespace: string,
  listener: Listener,
  routeNamespace: string,
  namespaceLabels: Map<string, Record<string, string>>,
): boolean {
  const policy = listener.allowedRoutes?.from ?? "Same";
  if (policy === "All") {
    return true;
  }
  if (policy === "Same") {
    return routeNamespace === gatewayNamespace;
  }
  return matchesSelector(
    listener.allowedRoutes?.selector,
    namespaceLabels.get(routeNamespace),
  );
}

function buildServiceIndex(services: Service[]): ServiceIndex {
  const index: ServiceIndex = new Map();
  for (const service of services) {
    index.set(serviceKey(service.metadata.namespace, service.metadata.name), service);
  }
  return index;
}

/**
 * Compile a full resource snapshot into per-Gateway routing tables plus
 * deterministic Gateway/HTTPRoute status reports.
 */
export function compileSnapshot(snapshot: Snapshot): CompiledSnapshot {
  const serviceIndex = buildServiceIndex(snapshot.services);
  const labels = new Map<string, Record<string, string>>(
    Object.entries(snapshot.namespaceLabels ?? {}),
  );
  const grants = new GrantRegistry(snapshot.referenceGrants);

  const gateways = snapshot.gateways.map((gateway) =>
    compileGateway(gateway, snapshot.httpRoutes, serviceIndex, grants, labels),
  );
  return { gateways };
}

function compileGateway(
  gateway: Gateway,
  routes: HTTPRoute[],
  serviceIndex: ServiceIndex,
  grants: GrantRegistry,
  namespaceLabels: Map<string, Record<string, string>>,
): CompiledGateway {
  const gatewayNamespace = gateway.metadata.namespace;
  const rules: CompiledRule[] = [];
  const routeStatuses = new Map<string, HTTPRouteStatus>();
  const listenerAttached = new Map<string, Set<string>>();

  for (const listener of gateway.spec.listeners) {
    listenerAttached.set(listener.name, new Set());
  }

  const ensureRouteStatus = (route: HTTPRoute): HTTPRouteStatus => {
    const key = serviceKey(route.metadata.namespace, route.metadata.name);
    let status = routeStatuses.get(key);
    if (!status) {
      status = {
        namespace: route.metadata.namespace,
        name: route.metadata.name,
        parents: {},
        conditions: [],
      };
      routeStatuses.set(key, status);
    }
    return status;
  };

  for (const route of routes) {
    const routeStatus = ensureRouteStatus(route);
    const parentKey = serviceKey(gatewayNamespace, gateway.metadata.name);

    let attachedToAnyListener = false;
    let blockedByNamespace = false;

    for (const listener of gateway.spec.listeners) {
      const allowed = namespaceAllowed(
        gatewayNamespace,
        listener,
        route.metadata.namespace,
        namespaceLabels,
      );
      if (!allowed) {
        blockedByNamespace = true;
        continue;
      }

      const intersection = intersectHostnameLists(
        listener.hostnames,
        route.spec.hostnames,
      );
      if (intersection.kind === "empty") {
        continue;
      }

      attachedToAnyListener = true;
      listenerAttached
        .get(listener.name)!
        .add(serviceKey(route.metadata.namespace, route.metadata.name));
    }

    if (attachedToAnyListener) {
      routeStatus.parents[parentKey] = [
        condition(
          "Accepted",
          "True",
          "Accepted",
          "Route attached to at least one Gateway listener",
        ),
      ];
      const compiled = compileRouteRules(route, serviceIndex, grants);
      rules.push(...compiled);
      const aggregated = aggregateRouteConditions(route, compiled);
      routeStatus.conditions = aggregated;
    } else {
      const reason = blockedByNamespace
        ? "NotAllowedByListeners"
        : "NoMatchingListenerHostname";
      const message = blockedByNamespace
        ? "No listener allows this route namespace"
        : "No listener hostname intersects route hostnames";
      routeStatus.parents[parentKey] = [
        condition("Accepted", "False", reason, message),
      ];
      routeStatus.conditions = [
        condition("Accepted", "False", reason, message),
      ];
    }
  }

  const gatewayStatus = buildGatewayStatus(gateway, listenerAttached);
  return {
    gateway,
    rules,
    gatewayStatus,
    routeStatuses: [...routeStatuses.values()],
  };
}

function compileRouteRules(
  route: HTTPRoute,
  serviceIndex: ServiceIndex,
  grants: GrantRegistry,
): CompiledRule[] {
  const hostnames: HostnameTerm[] = (route.spec.hostnames ?? []).map(parseHostname);

  return route.spec.rules.map((rule, ruleIndex) => {
    const backends = (rule.backendRefs ?? []).map((ref) =>
      resolveBackend(ref, route.metadata.namespace, serviceIndex, grants),
    );
    const effectiveWeightSum = backends.reduce((sum, backend) => {
      return backend.valid && backend.weight > 0 ? sum + backend.weight : sum;
    }, 0);
    return {
      routeNamespace: route.metadata.namespace,
      routeName: route.metadata.name,
      ruleIndex,
      creationTimestamp: route.metadata.creationTimestamp ?? "",
      hostnames,
      matches: rule.matches ?? [],
      backends,
      effectiveWeightSum,
    };
  });
}

function resolveBackend(
  ref: BackendRef,
  routeNamespace: string,
  serviceIndex: ServiceIndex,
  grants: GrantRegistry,
): CompiledBackend {
  const targetNamespace = ref.namespace ?? routeNamespace;
  const group = ref.group ?? "";
  const kind = ref.kind ?? "Service";

  const invalidWeight =
    ref.weight !== undefined && (!Number.isInteger(ref.weight) || ref.weight < 0);
  if (invalidWeight) {
    return {
      ref,
      targetNamespace,
      weight: 0,
      valid: false,
      invalidReason: "InvalidWeight",
    };
  }

  const weight = ref.weight ?? 1;
  const exists =
    group === SERVICE_GROUP_KIND.group &&
    kind === SERVICE_GROUP_KIND.kind &&
    serviceIndex.has(serviceKey(targetNamespace, ref.name));
  if (!exists) {
    return {
      ref,
      targetNamespace,
      weight,
      valid: false,
      invalidReason: "BackendNotFound",
    };
  }

  if (targetNamespace !== routeNamespace) {
    const permitted = grants.isReferencePermitted({
      fromGroup: HTTP_ROUTE_GROUP_KIND.group,
      fromKind: HTTP_ROUTE_GROUP_KIND.kind,
      fromNamespace: routeNamespace,
      toGroup: group,
      toKind: kind,
      toName: ref.name,
      toNamespace: targetNamespace,
    });
    if (!permitted) {
      return {
        ref,
        targetNamespace,
        weight,
        valid: false,
        invalidReason: "RefNotPermitted",
      };
    }
  }

  return { ref, targetNamespace, weight, valid: true };
}

function aggregateRouteConditions(
  route: HTTPRoute,
  compiledRules: CompiledRule[],
): Condition[] {
  const result: Condition[] = [];
  const reasons = new Set<NonNullable<CompiledBackend["invalidReason"]>>();
  let allWeightsZero = false;

  for (const compiled of compiledRules) {
    if (compiled.backends.length > 0 && compiled.effectiveWeightSum === 0) {
      allWeightsZero = true;
    }
    for (const backend of compiled.backends) {
      if (!backend.valid && backend.invalidReason) {
        reasons.add(backend.invalidReason);
      }
    }
  }

  if (reasons.size === 0 && !allWeightsZero) {
    result.push(
      condition(
        "ResolvedRefs",
        "True",
        "Accepted",
        "All backend references resolved successfully",
      ),
    );
    return result;
  }

  for (const reason of reasons) {
    result.push(
      condition(
        "ResolvedRefs",
        "False",
        reason,
        `Route ${route.metadata.namespace}/${route.metadata.name} has an invalid backend: ${reason}`,
      ),
    );
  }
  if (allWeightsZero) {
    result.push(
      condition(
        "ResolvedRefs",
        "False",
        "AllWeightsZero",
        "Every backend shard has zero effective weight",
      ),
    );
  }
  return result;
}

function buildGatewayStatus(
  gateway: Gateway,
  listenerAttached: Map<string, Set<string>>,
): GatewayStatus {
  const listeners: ListenerStatus[] = gateway.spec.listeners.map((listener) => {
    const attached = listenerAttached.get(listener.name) ?? new Set<string>();
    return {
      name: listener.name,
      attachedRoutes: attached.size,
      conditions: [
        condition(
          "Programmed",
          "True",
          "Ready",
          `Listener programmed with ${attached.size} attached route(s)`,
        ),
      ],
    };
  });
  return {
    namespace: gateway.metadata.namespace,
    name: gateway.metadata.name,
    listeners,
    conditions: [
      condition("Programmed", "True", "Ready", "Gateway programmed successfully"),
    ],
  };
}

/**
 * Determine the hostname context of a compiled rule against a concrete
 * request hostname, honoring the rule own hostnames (empty list = any).
 */
export function ruleHostnameContext(
  rule: CompiledRule,
  hostname: string,
): { termType: "exact" | "wildcard" | "any"; suffixLabels: number } | undefined {
  if (rule.hostnames.length === 0) {
    return { termType: "any", suffixLabels: 0 };
  }
  let best: HostnameTerm | undefined;
  let bestScore = -1;
  for (const term of rule.hostnames) {
    const score = hostnameScore(term, hostname);
    if (score !== undefined && score > bestScore) {
      bestScore = score;
      best = term;
    }
  }
  if (!best) {
    return undefined;
  }
  return {
    termType: best.type,
    suffixLabels: best.type === "wildcard" ? countLabels(best.suffix) : 0,
  };
}

function hostnameScore(term: HostnameTerm, hostname: string): number | undefined {
  const host = hostname.toLowerCase();
  if (term.type === "exact") {
    return term.value === host ? 1_000_000 + term.labelCount : undefined;
  }
  if (host === term.suffix || !host.endsWith(`.${term.suffix}`)) {
    return undefined;
  }
  return term.labelCount;
}

function countLabels(hostname: string): number {
  return hostname.split(".").filter((label) => label.length > 0).length;
}
