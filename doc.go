// Package gang provides dependency-free atomic Gang scheduling, hierarchical
// GPU topology placement, checkpoint-aware preemption, and head-of-line
// reservation with safe backfill.
//
// A placement is always all-or-nothing: either every worker receives its exact
// GPU set or no scheduler state changes. Workers never span nodes. Topology
// requirements are checked at worker granularity, except SAME_RACK which is a
// whole-gang node constraint.
//
// The exported PlanGang family is stateless and useful for dry runs. Scheduler
// owns running/pending state, preemption bookkeeping and reservations.
package gang
