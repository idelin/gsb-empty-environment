import assert from "node:assert/strict";
import { test } from "node:test";
import {
  hostnameMatches,
  intersectHostnameLists,
  intersectionCovers,
  parseHostname,
} from "../src/hostname.js";

test("wildcard matches multi-label subdomains but never the bare apex", () => {
  const wildcard = parseHostname("*.example.com");

  assert.equal(hostnameMatches(wildcard, "a.example.com"), true);
  assert.equal(hostnameMatches(wildcard, "a.b.example.com"), true);
  assert.equal(hostnameMatches(wildcard, "a.b.c.example.com"), true);
  assert.equal(hostnameMatches(wildcard, "example.com"), false);
  assert.equal(hostnameMatches(wildcard, "notexample.com"), false);
  assert.equal(hostnameMatches(wildcard, "evil.pn-example.com"), false);
});

test("exact hostname only matches itself", () => {
  const exact = parseHostname("api.example.com");
  assert.equal(hostnameMatches(exact, "api.example.com"), true);
  assert.equal(hostnameMatches(exact, "xapi.example.com"), false);
  assert.equal(hostnameMatches(exact, "sub.api.example.com"), false);
});

test("hostname matching is case insensitive", () => {
  const exact = parseHostname("API.Example.COM");
  assert.equal(hostnameMatches(exact, "api.example.com"), true);
});

test("invalid wildcard placement is rejected", () => {
  assert.throws(() => parseHostname("api.*.com"));
  assert.throws(() => parseHostname("*"));
});

test("exact/wildcard intersection keeps the exact name when covered", () => {
  const overlap = intersectHostnameLists(
    ["*.example.com"],
    ["api.example.com"],
  );
  assert.equal(overlap.kind, "terms");
  if (overlap.kind === "terms") {
    assert.deepEqual(overlap.terms.map((term) => term.value), ["api.example.com"]);
  }
});

test("exact/wildcard intersection is empty for the bare apex", () => {
  const overlap = intersectHostnameLists(
    ["*.example.com"],
    ["example.com"],
  );
  assert.equal(overlap.kind, "empty");
  assert.equal(intersectionCovers(overlap, "example.com"), false);
});

test("two wildcards intersect at the more specific suffix", () => {
  const overlap = intersectHostnameLists(
    ["*.example.com"],
    ["*.a.example.com"],
  );
  assert.equal(overlap.kind, "terms");
  if (overlap.kind === "terms") {
    assert.deepEqual(overlap.terms.map((term) => term.value), ["*.a.example.com"]);
    assert.equal(intersectionCovers(overlap, "x.a.example.com"), true);
    assert.equal(intersectionCovers(overlap, "x.example.com"), false);
  }
});

test("disjoint wildcards produce an empty intersection", () => {
  const overlap = intersectHostnameLists(
    ["*.example.com"],
    ["*.other.org"],
  );
  assert.equal(overlap.kind, "empty");
});

test("missing hostnames on either side mean full match", () => {
  const bothMissing = intersectHostnameLists(undefined, undefined);
  assert.equal(bothMissing.kind, "any");
  assert.equal(intersectionCovers(bothMissing, "anything.local"), true);

  const listenerWildcard = intersectHostnameLists(undefined, ["*.example.com"]);
  assert.equal(listenerWildcard.kind, "terms");
  if (listenerWildcard.kind === "terms") {
    assert.deepEqual(
      listenerWildcard.terms.map((term) => term.value),
      ["*.example.com"],
    );
  }

  const routeWildcard = intersectHostnameLists(["api.example.com"], undefined);
  assert.equal(routeWildcard.kind, "terms");
  if (routeWildcard.kind === "terms") {
    assert.deepEqual(
      routeWildcard.terms.map((term) => term.value),
      ["api.example.com"],
    );
  }
});

test("list intersections combine every non-empty pair", () => {
  const overlap = intersectHostnameLists(
    ["*.example.com", "api.other.org"],
    ["a.example.com", "api.other.org", "nomatch.net"],
  );
  assert.equal(overlap.kind, "terms");
  if (overlap.kind === "terms") {
    assert.deepEqual(
      overlap.terms.map((term) => term.value).sort(),
      ["a.example.com", "api.other.org"],
    );
  }
});
