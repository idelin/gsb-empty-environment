# nc — RFC 5280 Name Constraints Verification Library

A zero-dependency C++17 library that verifies the Name Constraints extension
(RFC 5280 §4.2.1.10) against the names carried in a leaf certificate while
walking a multi-level CA path (RFC 5280 §6.1). It parses raw DER directly —
no OpenSSL, BoringSSL or any other external library is required.

## Features

- **Strict DER decoding.** Rejects BER indefinite-length encodings,
  non-minimal length/integer encodings, trailing bytes and unexpected tags.
  In a `GeneralSubtree`, `minimumBaseDistance` must be absent or zero and
  `maximumBaseDistance` must be absent; any other value fails the parse.
- **Fail-closed GeneralName handling.** An unsupported GeneralName type inside
  Name Constraints rejects the whole extension/path. Unsupported types inside
  the Subject Alternative Name are skipped per RFC 5280 §4.2.1.6.
- **Supported name forms.** `dNSName` [2], `iPAddress` [7], `rfc822Name` [1],
  `uniformResourceIdentifier` [6] and `directoryName` [4].
- **Path-wide accumulation.** Excluded subtrees accumulate as a union;
  permitted subtrees converge as an intersection evaluated independently per
  CA level, and exclusions always take priority.

## Matching semantics

### dNSName

- `example.com` matches the bare host and every sub-domain; `.example.com`
  matches proper sub-domains only. Comparison is ASCII case-insensitive.
- Names containing NUL bytes, empty labels, a trailing root dot, illegal
  characters or partial/misplaced wildcards (`*.com`, `a*b.example.com`) are
  rejected at parse time. A SAN wildcard is valid only as the complete
  leftmost label with at least two labels remaining.
- A wildcard SAN (`*.corp.example.com`) is rejected when it intersects an
  excluded subtree that some concrete issued name could fall into, blocking
  partial overreach.

### iPAddress

- Constraints decode 8-byte (IPv4 address+mask) and 32-byte (IPv6) bodies.
  Subnet masks must be contiguous; e.g. `255.0.255.0` is rejected.
- IPv4-mapped IPv6 addresses (`::ffff:a.b.c.d`) are evaluated in both
  families, so a mapped SAN cannot bypass an IPv4 exclusion and vice versa.

### rfc822Name

- Full-mailbox constraints match exactly; bare domain constraints match the
  host and its sub-domains; a leading dot restricts the constraint to
  sub-domains of that host.

### uniformResourceIdentifier

- Only the host authority is extracted. Any userinfo (`user@host`), port
  suffix or IP literal is rejected, eliminating authority-confusion bypasses.

### directoryName

- Distinguished names are compared as RDN sequences: the constraint matches
  when the leaf DN begins with every constrained RDN (outermost first), using
  case-insensitive, whitespace-normalized comparison for DirectoryString
  attributes and exact byte comparison otherwise.

### Subject CN fallback

When the leaf has no DNS SAN entry and any DNS constraint exists on the path,
a domain-like subject commonName is validated against the DNS permitted and
excluded subtrees. Once a DNS SAN is present, the CN is not consulted.

## Layout

- `include/nc/name_constraints.hpp` — public, header-only interface.
- `src/der.hpp`, `src/der.cpp` — strict DER cursor and primitives.
- `src/core.cpp` — name validation, GeneralName decoding and the path engine.
- `tests/test_name_constraints.cpp` — self-contained unit tests with a local
  DER encoder (no test framework dependency).

## Building

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The library and tests compile cleanly under:

```
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror
```

On macOS the build automatically selects the Command Line Tools `ar`/`ranlib`
when the default `/usr/bin/ar` is an unavailable xcode-select stub.

## Usage sketch

```cpp
#include "nc/name_constraints.hpp"

nc::ConstraintState state;
for (const auto& ca : path_from_anchor_to_leaf_parent) {
    nc::NameConstraints nc;
    if (auto e = nc::DecodeNameConstraints(ext.data(), ext.size(), nc)) {
        return e;  // malformed/unsupported constraints => reject path
    }
    if (auto e = state.Add(nc)) {
        return e;
    }
}

std::vector<nc::GeneralName> san;
if (auto e = nc::DecodeSubjectAltName(san_der.data(), san_der.size(), san)) {
    return e;
}
std::string cn;
if (auto e = nc::ExtractCommonName(subject_der, subject_len, cn)) {
    return e;
}
return state.VerifyLeaf(san, subject_der, subject_len, cn);
```

The DER pointers passed to the decoder point at the extension value *after*
the outer OCTET STRING wrapper, i.e. the `NameConstraints` /
`SubjectAltName` SEQUENCE body. A returned `Error` with a non-zero `code`
always means validation must fail closed.
