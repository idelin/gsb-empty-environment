// Package fasttrack implements the FastTrack data-race detection algorithm for
// concurrent execution traces.  It also includes a full-vector-clock Djit+
// implementation so applications and tests can use the classic algorithm as a
// per-access oracle.
//
// A trace is replayed as events for logical threads numbered [0, threads).
// Memory accesses are recorded with Read, Write, or Access.  Synchronization
// events are recorded with Acquire/Release, Fork/Join, Barrier, and
// Send/Receive.  The detector is safe for concurrent calls, although a trace
// replayer will normally call it in trace order from one goroutine.
//
// FastTrack stores a write as the compact epoch (thread, clock) and adaptively
// stores reads as an epoch or a vector clock.  The vector representation is
// materialized only after two different threads have read the location, and it
// is discarded when a write makes the read history unnecessary.  Consequently
// the common exclusively-written/exclusively-read location is analyzed in
// constant time per access with one word of metadata.
package fasttrack
