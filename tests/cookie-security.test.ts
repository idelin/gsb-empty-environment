import assert from "node:assert/strict";
import test from "node:test";

import {
  CookieJar,
  createCookieJar,
  filterCookiesForRequest,
  getRegistrableDomain,
  getSiteRelation,
  parseCookieHeader,
  parseSetCookie,
  shouldSendCookie,
  type CookieForRequest,
} from "../src/index.ts";

const NOW = Date.parse("2026-12-01T00:00:00Z");

function https(host: string, path = "/"): string {
  return `https://${host}${path}`;
}

function accepted(raw: string, host = "example.com"): ReturnType<typeof parseSetCookie> & { ok: true } {
  const result = parseSetCookie(raw, { url: https(host), now: NOW });
  assert.equal(result.ok, true, result.ok ? undefined : result.message);
  return result as ReturnType<typeof parseSetCookie> & { ok: true };
}

function rejected(raw: string, code: string, host = "example.com", path = "/"): void {
  const result = parseSetCookie(raw, { url: https(host, path), now: NOW });
  assert.equal(result.ok, false, `expected ${code}, but parsed successfully`);
  if (!result.ok) {
    assert.equal(result.code, code);
  }
}

test("strict parser accepts a normal RFC 6265bis Set-Cookie", () => {
  const result = accepted(
    "sid=a.b%2Fc; Path=/auth; Secure; HttpOnly; SameSite=Lax; Expires=Fri, 01 Jan 2027 00:00:00 GMT",
  );
  assert.equal(result.cookie.name, "sid");
  assert.equal(result.cookie.value, "a.b%2Fc");
  assert.equal(result.cookie.path, "/auth");
  assert.equal(result.cookie.secure, true);
  assert.equal(result.cookie.httpOnly, true);
  assert.equal(result.cookie.sameSite, "Lax");
  assert.equal(result.cookie.hostOnly, true);
  assert.equal(result.cookie.sourceHost, "example.com");
  assert.equal(result.cookie.expires?.toISOString(), "2027-01-01T00:00:00.000Z");
});

test("strict parser rejects CRLF, controls, non-ASCII, semicolon injection, and malformed pairs", () => {
  rejected("sid=abc\r\nX-Injected: yes", "LINE_BREAK");
  rejected("sid=abc\nX-Injected: yes", "LINE_BREAK");
  rejected("sid=abc\r\n", "LINE_BREAK");
  rejected("\r\nsid=abc", "LINE_BREAK");
  rejected("sid=abc\u0000", "CONTROL_CHARACTER");
  rejected("sid=abc\u007f", "CONTROL_CHARACTER");
  rejected("sid=é", "NON_ASCII");
  rejected("sid=abc; Secure=1", "INVALID_ATTRIBUTE");
  rejected("sid=abc; HttpOnly=yes", "INVALID_ATTRIBUTE");
  rejected("sid=abc; Secure; Secure", "DUPLICATE_ATTRIBUTE");
  rejected("sid=abc; SameSite=Unexpected", "INVALID_SAMESITE");
  rejected("sid=abc; Path=relative", "INVALID_PATH");
  rejected("sid=abc; Expires=not-a-date", "INVALID_EXPIRES");
  rejected("sid=abc; Max-Age=1.2", "INVALID_MAX_AGE");
  rejected("=abc", "INVALID_COOKIE_PAIR");
  rejected("bad name=abc", "INVALID_COOKIE_NAME");
  rejected("sid=abc,def", "INVALID_COOKIE_VALUE");

  const invalidContext = parseSetCookie("sid=abc", { url: "not a url" });
  assert.equal(invalidContext.ok, false);
  if (!invalidContext.ok) {
    assert.equal(invalidContext.code, "INVALID_CONTEXT");
  }
});

test("semicolon injection cannot smuggle a second directive into the value", () => {
  const result = parseSetCookie('sid="abc; HttpOnly"; Secure', { url: https("example.com"), now: NOW });
  assert.equal(result.ok, false);
  if (!result.ok) {
    assert.match(result.code, /INVALID_COOKIE_VALUE|INVALID_ATTRIBUTE/);
  }
});

test("__Secure- requires Secure and HTTPS delivery", () => {
  const ok = accepted("__Secure-session=abc; Secure; Path=/", "example.com");
  assert.equal(ok.cookie.prefix, "__Secure-");

  rejected("__Secure-session=abc; Path=/", "SECURE_PREFIX_WITHOUT_SECURE");
  const insecure = parseSetCookie("__Secure-session=abc; Secure; Path=/", {
    url: "http://example.com/",
    now: NOW,
  });
  assert.equal(insecure.ok, false);
  if (!insecure.ok) {
    assert.equal(insecure.code, "SECURE_PREFIX_REQUIRES_HTTPS");
  }
});

test("__Host- enforces Secure, HTTPS, no Domain, and exact Path=/", () => {
  const ok = accepted("__Host-sid=abc; Secure; Path=/", "example.com");
  assert.equal(ok.cookie.prefix, "__Host-");
  assert.equal(ok.cookie.path, "/");

  rejected("__Host-sid=abc; Secure; Path=/foo", "HOST_PREFIX_REQUIRES_ROOT_PATH");
  rejected("__Host-sid=abc; Secure", "HOST_PREFIX_REQUIRES_ROOT_PATH");
  rejected("__Host-sid=abc; Secure; Path=/; Domain=example.com", "HOST_PREFIX_FORBIDS_DOMAIN");
  rejected("__Host-sid=abc; Secure; Path=/; Domain=.example.com", "HOST_PREFIX_FORBIDS_DOMAIN");
  rejected("__Host-sid=abc; Path=/", "HOST_PREFIX_REQUIRES_SECURE");
});

test("Domain attributes must be host-scoped and cannot be public suffixes", () => {
  const parent = accepted("sid=abc; Domain=example.com; Secure; Path=/", "example.com");
  assert.equal(parent.cookie.domain, "example.com");
  assert.equal(parent.cookie.hostOnly, false);

  rejected("sid=abc; Domain=example.com; Secure; Path=/", "DOMAIN_NOT_HOST_SCOPED", "shop.example.com");
  rejected("sid=abc; Domain=.example.com; Secure; Path=/", "DOMAIN_NOT_HOST_SCOPED", "shop.example.com");
  rejected("sid=abc; Domain=com; Secure; Path=/", "PUBLIC_SUFFIX_DOMAIN");
  rejected("sid=abc; Domain=127.0.0.1; Secure; Path=/", "INVALID_DOMAIN");
});

test("SameSite=None requires Secure", () => {
  rejected("sid=abc; SameSite=None", "SAMESITE_NONE_REQUIRES_SECURE");
  const ok = accepted("sid=abc; SameSite=None; Secure", "example.com");
  assert.equal(ok.cookie.sameSite, "None");
});

test("unknown attributes are ignored by RFC parsing but can be rejected by policy", () => {
  const ignored = accepted("sid=abc; Priority=High; Secure");
  assert.deepEqual(ignored.cookie.unknownAttributes, ["priority"]);

  const strict = parseSetCookie("sid=abc; Priority=High; Secure", {
    url: https("example.com"),
    now: NOW,
    rejectUnknownAttributes: true,
  });
  assert.equal(strict.ok, false);
  if (!strict.ok) {
    assert.equal(strict.code, "UNKNOWN_ATTRIBUTE");
  }
});

test("Cookie header parser rejects controls and reports ambiguous duplicate names", () => {
  const ok = parseCookieHeader("a=1; b=2");
  assert.equal(ok.ok, true);
  if (ok.ok) {
    assert.deepEqual(ok.values, { a: "1", b: "2" });
    assert.equal(ok.hasDuplicates, false);
  }

  const duplicate = parseCookieHeader("session=one; theme=dark; session=two");
  assert.equal(duplicate.ok, true);
  if (duplicate.ok) {
    assert.equal(duplicate.hasDuplicates, true);
    assert.deepEqual(duplicate.duplicates, ["session"]);
  }

  const rejectedDuplicate = parseCookieHeader("session=one; session=two", { rejectDuplicates: true });
  assert.equal(rejectedDuplicate.ok, false);
  if (!rejectedDuplicate.ok) {
    assert.equal(rejectedDuplicate.code, "DUPLICATE_COOKIE_NAME");
  }

  const rejectedHeader = parseCookieHeader("a=1\r\nInjected: yes");
  assert.equal(rejectedHeader.ok, false);
  if (!rejectedHeader.ok) {
    assert.equal(rejectedHeader.code, "LINE_BREAK");
  }
});

test("eTLD+1 site classification handles subdomains and multi-label ccTLDs", () => {
  assert.equal(getRegistrableDomain("https://shop.example.co.uk"), "example.co.uk");
  assert.equal(getRegistrableDomain("https://a.b.example.com"), "example.com");
  assert.equal(getSiteRelation("https://shop.example.co.uk", "https://example.co.uk/login"), "same-site");
  assert.equal(getSiteRelation("https://example.co.uk", "https://example.com"), "cross-site");
  assert.equal(getSiteRelation("https://example.com", "https://example.com"), "same-origin");
  assert.equal(getSiteRelation("https://sub.example.com", "https://example.com"), "same-site");
});

const baseCookie: CookieForRequest = {
  name: "sid",
  value: "abc",
  secure: true,
  sameSite: "Lax",
  domain: "example.com",
  hostOnly: false,
  sourceHost: "example.com",
  path: "/",
};

test("Strict blocks all cross-site sends even for top-level safe navigation", () => {
  const decision = shouldSendCookie(
    { ...baseCookie, sameSite: "Strict" },
    {
      url: https("example.com/app"),
      origin: "https://evil.example",
      method: "GET",
      topLevelNavigation: true,
    },
  );
  assert.equal(decision.allowed, false);
  assert.equal(decision.reason, "samesite-strict-cross-site");

  const sameSite = shouldSendCookie(
    { ...baseCookie, sameSite: "Strict" },
    {
      url: https("shop.example.com/app"),
      origin: "https://example.com",
      method: "POST",
      topLevelNavigation: false,
    },
  );
  assert.equal(sameSite.allowed, true);
});

test("Lax allows cross-site top-level safe navigation only", () => {
  const getNavigation = shouldSendCookie(baseCookie, {
    url: https("example.com/app"),
    origin: "https://evil.example",
    method: "GET",
    topLevelNavigation: true,
  });
  assert.equal(getNavigation.allowed, true);

  const postNavigation = shouldSendCookie(baseCookie, {
    url: https("example.com/app"),
    origin: "https://evil.example",
    method: "POST",
    topLevelNavigation: true,
  });
  assert.equal(postNavigation.allowed, false);
  assert.equal(postNavigation.reason, "samesite-lax-cross-site");

  const subresource = shouldSendCookie(baseCookie, {
    url: https("example.com/app"),
    origin: "https://evil.example",
    method: "GET",
    topLevelNavigation: false,
  });
  assert.equal(subresource.allowed, false);

  const sameSitePost = shouldSendCookie(baseCookie, {
    url: https("shop.example.com/app"),
    origin: "https://example.com",
    method: "POST",
    topLevelNavigation: false,
  });
  assert.equal(sameSitePost.allowed, true);
});

test("SameSite=None is sent cross-site only when Secure on an HTTPS request", () => {
  const none = { ...baseCookie, sameSite: "None" as const };
  const decision = shouldSendCookie(none, {
    url: https("example.com/app"),
    origin: "https://evil.example",
    method: "POST",
    topLevelNavigation: false,
  });
  assert.equal(decision.allowed, true);

  const missingSecure = shouldSendCookie(
    { ...none, secure: false },
    {
      url: https("example.com/app"),
      origin: "https://evil.example",
      method: "POST",
    },
  );
  assert.equal(missingSecure.allowed, false);
  assert.equal(missingSecure.reason, "samesite-none-without-secure");

  const insecureTransport = shouldSendCookie(none, {
    url: "http://example.com/app",
    origin: "https://evil.example",
    method: "POST",
  });
  assert.equal(insecureTransport.allowed, false);
  assert.equal(insecureTransport.reason, "secure-cookie-on-insecure-request");
});

test("send-time decisions revalidate prefix and scope invariants", () => {
  const hostBadPath = shouldSendCookie(
    {
      name: "__Host-sid",
      value: "abc",
      secure: true,
      sameSite: "Lax",
      hostOnly: true,
      sourceHost: "example.com",
      path: "/foo",
    },
    { url: https("example.com/foo"), origin: "https://example.com" },
  );
  assert.equal(hostBadPath.allowed, false);
  assert.equal(hostBadPath.reason, "host-prefix-without-root-path");

  const secureMissing = shouldSendCookie(
    { name: "__Secure-sid", value: "abc", secure: false, sameSite: "Lax", hostOnly: true, sourceHost: "example.com" },
    { url: https("example.com"), origin: "https://example.com" },
  );
  assert.equal(secureMissing.allowed, false);
  assert.equal(secureMissing.reason, "secure-prefix-without-secure");

  const overbroad = shouldSendCookie(
    {
      name: "sid",
      value: "abc",
      secure: true,
      sameSite: "Lax",
      domain: "example.com",
      hostOnly: false,
      sourceHost: "shop.example.com",
    },
    { url: https("example.com"), origin: "https://example.com" },
  );
  assert.equal(overbroad.allowed, false);
  assert.equal(overbroad.reason, "domain-scope-overbroad");
});

test("domain and path filtering prevents cookies from escaping their scope", () => {
  const selection = filterCookiesForRequest(
    [
      { ...baseCookie, name: "root", path: "/" },
      { ...baseCookie, name: "auth", path: "/auth" },
      { ...baseCookie, name: "other", domain: "other.example", sourceHost: "other.example", path: "/" },
      { ...baseCookie, name: "wrong-path", path: "/admin" },
      { ...baseCookie, name: "hostonly", hostOnly: true, domain: null, sourceHost: "example.com", path: "/" },
    ],
    {
      url: https("example.com/auth/login"),
      origin: "https://example.com",
      method: "GET",
    },
  );

  assert.deepEqual(selection.cookies.map((cookie) => cookie.name), ["auth", "root", "hostonly"]);
  assert.equal(selection.header, "auth=abc; root=abc; hostonly=abc");
  assert.equal(selection.blocked.some((entry) => entry.reason === "domain-mismatch"), true);
  assert.equal(selection.blocked.some((entry) => entry.reason === "path-mismatch"), true);
});

test("duplicate names from parent-domain and subdomain scopes are treated as tossing", () => {
  const parentDomainCookie: CookieForRequest = {
    name: "session",
    value: "trusted-parent",
    secure: true,
    sameSite: "Lax",
    domain: "example.com",
    hostOnly: false,
    sourceHost: "example.com",
    path: "/",
  };
  const childHostCookie: CookieForRequest = {
    name: "session",
    value: "attacker-child",
    secure: true,
    sameSite: "Lax",
    domain: null,
    hostOnly: true,
    sourceHost: "shop.example.com",
    path: "/login",
  };

  const selection = filterCookiesForRequest([parentDomainCookie, childHostCookie], {
    url: https("shop.example.com/login"),
    origin: "https://example.com",
    method: "GET",
  });
  assert.equal(selection.tossSuspected, true);
  assert.deepEqual(selection.duplicateNames, ["session"]);
  assert.equal(selection.header, "");
  assert.equal(selection.cookies.length, 0);
  assert.equal(selection.blocked.filter((entry) => entry.reason === "duplicate-cookie-name").length, 2);
});

test("cookie jar blocks subdomain widening and preserves parent host-only scope", () => {
  const jar = createCookieJar({ now: () => NOW });

  const parent = jar.setCookie("session=trusted; Domain=example.com; Secure; Path=/", {
    url: https("example.com"),
  });
  assert.equal(parent.ok, true);
  if (parent.ok) {
    assert.equal(parent.action, "stored");
  }

  const childWidening = jar.setCookie("session=tossed; Domain=example.com; Secure; Path=/", {
    url: https("shop.example.com"),
  });
  assert.equal(childWidening.ok, false);
  if (!childWidening.ok) {
    assert.equal(childWidening.code, "DOMAIN_NOT_HOST_SCOPED");
  }

  const childHostOnly = jar.setCookie("theme=dark", { url: https("shop.example.com") });
  assert.equal(childHostOnly.ok, true);

  assert.equal(jar.getCookieHeader({ url: https("example.com"), origin: "https://example.com" }), "session=trusted");
  assert.equal(
    jar.getCookieHeader({ url: https("shop.example.com"), origin: "https://example.com" }),
    "session=trusted; theme=dark",
  );

  const inbound = jar.filterInboundCookieHeader(
    "session=trusted; theme=dark; injected=evil",
    { url: https("shop.example.com"), origin: "https://example.com", method: "GET" },
  );
  assert.equal(inbound.ok, true);
  if (inbound.ok) {
    assert.equal(inbound.header, "session=trusted; theme=dark");
    assert.deepEqual(inbound.rejected.map((entry) => entry.name), ["injected"]);
  }
});

test("cookie jar detects parent/child same-name tossing at send time", () => {
  const jar = new CookieJar({ now: () => NOW });
  assert.equal(
    jar.setCookie("session=parent; Domain=example.com; Secure; Path=/", {
      url: https("example.com"),
    }).ok,
    true,
  );
  assert.equal(
    jar.setCookie("session=child; Secure; Path=/login", {
      url: https("shop.example.com"),
    }).ok,
    true,
  );

  const selection = jar.getCookieSelection({
    url: https("shop.example.com/login"),
    origin: "https://example.com",
    method: "GET",
  });
  assert.equal(selection.tossSuspected, true);
  assert.equal(selection.header, "");

  assert.equal(
    jar.getCookieHeader(
      { url: https("shop.example.com/login"), origin: "https://example.com", method: "GET" },
      { allowDuplicateNames: true },
    ),
    "session=child; session=parent",
  );
});

test("cookie jar rejects secure-cookie downgrade and handles deletion", () => {
  const jar = new CookieJar({ now: () => NOW });
  assert.equal(jar.setCookie("sid=one; Secure; Path=/", { url: https("example.com") }).ok, true);
  const downgrade = jar.setCookie("sid=two; Path=/", { url: https("example.com") });
  assert.equal(downgrade.ok, false);
  if (!downgrade.ok) {
    assert.equal(downgrade.code, "SECURE_COOKIE_DOWNGRADE");
  }

  const replacement = jar.setCookie("sid=two; Secure; Path=/", { url: https("example.com") });
  assert.equal(replacement.ok, true);
  if (replacement.ok) {
    assert.equal(replacement.action, "replaced");
  }

  const deletion = jar.setCookie("sid=gone; Secure; Path=/; Max-Age=0", { url: https("example.com") });
  assert.equal(deletion.ok, true);
  if (deletion.ok) {
    assert.equal(deletion.action, "deleted");
  }
  assert.equal(jar.getCookieHeader({ url: https("example.com"), origin: "https://example.com" }), "");
});
