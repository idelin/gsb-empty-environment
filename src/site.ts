export type SiteRelation = "same-origin" | "same-site" | "cross-site";

const IPV4_RE = /^(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)(?:\.(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)){3}$/;

const MULTI_LABEL_PUBLIC_SUFFIXES = new Set([
  "ac.uk", "co.uk", "gov.uk", "ltd.uk", "me.uk", "net.uk", "org.uk", "plc.uk", "sch.uk",
  "asn.au", "com.au", "edu.au", "gov.au", "id.au", "net.au", "org.au",
  "ac.nz", "co.nz", "geek.nz", "gen.nz", "govt.nz", "maori.nz", "net.nz", "org.nz", "schools.nz",
  "ac.jp", "ad.jp", "co.jp", "ed.jp", "go.jp", "gr.jp", "lg.jp", "ne.jp", "or.jp",
  "ac.kr", "co.kr", "com.kr", "go.kr", "ne.kr", "net.kr", "or.kr",
  "ac.cn", "com.cn", "edu.cn", "gov.cn", "net.cn", "org.cn",
  "com.hk", "edu.hk", "gov.hk", "idv.hk", "net.hk", "org.hk",
  "com.tw", "edu.tw", "gov.tw", "idv.tw", "net.tw", "org.tw",
  "com.sg", "edu.sg", "gov.sg", "net.sg", "org.sg", "per.sg",
  "ac.in", "co.in", "edu.in", "firm.in", "gen.in", "gov.in", "ind.in", "net.in", "nic.in", "org.in", "res.in",
  "art.br", "com.br", "edu.br", "gov.br", "net.br", "org.br",
  "com.mx", "edu.mx", "gob.mx", "net.mx", "org.mx",
  "com.ar", "edu.ar", "gov.ar", "net.ar", "org.ar", "tur.ar",
  "ac.za", "co.za", "edu.za", "gov.za", "net.za", "org.za",
  "com.ng", "edu.ng", "gov.ng", "net.ng", "org.ng",
  "co.ke", "go.ke", "info.ke", "me.ke", "org.ke",
  "ac.ae", "co.ae", "gov.ae", "net.ae", "org.ae",
  "com.sa", "edu.sa", "gov.sa", "med.sa", "net.sa", "org.sa",
  "ac.il", "co.il", "edu.il", "gov.il", "net.il", "org.il",
  "com.tr", "edu.tr", "gen.tr", "gov.tr", "net.tr", "org.tr", "web.tr",
  "com.pl", "gov.pl", "info.pl", "net.pl", "org.pl",
  "com.ro", "edu.ro", "gov.ro", "net.ro", "org.ro",
  "com.es", "edu.es", "gob.es", "nom.es", "org.es",
  "com.ru", "edu.ru", "gov.ru", "net.ru", "org.ru",
  "com.ua", "edu.ua", "gov.ua", "net.ua", "org.ua",
  "com.kz", "edu.kz", "gov.kz", "net.kz", "org.kz",
  "biz.id", "com.id", "edu.id", "gov.id", "net.id", "org.id",
  "com.my", "edu.my", "gov.my", "net.my", "org.my",
  "com.th", "edu.th", "gov.th", "net.th", "org.th",
  "com.ph", "edu.ph", "gov.ph", "net.ph", "org.ph",
  "com.vn", "edu.vn", "gov.vn", "net.vn", "org.vn",
  "com.pk", "edu.pk", "gov.pk", "net.pk", "org.pk",
  "com.bd", "edu.bd", "gov.bd", "net.bd", "org.bd",
  "com.lk", "edu.lk", "gov.lk", "net.lk", "org.lk",
]);

function hostnameFromInput(input: string | URL): string {
  if (input instanceof URL) {
    return normalizeHostname(input.hostname);
  }

  const text = String(input).trim();
  if (text.length === 0) {
    throw new TypeError("A non-empty URL or hostname is required");
  }

  try {
    return normalizeHostname(new URL(text).hostname);
  } catch {
    try {
      return normalizeHostname(new URL(`https://${text}`).hostname);
    } catch {
      throw new TypeError(`Invalid URL or hostname: ${JSON.stringify(text)}`);
    }
  }
}

export function normalizeHostname(hostname: string): string {
  const host = hostname.trim().toLowerCase();
  return host.endsWith(".") ? host.slice(0, -1) : host;
}

export function getHostname(input: string | URL): string {
  return hostnameFromInput(input);
}

export function isIpAddress(hostname: string): boolean {
  const host = normalizeHostname(hostname);
  if (IPV4_RE.test(host)) {
    return true;
  }
  return host.startsWith("[") && host.endsWith("]") || host.includes(":");
}

export function isPublicSuffix(domain: string): boolean {
  const host = normalizeHostname(domain).replace(/^\.+/, "");
  if (host.length === 0 || isIpAddress(host)) {
    return false;
  }

  const labels = host.split(".");
  if (labels.length === 1) {
    return true;
  }

  for (let index = 0; index < labels.length; index += 1) {
    if (MULTI_LABEL_PUBLIC_SUFFIXES.has(labels.slice(index).join("."))) {
      return index === 0;
    }
  }

  return labels.length === 1;
}

function findPublicSuffixStart(labels: string[]): number {
  for (let index = 0; index < labels.length; index += 1) {
    if (MULTI_LABEL_PUBLIC_SUFFIXES.has(labels.slice(index).join("."))) {
      return index;
    }
  }

  return labels.length - 1;
}

export function getRegistrableDomain(input: string | URL): string | null {
  const host = hostnameFromInput(input);
  if (host.length === 0 || isIpAddress(host) || host === "localhost") {
    return host.length === 0 ? null : host;
  }

  const labels = host.split(".");
  if (labels.length < 2) {
    return host === "localhost" ? host : null;
  }

  const suffixStart = findPublicSuffixStart(labels);
  if (suffixStart === 0) {
    return null;
  }

  return labels.slice(suffixStart - 1).join(".");
}

export function getSite(input: string | URL): string | null {
  return getRegistrableDomain(input);
}

export function parseOrigin(input: string | URL): URL {
  if (input instanceof URL) {
    return new URL(input.origin);
  }

  const text = String(input).trim();
  try {
    return new URL(text);
  } catch {
    return new URL(`https://${text}`);
  }
}

export function isSameOrigin(left: string | URL, right: string | URL): boolean {
  const leftOrigin = parseOrigin(left);
  const rightOrigin = parseOrigin(right);
  return (
    leftOrigin.protocol === rightOrigin.protocol &&
    leftOrigin.hostname === rightOrigin.hostname &&
    leftOrigin.port === rightOrigin.port
  );
}

export function isSameSite(left: string | URL, right: string | URL): boolean {
  const leftSite = getSite(left);
  const rightSite = getSite(right);
  return leftSite !== null && rightSite !== null && leftSite === rightSite;
}

export function getSiteRelation(left: string | URL, right: string | URL): SiteRelation {
  if (isSameOrigin(left, right)) {
    return "same-origin";
  }
  if (isSameSite(left, right)) {
    return "same-site";
  }
  return "cross-site";
}

export function domainMatches(host: string, domain: string): boolean {
  const normalizedHost = normalizeHostname(host);
  const normalizedDomain = normalizeHostname(domain).replace(/^\.+/, "");
  if (normalizedHost.length === 0 || normalizedDomain.length === 0) {
    return false;
  }
  return normalizedHost === normalizedDomain || normalizedHost.endsWith(`.${normalizedDomain}`);
}

export function pathMatches(requestPath: string, cookiePath: string): boolean {
  if (cookiePath === requestPath) {
    return true;
  }
  if (!requestPath.startsWith(cookiePath)) {
    return false;
  }
  if (cookiePath.endsWith("/")) {
    return true;
  }
  return requestPath.charAt(cookiePath.length) === "/";
}
