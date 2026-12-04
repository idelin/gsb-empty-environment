/**
 * Gateway API compile and routing engine.
 *
 * Import surface for the service-mesh control plane:
 *
 *   import { compileSnapshot, decide } from "./index.js";
 *   const compiled = compileSnapshot(snapshot);
 *   const decision = decide(compiled, request);
 */

export * from "./types.js";
export * from "./hostname.js";
export * from "./selector.js";
export * from "./grants.js";
export * from "./matching.js";
export * from "./weights.js";
export {
  compileSnapshot,
  namespaceAllowed,
  ruleHostnameContext,
  serviceKey,
} from "./compiler.js";
export { decide, listGatewayKeys, routeForGateway } from "./router.js";
