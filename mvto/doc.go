// Package mvto implements an in-memory optimistic multi-version timestamp
// ordering (MVTO) concurrency control engine.
//
// Each data item has a version chain ordered by write timestamp (WTS). A
// transaction's timestamp is assigned when it begins and never changes. Reads
// select the newest version whose WTS is not greater than the reader's
// timestamp. The read updates the version's maximum read timestamp (RTS). If
// that version was written by an uncommitted transaction, the reader waits
// until the writer commits or aborts; an uncommitted value is never returned.
//
// Writes reject a transaction when any version has
// WTS <= TS(T) < RTS, because installing the write would invalidate a read that
// is later than the write in timestamp order. Otherwise the write is inserted
// in WTS order, or an existing version written by the same transaction is
// overwritten in place.
//
// Waiters form a wait-for graph. Before adding an edge the engine checks for a
// cycle. A cycle aborts the requesting transaction when it is writable (or the
// blocking writer when the reader is read-only), so dirty-read dependencies
// cannot deadlock. Aborting a writer never aborts its waiters: they wake up and
// retry from an older committed version, which prevents cascading aborts.
//
// CollectGarbage retains every uncommitted version, the newest committed
// version at or below the minimum active timestamp, and all versions above
// that watermark. Older committed versions cannot be selected by any active
// transaction and are removed.
//
// Transactions are not intended to be used by several goroutines at once.
// Different transactions may be used concurrently.
package mvto
