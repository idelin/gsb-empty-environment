package aspa

import "testing"

func tableWith(t *testing.T, records ...Record) *Table {
	t.Helper()
	table := NewTable()
	for _, record := range records {
		if err := table.AddRecord(record); err != nil {
			t.Fatalf("AddRecord(%+v): %v", record, err)
		}
	}
	return table
}

func TestAuthorizationFunction(t *testing.T) {
	table := tableWith(t,
		Record{Customer: 65001, Providers: []ASN{65002, 65002}},
		Record{Customer: 65003},
	)

	if got := table.Authorized(65001, 65002); got != AuthProvider {
		t.Fatalf("authorized(65001,65002) = %s, want Provider+", got)
	}
	if got := table.Authorized(65001, 65004); got != AuthNotProvider {
		t.Fatalf("authorized(65001,65004) = %s, want Not Provider+", got)
	}
	if got := table.Authorized(65003, 65002); got != AuthNotProvider {
		t.Fatalf("authorized(empty record) = %s, want Not Provider+", got)
	}
	if got := table.Authorized(65009, 65002); got != AuthNoAttestation {
		t.Fatalf("authorized(missing) = %s, want No Attestation", got)
	}
	if !table.Has(65003) {
		t.Fatal("explicit empty record is not reported as present")
	}
	if providers, ok := table.Providers(65001); !ok || len(providers) != 1 || providers[0] != 65002 {
		t.Fatalf("Providers = %v, ok=%v", providers, ok)
	}
}

func TestTableValidationAndClone(t *testing.T) {
	table := NewTable()
	if err := table.Add(0, 65001); err == nil {
		t.Fatal("Add accepted zero customer")
	}
	if err := table.Add(65001, 0); err == nil {
		t.Fatal("Add accepted zero provider")
	}
	if err := table.Add(65001, 65001); err == nil {
		t.Fatal("Add accepted self-provider")
	}
	if err := table.Add(65001, 65002, 65003); err != nil {
		t.Fatal(err)
	}
	clone := table.Clone()
	if err := clone.Add(65001, 65004); err != nil {
		t.Fatal(err)
	}
	if got := table.Authorized(65001, 65004); got != AuthNotProvider {
		t.Fatal("clone mutation affected original table")
	}
	if !table.Remove(65001) || table.Remove(65001) {
		t.Fatal("Remove return value is wrong")
	}
	if table.Len() != 0 {
		t.Fatalf("Len = %d, want 0", table.Len())
	}
}

func TestCustomerAndPeerUpRamp(t *testing.T) {
	table := tableWith(t,
		Record{Customer: 65012, Providers: []ASN{65011}},
		Record{Customer: 65011, Providers: []ASN{65010}},
	)
	path := []ASN{65010, 65011, 65012}
	for _, relation := range []Relation{FromCustomer, FromPeer} {
		outcome := table.VerifyDetailed(path, relation)
		if outcome.Result != Valid {
			t.Fatalf("%s path = %s (%s), want Valid", relation, outcome.Result, outcome.Reason)
		}
		if outcome.MaxUpRamp != 3 || outcome.MinUpRamp != 3 {
			t.Fatalf("%s ramps = %d/%d, want 3/3", relation, outcome.MaxUpRamp, outcome.MinUpRamp)
		}
	}

	prepended := []ASN{65010, 65010, 65010, 65011, 65012, 65012}
	if got := table.VerifyPath(prepended, FromCustomer); got != Valid {
		t.Fatalf("AS-Prepending collapse = %s, want Valid", got)
	}
}

func TestCustomerAndPeerLeakAndUnknown(t *testing.T) {
	leakTable := tableWith(t,
		Record{Customer: 65030, Providers: []ASN{65020}},
		Record{Customer: 65020},
	)
	path := []ASN{65010, 65020, 65030}
	for _, relation := range []Relation{FromCustomer, FromPeer} {
		outcome := leakTable.VerifyDetailed(path, relation)
		if outcome.Result != Invalid {
			t.Fatalf("%s leak path = %s (%s), want Invalid", relation, outcome.Result, outcome.Reason)
		}
	}

	unknownTable := tableWith(t,
		Record{Customer: 65030, Providers: []ASN{65020}},
	)
	for _, relation := range []Relation{FromCustomer, FromPeer} {
		outcome := unknownTable.VerifyDetailed(path, relation)
		if outcome.Result != Unknown {
			t.Fatalf("%s missing-ASPA path = %s (%s), want Unknown", relation, outcome.Result, outcome.Reason)
		}
	}
}

func TestProviderValleyFreePath(t *testing.T) {
	// A customer of B, B customer of C, D customer of C.  From provider A
	// this is a legitimate up-ramp to C followed by a down-ramp to D.
	table := tableWith(t,
		Record{Customer: 65030, Providers: []ASN{65031}},
		Record{Customer: 65031, Providers: []ASN{65032}},
		Record{Customer: 65033, Providers: []ASN{65032}},
		Record{Customer: 65032},
	)
	path := []ASN{65030, 65031, 65032, 65033}
	outcome := table.VerifyDetailed(path, FromProvider)
	if outcome.Result != Valid {
		t.Fatalf("valley-free path = %s (%s), want Valid", outcome.Result, outcome.Reason)
	}
	if outcome.MaxUpRamp != 2 || outcome.MinUpRamp != 2 ||
		outcome.MaxDownRamp != 3 || outcome.MinDownRamp != 3 {
		t.Fatalf("ramps = up %d/%d down %d/%d, want 2/2 and 3/3",
			outcome.MaxUpRamp, outcome.MinUpRamp, outcome.MaxDownRamp, outcome.MinDownRamp)
	}
}

func TestProviderValleyLeak(t *testing.T) {
	table := tableWith(t,
		Record{Customer: 65040, Providers: []ASN{65041}},
		Record{Customer: 65044, Providers: []ASN{65043}},
		Record{Customer: 65041},
		Record{Customer: 65043},
		Record{Customer: 65042},
	)
	path := []ASN{65040, 65041, 65042, 65043, 65044}
	outcome := table.VerifyDetailed(path, FromProvider)
	if outcome.Result != Invalid {
		t.Fatalf("leak path = %s (%s), want Invalid", outcome.Result, outcome.Reason)
	}
	if outcome.MaxUpRamp+outcome.MaxDownRamp >= len(path) {
		t.Fatalf("unexpected ramp coverage: up=%d down=%d", outcome.MaxUpRamp, outcome.MaxDownRamp)
	}
}

func TestProviderMissingASPAIsUnknown(t *testing.T) {
	table := tableWith(t,
		Record{Customer: 65040, Providers: []ASN{65041}},
		Record{Customer: 65044, Providers: []ASN{65043}},
	)
	path := []ASN{65040, 65041, 65042, 65043, 65044}
	outcome := table.VerifyDetailed(path, FromProvider)
	if outcome.Result != Unknown {
		t.Fatalf("missing-ASPA downstream path = %s (%s), want Unknown", outcome.Result, outcome.Reason)
	}
}

func TestProviderSingleLateralHop(t *testing.T) {
	table := tableWith(t,
		Record{Customer: 65050, Providers: []ASN{65051}},
		Record{Customer: 65051},
		Record{Customer: 65053, Providers: []ASN{65052}},
		Record{Customer: 65052},
	)
	path := []ASN{65050, 65051, 65052, 65053}
	if got := table.VerifyPath(path, FromProvider); got != Valid {
		t.Fatalf("single lateral hop = %s, want Valid", got)
	}

	missingMiddle := tableWith(t,
		Record{Customer: 65050, Providers: []ASN{65051}},
		Record{Customer: 65053, Providers: []ASN{65052}},
		Record{Customer: 65052},
	)
	if got := missingMiddle.VerifyPath(path, FromProvider); got != Unknown {
		t.Fatalf("lateral hop with missing ASPA = %s, want Unknown", got)
	}
}

func TestSegmentsAndMalformedPaths(t *testing.T) {
	table := tableWith(t,
		Record{Customer: 65012, Providers: []ASN{65011}},
		Record{Customer: 65011, Providers: []ASN{65010}},
	)
	if got := table.VerifySegments([]Segment{
		{Type: ASSequence, ASNs: []ASN{65010, 65011}},
		{Type: ASSet, ASNs: []ASN{65012, 65013}},
	}, FromCustomer); got != Invalid {
		t.Fatalf("AS_SET path = %s, want Invalid", got)
	}
	if got := table.VerifyPath([]ASN{65010, 65011, 65010}, FromCustomer); got != Invalid {
		t.Fatalf("AS loop = %s, want Invalid", got)
	}
	if got := table.VerifyPath([]ASN{0, 65010}, FromCustomer); got != Invalid {
		t.Fatalf("AS0 path = %s, want Invalid", got)
	}
	if got := table.VerifyPath(nil, FromCustomer); got != Invalid {
		t.Fatalf("empty path = %s, want Invalid", got)
	}
	if got := table.VerifyPath([]ASN{65010}, FromProvider); got != Valid {
		t.Fatalf("single-AS path = %s, want Valid", got)
	}
}
