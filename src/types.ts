import type { SiteRelation } from "./site.ts";

export type CookieSameSite = "Strict" | "Lax" | "None";
export type CookiePrefix = "__Secure-" | "__Host-";

export type CookieErrorCode =
  | "EMPTY_SET_COOKIE"
  | "INVALID_CONTEXT"
  | "CONTROL_CHARACTER"
  | "LINE_BREAK"
  | "NON_ASCII"
  | "INVALID_COOKIE_PAIR"
  | "INVALID_COOKIE_NAME"
  | "INVALID_COOKIE_VALUE"
  | "DUPLICATE_COOKIE_NAME"
  | "INVALID_ATTRIBUTE"
  | "DUPLICATE_ATTRIBUTE"
  | "UNKNOWN_ATTRIBUTE"
  | "INVALID_DOMAIN"
  | "PUBLIC_SUFFIX_DOMAIN"
  | "DOMAIN_NOT_HOST_SCOPED"
  | "DOMAIN_CONTEXT_REQUIRED"
  | "INVALID_PATH"
  | "INVALID_EXPIRES"
  | "INVALID_MAX_AGE"
  | "INVALID_SAMESITE"
  | "SECURE_PREFIX_WITHOUT_SECURE"
  | "SECURE_PREFIX_REQUIRES_HTTPS"
  | "HOST_PREFIX_REQUIRES_SECURE"
  | "HOST_PREFIX_REQUIRES_HTTPS"
  | "HOST_PREFIX_FORBIDS_DOMAIN"
  | "HOST_PREFIX_REQUIRES_ROOT_PATH"
  | "SAMESITE_NONE_REQUIRES_SECURE"
  | "SECURE_COOKIE_REQUIRES_HTTPS"
  | "SECURE_COOKIE_DOWNGRADE";

export type CookieBlockReason =
  | "invalid-cookie"
  | "invalid-domain"
  | "domain-mismatch"
  | "domain-scope-overbroad"
  | "path-mismatch"
  | "expired"
  | "secure-cookie-on-insecure-request"
  | "secure-prefix-without-secure"
  | "secure-prefix-on-insecure-request"
  | "host-prefix-without-secure"
  | "host-prefix-without-host-only-scope"
  | "host-prefix-without-root-path"
  | "host-prefix-with-domain"
  | "samesite-none-without-secure"
  | "samesite-strict-cross-site"
  | "samesite-lax-cross-site"
  | "duplicate-cookie-name";

export interface CookieParseContext {
  url?: string | URL;
  requestUrl?: string | URL;
  origin?: string | URL;
  requestOrigin?: string | URL;
  secure?: boolean;
  isSecure?: boolean;
  secureTransport?: boolean;
  now?: number | Date;
  rejectUnknownAttributes?: boolean;
}

export interface ParsedCookieAttributes {
  expires: Date | null;
  maxAge: number | null;
  domain: string | null;
  path: string | null;
  secure: boolean;
  httpOnly: boolean;
  sameSite: CookieSameSite | null;
  partitioned: boolean;
}

export interface ParsedSetCookie {
  name: string;
  value: string;
  raw: string;
  prefix: CookiePrefix | null;
  domain: string | null;
  hostOnly: boolean;
  path: string;
  pathAttribute: string | null;
  sourceHost: string | null;
  secure: boolean;
  httpOnly: boolean;
  sameSite: CookieSameSite | null;
  partitioned: boolean;
  expires: Date | null;
  expiresAt: number | null;
  maxAge: number | null;
  creationTime: number;
  deliveredOverHttps: boolean;
  attributes: ParsedCookieAttributes;
  unknownAttributes: string[];
}

export interface CookieParseFailure {
  ok: false;
  cookie: null;
  value: null;
  code: CookieErrorCode;
  message: string;
  error: CookieSecurityError;
}

export interface CookieParseSuccess {
  ok: true;
  cookie: ParsedSetCookie;
  value: ParsedSetCookie;
}

export type SetCookieResult = CookieParseSuccess | CookieParseFailure;

export interface CookieHeaderPair {
  name: string;
  value: string;
  raw: string;
  index: number;
}

export interface CookieHeaderSuccess {
  ok: true;
  cookies: CookieHeaderPair[];
  pairs: CookieHeaderPair[];
  values: Record<string, string>;
  duplicates: string[];
  hasDuplicates: boolean;
}

export interface CookieHeaderFailure {
  ok: false;
  cookies: null;
  pairs: null;
  values: null;
  duplicates: string[];
  hasDuplicates: boolean;
  code: CookieErrorCode;
  message: string;
  error: CookieSecurityError;
}

export type CookieHeaderResult = CookieHeaderSuccess | CookieHeaderFailure;

export interface CookieHeaderParseOptions {
  rejectDuplicates?: boolean;
}

export interface CookieRequestContext {
  url?: string | URL;
  requestUrl?: string | URL;
  origin?: string | URL | null;
  requestOrigin?: string | URL | null;
  siteForCookies?: string | URL | null;
  siteRelation?: SiteRelation;
  method?: string;
  requestMethod?: string;
  topLevelNavigation?: boolean;
  isTopLevelNavigation?: boolean;
  topLevel?: boolean;
  now?: number | Date;
}

export interface CookieForRequest {
  name: string;
  value: string;
  prefix?: CookiePrefix | null;
  secure?: boolean;
  httpOnly?: boolean;
  sameSite?: CookieSameSite | "strict" | "lax" | "none" | null;
  domain?: string | null;
  hostOnly?: boolean;
  path?: string | null;
  pathAttribute?: string | null;
  sourceHost?: string | null;
  expires?: Date | number | string | null;
  expiresAt?: number | null;
  maxAge?: number | null;
  creationTime?: number;
}

export interface CookieSendDecision {
  allowed: boolean;
  reason: CookieBlockReason | "allowed";
  siteRelation: SiteRelation;
  sameSite: CookieSameSite;
  targetOrigin: string;
  sourceOrigin: string | null;
  topLevelNavigation: boolean;
  method: string;
}

export interface BlockedCookie {
  cookie: CookieForRequest;
  reason: CookieBlockReason;
}

export interface CookieSelection {
  ok: true;
  cookies: CookieForRequest[];
  header: string;
  blocked: BlockedCookie[];
  duplicateNames: string[];
  tossSuspected: boolean;
  siteRelation: SiteRelation;
  targetOrigin: string;
  sourceOrigin: string | null;
  topLevelNavigation: boolean;
  method: string;
}

export interface InboundCookieFilterSuccess {
  ok: true;
  header: string;
  cookies: CookieHeaderPair[];
  rejected: CookieHeaderPair[];
  selection: CookieSelection;
}

export type InboundCookieFilterResult = InboundCookieFilterSuccess | CookieHeaderFailure;

export interface CookieSelectionOptions {
  allowDuplicateNames?: boolean;
  now?: number | Date;
}

export interface CookieJarOptions {
  now?: () => number;
  rejectUnknownAttributes?: boolean;
  rejectDuplicateNames?: boolean;
}

export interface CookieJarSetSuccess {
  ok: true;
  cookie: ParsedSetCookie;
  action: "stored" | "replaced" | "deleted";
  previous: ParsedSetCookie | null;
}

export type CookieJarSetResult = CookieJarSetSuccess | CookieParseFailure;

export class CookieSecurityError extends Error {
  code: CookieErrorCode;

  constructor(code: CookieErrorCode, message: string) {
    super(message);
    this.name = "CookieSecurityError";
    this.code = code;
  }
}
