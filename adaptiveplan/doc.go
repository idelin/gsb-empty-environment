// Package adaptiveplan implements a standard-library-only adaptive prepared
// statement plan cache.
//
// The package combines Equi-Height/MCV histogram selectivity intervals with
// runtime cardinality feedback, keeps multiple selectivity-bucket plan slots
// for parameter-sensitive statements, enforces an LRU memory quota, and
// atomically evicts entries when statistics or schema metadata change.
package adaptiveplan
