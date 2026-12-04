# PRINS N32-f verification package

`prins` is an importable Go package for a 5G core edge proxy acting on an N32-f
message relayed through one or more IPX intermediaries. It uses only the Go
standard library and performs no network or filesystem I/O.

## Checks performed

- Strictly parses `reformattedData`, `dataToIntegrityProtectBlock`,
  `dataToIntegrityProtectAndCipherBlock` and `modificationsBlock`.
- Validates the flattened JWE in `reformattedData` using AES-GCM. The
  integrity-protect block is required to equal the authenticated JWE AAD, and
  the top-level encrypted block is required to equal the decrypted JWE
  plaintext.
- The two outer block fields are optional mirrors. When omitted, the verifier
  derives them from the authenticated AAD/plaintext of `reformattedData`.
- Verifies each `modificationsBlock` entry as a flattened JWS using the
  negotiated per-IPX credential: HMAC-SHA-256 (`HS256`) or ECDSA P-256
  (`ES256`).
- Requires the negotiated `securityContextId` in the envelope, JWE protected
  header and every JWS protected header. Contexts and replay windows are keyed
  by `(securityContextId, IPX ID)`, so partners cannot reuse each other's
  sequence numbers.
- Accepts only `add`, `replace` and `remove`. Every decoded JSON Pointer must
  match an exact modification-policy entry for that IPX.
- Applies a hard, non-overridable deny rule to SUPI/GPSI/SUCI,
  authentication fields and N32-f context/message identifiers, including
  ancestors, descendants, newly injected sensitive fields and indirect
  array-index shifts.
- Rejects malformed/duplicate-key JSON, `~` escapes decoded more than once,
  `..` traversal, percent-encoded separators, unprotected JOSE headers,
  unsigned patches, JWE algorithm downgrade and sequence replay.
- Commits sequence state only after the entire message, every signature and
  every patch has passed. A rejected message cannot consume a sequence.

## Wire profile

```json
{
  "securityContextId": "ctx-roam-a",
  "reformattedData": {
    "protected": "<base64url JOSE header>",
    "iv": "<base64url 12-byte nonce>",
    "ciphertext": "<base64url>",
    "tag": "<base64url 16-byte GCM tag>",
    "aad": "<base64url integrity-protect block>"
  },
  "dataToIntegrityProtectBlock": {
    "clearTextEncapsulatedMessage": {
      "headers": {"3gpp-Sbi-Target-apiRoot": "https://old.example"}
    },
    "supi": "imsi-001010123456789",
    "authenticationVectors": {"rand": "...", "autn": "..."}
  },
  "dataToIntegrityProtectAndCipherBlock": {
    "dataToEncrypt": [{"index": 7, "value": "..."}]
  },
  "modificationsBlock": [
    {
      "protected": "<base64url JWS header>",
      "payload": "<base64url JSON Patch array>",
      "signature": "<base64url HS256 or ES256 signature>"
    }
  ]
}
```

The JWE protected header is:

```json
{"alg":"dir","enc":"A256GCM","securityContextId":"ctx-roam-a"}
```

The JWS protected header is:

```json
{
  "alg": "HS256",
  "kid": "ipx-a",
  "ipxId": "ipx-a",
  "securityContextId": "ctx-roam-a",
  "seq": 17
}
```

The JWS payload is a JSON Patch array. Only protected headers are trusted;
unprotected JOSE headers are rejected.

## Configuration

```go
import prins "formal.local/w05-cc8bebaf00"

config := prins.Config{
    Contexts: map[string]prins.ContextConfig{
        "ctx-roam-a": {
            Protection: prins.ProtectionPolicy{
                KeyManagement:     "dir",
                ContentEncryption: "A256GCM",
            },
            SessionKey:     sessionKey, // 32 bytes for A256GCM
            SequenceWindow: 64,
            IPX: map[string]prins.IPXCredential{
                "ipx-a": {
                    Algorithm: prins.JWSHMACSHA256,
                    HMACKey:   hmacKey, // at least 32 bytes
                    ModificationPolicy: prins.ModificationPolicy{
                        Whitelist: []prins.WhitelistEntry{{
                            Path:       "/clearTextEncapsulatedMessage/headers/3gpp-Sbi-Target-apiRoot",
                            Operations: []prins.PatchOp{prins.PatchReplace},
                        }},
                    },
                },
            },
        },
    },
}
verifier, err := prins.NewVerifier(config)
verified, err := verifier.Verify(rawMessage, "ctx-roam-a")
```

For ES256, set `Algorithm: prins.JWSECDSAP256` and supply
`ECDSAPublicKey: &p256PublicKey`. A credential's `IPXID` defaults to its map
key (`kid`). Set it explicitly when a stable intermediary identity spans key
rotation; the optional JWS `ipxId` header must then equal that identity.

`VerifiedMessage.Reconstructed` is the integrity-protect block after all
approved JSON Patches have been applied. `VerifiedMessage.Modifications`
contains the authenticated IPX identities, `kid`s, sequence numbers and
operations.

## Important operational notes

- `Verifier` is concurrency-safe, but replay state is in memory. A process
  restart loses windows; deployments requiring replay protection across
  restarts must persist the last accepted sequence per context/IPX externally.
- Contexts and keys are immutable. Re-run `NewVerifier` after an N32-c
  renegotiation or key rotation.
- `A256GCM` is the default. `A128GCM` and `A192GCM` are also recognized, but
  the negotiated policy must match the JWE header exactly. Key wrapping is not
  supported; this profile uses `alg=dir`.
- Tests: `go test ./...`.
