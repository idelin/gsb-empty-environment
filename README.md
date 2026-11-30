# Gateway Cookie Security

Zero-dependency TypeScript helpers for RFC 6265bis `Set-Cookie` / `Cookie`
validation, cookie-prefix invariants, Cookie Tossing defense, and SameSite
send-time decisions. The library is fail-closed and never performs network I/O.

## Security invariants

- Raw `Set-Cookie` input rejects CR/LF, control characters, non-ASCII octets,
  malformed cookie pairs, duplicate attributes, invalid attribute syntax, and
  invalid `Expires` / `Max-Age` values.
- `__Secure-` cookies require both the `Secure` attribute and HTTPS delivery.
- `__Host-` cookies require HTTPS, `Secure`, no `Domain`, and an explicit
  `Path=/`.
- `SameSite=None` requires `Secure`; send-time policy also requires an HTTPS
  request.
- A `Set-Cookie` carrying `Domain` must scope exactly to the responding host.
  A subdomain therefore cannot widen `shop.example.com` to `.example.com`.
- A `Domain` value that is a public suffix (for example `com` or `co.uk`) is
  rejected.
- Send-time decisions re-check every invariant. They do not trust parser output
  or externally supplied cookie metadata.
- Ambiguous duplicate cookie names are rejected by default. This catches the
  parent-domain plus subdomain-host shadow pattern used in Cookie Tossing.

Site relationships use registrable domains (eTLD+1). The source site comes from
the request `Origin` header when supplied; `siteForCookies` and an explicit
`siteRelation` are also supported. If no origin is available, a request is
treated as same-origin with its target. Set `origin: "null"`, or supply
`siteForCookies`, when the gateway needs a different fail-closed classification.

## Import

The package exports TypeScript source directly and has no runtime dependencies:

```ts
import {
  CookieJar,
  filterCookiesForRequest,
  getSiteRelation,
  parseCookieHeader,
  parseSetCookie,
  serializeSetCookie,
  shouldSendCookie,
} from "./src/index.ts";
```

## Outbound Set-Cookie validation and rewrite

Always pass the responding URL. It supplies the source host and establishes
whether the cookie was delivered over HTTPS.

```ts
const result = parseSetCookie(
  "__Host-session=abc; Secure; Path=/; HttpOnly; SameSite=Lax",
  { url: "https://example.com/login", now: Date.now() },
);

if (!result.ok) {
  // Reject the upstream response header. Do not forward it.
  throw result.error;
}

const safeHeader = serializeSetCookie(result.cookie);
```

`parseSetCookie()` returns a discriminated result:

```ts
type SetCookieResult =
  | { ok: true; cookie: ParsedSetCookie; value: ParsedSetCookie }
  | {
      ok: false;
      cookie: null;
      value: null;
      code: CookieErrorCode;
      message: string;
      error: CookieSecurityError;
    };
```

Use `parseSetCookieOrThrow()` when exception-based handling is preferred.
Unknown but syntactically valid attributes are ignored per RFC behavior; set
`rejectUnknownAttributes: true` for a gateway allowlist policy.

## Inbound Cookie send decisions

Pure decisions work with parsed cookies or metadata loaded from a store:

```ts
const decision = shouldSendCookie(
  {
    name: "session",
    value: "abc",
    secure: true,
    sameSite: "Lax",
    domain: "example.com",
    hostOnly: false,
    sourceHost: "example.com",
    path: "/",
  },
  {
    url: "https://example.com/account",
    origin: "https://evil.example",
    method: "POST",
    topLevelNavigation: true,
  },
);

// decision.allowed === false
// decision.reason === "samesite-lax-cross-site"
```

The matrix is:

| SameSite | Cross-site subresource | Cross-site top-level safe navigation | Cross-site unsafe request | Same-site |
| --- | --- | --- | --- | --- |
| `Strict` | blocked | blocked | blocked | allowed |
| `Lax` / unset | blocked | allowed (`GET`/`HEAD`/`OPTIONS`/`TRACE`) | blocked | allowed |
| `None` | allowed only with `Secure` + HTTPS | same | same | allowed only with `Secure` + HTTPS |

`filterCookiesForRequest()` applies domain/path/expiry/Secure/SameSite rules,
sorts by longest path then creation time, serializes the final `Cookie` header,
and reports blocked entries:

```ts
const selection = filterCookiesForRequest(parsedCookies, request);
requestHeaders.set("cookie", selection.header);
```

When two otherwise-allowed cookies share a name, the default behavior is to
remove both and set `selection.tossSuspected = true`. Opt into ambiguous
behavior with `{ allowDuplicateNames: true }` only when the backend is known to
handle same-name path cookies safely.

## Stateful jar

`CookieJar` stores host-only and domain cookies using the RFC key
`(name, domain, path)`, enforces host-scoped `Domain`, preserves creation order,
blocks Secure-cookie downgrade, and supports expiry/deletion:

```ts
const jar = new CookieJar();

jar.setCookie("session=parent; Domain=example.com; Secure; Path=/", {
  url: "https://example.com/",
});

// Rejected: a subdomain cannot toss a parent-domain session cookie.
jar.setCookie("session=attacker; Domain=example.com; Secure; Path=/", {
  url: "https://shop.example.com/",
});

const header = jar.getCookieHeader({
  url: "https://shop.example.com/login",
  origin: "https://example.com",
  method: "GET",
});
```

`parseCookieHeader()` strictly parses an inbound raw header and reports
duplicate names. `serializeCookieHeader()` provides a minimal serializer for
already-approved cookies. `jar.filterInboundCookieHeader(raw, request)` removes
cookies that are absent from the jar's allowed set and drops duplicate names
before forwarding a request upstream.

## Tests

```sh
npm test
```

The suite covers CRLF/control injection, prefix violations, public-suffix and
subdomain `Domain` widening, Cookie Tossing through duplicate names, eTLD+1
classification, the Strict/Lax/None matrix, path/domain filtering, secure
downgrade, replacement, and deletion.
