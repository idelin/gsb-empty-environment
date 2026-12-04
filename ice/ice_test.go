package ice

import (
	"encoding/binary"
	"errors"
	"testing"
)

func TestCandidatePriorityFormula(t *testing.T) {
	t.Parallel()

	cases := []struct {
		name            string
		typePreference  uint32
		localPreference uint32
		componentID     int
		want            uint32
	}{
		{name: "host component 1", typePreference: TypePreferenceHost, localPreference: 0, componentID: 1, want: uint32(126)<<24 + 255},
		{name: "host component 2", typePreference: TypePreferenceHost, localPreference: 0, componentID: 2, want: uint32(126)<<24 + 254},
		{name: "srflx full local preference", typePreference: TypePreferenceServerReflexive, localPreference: 65535, componentID: 1, want: uint32(110)<<24 + uint32(65535)<<8 + 255},
		{name: "prflx", typePreference: TypePreferencePeerReflexive, localPreference: 32512, componentID: 1, want: uint32(100)<<24 + uint32(32512)<<8 + 255},
		{name: "relay", typePreference: TypePreferenceRelayed, localPreference: 0, componentID: 1, want: 255},
	}

	for _, tc := range cases {
		tc := tc
		t.Run(tc.name, func(t *testing.T) {
			t.Parallel()
			if got := CandidatePriority(tc.typePreference, tc.localPreference, tc.componentID); got != tc.want {
				t.Fatalf("CandidatePriority() = %d, want %d", got, tc.want)
			}
		})
	}
}

func TestDeduplicateRedundantSameKindAddresses(t *testing.T) {
	t.Parallel()

	first := NewCandidate("foundation-a", "audio", 1, CandidateHost, "10.0.0.1", 1000, 100)
	exactDuplicate := first
	sameTupleDifferentFoundation := first
	sameTupleDifferentFoundation.Foundation = "foundation-changed"
	sameTupleDifferentFoundation.ID = "different-id"
	differentComponent := NewCandidate("foundation-a", "audio", 2, CandidateHost, "10.0.0.1", 1000, 100)
	differentType := NewCandidate("foundation-b", "audio", 1, CandidateServerReflexive, "10.0.0.1", 1000, 100)

	got := DeduplicateCandidates([]Candidate{
		first, exactDuplicate, sameTupleDifferentFoundation, differentComponent, differentType,
	})
	if len(got) != 3 {
		t.Fatalf("DeduplicateCandidates() returned %d candidates, want 3: %+v", len(got), got)
	}
	if got[0].Foundation != "foundation-a" {
		t.Fatalf("first occurrence was not preserved: %+v", got[0])
	}
	if got[1].ComponentID != 2 || got[2].Type != CandidateServerReflexive {
		t.Fatalf("unexpected deduplication order/types: %+v %+v", got[1], got[2])
	}
}

func priorityCandidate(foundation string, component int, candidateType CandidateType, address string, port int, priority uint32) Candidate {
	return Candidate{
		Foundation:  foundation,
		StreamID:    "",
		ComponentID: component,
		Type:        candidateType,
		Network:     "udp",
		Address:     address,
		Port:        port,
		Priority:    priority,
	}
}

func TestPairPriorityFormulaAndRoleOrientation(t *testing.T) {
	t.Parallel()

	localLow := priorityCandidate("local", 1, CandidateHost, "10.0.0.1", 1000, 1000)
	remoteHigh := priorityCandidate("remote", 1, CandidateHost, "10.0.1.1", 2000, 2000)

	controllingWant := uint64(1)<<32*1000 + 2*2000
	if got := PairPriority(RoleControlling, localLow, remoteHigh); got != controllingWant {
		t.Fatalf("controlling PairPriority = %d, want %d", got, controllingWant)
	}

	controlledWant := controllingWant + 1
	if got := PairPriority(RoleControlled, localLow, remoteHigh); got != controlledWant {
		t.Fatalf("controlled PairPriority = %d, want %d", got, controlledWant)
	}

	cl, err := NewCheckList(CheckListConfig{StreamID: "priority", Role: RoleControlling},
		[]Candidate{localLow}, []Candidate{remoteHigh})
	if err != nil {
		t.Fatal(err)
	}
	infos := cl.PairInfos()
	if len(infos) != 1 || infos[0].Priority != controllingWant {
		t.Fatalf("check list pair = %+v, want priority %d", infos, controllingWant)
	}

	clControlled, err := NewCheckList(CheckListConfig{StreamID: "priority", Role: RoleControlled},
		[]Candidate{localLow}, []Candidate{remoteHigh})
	if err != nil {
		t.Fatal(err)
	}
	if got := clControlled.PairInfos()[0].Priority; got != controlledWant {
		t.Fatalf("controlled checklist priority = %d, want %d", got, controlledWant)
	}
}

func TestCheckListSortedDescending(t *testing.T) {
	t.Parallel()

	local := []Candidate{
		priorityCandidate("l1", 1, CandidateHost, "10.0.0.1", 1001, 3000),
		priorityCandidate("l2", 1, CandidateHost, "10.0.0.2", 1002, 1000),
		priorityCandidate("l3", 1, CandidateHost, "10.0.0.3", 1003, 2000),
	}
	remote := []Candidate{
		priorityCandidate("r1", 1, CandidateHost, "10.0.1.1", 2001, 2500),
	}
	cl, err := NewCheckList(CheckListConfig{StreamID: "sort", Role: RoleControlling}, local, remote)
	if err != nil {
		t.Fatal(err)
	}
	infos := cl.PairInfos()
	for i := 1; i < len(infos); i++ {
		if infos[i-1].Priority < infos[i].Priority {
			t.Fatalf("pairs are not descending at %d: %d < %d", i, infos[i-1].Priority, infos[i].Priority)
		}
	}
}

func TestInitialFreezeAndSuccessPropagation(t *testing.T) {
	t.Parallel()

	local := []Candidate{
		NewCandidate("foundation-a", "audio", 1, CandidateHost, "10.0.0.1", 1001, 65535),
		NewCandidate("foundation-a", "audio", 2, CandidateHost, "10.0.0.1", 1002, 65535),
		NewCandidate("foundation-b", "audio", 1, CandidateHost, "10.0.0.2", 1003, 65535),
	}
	remote := []Candidate{
		NewCandidate("peer-a", "audio", 1, CandidateHost, "10.0.1.1", 2001, 65535),
		NewCandidate("peer-a", "audio", 2, CandidateHost, "10.0.1.1", 2002, 65535),
		NewCandidate("peer-b", "audio", 1, CandidateHost, "10.0.1.2", 2003, 65535),
	}
	cl, err := NewCheckList(CheckListConfig{StreamID: "audio", Role: RoleControlling}, local, remote)
	if err != nil {
		t.Fatal(err)
	}

	counts := cl.Counts()
	if counts[PairWaiting] != 4 || counts[PairFrozen] != 1 {
		t.Fatalf("initial counts = %+v, want Waiting=4 Frozen=1", counts)
	}

	var componentOneA, componentTwoA, componentOneB *PairInfo
	infos := cl.PairInfos()
	for i := range infos {
		info := infos[i]
		if info.LocalEndpoint.Port == 1001 && info.RemoteEndpoint.Port == 2001 {
			componentOneA = &infos[i]
		}
		if info.LocalEndpoint.Port == 1002 && info.RemoteEndpoint.Port == 2002 {
			componentTwoA = &infos[i]
		}
		if info.LocalEndpoint.Port == 1003 && info.RemoteEndpoint.Port == 2003 {
			componentOneB = &infos[i]
		}
	}
	if componentOneA == nil || componentTwoA == nil || componentOneB == nil {
		t.Fatalf("missing expected pairs: %+v", infos)
	}
	if componentOneA.State != PairWaiting || componentTwoA.State != PairFrozen || componentOneB.State != PairWaiting {
		t.Fatalf("unexpected initial states: A1=%s A2=%s B1=%s", componentOneA.State, componentTwoA.State, componentOneB.State)
	}

	pairA2, ok := cl.PairByID(componentTwoA.ID)
	if !ok {
		t.Fatal("missing A2 pair")
	}
	_, unfrozen, err := cl.MarkSucceeded(componentOneA.ID)
	if err != nil {
		t.Fatal(err)
	}
	if pairA2.State != PairWaiting {
		t.Fatalf("same-foundation component pair state = %s, want Waiting", pairA2.State)
	}
	if len(unfrozen) != 1 || unfrozen[0].ID != componentTwoA.ID {
		t.Fatalf("unfrozen = %+v, want only %s", unfrozen, componentTwoA.ID)
	}
	if cl.StateValue() != ChecklistRunning {
		t.Fatalf("checklist state = %s, want Running", cl.StateValue())
	}
}

func TestTriggeredQueueHasPriorityOverOrdinaryOrder(t *testing.T) {
	t.Parallel()

	local := []Candidate{
		priorityCandidate("l1", 1, CandidateHost, "10.0.0.1", 1001, 3000),
		priorityCandidate("l2", 1, CandidateHost, "10.0.0.2", 1002, 2000),
	}
	remote := []Candidate{
		priorityCandidate("r1", 1, CandidateHost, "10.0.1.1", 2001, 3000),
		priorityCandidate("r2", 1, CandidateHost, "10.0.1.2", 2002, 2000),
	}
	cl, err := NewCheckList(CheckListConfig{StreamID: "queue", Role: RoleControlling}, local, remote)
	if err != nil {
		t.Fatal(err)
	}
	infos := cl.PairInfos()
	highPriorityID := infos[0].ID
	lowPriorityID := infos[len(infos)-1].ID

	if err := cl.EnqueueTriggered(lowPriorityID); err != nil {
		t.Fatal(err)
	}
	nextID, ok := cl.NextEligiblePairID()
	if !ok || nextID != lowPriorityID {
		t.Fatalf("NextEligiblePairID() = %q,%v; want triggered %q", nextID, ok, lowPriorityID)
	}
	if _, err := cl.BeginCheck(lowPriorityID); err != nil {
		t.Fatal(err)
	}
	nextID, ok = cl.NextEligiblePairID()
	if !ok || nextID != highPriorityID {
		t.Fatalf("ordinary scheduling after trigger = %q,%v; want %q", nextID, ok, highPriorityID)
	}
}

func TestCheckListFailedWhenNoActiveOrSucceededPair(t *testing.T) {
	t.Parallel()

	local := []Candidate{priorityCandidate("l", 1, CandidateHost, "10.0.0.1", 1000, 100)}
	remote := []Candidate{priorityCandidate("r", 1, CandidateHost, "10.0.1.1", 2000, 200)}
	cl, err := NewCheckList(CheckListConfig{StreamID: "failed", Role: RoleControlling}, local, remote)
	if err != nil {
		t.Fatal(err)
	}
	pairID := cl.PairInfos()[0].ID
	if _, err := cl.BeginCheck(pairID); err != nil {
		t.Fatal(err)
	}
	if _, err := cl.MarkFailed(pairID); err != nil {
		t.Fatal(err)
	}
	if cl.StateValue() != ChecklistFailed {
		t.Fatalf("state = %s, want Failed", cl.StateValue())
	}

	empty, err := NewCheckList(CheckListConfig{StreamID: "empty"}, nil, nil)
	if err != nil {
		t.Fatal(err)
	}
	if empty.StateValue() != ChecklistFailed {
		t.Fatalf("empty checklist state = %s, want Failed", empty.StateValue())
	}
}

func TestSTUNMessageRoundTripAndICEAttributes(t *testing.T) {
	t.Parallel()

	tx := [12]byte{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c}
	request := NewBindingRequest(tx)
	request.AddUint32(attrPriority, 2130706431)
	request.AddRoleAttribute(RoleControlling, 0x1122334455667788)
	request.AddUseCandidate()
	data, err := request.Encode()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseSTUNMessage(data)
	if err != nil {
		t.Fatal(err)
	}
	if parsed.Type != StunBindingRequest || parsed.TransactionID != tx {
		t.Fatalf("bad parsed header: type=%#x tx=%x", parsed.Type, parsed.TransactionID)
	}
	if priority, ok := parsed.Uint32Attribute(attrPriority); !ok || priority != 2130706431 {
		t.Fatalf("priority = %d,%v", priority, ok)
	}
	role, tieBreaker, ok := parsed.RoleAttribute()
	if !ok || role != RoleControlling || tieBreaker != 0x1122334455667788 {
		t.Fatalf("role attribute = %q,%d,%v", role, tieBreaker, ok)
	}
	if !parsed.HasUseCandidate() {
		t.Fatal("USE-CANDIDATE was not parsed")
	}

	errorReply := NewBindingErrorResponse(tx, 487, "Role Conflict")
	errorReply.AddRoleAttribute(RoleControlling, 0x99)
	errorData, err := errorReply.Encode()
	if err != nil {
		t.Fatal(err)
	}
	parsedError, err := ParseSTUNMessage(errorData)
	if err != nil {
		t.Fatal(err)
	}
	code, reason, ok := parsedError.ErrorCode()
	if !ok || code != 487 || reason != "Role Conflict" {
		t.Fatalf("error code = %d %q %v", code, reason, ok)
	}
	if role, tieBreaker, ok := parsedError.RoleAttribute(); !ok || role != RoleControlling || tieBreaker != 0x99 {
		t.Fatalf("error role = %q %d %v", role, tieBreaker, ok)
	}

	success, err := NewBindingSuccessResponse(tx, Endpoint{Network: "udp", Address: "203.0.113.10", Port: 40000})
	if err != nil {
		t.Fatal(err)
	}
	successData, err := success.Encode()
	if err != nil {
		t.Fatal(err)
	}
	parsedSuccess, err := ParseSTUNMessage(successData)
	if err != nil {
		t.Fatal(err)
	}
	mapped, ok := parsedSuccess.XORMappedAddress()
	if !ok || mapped.Address != "203.0.113.10" || mapped.Port != 40000 {
		t.Fatalf("XOR mapped = %+v,%v", mapped, ok)
	}
}

func TestParseSTUNRejectsBadCookie(t *testing.T) {
	t.Parallel()

	request := NewBindingRequest([12]byte{1})
	data, err := request.Encode()
	if err != nil {
		t.Fatal(err)
	}
	binary.BigEndian.PutUint32(data[4:8], 0xdeadbeef)
	if _, err := ParseSTUNMessage(data); !errors.Is(err, ErrInvalidSTUN) {
		t.Fatalf("ParseSTUNMessage() error = %v, want ErrInvalidSTUN", err)
	}
}
