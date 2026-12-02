package qstats

import (
	"errors"
	"strconv"
)

// ErrNilStats is returned when validation is invoked on a nil stats snapshot.
var ErrNilStats = errors.New("qstats: nil column stats")

// InvariantError describes a violated statistics accounting invariant.
type InvariantError struct {
	Column string
	Reason string
	Detail string
}

func (e *InvariantError) Error() string {
	msg := "qstats: invariant violation for column " + strconv.Quote(e.Column) + ": " + e.Reason
	if e.Detail != "" {
		msg += " (" + e.Detail + ")"
	}
	return msg
}

func formatInt(v int64) string { return strconv.FormatInt(v, 10) }
