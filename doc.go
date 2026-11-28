// Package mvcc implements a small, dependency-free MVCC transaction engine with
// Serializable Snapshot Isolation (SSI).
//
// The engine stores multiple versions per key, gives every transaction a fixed
// snapshot, and uses first-committer-wins for write/write conflicts. Reads do not
// block writers. Instead, point reads and range scans acquire SIREAD predicate
// locks. A write that is concurrent with a matching SIREAD lock creates an
// rw-antidependency reader -> writer.
//
// SSI aborts a transaction when it observes a dangerous structure
//
//	T1 --rw--> T2 --rw--> T3
//
// where T3 is the first committer. If T2 is still active it is the preferred
// victim; otherwise an active T1 is aborted; if neither can be aborted, T3's
// commit is rejected. This guarantees that committed histories are serializable
// while reads never block writes.
//
// Range scans use half-open intervals [start, end). A predicate lock is acquired
// even when the interval contains no rows, which is what allows an insert into a
// previously empty gap to create the required rw edge.
package mvcc
