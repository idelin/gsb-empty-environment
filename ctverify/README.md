# ctverify

`ctverify` is a zero-dependency Go package (standard library only) for offline
cryptographic verification of RFC 6962 Certificate Transparency data.

## Features

- **Domain-separated Merkle tree** (`merkle.go`)
  - `MTH({}) = SHA-256()`, leaves `SHA-256(0x00 || leaf)`, internal nodes
    `SHA-256(0x01 || left || right)` — the prefixes block second-preimage
    confusion between leaves and internal nodes.
  - `VerifyInclusionProof` rejects empty trees, out-of-range indices, and any
    missing/extra/wrongly-sized audit node, placing siblings by the exact
    binary left/right rule.
  - `VerifyConsistencyProof` handles `first == second`, exact power-of-two and
    non-power-of-two `first` sizes, proving append-only growth to block
    split-view history rewrites. Proof length is validated before hashing.
- **SCT v1 / STH codec and signatures** (`sct.go`, `tbs.go`)
  - Big-endian `SignedCertificateTimestamp`, `DigitallySigned`,
    `MerkleTreeLeaf` and `SignedTreeHead` marshal/unmarshal.
  - Both `x509_entry` (0) and `precert_entry` (1) leaves; the precert path
    binds `issuer_key_hash` and a TBS with the poison extension
    (`1.3.6.1.4.1.11129.2.4.3`) removed via `RemovePoisonExtension`.
  - `certificate_timestamp` and `tree_hash` signing inputs, verified with
    ECDSA P-256 (ASN.1) or RSA PKCS#1 v1.5 public keys. LogID is
    `SHA-256(SubjectPublicKeyInfo)`.
- **Client policy and split-view monitor** (`policy.go`)
  - Rejects future timestamps (configurable clock skew), duplicate LogIDs,
    unknown logs and bad signatures; enforces a minimum number of distinct
    operators.
  - `Monitor` forces monotonic STH tree sizes and valid consistency proofs,
    raising the critical `SPLIT_VIEW_DETECTED` alert on any conflict.

## Tests

```sh
go test ./...
go test ./... -race -count=1
```

The suite uses an independent recursive Merkle reference and exhaustively
cross-checks inclusion and consistency proofs for every leaf and every
`1 <= m <= n <= 70` size pair, including power-of-two and non-power-of-two
trees, prefix-confusion attacks, tampered history, duplicate/future SCTs and
conflicting STHs.
