import { getHostname, isIpAddress, isPublicSuffix } from "./site.ts";
import {
  CookieSecurityError,
  type CookieErrorCode,
  type CookieHeaderParseOptions,
  type CookieHeaderResult,
  type CookieHeaderSuccess,
  type CookieParseContext,
  type CookiePrefix,
  type CookieSameSite,
  type ParsedSetCookie,
  type SetCookieResult,
} from "./types.ts";

const TOKEN_RE = /^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/;
const DOMAIN_LABEL_RE = /^[a-z0-9](?:[a-z0-9-]*[a-z0-9])?$/;
const MAX_AGE_RE = /^-?[0-9]+$/;
const KNOWN_ATTRIBUTES = new Set([
  "expires",
  "max-age",
  "domain",
  "path",
  "secure",
  "httponly",
  "samesite",
  "partitioned",
]);

function failure(code: CookieErrorCode, message: string): SetCookieResult {
  const error = new CookieSecurityError(code, message);
  return {
    ok: false,
    cookie: null,
    value: null,
    code,
    message,
    error,
  };
}

function nowFrom(value: number | Date | undefined): number {
  if (value instanceof Date) {
    return value.getTime();
  }
  if (typeof value === "number" && Number.isFinite(value)) {
    return value;
  }
  return Date.now();
}

function validateAscii(raw: string): { ok: true } | { ok: false; code: CookieErrorCode; message: string } {
  for (let index = 0; index < raw.length; index += 1) {
    const code = raw.charCodeAt(index);
    if (code === 0x0d || code === 0x0a) {
      return { ok: false, code: "LINE_BREAK", message: "CR/LF is not permitted in a Set-Cookie value" };
    }
    if (code <= 0x1f || code === 0x7f) {
      return { ok: false, code: "CONTROL_CHARACTER", message: "Control characters are not permitted in a cookie" };
    }
    if (code > 0x7e) {
      return { ok: false, code: "NON_ASCII", message: "Non-ASCII characters are not permitted in a cookie" };
    }
  }
  return { ok: true };
}

export function isValidCookieName(name: string): boolean {
  return name.length > 0 && TOKEN_RE.test(name);
}

function normalizeCookieValue(value: string): string | null {
  let body = value;
  if (value.startsWith('"') || value.endsWith('"')) {
    if (value.length < 2 || !value.startsWith('"') || !value.endsWith('"')) {
      return null;
    }
    body = value.slice(1, -1);
  }

  for (let index = 0; index < body.length; index += 1) {
    const code = body.charCodeAt(index);
    const valid =
      code === 0x21 ||
      (code >= 0x23 && code <= 0x2b) ||
      (code >= 0x2d && code <= 0x3a) ||
      (code >= 0x3c && code <= 0x5b) ||
      (code >= 0x5d && code <= 0x7e);
    if (!valid) {
      return null;
    }
  }
  return body;
}

export function isValidCookieValue(value: string): boolean {
  return normalizeCookieValue(value) !== null;
}

function parseCookiePair(
  text: string,
): { ok: true; name: string; value: string } | { ok: false; code: CookieErrorCode; message: string } {
  const equals = text.indexOf("=");
  if (equals <= 0) {
    return { ok: false, code: "INVALID_COOKIE_PAIR", message: "A cookie must contain a non-empty name and an '=' separator" };
  }

  const name = text.slice(0, equals);
  const rawValue = text.slice(equals + 1);
  if (!isValidCookieName(name)) {
    return { ok: false, code: "INVALID_COOKIE_NAME", message: `Invalid cookie name: ${JSON.stringify(name)}` };
  }

  const value = normalizeCookieValue(rawValue);
  if (value === null) {
    return { ok: false, code: "INVALID_COOKIE_VALUE", message: `Invalid cookie value for ${JSON.stringify(name)}` };
  }

  return { ok: true, name, value };
}

function normalizeDomain(value: string): { ok: true; domain: string } | { ok: false; code: CookieErrorCode; message: string } {
  let domain = value.trim().toLowerCase();
  if (domain.startsWith(".")) {
    domain = domain.slice(1);
  }
  if (domain.length === 0 || domain.endsWith(".") || domain.includes("..")) {
    return { ok: false, code: "INVALID_DOMAIN", message: "Domain must be a non-empty hostname without empty labels" };
  }
  if (isIpAddress(domain)) {
    return { ok: false, code: "INVALID_DOMAIN", message: "A Domain attribute cannot be an IP address" };
  }
  if (domain.length > 253) {
    return { ok: false, code: "INVALID_DOMAIN", message: "Domain is longer than 253 characters" };
  }

  for (const label of domain.split(".")) {
    if (label.length === 0 || label.length > 63 || !DOMAIN_LABEL_RE.test(label)) {
      return { ok: false, code: "INVALID_DOMAIN", message: `Invalid Domain label: ${JSON.stringify(label)}` };
    }
  }

  if (isPublicSuffix(domain)) {
    return { ok: false, code: "PUBLIC_SUFFIX_DOMAIN", message: "A cookie Domain must not be a public suffix" };
  }
  return { ok: true, domain };
}

function defaultCookiePath(pathname: string | undefined): string {
  if (pathname === undefined || pathname.length === 0 || !pathname.startsWith("/")) {
    return "/";
  }
  if (pathname === "/") {
    return "/";
  }
  const lastSlash = pathname.lastIndexOf("/");
  return lastSlash <= 0 ? "/" : pathname.slice(0, lastSlash);
}

function detectPrefix(name: string): CookiePrefix | null {
  if (name.startsWith("__Host-")) {
    return "__Host-";
  }
  if (name.startsWith("__Secure-")) {
    return "__Secure-";
  }
  return null;
}

interface AttributeRecord {
  expires: Date | null;
  maxAge: number | null;
  domain: string | null;
  path: string | null;
  secure: boolean;
  httpOnly: boolean;
  sameSite: CookieSameSite | null;
  partitioned: boolean;
  unknown: string[];
}

interface AttributeParseSuccess {
  ok: true;
  attributes: AttributeRecord;
}

interface AttributeParseFailure {
  ok: false;
  code: CookieErrorCode;
  message: string;
}

function invalidAttribute(message: string): AttributeParseFailure {
  return { ok: false, code: "INVALID_ATTRIBUTE", message };
}

function parseAttributes(parts: string[], rejectUnknown: boolean): AttributeParseSuccess | AttributeParseFailure {
  const attributes: AttributeRecord = {
    expires: null,
    maxAge: null,
    domain: null,
    path: null,
    secure: false,
    httpOnly: false,
    sameSite: null,
    partitioned: false,
    unknown: [],
  };
  const seen = new Set<string>();

  for (let index = 1; index < parts.length; index += 1) {
    const part = parts[index].trim();
    if (part.length === 0) {
      return invalidAttribute("Empty cookie attributes are not permitted");
    }

    const equals = part.indexOf("=");
    const hasValue = equals >= 0;
    const name = (hasValue ? part.slice(0, equals) : part).trim().toLowerCase();
    const value = hasValue ? part.slice(equals + 1).trim() : null;

    if (!isValidCookieName(name)) {
      return invalidAttribute(`Invalid cookie attribute name: ${JSON.stringify(name)}`);
    }
    if (seen.has(name)) {
      return { ok: false, code: "DUPLICATE_ATTRIBUTE", message: `Duplicate cookie attribute: ${name}` };
    }
    seen.add(name);

    if (!KNOWN_ATTRIBUTES.has(name)) {
      if (rejectUnknown) {
        return { ok: false, code: "UNKNOWN_ATTRIBUTE", message: `Unsupported cookie attribute: ${name}` };
      }
      attributes.unknown.push(name);
      continue;
    }

    if (name === "secure" || name === "httponly" || name === "partitioned") {
      if (hasValue) {
        return invalidAttribute(`The ${name} attribute must not have a value`);
      }
      if (name === "secure") {
        attributes.secure = true;
      } else if (name === "httponly") {
        attributes.httpOnly = true;
      } else {
        attributes.partitioned = true;
      }
      continue;
    }

    if (!hasValue || value === null || value.length === 0) {
      return invalidAttribute(`The ${name} attribute requires a non-empty value`);
    }

    if (name === "expires") {
      const timestamp = Date.parse(value);
      if (!Number.isFinite(timestamp)) {
        return { ok: false, code: "INVALID_EXPIRES", message: `Invalid Expires value: ${JSON.stringify(value)}` };
      }
      attributes.expires = new Date(timestamp);
      continue;
    }

    if (name === "max-age") {
      if (!MAX_AGE_RE.test(value)) {
        return { ok: false, code: "INVALID_MAX_AGE", message: `Invalid Max-Age value: ${JSON.stringify(value)}` };
      }
      const maxAge = Number(value);
      if (!Number.isSafeInteger(maxAge)) {
        return { ok: false, code: "INVALID_MAX_AGE", message: "Max-Age is outside the safe integer range" };
      }
      attributes.maxAge = maxAge;
      continue;
    }

    if (name === "domain") {
      const domain = normalizeDomain(value);
      if (!domain.ok) {
        return domain;
      }
      attributes.domain = domain.domain;
      continue;
    }

    if (name === "path") {
      if (!value.startsWith("/")) {
        return { ok: false, code: "INVALID_PATH", message: "Path must start with '/'" };
      }
      attributes.path = value;
      continue;
    }

    if (name === "samesite") {
      const lower = value.toLowerCase();
      if (lower === "strict") {
        attributes.sameSite = "Strict";
      } else if (lower === "lax") {
        attributes.sameSite = "Lax";
      } else if (lower === "none") {
        attributes.sameSite = "None";
      } else {
        return { ok: false, code: "INVALID_SAMESITE", message: `Invalid SameSite value: ${JSON.stringify(value)}` };
      }
    }
  }

  return { ok: true, attributes };
}

interface ResolvedParseContext {
  url: URL | null;
  host: string | null;
  deliveredOverHttps: boolean;
  now: number;
}

function resolveParseContext(context: CookieParseContext | undefined): ResolvedParseContext {
  const urlInput = context?.url ?? context?.requestUrl ?? context?.origin ?? context?.requestOrigin;
  let url: URL | null = null;
  if (urlInput !== undefined) {
    url = urlInput instanceof URL ? new URL(urlInput.toString()) : new URL(String(urlInput));
  }

  let host: string | null = null;
  if (url !== null && url.hostname.length > 0) {
    host = getHostname(url);
  }

  const deliveredOverHttps =
    context?.secure ??
    context?.isSecure ??
    context?.secureTransport ??
    (url !== null && url.protocol === "https:");
  return {
    url,
    host,
    deliveredOverHttps,
    now: nowFrom(context?.now),
  };
}

function prefixFailure(
  prefix: CookiePrefix,
  secure: boolean,
  https: boolean,
  domain: string | null,
  pathAttribute: string | null,
): { code: CookieErrorCode; message: string } | null {
  if (prefix === "__Secure-") {
    if (!secure) {
      return { code: "SECURE_PREFIX_WITHOUT_SECURE", message: "__Secure- cookies require the Secure attribute" };
    }
    if (!https) {
      return { code: "SECURE_PREFIX_REQUIRES_HTTPS", message: "__Secure- cookies must be delivered over HTTPS" };
    }
  }

  if (prefix === "__Host-") {
    if (!secure) {
      return { code: "HOST_PREFIX_REQUIRES_SECURE", message: "__Host- cookies require the Secure attribute" };
    }
    if (!https) {
      return { code: "HOST_PREFIX_REQUIRES_HTTPS", message: "__Host- cookies must be delivered over HTTPS" };
    }
    if (domain !== null) {
      return { code: "HOST_PREFIX_FORBIDS_DOMAIN", message: "__Host- cookies must not contain Domain" };
    }
    if (pathAttribute !== "/") {
      return { code: "HOST_PREFIX_REQUIRES_ROOT_PATH", message: "__Host- cookies require Path=/" };
    }
  }

  return null;
}

export function parseSetCookie(raw: string, context?: CookieParseContext): SetCookieResult {
  if (typeof raw !== "string") {
    throw new TypeError("parseSetCookie expects a raw string");
  }

  if (raw.length === 0) {
    return failure("EMPTY_SET_COOKIE", "A Set-Cookie value must not be empty");
  }

  const ascii = validateAscii(raw);
  if (!ascii.ok) {
    return failure(ascii.code, ascii.message);
  }

  const text = raw.trim();
  if (text.length === 0) {
    return failure("EMPTY_SET_COOKIE", "A Set-Cookie value must not be empty");
  }

  const parts = text.split(";");
  const pair = parseCookiePair(parts[0]);
  if (!pair.ok) {
    return failure(pair.code, pair.message);
  }

  let attributes: AttributeRecord;
  if (parts.length === 1) {
    attributes = {
      expires: null,
      maxAge: null,
      domain: null,
      path: null,
      secure: false,
      httpOnly: false,
      sameSite: null,
      partitioned: false,
      unknown: [],
    };
  } else {
    const parsedAttributes = parseAttributes(parts, context?.rejectUnknownAttributes ?? false);
    if (!parsedAttributes.ok) {
      return failure(parsedAttributes.code, parsedAttributes.message);
    }
    attributes = parsedAttributes.attributes;
  }

  let resolved: ResolvedParseContext;
  try {
    resolved = resolveParseContext(context);
  } catch {
    return failure("INVALID_CONTEXT", "The Set-Cookie response URL or origin is invalid");
  }
  if (attributes.sameSite === "None" && !attributes.secure) {
    return failure("SAMESITE_NONE_REQUIRES_SECURE", "SameSite=None requires the Secure attribute");
  }

  const prefix = detectPrefix(pair.name);
  if (prefix !== null) {
    const problem = prefixFailure(
      prefix,
      attributes.secure,
      resolved.deliveredOverHttps,
      attributes.domain,
      attributes.path,
    );
    if (problem !== null) {
      return failure(problem.code, problem.message);
    }
  }

  if (attributes.domain !== null && resolved.host !== null && attributes.domain !== resolved.host) {
    return failure(
      "DOMAIN_NOT_HOST_SCOPED",
      "A gateway Set-Cookie Domain must exactly match the responding host to prevent cookie tossing",
    );
  }

  const path = attributes.path ?? defaultCookiePath(resolved.url?.pathname);
  const expires = attributes.expires;
  let expiresAt = expires === null ? null : expires.getTime();
  if (attributes.maxAge !== null) {
    if (attributes.maxAge <= 0) {
      expiresAt = resolved.now;
    } else {
      const next = resolved.now + attributes.maxAge * 1000;
      expiresAt = Number.isFinite(next) ? next : resolved.now;
    }
  }

  const cookie: ParsedSetCookie = {
    name: pair.name,
    value: pair.value,
    raw: text,
    prefix,
    domain: attributes.domain,
    hostOnly: attributes.domain === null,
    path,
    pathAttribute: attributes.path,
    sourceHost: resolved.host,
    secure: attributes.secure,
    httpOnly: attributes.httpOnly,
    sameSite: attributes.sameSite,
    partitioned: attributes.partitioned,
    expires,
    expiresAt,
    maxAge: attributes.maxAge,
    creationTime: resolved.now,
    deliveredOverHttps: resolved.deliveredOverHttps,
    attributes: {
      expires: attributes.expires,
      maxAge: attributes.maxAge,
      domain: attributes.domain,
      path: attributes.path,
      secure: attributes.secure,
      httpOnly: attributes.httpOnly,
      sameSite: attributes.sameSite,
      partitioned: attributes.partitioned,
    },
    unknownAttributes: attributes.unknown,
  };

  return { ok: true, cookie, value: cookie };
}

export function parseSetCookieOrThrow(raw: string, context?: CookieParseContext): ParsedSetCookie {
  const result = parseSetCookie(raw, context);
  if (!result.ok) {
    throw result.error;
  }
  return result.cookie;
}

export const parseSetCookieStrict = parseSetCookie;

export function serializeSetCookie(cookie: ParsedSetCookie): string {
  const pieces = [`${cookie.name}=${cookie.value}`];
  if (cookie.domain !== null) {
    pieces.push(`Domain=${cookie.domain}`);
  }
  if (cookie.pathAttribute !== null) {
    pieces.push(`Path=${cookie.pathAttribute}`);
  } else if (cookie.prefix === "__Host-") {
    pieces.push("Path=/");
  }
  if (cookie.expires !== null) {
    pieces.push(`Expires=${cookie.expires.toUTCString()}`);
  }
  if (cookie.maxAge !== null) {
    pieces.push(`Max-Age=${cookie.maxAge}`);
  }
  if (cookie.secure) {
    pieces.push("Secure");
  }
  if (cookie.httpOnly) {
    pieces.push("HttpOnly");
  }
  if (cookie.sameSite !== null) {
    pieces.push(`SameSite=${cookie.sameSite}`);
  }
  if (cookie.partitioned) {
    pieces.push("Partitioned");
  }
  return pieces.join("; ");
}

export function parseCookieHeader(raw: string, options?: CookieHeaderParseOptions): CookieHeaderResult {
  if (typeof raw !== "string") {
    throw new TypeError("parseCookieHeader expects a raw string");
  }
  if (raw.length === 0 || raw.trim().length === 0) {
    const empty: CookieHeaderSuccess = {
      ok: true,
      cookies: [],
      pairs: [],
      values: {},
      duplicates: [],
      hasDuplicates: false,
    };
    return empty;
  }

  const ascii = validateAscii(raw);
  if (!ascii.ok) {
    const error = new CookieSecurityError(ascii.code, ascii.message);
    return {
      ok: false,
      cookies: null,
      pairs: null,
      values: null,
      duplicates: [],
      hasDuplicates: false,
      code: ascii.code,
      message: ascii.message,
      error,
    };
  }

  const cookies: CookieHeaderSuccess["cookies"] = [];
  const values: Record<string, string> = {};
  const duplicates: string[] = [];

  for (const segment of raw.split(";")) {
    const text = segment.trim();
    if (text.length === 0) {
      const error = new CookieSecurityError("INVALID_COOKIE_PAIR", "Empty Cookie header segment");
      return {
        ok: false,
        cookies: null,
        pairs: null,
        values: null,
        duplicates,
        hasDuplicates: duplicates.length > 0,
        code: "INVALID_COOKIE_PAIR",
        message: error.message,
        error,
      };
    }

    const pair = parseCookiePair(text);
    if (!pair.ok) {
      const error = new CookieSecurityError(pair.code, pair.message);
      return {
        ok: false,
        cookies: null,
        pairs: null,
        values: null,
        duplicates,
        hasDuplicates: duplicates.length > 0,
        code: pair.code,
        message: pair.message,
        error,
      };
    }

    if (Object.hasOwn(values, pair.name)) {
      duplicates.push(pair.name);
    } else {
      values[pair.name] = pair.value;
    }
    cookies.push({
      name: pair.name,
      value: pair.value,
      raw: text,
      index: cookies.length,
    });
  }

  if (duplicates.length > 0 && options?.rejectDuplicates === true) {
    const uniqueDuplicates = [...new Set(duplicates)];
    const error = new CookieSecurityError(
      "DUPLICATE_COOKIE_NAME",
      `Ambiguous duplicate Cookie names: ${uniqueDuplicates.join(", ")}`,
    );
    return {
      ok: false,
      cookies: null,
      pairs: null,
      values: null,
      duplicates: uniqueDuplicates,
      hasDuplicates: true,
      code: "DUPLICATE_COOKIE_NAME",
      message: error.message,
      error,
    };
  }

  const uniqueDuplicates = [...new Set(duplicates)];
  return {
    ok: true,
    cookies,
    pairs: cookies,
    values,
    duplicates: uniqueDuplicates,
    hasDuplicates: uniqueDuplicates.length > 0,
  };
}

export function parseCookieHeaderOrThrow(raw: string, options?: CookieHeaderParseOptions): CookieHeaderSuccess {
  const result = parseCookieHeader(raw, options);
  if (!result.ok) {
    throw result.error;
  }
  return result;
}

export function serializeCookieHeader(
  cookies: ReadonlyArray<{ name: string; value: string }> | Record<string, string>,
): string {
  const serialize = (name: string, value: string): string => {
    if (!isValidCookieName(name)) {
      throw new CookieSecurityError("INVALID_COOKIE_NAME", `Invalid cookie name: ${JSON.stringify(name)}`);
    }
    const normalizedValue = normalizeCookieValue(value);
    if (normalizedValue === null) {
      throw new CookieSecurityError("INVALID_COOKIE_VALUE", `Invalid cookie value for ${JSON.stringify(name)}`);
    }
    return `${name}=${normalizedValue}`;
  };

  if (Array.isArray(cookies)) {
    return cookies.map((cookie) => serialize(cookie.name, cookie.value)).join("; ");
  }
  const record = cookies as Record<string, string>;
  return Object.entries(record).map(([name, value]) => serialize(name, value)).join("; ");
}
