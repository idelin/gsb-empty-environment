import { ruleHostnameContext } from "./compiler.js";
import { evaluateRule, selectBestCandidate } from "./matching.js";
import type {
  CompiledGateway,
  CompiledSnapshot,
  HTTPRequest,
  RouteDecision,
} from "./types.js";
import { buildRequestKey, selectWeightedBackend } from "./weights.js";

function gatewayKey(gateway: CompiledGateway): string {
  return `${gateway.gateway.metadata.namespace}/${gateway.gateway.metadata.name}`;
}

function noMatch(): RouteDecision {
  return { outcome: "no-match", statusCode: 404 };
}

/**
 * Evaluate a request against one compiled Gateway.
 * Returns undefined when no rule matches, so callers can try other Gateways.
 */
export function routeForGateway(
  compiled: CompiledGateway,
  request: HTTPRequest,
): RouteDecision | undefined {
  const candidates = [];
  for (const rule of compiled.rules) {
    const hostnameContext = ruleHostnameContext(rule, request.hostname);
    if (!hostnameContext) {
      continue;
    }
    candidates.push(...evaluateRule(rule, request, hostnameContext));
  }

  const winner = selectBestCandidate(candidates);
  if (!winner) {
    return undefined;
  }

  const matched = {
    gatewayNamespace: compiled.gateway.metadata.namespace,
    gatewayName: compiled.gateway.metadata.name,
    routeNamespace: winner.rule.routeNamespace,
    routeName: winner.rule.routeName,
    ruleIndex: winner.rule.ruleIndex,
  };

  const requestKey = buildRequestKey({
    hostname: request.hostname,
    path: request.path,
    method: request.method,
  });
  const selection = selectWeightedBackend(winner.rule, requestKey);

  if (selection.kind === "error") {
    return {
      outcome: "error",
      statusCode: 500,
      reason: selection.reason,
      matched,
    };
  }

  return {
    outcome: "forward",
    statusCode: 200,
    backend: {
      namespace: selection.backend.targetNamespace,
      name: selection.backend.ref.name,
      port: selection.backend.ref.port,
    },
    matched,
  };
}

/**
 * Top-level decision entry point.
 *
 * Gateways are consulted in snapshot order; the first Gateway whose compiled
 * rules match the request wins. A matching rule whose selected shard is
 * invalid deterministically returns 500 and is not retried on another
 * Gateway, mirroring data-plane behavior after attachment.
 */
export function decide(
  compiled: CompiledSnapshot,
  request: HTTPRequest,
  gateway?: string,
): RouteDecision {
  const targets = gateway
    ? compiled.gateways.filter((entry) => gatewayKey(entry) === gateway)
    : compiled.gateways;

  for (const target of targets) {
    const decision = routeForGateway(target, request);
    if (decision) {
      return decision;
    }
  }
  return noMatch();
}

/** Convenience helper used by control-plane tooling and tests. */
export function listGatewayKeys(compiled: CompiledSnapshot): string[] {
  return compiled.gateways.map(gatewayKey);
}
