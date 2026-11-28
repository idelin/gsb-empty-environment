package mvcc

// Revision is a point-in-time identifier of the store. Main is bumped once
// per atomic write batch; Sub orders multiple writes inside one batch.
type Revision struct {
	Main int64
	Sub  int64
}

// GreaterThan reports whether a is strictly after b in (Main, Sub) order.
func (a Revision) GreaterThan(b Revision) bool {
	if a.Main != b.Main {
		return a.Main > b.Main
	}
	return a.Sub > b.Sub
}

// LessThan reports whether a is strictly before b in (Main, Sub) order.
func (a Revision) LessThan(b Revision) bool { return b.GreaterThan(a) }
