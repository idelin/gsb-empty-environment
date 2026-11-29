// Package ownership is a zero-dependency, in-process simulation of Ray-style
// distributed object ownership, borrowing, object directories, and lineage
// reconstruction.
//
// Every object has exactly one owner node. The owner tracks five reference
// classes:
//
//   - Local: references held by processes on the owner node.
//   - Submitted: arguments of in-flight tasks submitted by the owner.
//   - Borrowed: remote nodes currently holding a borrowed reference.
//   - Nested: references embedded in another owned object.
//   - Lineage: references retained so a dependent output can be rebuilt.
//
// An object is collected when the sum of all five classes reaches zero. Nested
// references are converted from borrowed references with NestBorrow; the
// resulting ContainedInOwned chain keeps the original object alive until every
// carrier is released. This prevents a borrower that embeds an ObjectRef in its
// own output from allowing the original owner to free the object too early.
//
// While an output is alive, its TaskSpec and lineage refs on its inputs are
// retained. Lineage storage is charged against a global byte budget. When the
// budget is exceeded, the oldest unpinned entries are evicted FIFO, their
// lineage refs released, and their outputs marked non-recomputable.
//
// FailNode removes replicas hosted by a failed node and records replica loss.
// Recoverable lost objects can be planned with PlanReconstruction, which walks
// the lineage DAG upward and skips intermediate objects that still have a live
// replica. ExecutePlan schedules the minimal task set in topological order and
// enforces each task's MaxRetries limit. If lineage was evicted, a task is
// non-deterministic, or retries are exhausted, an ObjectLostError is delivered
// to tasks waiting on the result. If an object's owner fails, dependent tasks
// immediately fail with OwnerDiedError.
package ownership
