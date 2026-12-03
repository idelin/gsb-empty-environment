// Package grllgr implements an importable, standard-library-only BGP
// Graceful Restart (RFC 4724) and Long-Lived Graceful Restart (RFC 9494)
// control-plane model.
//
// The package provides three cooperating parts:
//
//   - Capabilities and a per-AFI/SAFI session transition machine for the
//     GR Restart phase and the RFC 9494 LLGR phase.
//   - A RIB and Best-Path selector that applies the strict LLGR_STALE
//     depression before ordinary BGP attributes.
//   - A Manager that applies route updates, EOR markers, timer-driven
//     promotions, NO_LLGR cleanup, and incremental reconciliation after
//     session re-establishment.
//
// Timers are expressed as absolute deadlines and can be driven with
// FakeClock for deterministic tests or with Manager.Run for a real
// time-based polling loop.
package grllgr
