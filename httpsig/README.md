# httpsig — RFC 9421 message signatures for Go gateways

Importable signature verification and bounded anti-replay for open-banking
and cross-domain API gateways. Standard library only (Go 1.22+). The caller
owns the key directory and the cryptographic verify callback; this package
owns RFC 8941 Structured Fields parsing, the RFC 9421 signature base,
coverage/duplicate policy, algorithm binding, time windows and replay
protection.

```go
import "formal.local/w06-a2be63ada3/httpsig"

// 1. Caller-provided key directory (or any KeyLookup backed by KMS/JWKS).
secret := []byte(os.Getenv("SIGNING_HMAC_SECRET"))
directory := httpsig.KeyDirectory{
    "partner-001": {KeyID: "partner-001", Alg: httpsig.AlgHMACSHA256, Key: secret},
}

// 2. Policy: which labels are mandatory and what every signature must cover.
policy := httpsig.DefaultPolicy()
policy.RequiredLabels = []string{"sig1"}
policy.AllowedAlgorithms = []httpsig.Algorithm{httpsig.AlgHMACSHA256, httpsig.AlgEd25519}
policy.RequiredComponents = []httpsig.ComponentRequirement{
    httpsig.RequireDerived("@method"),
    httpsig.RequireDerived("@authority"),
    httpsig.RequireDerived("@path"),
    httpsig.RequireQueryParam("tenant"),
    httpsig.RequireHeader("x-tenant"),
}

verifier := httpsig.NewVerifier(httpsig.Config{
    Lookup: directory.Lookup,          // caller key-directory query
    Verify: httpsig.StdlibVerify,     // or your own KMS-backed VerifyFunc
    Policy: policy,
})

// 3. Verify an inbound request (or use verifier.VerifyHeader / Verify with
//    raw Signature-Input and Signature field values).
result, err := verifier.VerifyRequest(r)
if err != nil {
    // errors.Is(err, httpsig.ErrDuplicateComponent|ErrKeyBinding|
    //   ErrAlgorithmDenied|ErrTimestamp|ErrSignature|ErrReplay|...)
    http.Error(w, "signature rejected", http.StatusUnauthorized)
    return
}
_ = result
```

For raw header blocks (e.g. a gateway that does not use `net/http`), parse
with `httpsig.ParseHeaderBlock`, build an `httpsig.Message`, and call
`verifier.Verify(inputHeader, signatureHeader, msg)`.

## What is enforced

- RFC 8941 dictionary parsing of `Signature-Input` and `Signature`, including
  escaped strings, parameters, inner lists and SF byte sequences; multiple
  labels (`sig1`, `sig2`, ...) are supported and selected by
  `Policy.RequiredLabels`.
- Covered components: ordinary fields (name lower-cased, repeated values
  joined with `", "`, outer whitespace trimmed) and the derived components
  `@method`, `@authority`, `@scheme`, `@target-uri`, `@request-target`,
  `@path`, `@query`, `@query-param` (`name` parameter, RFC 9421 §2.2.8
  missing/duplicate-name rules) and `@status` (plus the `;req` selector).
- Signature base built strictly in covered-list order with LF line joins and
  the quoted `"@signature-params"` final line, with no trailing newline; the
  `@signature-params` value is the canonical SF serialization of the covered
  inner list and all signature parameters.
- Duplicate component identities in one covered list are rejected, including
  parameter-identical repeats and parameter-order variants.
- `keyid` and `alg` must resolve in the caller directory and match the
  directory entry's bound algorithm exactly; `alg` must also pass the policy
  allowlist. The built-in `StdlibVerify` additionally checks key type per
  algorithm (`hmac-sha256`, `rsa-v1_5-sha256`, `rsa-pss-sha512`,
  `ecdsa-p256-sha256`, `ecdsa-p384-sha384`, `ed25519`).
- `created`/`expires` window with configurable clock skew, maximum age,
  future-clock rejection and inverted-window rejection.
- Bounded anti-replay keyed by `(keyid, nonce, tag)` when a nonce is present,
  otherwise by `keyid` plus the SHA-256 fingerprint of the signature bytes.
  `MemoryReplayStore` is concurrency-safe and capacity-bounded; implement
  `ReplayStore` for a shared Redis/etc. window across replicas.

The package also ships `SignMessage`/`StdlibSign` as the reference signing
counterpart used by the unit tests; gateway hosts that originate signatures
can reuse it or supply their own `SignFunc`.

## Tests

```sh
go test ./httpsig -count=1
go test -race ./httpsig -count=1
```

All tests use only the Go standard library and in-process key material; no
network or third-party modules are required.
