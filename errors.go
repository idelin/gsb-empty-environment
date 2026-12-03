package descheduler

import "errors"

// ErrInvalidCluster indicates an internally inconsistent cluster snapshot.
var ErrInvalidCluster = errors.New("invalid cluster snapshot")

// ErrInvalidConfig indicates an unusable planner configuration.
var ErrInvalidConfig = errors.New("invalid descheduler configuration")
