package dnsupdate

import "bytes"

// checkPrerequisites evaluates RFC 2136 section 3.2 against the working
// snapshot. It returns an RCODE constant (RcodeNoError on success).
//
// The five valid prerequisite forms are:
//
//  1. CLASS=ANY, TYPE!=ANY, RDLENGTH=0  -> RRset exists (value independent)
//  2. CLASS=zone class, RDLENGTH>0      -> RRset exists with exact RDATA set
//  3. CLASS=NONE, TYPE!=ANY, RDLENGTH=0 -> RRset does not exist
//  4. CLASS=ANY, TYPE=ANY, RDLENGTH=0   -> name is in use
//  5. CLASS=NONE, TYPE=ANY, RDLENGTH=0  -> name is not in use
func checkPrerequisites(d *zoneData, zoneClass uint16, pre []RR) uint8 {
	// valueDependent groups value-dependent prerequisites (form 2) by
	// owner/type so the full RRset can be compared as a set.
	type key struct {
		name string
		typ  uint16
	}
	valueDependent := map[key][]RR{}

	for _, rr := range pre {
		name := canonicalName(rr.Name)
		if !d.inZone(name) {
			return RcodeNotZone
		}
		switch {
		// Form 1: RRset exists (value independent).
		case rr.Class == ClassANY && rr.Type != TypeANY && len(rr.RData) == 0:
			if len(d.lookupRRset(name, rr.Type)) == 0 {
				return RcodeNXRrset
			}
		// Form 2: RRset exists with these exact records.
		case rr.Class == zoneClass && len(rr.RData) > 0:
			k := key{name, rr.Type}
			valueDependent[k] = append(valueDependent[k], rr)
		// Form 3: RRset does not exist.
		case rr.Class == ClassNONE && rr.Type != TypeANY && len(rr.RData) == 0:
			if len(d.lookupRRset(name, rr.Type)) > 0 {
				return RcodeYXRrset
			}
		// Form 4: name is in use.
		case rr.Class == ClassANY && rr.Type == TypeANY && len(rr.RData) == 0:
			if !d.nameExists(name) {
				return RcodeNXDomain
			}
		// Form 5: name is not in use.
		case rr.Class == ClassNONE && rr.Type == TypeANY && len(rr.RData) == 0:
			if d.nameExists(name) {
				return RcodeYXDomain
			}
		default:
			// Any other combination (e.g. NONE/ANY with RDATA, unknown
			// class, zero-length zone-class prerequisite) is malformed.
			return RcodeFormErr
		}
	}

	for k, wanted := range valueDependent {
		existing := d.lookupRRset(k.name, k.typ)
		if len(existing) != len(wanted) {
			return RcodeNXRrset
		}
		// Exact-set match: every wanted RDATA must exist once, and the
		// cardinalities already guarantee "no extra, no missing".
		matched := make([]bool, len(existing))
		for _, w := range wanted {
			found := false
			for i, e := range existing {
				if matched[i] {
					continue
				}
				if bytes.Equal(e.RData, w.RData) {
					matched[i] = true
					found = true
					break
				}
			}
			if !found {
				return RcodeNXRrset
			}
		}
	}
	return RcodeNoError
}
