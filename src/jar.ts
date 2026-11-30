import { filterCookiesForRequest } from "./policy.ts";
import { parseCookieHeader, parseSetCookie } from "./set-cookie.ts";
import {
  CookieSecurityError,
  type CookieHeaderResult,
  type CookieJarOptions,
  type CookieJarSetResult,
  type CookieJarSetSuccess,
  type CookieErrorCode,
  type CookieParseContext,
  type CookieRequestContext,
  type CookieSelection,
  type CookieSelectionOptions,
  type InboundCookieFilterResult,
  type ParsedSetCookie,
} from "./types.ts";

function failure(code: CookieErrorCode, message: string): CookieJarSetResult {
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

function cookieKey(cookie: ParsedSetCookie): string {
  return `${cookie.domain ?? cookie.sourceHost ?? ""}\u0000${cookie.path}\u0000${cookie.name}`;
}

function cloneCookie(cookie: ParsedSetCookie): ParsedSetCookie {
  return {
    ...cookie,
    expires: cookie.expires === null ? null : new Date(cookie.expires.getTime()),
    attributes: {
      ...cookie.attributes,
      expires: cookie.attributes.expires === null ? null : new Date(cookie.attributes.expires.getTime()),
    },
    unknownAttributes: [...cookie.unknownAttributes],
  };
}

export class CookieJar {
  private cookies: ParsedSetCookie[];
  private clock: () => number;
  private rejectUnknownAttributes: boolean;
  private rejectDuplicateNames: boolean;

  constructor(options?: CookieJarOptions) {
    this.cookies = [];
    this.clock = options?.now ?? Date.now;
    this.rejectUnknownAttributes = options?.rejectUnknownAttributes ?? false;
    this.rejectDuplicateNames = options?.rejectDuplicateNames ?? true;
  }

  get size(): number {
    return this.cookies.length;
  }

  setCookie(raw: string, context?: CookieParseContext): CookieJarSetResult {
    const contextNow = context?.now ?? this.clock();
    const now = contextNow instanceof Date ? contextNow.getTime() : contextNow;
    const mergedContext: CookieParseContext = {
      ...(context ?? {}),
      now,
      rejectUnknownAttributes: context?.rejectUnknownAttributes ?? this.rejectUnknownAttributes,
    };
    const parsed = parseSetCookie(raw, mergedContext);
    if (!parsed.ok) {
      return parsed;
    }

    const cookie = parsed.cookie;
    if (cookie.sourceHost === null) {
      return failure("DOMAIN_CONTEXT_REQUIRED", "The jar requires the responding URL or host to scope Set-Cookie");
    }
    if (cookie.domain !== null && cookie.domain !== cookie.sourceHost) {
      return failure("DOMAIN_NOT_HOST_SCOPED", "A subdomain must not set a cookie for a broader Domain");
    }

    const key = cookieKey(cookie);
    const previousIndex = this.cookies.findIndex((existing) => cookieKey(existing) === key);
    const previous = previousIndex >= 0 ? this.cookies[previousIndex] : null;

    if (previous !== null && previous.secure && !cookie.secure) {
      return failure("SECURE_COOKIE_DOWNGRADE", "An insecure cookie cannot replace a Secure cookie");
    }

    const deletion = cookie.expiresAt !== null && cookie.expiresAt <= now;
    if (deletion) {
      if (previous !== null) {
        this.cookies.splice(previousIndex, 1);
      }
      const result: CookieJarSetSuccess = {
        ok: true,
        cookie,
        action: "deleted",
        previous: previous === null ? null : cloneCookie(previous),
      };
      return result;
    }

    const stored = previous === null ? cookie : { ...cookie, creationTime: previous.creationTime };
    if (previousIndex >= 0) {
      this.cookies[previousIndex] = stored;
    } else {
      this.cookies.push(stored);
    }

    const result: CookieJarSetSuccess = {
      ok: true,
      cookie: stored,
      action: previous === null ? "stored" : "replaced",
      previous: previous === null ? null : cloneCookie(previous),
    };
    return result;
  }

  getCookies(): ParsedSetCookie[] {
    return this.cookies.map(cloneCookie);
  }

  clear(): void {
    this.cookies = [];
  }

  removeCookie(name: string, domain?: string, path?: string): boolean {
    const before = this.cookies.length;
    this.cookies = this.cookies.filter((cookie) => {
      if (cookie.name !== name) {
        return true;
      }
      if (domain !== undefined && (cookie.domain ?? cookie.sourceHost) !== domain) {
        return true;
      }
      if (path !== undefined && cookie.path !== path) {
        return true;
      }
      return false;
    });
    return this.cookies.length !== before;
  }

  getCookieSelection(request: CookieRequestContext, options?: CookieSelectionOptions): CookieSelection {
    const now = options?.now ?? request.now ?? this.clock();
    return filterCookiesForRequest(this.cookies, request, {
      ...(options ?? {}),
      now,
      allowDuplicateNames: options?.allowDuplicateNames ?? !this.rejectDuplicateNames,
    });
  }

  getCookieHeader(request: CookieRequestContext, options?: CookieSelectionOptions): string {
    return this.getCookieSelection(request, options).header;
  }

  filterInboundCookieHeader(
    raw: string,
    request: CookieRequestContext,
    options?: CookieSelectionOptions,
  ): InboundCookieFilterResult {
    const parsed = parseCookieHeader(raw, { rejectDuplicates: true });
    if (!parsed.ok) {
      return parsed;
    }

    const selection = this.getCookieSelection(request, options);
    const approved = new Set(
      selection.cookies.map((cookie) => `${cookie.name}\u0000${cookie.value}`),
    );
    const kept = parsed.cookies.filter((pair) => approved.has(`${pair.name}\u0000${pair.value}`));
    const rejected = parsed.cookies.filter((pair) => !approved.has(`${pair.name}\u0000${pair.value}`));
    const header = kept.map((pair) => `${pair.name}=${pair.value}`).join("; ");
    return {
      ok: true,
      header,
      cookies: kept,
      rejected,
      selection,
    };
  }

  inspectInboundCookieHeader(raw: string, request: CookieRequestContext): CookieHeaderResult {
    return parseCookieHeader(raw, optionsForJar(this.rejectDuplicateNames));
  }
}

function optionsForJar(rejectDuplicates: boolean): { rejectDuplicates: boolean } {
  return { rejectDuplicates };
}

export function createCookieJar(options?: CookieJarOptions): CookieJar {
  return new CookieJar(options);
}
