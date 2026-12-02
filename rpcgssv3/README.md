# rpcgssv3

Dependency-free Go verification core for an ONC RPC (RFC 5531) storage
front-end gateway carrying RPCSEC_GSSv3 (RFC 2203 / RFC 7861) composite
security contexts and MAC labels. Only the Go standard library is used.

Import path: `formal.local/w03-fa9eb52e2f/rpcgssv3`

## What it verifies

- **Record Marking reassembly** (`RecordAssembler`, `ReadRecord`,
  `FrameRecord`): 32-bit big-endian fragment headers (high bit = last
  fragment, low 31 bits = length). Non-last zero-length fragments are
  rejected (`ErrZeroLengthFragment`), total/fragment sizes are capped by
  `FramePolicy`, and XDR 4-byte alignment padding must be zero
  (`ErrNonZeroPadding`).
- **RPC call decoding** (`ParseCall`): `xid`, `mtype=0`, `rpcvers=2`,
  `prog/vers/proc`; credential and verifier flavors must be `6`
  (`RPCSEC_GSS`); `rpc_gss_cred_t` must be `version=3` with known
  `gss_proc` (`DATA=0, INIT=1, CONTINUE_INIT=2, DESTROY=3, CREATE=4,
  LIST=5`), `seq_num`, `service` (`NONE=1, INTEGRITY=2, PRIVACY=3`) and
  `handle`.
- **Replay protection** (`ReplayWindow`): `seq_num > 0x80000000`
  (`MaxSeq`) is illegal; each handle owns a configurable-width sliding
  bitmap that rejects duplicates (`ErrSeqReplayed`) and sequences behind
  the lower bound (`ErrSeqTooOld`) before business payload unpacking.
- **Service downgrade policy**: a message service below
  `max(Policy.MinService, Context.MinService())` is rejected with
  `ErrServiceDowngrade`.
- **MIC / Wrap callbacks**: cryptographic mechanism work is injected via
  `Verifier.VerifyMIC` and `Verifier.Unwrap`. The MIC receives
  `Call.HeaderBytes`, the exact XDR prefix from `xid` through the end of
  the encoded credential (the RPC header including the credential, per
  RFC 2203), plus the raw verifier token and resolved context.
- **DESTROY**: sequence, service floor and MIC are checked against the
  handle named in the credential before `Registry.Revoke`; forged or
  replayed teardowns leave the context active.
- **RPCSEC_GSS3_CREATE** (`ParseCreateRequest`, `Verifier.verifyCreate`):
  the embedded parent handle must equal the credential handle; channel
  bindings must equal the per-call transport digest supplied via
  `WithChannelBindings` (constant-time compare); `Label`, `Privilege` and
  `Multi-Principal` assertions must be strict members of the parent
  `PrincipalClosure`; multi-principal proofs are checked through
  `Verifier.VerifyPrincipalProof` and the principal must be in
  `AllowedPrincipals`. A successful CREATE registers a restricted child
  context in the `Registry`.

## Quick start

```go
reg := rpcgssv3.NewRegistry(
    rpcgssv3.WithRegistryWindowWidth(64),
    rpcgssv3.WithHandleAllocator(myRandomHandle),
)
reg.Register(rpcgssv3.NewContext(rpcgssv3.ContextSpec{
    Handle: parentHandle, Principal: "tenant-root",
    MinService: rpcgssv3.ServicePrivacy,
    Closure: rpcgssv3.PrincipalClosure{
        Labels:     []rpcgssv3.Label{{Format: 1, Value: labelBytes}},
        Privileges: []rpcgssv3.PrivilegeGrant{{ListName: "fs.access", IDs: []uint32{1, 2}}},
        AllowedPrincipals: []string{"tenant-admin"},
    },
}))

v := rpcgssv3.NewVerifier(reg, rpcgssv3.StrictStoragePolicy(), myMICVerifier)
v.Unwrap = myWrapOpener
v.VerifyPrincipalProof = myPrincipalProofValidator

dec, err := v.VerifyStream(conn, rpcgssv3.FramePolicy{MaxMessageBytes: 1 << 20},
    rpcgssv3.WithChannelBindings(transportChannelDigest))
if err != nil {
    // reject the record and close the connection
}
switch dec.Action {
case rpcgssv3.ActionCreate:
    _ = dec.Child // registered composite context
case rpcgssv3.ActionData:
    payload := dec.Payload // unpacked business arguments
case rpcgssv3.ActionDestroy:
    _ = dec.Destroyed // revoked context
}
```

## Tests

```sh
go test ./rpcgssv3/... -count=1
go test ./rpcgssv3/... -race
```

The offline test suite builds its own XDR frames and HMAC/AES-GCM test
callbacks and covers multi-fragment reassembly, composite CREATE (all three
assertion types), zero-length fragments, non-zero XDR padding, MAXSEQ,
sliding-window replay, service downgrade, label/privilege overreach,
multi-principal proof failures, channel-binding and parent-binding
violations, and forged DESTROY defense.
