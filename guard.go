package bgpsec

// Guard is the control-plane entry point used by the border router daemon
// immediately before an external BGP-4 route is installed into the RIB.
// It bundles frame parsing, BGPsec hop verification, RPKI ROA validation and
// strict downgrade policy behind one Check call.
type Guard struct {
	opts Options
}

// NewGuard creates a Guard with the given verification options.
func NewGuard(opts Options) *Guard {
	return &Guard{opts: opts}
}

// Check inspects one raw BGP UPDATE frame. On success the returned Report has
// Accepted == true and every hop verified. On policy/crypto failure the
// returned error is a *RejectError whose Code identifies the blocked attack.
func (g *Guard) Check(rawUpdate []byte) (*Report, error) {
	return VerifyRaw(rawUpdate, g.opts)
}

// Accept reports whether the frame passes the joint verification pipeline.
func (g *Guard) Accept(rawUpdate []byte) bool {
	r, err := g.Check(rawUpdate)
	return err == nil && r != nil && r.Accepted
}
