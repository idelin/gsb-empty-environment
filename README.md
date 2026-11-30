# certmigration

`certmigration` is a dependency-free Go package for accepting or rejecting a staged certificate-signature migration. It models an abstract certificate graph rather than parsing X.509, so the same verifier can be fed by an inventory pipeline.

## Model

- `Certificate` carries a stable certificate number and a separate `KeyID`; banning a key rejects every certificate number using that key.
- `Edge` is an issuer-to-subject signature edge with an algorithm and required/forbidden client feature bits.
- `AnchorGroup` controls anchor introduction and retirement, and can itself be gated by client features.
- `Update` defines signed release ordering through `DependsOn`; reachable states are dependency-closed prefixes represented as `uint16` bit masks.
- `Update.RetireAlgorithms` removes algorithms for that state and every later reachable state.
- `ClientPolicy.AllowedMasks` explicitly enumerates legal client configurations. At most 16 feature bits and 16 updates are supported.
- `Target` binds a service leaf to a purpose; every intermediate certificate in a chosen path must allow that purpose.

## Evaluation

Call `Evaluate` with a `MigrationSpec` and optional `Budget`:

```go
report, err := certmigration.Evaluate(spec, certmigration.Options{
    Budget: certmigration.Budget{MaxTransitions: 10_000},
})
```

The solver enumerates reachable release states by increasing change count, then legal clients and targets. A transition is one state/client/target path check. A positive budget returns `StatusBudgetExceeded` as soon as it is exceeded; a zero budget is unlimited.

On success, `Report.Coverage` is a compressed coverage certificate. State/client pairs are linearized as:

```text
pairIndex = stateIndex * len(clients) + clientIndex
```

Each target contains deterministic path entries. An entry stores one path and adjacent pair ranges where that path is valid. The same path key is reused across entries, avoiding duplicated path material.

## Failure Proofs

On failure, `Report.Failure` identifies the shortest change-count state and deterministic client/target pair that cannot be accepted.

- `ReasonBannedAnchor` lists active anchors whose `KeyID` is banned, even if they were reintroduced under a different certificate number.
- `ReasonNoCompliantPath` contains a `TruncationSet`: a rooted trie of the finite DFS exploration. Each branch records reused certificates, retired algorithms, client-feature failures, purpose violations, banned anchors, and dead ends.

Self-signed and cross-signed cycles are safe because the DFS marks certificates on the current branch and rejects any repeated certificate. The trie is independently checked by `VerifyFailure`; it does not require trusting the solver's traversal.

## Independent Verification

```go
if report.Status == certmigration.StatusSuccess {
    err = certmigration.VerifyCoverage(spec, report.Coverage)
} else if report.Status == certmigration.StatusFailed {
    err = certmigration.VerifyFailure(spec, report.Failure)
}
```

Coverage verification checks state/client enumeration, full and non-overlapping pair coverage, graph connectivity, no certificate reuse, active client anchors, purpose constraints, feature gates, and algorithm availability. Failure verification reconstructs release-state algorithms and anchors and validates every trie edge and terminal.

## Tests

The package includes small exhaustive configurations for:

- cross-signing cycles and branch truncation;
- the same banned key under a replacement certificate number;
- mutually exclusive client feature sets;
- an endpoint that loses its only path exactly when an old algorithm retires;
- purpose overreach on an intermediate certificate;
- signed release dependency prefixes;
- explicit budget exhaustion;
- tampered coverage certificates and truncation sets.

Run:

```sh
go test ./... -count=1
go vet ./...
```
