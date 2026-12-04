/**
 * Kubernetes Gateway API resource model and engine types.
 *
 * The resource shapes mirror the v1 Gateway API objects
 * (Gateway / HTTPRoute / ReferenceGrant / Service) as plain data, so
 * snapshots can be produced from JSON or an informer cache.
 */

export type GroupKind = {
  group: string;
  kind: string;
};

export type ObjectMeta = {
  namespace: string;
  name: string;
  creationTimestamp?: string;
  labels?: Record<string, string>;
};

// ---------------------------------------------------------------------------
// Gateway
// ---------------------------------------------------------------------------

export type AllowedRoutes = {
  // Same     -> only routes in the Gateway namespace
  // All      -> routes from every namespace
  // Selector -> only namespaces whose labels match `selector`
  from: "Same" | "All" | "Selector";
  selector?: LabelSelector;
};

export type LabelSelector = {
  matchLabels?: Record<string, string>;
  matchExpressions?: LabelSelectorRequirement[];
};

export type LabelSelectorRequirement = {
  key: string;
  operator: "In" | "NotIn" | "Exists" | "DoesNotExist";
  values?: string[];
};

export type Listener = {
  name: string;
  protocol: "HTTP" | "HTTPS";
  port: number;
  // Empty or undefined means "matches every hostname".
  hostnames?: string[];
  allowedRoutes?: AllowedRoutes;
};

export type GatewaySpec = {
  listeners: Listener[];
};

export type Gateway = {
  apiVersion?: string;
  kind?: "Gateway";
  metadata: ObjectMeta;
  spec: GatewaySpec;
};

// ---------------------------------------------------------------------------
// HTTPRoute
// ---------------------------------------------------------------------------

export type PathMatchType = "Exact" | "PathPrefix" | "RegularExpression";

export type HTTPPathMatch = {
  type: PathMatchType;
  value: string;
};

export type HTTPHeaderMatch = {
  type: "Exact";
  name: string;
  value: string;
};

export type HTTPQueryParamMatch = {
  type: "Exact";
  name: string;
  value: string;
};

export type HTTPMethodMatch =
  | "GET"
  | "HEAD"
  | "POST"
  | "PUT"
  | "DELETE"
  | "PATCH"
  | "OPTIONS"
  | "CONNECT"
  | "TRACE";

export type HTTPRouteMatch = {
  path?: HTTPPathMatch;
  headers?: HTTPHeaderMatch[];
  queryParams?: HTTPQueryParamMatch[];
  method?: HTTPMethodMatch;
};

export type BackendRef = {
  group?: string;
  kind?: string;
  // Omitted means the route own namespace.
  namespace?: string;
  name: string;
  port?: number;
  // Non-negative integer. Omitted defaults to 1; 0 receives no traffic.
  weight?: number;
};

export type HTTPRouteRule = {
  name?: string;
  matches?: HTTPRouteMatch[];
  backendRefs?: BackendRef[];
};

export type HTTPRouteSpec = {
  hostnames?: string[];
  rules: HTTPRouteRule[];
};

export type HTTPRoute = {
  apiVersion?: string;
  kind?: "HTTPRoute";
  metadata: ObjectMeta;
  spec: HTTPRouteSpec;
};

// ---------------------------------------------------------------------------
// ReferenceGrant
// ---------------------------------------------------------------------------

export type ReferenceGrantFrom = GroupKind & {
  namespace: string;
};

export type ReferenceGrantTo = GroupKind & {
  // Empty name is a wildcard for every object of the group/kind.
  name?: string;
};

export type ReferenceGrant = {
  apiVersion?: string;
  kind?: "ReferenceGrant";
  metadata: ObjectMeta;
  spec: {
    from: ReferenceGrantFrom[];
    to: ReferenceGrantTo[];
  };
};

// ---------------------------------------------------------------------------
// Service (existence is enough for resolution)
// ---------------------------------------------------------------------------

export type Service = {
  apiVersion?: string;
  kind?: "Service";
  metadata: ObjectMeta;
  spec?: {
    ports?: Array<{ name?: string; port: number }>;
  };
};

export type Snapshot = {
  gateways: Gateway[];
  httpRoutes: HTTPRoute[];
  referenceGrants: ReferenceGrant[];
  services: Service[];
  /**
   * Labels per namespace name, used when a Listener selects routes via
   * allowedRoutes.from = Selector. Optional because Same/All do not need it.
   */
  namespaceLabels?: Record<string, Record<string, string>>;
};

// ---------------------------------------------------------------------------
// Status reporting
// ---------------------------------------------------------------------------

export type ConditionType = "Accepted" | "ResolvedRefs" | "Programmed";

export type ConditionReason =
  | "Accepted"
  | "NotAllowedByListeners"
  | "NoMatchingListenerHostname"
  | "NoConflictingHostname"
  | "BackendNotFound"
  | "RefNotPermitted"
  | "InvalidWeight"
  | "AllWeightsZero"
  | "Ready";

export type Condition = {
  type: ConditionType;
  status: "True" | "False";
  reason: ConditionReason;
  message: string;
};

export type ListenerStatus = {
  name: string;
  attachedRoutes: number;
  conditions: Condition[];
};

export type GatewayStatus = {
  namespace: string;
  name: string;
  listeners: ListenerStatus[];
  conditions: Condition[];
};

export type HTTPRouteStatus = {
  namespace: string;
  name: string;
  // Parent references keyed by `${gatewayNamespace}/${gatewayName}`.
  parents: Record<string, Condition[]>;
  // Route-level ResolvedRefs-style conditions aggregated across rules.
  conditions: Condition[];
};

export type CompiledBackend = {
  ref: BackendRef;
  targetNamespace: string;
  weight: number;
  valid: boolean;
  // Undefined when valid; explains why the backend can never receive traffic.
  invalidReason?: "BackendNotFound" | "RefNotPermitted" | "InvalidWeight";
};

export type CompiledRule = {
  routeNamespace: string;
  routeName: string;
  ruleIndex: number;
  creationTimestamp: string;
  // Parsed route hostnames; an empty array means "all hostnames".
  hostnames: import("./hostname.js").HostnameTerm[];
  matches: HTTPRouteMatch[];
  backends: CompiledBackend[];
  // Sum of weights of valid, positive-weight backends.
  effectiveWeightSum: number;
};

export type CompiledGateway = {
  gateway: Gateway;
  rules: CompiledRule[];
  gatewayStatus: GatewayStatus;
  routeStatuses: HTTPRouteStatus[];
};

export type CompiledSnapshot = {
  gateways: CompiledGateway[];
};

// ---------------------------------------------------------------------------
// Runtime request model and decision output
// ---------------------------------------------------------------------------

export type HTTPRequest = {
  method: string;
  // Host header or :authority, without port and lower-cased by the caller.
  hostname: string;
  path: string;
  headers?: Record<string, string>;
  queryParams?: Record<string, string>;
};

export type RouteDecision =
  | {
      outcome: "forward";
      statusCode: 200;
      backend: {
        namespace: string;
        name: string;
        port?: number;
      };
      matched: {
        gatewayNamespace: string;
        gatewayName: string;
        routeNamespace: string;
        routeName: string;
        ruleIndex: number;
      };
    }
  | {
      outcome: "error";
      statusCode: 500;
      reason: "RefNotPermitted" | "BackendNotFound" | "InvalidWeight" | "AllWeightsZero";
      matched: {
        gatewayNamespace: string;
        gatewayName: string;
        routeNamespace: string;
        routeName: string;
        ruleIndex: number;
      };
    }
  | {
      outcome: "no-match";
      statusCode: 404;
    };

export type GatewayKey = string;
