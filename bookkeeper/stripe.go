package bookkeeper

// writeSet returns the write-quorum bookies entry eid is striped onto:
// the consecutive (wrapping) run of the ensemble starting at index
// eid % len(ensemble). Writers, readers and recovery must all use this
// exact mapping so entries can be located across fragment boundaries.
func writeSet(ensemble []BookieID, writeQuorum int, eid int64) []BookieID {
	n := len(ensemble)
	start := int(eid % int64(n))
	out := make([]BookieID, writeQuorum)
	for i := 0; i < writeQuorum; i++ {
		out[i] = ensemble[(start+i)%n]
	}
	return out
}

func containsBookie(ensemble []BookieID, id BookieID) bool {
	for _, b := range ensemble {
		if b == id {
			return true
		}
	}
	return false
}
