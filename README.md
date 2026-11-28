# RPKI ROV + RTR v1 + ASPA

Zero-dependency Go packages for BGP routing-security control planes:

| Package | Import path | Purpose |
| --- | --- | --- |
| `rov` | `prescreen.local/ps-8c44743dd3/rov` | IPv4/IPv6 ROA prefix trie and RFC 6811 three-state ROV |
| `rtr` | `prescreen.local/ps-8c44743dd3/rtr` | RTR v1 binary PDU codec, transactional cache sync, immutable snapshots |
| `aspa` | `prescreen.local/ps-8c44743dd3/aspa` | ASPA Customer -> ProviderSet table and valley-free AS_PATH verification |

All packages use only the Go standard library.

## ROV

`rov.Table` stores ROAs in separate IPv4 and IPv6 binary tries. A lookup visits
only the ROAs on the query prefix's ancestor path.

```go
table := rov.NewTable()
_ = table.AddString("192.0.2.0/24", 24, 64500)
_ = table.AddString("192.0.2.0/24", 24, 0) // AS0 negative ROA

result := table.Validate(netip.MustParsePrefix("192.0.2.0/24"), 64500)
// result == rov.Invalid: AS0 wins over the positive ROA.
```

Semantics:

- `NotFound`: no ROA prefix contains the route prefix.
- `Invalid`: at least one ROA contains the route prefix, but none with
  `ROA.ASN == origin && route length <= ROA.MaxLength`.
- `Valid`: at least one covering ROA matches both origin ASN and maxLength.
- An AS0 ROA whose prefix contains the route prefix is a negative attestation
  and forces `Invalid`, even if another ROA would authorize the origin. AS0
  covers the ROA prefix and all more-specific prefixes; its maxLength does not
  weaken the negative attestation.
- `MaxLength == 0` means "the ROA prefix length" for non-zero prefixes.

## RTR v1

The `rtr` package implements the RFC 8210 header and these PDUs:

- `SerialNotify`, `SerialQuery`, `ResetQuery`, `CacheResponse`
- `IPv4Prefix`, `IPv6Prefix`
- `EndOfData`, `CacheReset`, `ErrorReport`
- ASPA PDU type 11 (latest flags/customer/provider layout)

`Synchronizer` uses double buffering. Payload PDUs are applied to a private
pending snapshot and become visible only when `EndOfData` for the matching
session arrives. A failed transaction is discarded without touching the
published snapshot. A session-ID change or `CacheReset` clears the old cache so
the next transaction is a full rebuild.

Duplicate prefix announcements and withdrawals of unknown records return
`ErrCorruptData` (RFC 8210 Corrupt Data).

```go
var sync rtr.Synchronizer
_ = sync.Apply(&rtr.PDU{Type: rtr.TypeCacheResponse, SessionID: 7})
announce, _ := rtr.NewIPv4Prefix(true, netip.MustParsePrefix("192.0.2.0/24"), 24, 64500)
_ = sync.ApplyAll([]rtr.PDU{
    announce,
    rtr.NewEndOfData(7, 100),
})
snap := sync.Snapshot()
roaTable := snap.ROVTable()
aspaTable := snap.ASPATable()
```

## ASPA

`aspa.Table` stores the global Customer -> ProviderSet authorization relation.
`VerifyPath`/`VerifySegments` take an AS_PATH in normal BGP wire order:

- `path[0]` is the neighbor from which the route was received.
- `path[len-1]` is the origin.
- Consecutive duplicate ASNs (AS-Prepending) are collapsed.
- Any `AS_SET` or `AS_CONFED_SET` segment is `Invalid`.
- An AS loop, an empty path, or AS0 in the path is `Invalid`.

Neighbor relation selects the procedure:

- `FromCustomer` / `FromPeer`: every hop must be an authorized
  customer-to-provider up-ramp. Any explicit non-provider relationship is
  `Invalid`; a missing ASPA record is `Unknown`.
- `FromProvider`: an up-ramp followed by a down-ramp is accepted. If even the
  maximum ramps cannot cover the path, the result is `Invalid`; if only missing
  attestations prevent the minimum ramps from covering it, the result is
  `Unknown`. A single lateral hop between the ramp apexes is allowed when both
  directions are explicitly non-provider.

```go
table := aspa.NewTable()
_ = table.Add(65012, 65011)
_ = table.Add(65011, 65010)

outcome := table.VerifyDetailed(
    []aspa.ASN{65010, 65011, 65012},
    aspa.FromCustomer,
)
// outcome.Result == aspa.Valid
```

## Tests

```sh
go test ./...
go test -race ./...
go vet ./...
```

The test suite covers overlapping ROAs with interleaved `maxLength` values and
AS0 blocking, RTR `EndOfData` atomic commit / `CacheReset` / session changes /
corruption handling, and ASPA route leaks and missing-attestation boundaries
for customer, peer, and provider neighbors.
