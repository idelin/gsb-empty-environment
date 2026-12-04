package dnsupdate

// prescan implements RFC 2136 section 3.5: every RR in the Update section is
// validated before any state change happens. A failure here aborts the whole
// transaction and the zone is left untouched.
//
// maxTTL is the zone's maximum permitted TTL, taken from the SOA minimum
// field. Form 1 (add) RRs must satisfy 0 <= TTL <= maxTTL; all delete forms
// must carry TTL == 0.
func prescan(d *zoneData, zoneClass uint16, updates []RR) uint8 {
	soa, err := ParseSOA(d.soa().RData)
	if err != nil {
		return RcodeServFail
	}
	maxTTL := soa.Minimum

	for _, rr := range updates {
		name := canonicalName(rr.Name)
		if !d.inZone(name) {
			return RcodeNotZone
		}

		switch rr.Class {
		case zoneClass:
			// Add to an RRset: section 3.4.2.
			if rr.Type == TypeANY {
				return RcodeFormErr
			}
			// The SOA TTL is independent of the negative-cache minimum
			// (RFC 2308); only ordinary RRsets are bounded by it here.
			if rr.Type != TypeSOA && rr.TTL > maxTTL {
				return RcodeRefused
			}
			if len(rr.RData) == 0 {
				return RcodeFormErr
			}
			if !validateRData(rr.Type, rr.RData) {
				return RcodeFormErr
			}
			// The SOA may only be added at the zone apex.
			if rr.Type == TypeSOA && name != d.origin {
				return RcodeNotZone
			}
			// CNAME is forbidden at the apex (it would shadow SOA/NS).
			if rr.Type == TypeCNAME && name == d.origin {
				return RcodeFormErr
			}
		case ClassANY:
			// Deletion forms: TTL must be zero and no RDATA allowed.
			if rr.TTL != 0 || len(rr.RData) != 0 {
				return RcodeFormErr
			}
		case ClassNONE:
			// Delete a single RR: TTL must be zero, RDATA required.
			if rr.TTL != 0 {
				return RcodeFormErr
			}
			if rr.Type == TypeANY || len(rr.RData) == 0 {
				return RcodeFormErr
			}
			if !validateRData(rr.Type, rr.RData) {
				return RcodeFormErr
			}
		default:
			// Class must be the zone class, NONE or ANY.
			return RcodeFormErr
		}
	}
	return RcodeNoError
}
