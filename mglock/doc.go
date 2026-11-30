// Package mglock is a zero-dependency multi-granularity lock manager for a
// transactional database kernel.
//
// # Model
//
// Resources form a four-level hierarchy: Database -> Table -> Page -> Row.
// Each resource can be locked in one of five modes:
//
//   - IS  (intention shared): descendants will be read,
//   - IX  (intention exclusive): descendants will be modified,
//   - S   (shared): the resource itself is read,
//   - SIX (shared + intention exclusive): the resource is read and some
//     descendants will be modified,
//   - X   (exclusive): the resource itself is modified.
//
// The full classical 5x5 compatibility matrix lives in mode.go and is exposed
// through Compatible. Same-transaction re-locking uses a conversion table
// (Convert); for example holding S and requesting IX composes to SIX, while
// S -> X is the upgrade case that requires Wound-Wait arbitration.
//
// # Hierarchy rules
//
// Locks are acquired top-down and released bottom-up. Before locking a
// descendant, every ancestor must already carry an adequate intention lock
// (IS for S/IS descendants, IX - or stronger SIX/X - for X/IX/SIX
// descendants); violations fail with ErrHierarchy before any waiting occurs.
// Releasing a lock while descendant locks remain fails with
// ErrDescendantLocks, so an intention lock can never be dropped while a row
// lock is still outstanding.
//
// # Wound-Wait arbitration
//
// Every transaction has a globally unique, monotonically increasing timestamp
// (Transaction.TS); smaller means older and higher priority. When a request
// conflicts with a granted holder:
//
//   - an older requester immediately wounds every younger conflicting holder.
//     Wounding marks the victim WOUNDED, reclaims all of its locks across the
//     whole hierarchy, fails every request it has queued anywhere and
//     cascades queue reprocessing so waiters wake without a deadlock scan;
//   - a younger requester parks in the resource's FIFO wait queue, ordered by
//     ascending timestamp. It never overtakes an earlier conflicting waiter.
//
// Lock upgrade requests (Acquire/Upgrade on an already held resource) are
// queued ahead of ordinary external waiters. Two S readers upgrading to X
// would otherwise form the classical conversion deadlock: the manager
// arbitrates queued upgraders purely by timestamp, wounding the younger one,
// so no circular wait can arise.
//
// Once a transaction is WOUNDED, every further Acquire or Upgrade fails
// immediately with ErrTxnWounded; only Rollback (which releases all remaining
// locks) remains available.
//
// # Concurrency
//
// A single mutex serializes manager state transitions; request goroutines
// block on per-request buffered channels while parked, never while holding the
// mutex. The package therefore cannot deadlock internally and is safe for
// concurrent use by arbitrarily many transactions.
package mglock
