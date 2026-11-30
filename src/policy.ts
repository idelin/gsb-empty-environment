import {
  domainMatches,
  getHostname,
  getSiteRelation,
  isPublicSuffix,
  normalizeHostname,
  parseOrigin,
  pathMatches,
  type SiteRelation,
} from "./site.ts";
import { isValidCookieName, isValidCookieValue } from "./set-cookie.ts";
import {
  type BlockedCookie,
  type CookieBlockReason,
  type CookieForRequest,
  type CookieRequestContext,
  type CookieSameSite,
  type CookieSelection,
  type CookieSelectionOptions,
  type CookieSendDecision,
} from "./types.ts";

const SAFE_METHODS = new Set(["GET", "HEAD", "OPTIONS", "TRACE"]);

interface ResolvedRequest {
  target: URL;
  source: URL | null;
  relation: SiteRelation;
  sourceOrigin: string | null;
  method: string;
  topLevelNavigation: boolean;
  secure: boolean;
  now: number;
}

function nowFrom(value: number | Date | string | null | undefined): number {
  if (value instanceof Date) {
    return value.getTime();
  }
  if (typeof value === "number" && Number.isFinite(value)) {
    return value;
  }
  if (typeof value === "string") {
    const parsed = Date.parse(value);
    return Number.isNaN(parsed) ? Date.now() : parsed;
  }
  return Date.now();
}

function resolveRequest(request: CookieRequestContext, nowOverride?: number | Date): ResolvedRequest {
  const urlInput = request.url ?? request.requestUrl;
  if (urlInput === undefined) {
    throw new TypeError("A request URL is required for a cookie send decision");
  }

  const target = urlInput instanceof URL ? new URL(urlInput.toString()) : new URL(String(urlInput));
  const method = String(request.method ?? request.requestMethod ?? "GET").toUpperCase();
  const topLevelNavigation = request.topLevelNavigation ?? request.isTopLevelNavigation ?? request.topLevel ?? false;
  const secure = target.protocol === "https:";

  let source: URL | null = null;
  const originValue =
    request.origin !== undefined
      ? request.origin
      : request.requestOrigin !== undefined
        ? request.requestOrigin
        : request.siteForCookies !== undefined
          ? request.siteForCookies
          : undefined;

  if (originValue !== undefined) {
    if (originValue === null) {
      source = null;
    } else {
      const originText = String(originValue).trim().toLowerCase();
      if (originText.length === 0 || originText === "null") {
        source = null;
      } else {
        source = parseOrigin(originValue);
      }
    }
  } else {
    source = new URL(target.origin);
  }

  let relation: SiteRelation;
  if (request.siteRelation !== undefined) {
    relation = request.siteRelation;
  } else if (source === null) {
    relation = "cross-site";
  } else {
    relation = getSiteRelation(source, target);
  }

  const now = nowOverride === undefined ? nowFrom(request.now) : nowFrom(nowOverride);
  return {
    target,
    source,
    relation,
    sourceOrigin: source === null ? null : source.origin,
    method,
    topLevelNavigation,
    secure,
    now,
  };
}

export function normalizeSameSite(value: CookieForRequest["sameSite"]): CookieSameSite | null {
  if (value === null || value === undefined) {
    return null;
  }
  if (value === "Strict" || value === "Lax" || value === "None") {
    return value;
  }
  const lower = String(value).toLowerCase();
  if (lower === "strict") {
    return "Strict";
  }
  if (lower === "lax") {
    return "Lax";
  }
  if (lower === "none") {
    return "None";
  }
  return null;
}

function cookiePrefix(cookie: CookieForRequest): "__Host-" | "__Secure-" | null {
  if (cookie.name.startsWith("__Host-")) {
    return "__Host-";
  }
  if (cookie.name.startsWith("__Secure-")) {
    return "__Secure-";
  }
  return null;
}

function cookieExpiry(cookie: CookieForRequest): number | null {
  if (typeof cookie.expiresAt === "number" && Number.isFinite(cookie.expiresAt)) {
    return cookie.expiresAt;
  }
  if (cookie.expires instanceof Date) {
    return cookie.expires.getTime();
  }
  if (typeof cookie.expires === "number" && Number.isFinite(cookie.expires)) {
    return cookie.expires;
  }
  if (typeof cookie.expires === "string") {
    const parsed = Date.parse(cookie.expires);
    if (!Number.isNaN(parsed)) {
      return parsed;
    }
  }
  if (typeof cookie.maxAge === "number" && Number.isFinite(cookie.maxAge)) {
    if (cookie.maxAge <= 0) {
      return 0;
    }
    if (typeof cookie.creationTime === "number" && Number.isFinite(cookie.creationTime)) {
      return cookie.creationTime + cookie.maxAge * 1000;
    }
  }
  return null;
}

function normalizeCookieDomain(domain: string | null | undefined): string | null {
  if (domain === null || domain === undefined) {
    return null;
  }
  const normalized = normalizeHostname(domain).replace(/^\.+/, "");
  return normalized.length > 0 ? normalized : null;
}

interface DecisionInternal {
  decision: CookieSendDecision;
  cookieDomain: string | null;
  hostOnly: boolean;
}

function deny(
  resolved: ResolvedRequest,
  sameSite: CookieSameSite,
  reason: CookieBlockReason,
): CookieSendDecision {
  return {
    allowed: false,
    reason,
    siteRelation: resolved.relation,
    sameSite,
    targetOrigin: resolved.target.origin,
    sourceOrigin: resolved.sourceOrigin,
    topLevelNavigation: resolved.topLevelNavigation,
    method: resolved.method,
  };
}

function allow(resolved: ResolvedRequest, sameSite: CookieSameSite): CookieSendDecision {
  return {
    allowed: true,
    reason: "allowed",
    siteRelation: resolved.relation,
    sameSite,
    targetOrigin: resolved.target.origin,
    sourceOrigin: resolved.sourceOrigin,
    topLevelNavigation: resolved.topLevelNavigation,
    method: resolved.method,
  };
}

function decide(cookie: CookieForRequest, resolved: ResolvedRequest): DecisionInternal {
  const rawSameSite = cookie.sameSite;
  const normalizedSameSite = normalizeSameSite(rawSameSite);
  const sameSite = normalizedSameSite ?? "Lax";
  const domain = normalizeCookieDomain(cookie.domain);
  const hostOnly = cookie.hostOnly ?? (cookie.domain === null || cookie.domain === undefined);
  const targetHost = getHostname(resolved.target);

  if (!isValidCookieName(cookie.name) || !isValidCookieValue(cookie.value)) {
    return { decision: deny(resolved, sameSite, "invalid-cookie"), cookieDomain: domain, hostOnly };
  }
  if (rawSameSite !== undefined && rawSameSite !== null && normalizedSameSite === null) {
    return { decision: deny(resolved, sameSite, "invalid-cookie"), cookieDomain: domain, hostOnly };
  }

  const prefix = cookiePrefix(cookie);
  if (prefix === "__Secure-" && (!cookie.secure || !resolved.secure)) {
    return {
      decision: deny(
        resolved,
        sameSite,
        cookie.secure ? "secure-prefix-on-insecure-request" : "secure-prefix-without-secure",
      ),
      cookieDomain: domain,
      hostOnly,
    };
  }
  if (prefix === "__Host-") {
    if (!cookie.secure) {
      return { decision: deny(resolved, sameSite, "host-prefix-without-secure"), cookieDomain: domain, hostOnly };
    }
    if (!resolved.secure) {
      return {
        decision: deny(resolved, sameSite, "host-prefix-without-secure"),
        cookieDomain: domain,
        hostOnly,
      };
    }
    if (!hostOnly || domain !== null) {
      return {
        decision: deny(resolved, sameSite, "host-prefix-without-host-only-scope"),
        cookieDomain: domain,
        hostOnly,
      };
    }
    if (cookie.path !== "/") {
      return {
        decision: deny(resolved, sameSite, "host-prefix-without-root-path"),
        cookieDomain: domain,
        hostOnly,
      };
    }
    if (cookie.pathAttribute !== undefined && cookie.pathAttribute !== null && cookie.pathAttribute !== "/") {
      return {
        decision: deny(resolved, sameSite, "host-prefix-without-root-path"),
        cookieDomain: domain,
        hostOnly,
      };
    }
  }

  if (sameSite === "None" && !cookie.secure) {
    return { decision: deny(resolved, sameSite, "samesite-none-without-secure"), cookieDomain: domain, hostOnly };
  }

  if (domain !== null && !hostOnly) {
    if (isPublicSuffix(domain)) {
      return { decision: deny(resolved, sameSite, "invalid-domain"), cookieDomain: domain, hostOnly };
    }
    if (cookie.sourceHost !== undefined && cookie.sourceHost !== null) {
      const sourceHost = normalizeHostname(cookie.sourceHost);
      if (sourceHost.length > 0 && sourceHost !== domain) {
        return { decision: deny(resolved, sameSite, "domain-scope-overbroad"), cookieDomain: domain, hostOnly };
      }
    }
    if (!domainMatches(targetHost, domain)) {
      return { decision: deny(resolved, sameSite, "domain-mismatch"), cookieDomain: domain, hostOnly };
    }
  } else {
    const expectedHost = domain ?? (cookie.sourceHost ? normalizeHostname(cookie.sourceHost) : null);
    if (expectedHost !== null && targetHost !== expectedHost) {
      return { decision: deny(resolved, sameSite, "domain-mismatch"), cookieDomain: domain, hostOnly };
    }
  }

  if (cookie.path !== undefined && cookie.path !== null && !pathMatches(resolved.target.pathname, cookie.path)) {
    return { decision: deny(resolved, sameSite, "path-mismatch"), cookieDomain: domain, hostOnly };
  }

  if (cookie.secure && !resolved.secure) {
    return {
      decision: deny(resolved, sameSite, "secure-cookie-on-insecure-request"),
      cookieDomain: domain,
      hostOnly,
    };
  }

  const expiry = cookieExpiry(cookie);
  if (expiry !== null && expiry <= resolved.now) {
    return { decision: deny(resolved, sameSite, "expired"), cookieDomain: domain, hostOnly };
  }

  if (resolved.relation === "cross-site") {
    if (sameSite === "Strict") {
      return { decision: deny(resolved, sameSite, "samesite-strict-cross-site"), cookieDomain: domain, hostOnly };
    }
    if (sameSite === "Lax") {
      if (!resolved.topLevelNavigation || !SAFE_METHODS.has(resolved.method)) {
        return {
          decision: deny(resolved, sameSite, "samesite-lax-cross-site"),
          cookieDomain: domain,
          hostOnly,
        };
      }
    }
    if (sameSite === "None" && (!cookie.secure || !resolved.secure)) {
      return {
        decision: deny(resolved, sameSite, "samesite-none-without-secure"),
        cookieDomain: domain,
        hostOnly,
      };
    }
  }

  return { decision: allow(resolved, sameSite), cookieDomain: domain, hostOnly };
}

export function shouldSendCookie(cookie: CookieForRequest, request: CookieRequestContext): CookieSendDecision {
  const resolved = resolveRequest(request);
  return decide(cookie, resolved).decision;
}

export const decideCookieSend = shouldSendCookie;
export const evaluateCookieSend = shouldSendCookie;

function sortCookies(cookies: CookieForRequest[]): CookieForRequest[] {
  return [...cookies].sort((left, right) => {
    const leftPath = left.path ?? "/";
    const rightPath = right.path ?? "/";
    if (leftPath.length !== rightPath.length) {
      return rightPath.length - leftPath.length;
    }
    const leftCreation = left.creationTime ?? 0;
    const rightCreation = right.creationTime ?? 0;
    return leftCreation - rightCreation;
  });
}

export function filterCookiesForRequest(
  cookies: ReadonlyArray<CookieForRequest>,
  request: CookieRequestContext,
  options?: CookieSelectionOptions,
): CookieSelection {
  const resolved = resolveRequest(request, options?.now);
  const allowed: CookieForRequest[] = [];
  const blocked: BlockedCookie[] = [];

  for (const cookie of cookies) {
    const outcome = decide(cookie, resolved);
    if (outcome.decision.allowed) {
      allowed.push(cookie);
    } else {
      blocked.push({ cookie, reason: outcome.decision.reason as CookieBlockReason });
    }
  }

  const counts = new Map<string, number>();
  for (const cookie of allowed) {
    counts.set(cookie.name, (counts.get(cookie.name) ?? 0) + 1);
  }
  const duplicateNames = [...counts.entries()]
    .filter(([, count]) => count > 1)
    .map(([name]) => name)
    .sort();

  let selected = allowed;
  if (duplicateNames.length > 0 && options?.allowDuplicateNames !== true) {
    const duplicateSet = new Set(duplicateNames);
    selected = allowed.filter((cookie) => !duplicateSet.has(cookie.name));
    for (const cookie of allowed) {
      if (duplicateSet.has(cookie.name)) {
        blocked.push({ cookie, reason: "duplicate-cookie-name" });
      }
    }
  }

  selected = sortCookies(selected);
  const header = selected.map((cookie) => `${cookie.name}=${cookie.value}`).join("; ");
  return {
    ok: true,
    cookies: selected,
    header,
    blocked,
    duplicateNames,
    tossSuspected: duplicateNames.length > 0,
    siteRelation: resolved.relation,
    targetOrigin: resolved.target.origin,
    sourceOrigin: resolved.sourceOrigin,
    topLevelNavigation: resolved.topLevelNavigation,
    method: resolved.method,
  };
}

export const selectCookiesForRequest = filterCookiesForRequest;

export function buildCookieHeader(
  cookies: ReadonlyArray<CookieForRequest>,
  request: CookieRequestContext,
  options?: CookieSelectionOptions,
): string {
  return filterCookiesForRequest(cookies, request, options).header;
}

export function filterCookieHeader(
  cookies: ReadonlyArray<CookieForRequest>,
  request: CookieRequestContext,
  options?: CookieSelectionOptions,
): string {
  return buildCookieHeader(cookies, request, options);
}
