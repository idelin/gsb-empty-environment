# IS-IS L1/L2 LSDB Synchronization and Leak-Safe Routing

`isis` is a zero-dependency Go package for IS-IS backbone control-plane
simulation and integration.  It models the parts of ISO 10589 / RFC 1195 /
RFC 5302 needed to synchronize independent Level-1 and Level-2 databases,
recover locally originated LSPs, and compute loop-safe leaked routes.

Import path:

```go
import isis "prescreen.local/ps-ce1285da83"
import "net/netip"
```

## What Is Included

- Six-octet `SystemID`, canonical `LSPID` (`SystemID.Pseudonode-Fragment`),
  sequence numbers, remaining lifetime, Attached/Overload flags, IPv4/IPv6
  prefix TLVs, and adjacency TLVs.
- ISO 8473 Fletcher-16 check-byte generation and strict LSP validation.  The
  checksum covers everything from the LSP-ID onward, but not
  `RemainingLifetime`, so aging does not require re-signing.
- Independent `LSDB` instances for `Level1` and `Level2`, grouped by
  `DualLSDB`, with strict sequence-number ordering and purge tombstones.
- CSNP/PSNP comparison that returns the exact LSPs to flood and the exact SNP
  entries to request.  A CSNP is treated as complete; a PSNP is partial and
  may also act as an explicit request for equal-sequence LSPs.
- Local-origin self-healing: a tampered or purged local LSP is restored from
  trusted local content at `max(local, received)+1`.
- SPF route computation with nearest-`ATT` fallback for L1-only routers.
- RFC 5302 leak policy: L2-to-L1 prefixes are installed with `UpDown=true`;
  `SummarizeL1ToL2` and the L2 RIB construction unconditionally drop every
  `Up/Down=1` route.

## Synchronization

```go
localID := isis.MustParseSystemID("0000.0000.0001")
dual := isis.NewDualLSDB()
sync := isis.NewSynchronizer(localID, dual.L1, dual.L2)

lsp, err := sync.Originate(isis.Level1, isis.LSP{
    LSPID: isis.MustParseLSPID("0000.0000.0001.00-00"),
    Prefixes: []isis.Prefix{{
        Prefix: netip.MustParsePrefix("192.0.2.0/24"),
        Metric: 10,
    }},
})
if err != nil {
    return err
}

csnp, _ := sync.BuildCSNP(isis.Level1)
result, err := peer.ReceiveCSNP(csnp)
if err != nil {
    return err
}
for _, update := range result.Updates {
    // Flood update to peer.
}
if len(result.Requests) > 0 {
    // Ask peer for these entries with a PSNP.
    psnp := result.RequestPSNP(isis.Level1)
    _ = psnp
}
```

`ReceivePSNP` returns local LSP updates for entries the peer is missing,
including equal-sequence explicit requests.  `LSPsForPSNP` is a convenience for
fulfilling a request list directly.

## Routing

```go
table := isis.ComputeRoutes(localID, dual.L1, dual.L2)
route, ok := table.Lookup(netip.MustParseAddr("203.0.113.7"))
if ok && route.Default {
    // No prefix matched; this is the nearest ATT L1/L2 exit.
}
```

For an L1-only database, `RouteTable.Default` is the nearest reachable LSP with
the Attached bit.  An exact/longer-prefix intra-area route always takes
precedence over that fallback.  For a dual-level router, L2 prefixes appear in
the L1 RIB with `Route.UpDown == true`; `Route.SourceLevel` records L2.  The L2
RIB never contains a Down route.

The wire encoding in `LSP.MarshalBinary` is a deterministic package-local
encoding, not a complete ISO packet-header codec.  The LSP-ID, sequence,
lifetime, Fletcher-16 behavior, and route-leaking semantics are the stable
interoperability surface.

## Verification

```sh
go test -race ./...
go vet ./...
```

The test suite covers checksum vectors and tamper rejection, LSP round trips,
CSNP/PSNP two-way fill, purge/tamper self-healing, nearest-ATT selection,
intra-area preference over leaked routes, and the two-boundary RFC 5302
Down-bit loop barrier.
