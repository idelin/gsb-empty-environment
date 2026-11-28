// Package rediscluster is a zero-dependency in-process implementation of the
// Redis Cluster routing and client redirection semantics.
//
// The package models the four routing states a slot can be in on a node
// (OWNED, MIGRATING, IMPORTING and REMOTE), the one-shot ASKING session
// flag, the CROSSSLOT / TRYAGAIN / ASK / MOVED verdicts defined by Redis
// Cluster, atomic per-key migration with rollback (SETSLOT STABLE) and the
// configEpoch arbitration used to converge slot ownership.
//
// Everything is implemented with the Go standard library only.
package rediscluster
