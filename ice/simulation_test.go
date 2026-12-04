package ice

import (
	"encoding/binary"
	"errors"
	"testing"
)

type recordedSink struct {
	packets []Packet
}

func (s *recordedSink) SendPacket(packet Packet) error {
	s.packets = append(s.packets, packet)
	return nil
}

type symmetricNAT struct {
	public   string
	nextPort int
	outbound map[string]Endpoint
	reverse  map[string]Endpoint
}

func newSymmetricNAT(public string, firstPort int) *symmetricNAT {
	return &symmetricNAT{
		public:   public,
		nextPort: firstPort,
		outbound: make(map[string]Endpoint),
		reverse:  make(map[string]Endpoint),
	}
}

// translateOut models an endpoint-dependent symmetric NAT mapping: the same
// internal endpoint gets a different external port for each remote endpoint.
func (n *symmetricNAT) translateOut(source, destination Endpoint) Endpoint {
	key := endpointKey(source) + "->" + endpointKey(destination)
	if mapped, ok := n.outbound[key]; ok {
		return mapped
	}
	mapped := Endpoint{Network: source.Network, Address: n.public, Port: n.nextPort}
	if mapped.Network == "" {
		mapped.Network = "udp"
	}
	n.nextPort++
	n.outbound[key] = mapped
	n.reverse[endpointKey(mapped)] = source
	return mapped
}

func (n *symmetricNAT) resolveIn(destination Endpoint) (Endpoint, bool) {
	internal, ok := n.reverse[endpointKey(destination)]
	return internal, ok
}

type simulationNode struct {
	name      string
	engine    *Engine
	nat       *symmetricNAT
	inbox     []Packet
	txCounter uint32
}

type simulationNetwork struct {
	t     *testing.T
	nodes map[string]*simulationNode
	order []string
}

func newSimulationNetwork(t *testing.T) *simulationNetwork {
	t.Helper()
	return &simulationNetwork{t: t, nodes: make(map[string]*simulationNode)}
}

func (n *simulationNetwork) addNode(name string, config EngineConfig) *simulationNode {
	n.t.Helper()
	node := &simulationNode{name: name}
	config.Sink = PacketSinkFunc(func(packet Packet) error {
		return n.route(name, packet)
	})
	config.TransactionID = func() [12]byte {
		node.txCounter++
		var transactionID [12]byte
		binary.BigEndian.PutUint32(transactionID[0:4], node.txCounter)
		binary.BigEndian.PutUint32(transactionID[8:12], uint32(len(name)))
		return transactionID
	}
	engine, err := NewEngine(config)
	if err != nil {
		n.t.Fatalf("create engine %s: %v", name, err)
	}
	node.engine = engine
	n.nodes[name] = node
	n.order = append(n.order, name)
	return node
}

func (n *simulationNetwork) addNATNode(name string, config EngineConfig, publicAddress string, firstPort int) *simulationNode {
	node := n.addNode(name, config)
	node.nat = newSymmetricNAT(publicAddress, firstPort)
	return node
}

func (n *simulationNetwork) route(from string, packet Packet) error {
	sender := n.nodes[from]
	source := packet.Source
	if sender.nat != nil {
		source = sender.nat.translateOut(packet.Source, packet.Destination)
	}
	targetName := n.targetForDestination(packet.Destination)
	if targetName == "" {
		return errors.New("no simulation target for destination " + packet.Destination.String())
	}
	target := n.nodes[targetName]
	destination := packet.Destination
	if target.nat != nil {
		if internal, ok := target.nat.resolveIn(packet.Destination); ok {
			destination = internal
		}
	}
	copiedData := append([]byte(nil), packet.Data...)
	target.inbox = append(target.inbox, Packet{
		Data:        copiedData,
		Source:      source,
		Destination: destination,
	})
	return nil
}

func (n *simulationNetwork) targetForDestination(destination Endpoint) string {
	for _, name := range n.order {
		node := n.nodes[name]
		for _, candidate := range node.engine.CheckList().LocalCandidates {
			if candidate.Endpoint().Equal(destination) {
				return name
			}
		}
		if node.nat != nil {
			if _, ok := node.nat.resolveIn(destination); ok {
				return name
			}
		}
	}
	return ""
}

func (n *simulationNetwork) drainInboxes() {
	n.t.Helper()
	for step := 0; step < 100; step++ {
		progressed := false
		for _, name := range n.order {
			node := n.nodes[name]
			for len(node.inbox) > 0 {
				packet := node.inbox[0]
				node.inbox = node.inbox[1:]
				if err := node.engine.Receive(packet); err != nil {
					n.t.Fatalf("node %s receive: %v", name, err)
				}
				progressed = true
			}
		}
		if !progressed {
			return
		}
	}
	n.t.Fatal("simulation inbox drain did not converge")
}

func (n *simulationNetwork) sendNext(name string) bool {
	n.t.Helper()
	err := n.nodes[name].engine.SendNextCheck()
	if errors.Is(err, ErrNoEligibleCheck) {
		return false
	}
	if err != nil {
		n.t.Fatalf("node %s send next check: %v", name, err)
	}
	return true
}

func pairIDForComponent(t *testing.T, checklist *CheckList, component int) string {
	t.Helper()
	for _, info := range checklist.PairInfos() {
		if info.ComponentID == component {
			return info.ID
		}
	}
	t.Fatalf("no pair for component %d", component)
	return ""
}

func TestSymmetricNATPeerReflexiveDiscoveryAndTriggeredQueue(t *testing.T) {
	t.Parallel()

	network := newSimulationNetwork(t)
	aliceLocal := []Candidate{
		NewCandidate("alice-host", "audio", 1, CandidateHost, "10.0.0.10", 1000, 65535),
		NewCandidate("alice-srflx", "audio", 1, CandidateServerReflexive, "203.0.113.10", 3000, 32512),
	}
	bobRemote := []Candidate{
		NewCandidate("bob-host", "audio", 1, CandidateHost, "10.0.1.20", 2000, 65535),
		NewCandidate("bob-srflx", "audio", 1, CandidateServerReflexive, "198.51.100.20", 4000, 32512),
	}
	bobLocal := []Candidate{
		NewCandidate("bob-host", "audio", 1, CandidateHost, "10.0.1.20", 2000, 65535),
		NewCandidate("bob-srflx", "audio", 1, CandidateServerReflexive, "198.51.100.20", 4000, 32512),
	}
	aliceRemote := []Candidate{
		NewCandidate("alice-host", "audio", 1, CandidateHost, "10.0.0.10", 1000, 65535),
		NewCandidate("alice-srflx", "audio", 1, CandidateServerReflexive, "203.0.113.10", 3000, 32512),
	}

	alice := network.addNATNode("alice", EngineConfig{
		StreamID: "audio", Role: RoleControlling, TieBreaker: 100,
		LocalCandidates: aliceLocal, RemoteCandidates: bobRemote,
	}, "203.0.113.10", 40000)
	bob := network.addNATNode("bob", EngineConfig{
		StreamID: "audio", Role: RoleControlled, TieBreaker: 200,
		LocalCandidates: bobLocal, RemoteCandidates: aliceRemote,
	}, "198.51.100.20", 50000)

	originalAlicePair := alice.engine.CheckList().PairInfos()[0].ID
	if !network.sendNext("alice") {
		t.Fatal("Alice had no eligible initial check")
	}
	if len(bob.inbox) != 1 {
		t.Fatalf("Bob inbox length = %d, want 1", len(bob.inbox))
	}
	inbound := bob.inbox[0]
	bob.inbox = bob.inbox[:0]
	request, err := ParseSTUNMessage(inbound.Data)
	if err != nil {
		t.Fatal(err)
	}
	if request.Type != StunBindingRequest {
		t.Fatalf("message type = %#x, want Binding Request", request.Type)
	}
	if role, tieBreaker, ok := request.RoleAttribute(); !ok || role != RoleControlling || tieBreaker != 100 {
		t.Fatalf("Alice role attribute = %q,%d,%v", role, tieBreaker, ok)
	}
	if request.HasUseCandidate() {
		t.Fatal("ordinary initial check must not carry USE-CANDIDATE")
	}

	if err := bob.engine.Receive(inbound); err != nil {
		t.Fatalf("Bob process inbound: %v", err)
	}

	var learnedAlicePRFLX *Candidate
	for i := range bob.engine.CheckList().RemoteCandidates {
		candidate := bob.engine.CheckList().RemoteCandidates[i]
		if candidate.Type == CandidatePeerReflexive {
			learnedAlicePRFLX = &candidate
		}
	}
	if learnedAlicePRFLX == nil {
		t.Fatal("Bob did not learn a peer-reflexive candidate")
	}
	if learnedAlicePRFLX.Address != "203.0.113.10" || learnedAlicePRFLX.Port != 40000 {
		t.Fatalf("learned prflx = %s:%d, want symmetric NAT mapping 203.0.113.10:40000",
			learnedAlicePRFLX.Address, learnedAlicePRFLX.Port)
	}
	if learnedAlicePRFLX.Port == 3000 {
		t.Fatal("symmetric NAT mapping incorrectly reused the server-reflexive port")
	}

	queueIDs := bob.engine.CheckList().TriggeredIDs()
	if len(queueIDs) != 1 {
		t.Fatalf("triggered queue = %v, want one pair", queueIDs)
	}
	triggeredPair, ok := bob.engine.CheckList().PairByID(queueIDs[0])
	if !ok || triggeredPair.Remote.Type != CandidatePeerReflexive {
		t.Fatalf("triggered pair = %+v ok=%v", triggeredPair, ok)
	}

	network.drainInboxes()
	originalPair, ok := alice.engine.CheckList().PairByID(originalAlicePair)
	if !ok {
		t.Fatal("original Alice pair disappeared")
	}
	if originalPair.State != PairSucceeded {
		t.Fatalf("original Alice pair state = %s, want Succeeded", originalPair.State)
	}

	if !network.sendNext("bob") {
		t.Fatal("Bob triggered queue did not produce a check")
	}
	if triggeredPair.State != PairInProgress {
		t.Fatalf("triggered pair state after send = %s, want In-Progress", triggeredPair.State)
	}
	network.drainInboxes()
	if triggeredPair.State != PairSucceeded {
		t.Fatalf("triggered prflx pair state = %s, want Succeeded", triggeredPair.State)
	}

	var aliceLearnedBobPRFLX bool
	for _, candidate := range alice.engine.CheckList().RemoteCandidates {
		if candidate.Type == CandidatePeerReflexive && candidate.Address == "198.51.100.20" {
			aliceLearnedBobPRFLX = true
		}
	}
	if !aliceLearnedBobPRFLX {
		t.Fatal("Alice did not learn Bob's symmetric-NAT peer-reflexive mapping")
	}

	var discoveryEvents int
	for _, event := range bob.engine.Events() {
		if event.Type == "peer_reflexive_discovered" && event.IsNewPeerReflexive {
			discoveryEvents++
		}
	}
	if discoveryEvents != 1 {
		t.Fatalf("Bob prflx discovery events = %d, want 1", discoveryEvents)
	}
}

func TestRoleConflictSwitch487AndPriorityRecompute(t *testing.T) {
	t.Parallel()

	aliceSink := &recordedSink{}
	alice, err := NewEngine(EngineConfig{
		StreamID: "role-conflict", Role: RoleControlling, TieBreaker: 100, Sink: aliceSink,
		LocalCandidates:  []Candidate{priorityCandidate("alice", 1, CandidateHost, "10.0.0.10", 1000, 1000)},
		RemoteCandidates: []Candidate{priorityCandidate("bob", 1, CandidateHost, "10.0.1.20", 2000, 2000)},
	})
	if err != nil {
		t.Fatal(err)
	}
	bobSink := &recordedSink{}
	bob, err := NewEngine(EngineConfig{
		StreamID: "role-conflict", Role: RoleControlling, TieBreaker: 200, Sink: bobSink,
		LocalCandidates:  []Candidate{priorityCandidate("bob", 1, CandidateHost, "10.0.1.20", 2000, 2000)},
		RemoteCandidates: []Candidate{priorityCandidate("alice", 1, CandidateHost, "10.0.0.10", 1000, 1000)},
	})
	if err != nil {
		t.Fatal(err)
	}

	aliceBefore := alice.CheckList().PairInfos()[0].Priority
	if err := alice.SendNextCheck(); err != nil {
		t.Fatal(err)
	}
	if len(aliceSink.packets) != 1 {
		t.Fatalf("Alice sent %d packets", len(aliceSink.packets))
	}
	requestPacket := aliceSink.packets[0]
	request, err := ParseSTUNMessage(requestPacket.Data)
	if err != nil {
		t.Fatal(err)
	}
	if role, tieBreaker, ok := request.RoleAttribute(); !ok || role != RoleControlling || tieBreaker != 100 {
		t.Fatalf("initial request role = %q,%d,%v", role, tieBreaker, ok)
	}

	reply, err := bob.HandlePacket(requestPacket)
	if err != nil {
		t.Fatal(err)
	}
	if reply.Type != StunBindingErrorResponse {
		t.Fatalf("Bob reply type = %#x, want error response", reply.Type)
	}
	code, reason, ok := reply.ErrorCode()
	if !ok || code != 487 || reason != "Role Conflict" {
		t.Fatalf("Bob error = %d %q %v", code, reason, ok)
	}
	if role, tieBreaker, ok := reply.RoleAttribute(); !ok || role != RoleControlling || tieBreaker != 200 {
		t.Fatalf("487 role attribute = %q,%d,%v", role, tieBreaker, ok)
	}
	if bob.Role() != RoleControlling {
		t.Fatalf("winning Bob role = %s, want Controlling", bob.Role())
	}
	bobExpectedPriority := PairPriority(RoleControlling,
		bob.CheckList().LocalCandidates[0], bob.CheckList().RemoteCandidates[0])
	if bob.CheckList().PairInfos()[0].Priority != bobExpectedPriority {
		t.Fatal("Bob did not recompute pair priority after 487")
	}

	replyData, err := reply.Encode()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := alice.HandlePacket(Packet{Data: replyData, Source: requestPacket.Destination, Destination: requestPacket.Source}); err != nil {
		t.Fatal(err)
	}
	if alice.Role() != RoleControlled {
		t.Fatalf("Alice role after 487 = %s, want Controlled", alice.Role())
	}
	aliceInfo := alice.CheckList().PairInfos()[0]
	aliceExpectedAfter := PairPriority(RoleControlled,
		alice.CheckList().LocalCandidates[0], alice.CheckList().RemoteCandidates[0])
	if aliceInfo.Priority != aliceExpectedAfter {
		t.Fatalf("Alice recomputed priority = %d, want %d", aliceInfo.Priority, aliceExpectedAfter)
	}
	if aliceInfo.Priority != aliceBefore+1 {
		t.Fatalf("role switch priority changed from %d to %d; want %d", aliceBefore, aliceInfo.Priority, aliceBefore+1)
	}
	alicePair, ok := alice.CheckList().PairByID(aliceInfo.ID)
	if !ok || alicePair.State != PairWaiting {
		t.Fatalf("post-conflict pair = %+v ok=%v, want Waiting", alicePair, ok)
	}

	aliceSink.packets = nil
	if err := alice.SendNextCheck(); err != nil {
		t.Fatal(err)
	}
	corrected, err := ParseSTUNMessage(aliceSink.packets[len(aliceSink.packets)-1].Data)
	if err != nil {
		t.Fatal(err)
	}
	if role, _, ok := corrected.RoleAttribute(); !ok || role != RoleControlled {
		t.Fatalf("corrected Alice role = %q,%v; want Controlled", role, ok)
	}
	correctedReply, err := bob.HandlePacket(aliceSink.packets[len(aliceSink.packets)-1])
	if err != nil {
		t.Fatal(err)
	}
	if correctedReply.Type != StunBindingSuccessResponse {
		t.Fatalf("corrected request reply type = %#x, want success", correctedReply.Type)
	}

	var switchedEvent bool
	for _, event := range alice.Events() {
		if event.Type == "role_switch" {
			switchedEvent = true
		}
	}
	if !switchedEvent {
		t.Fatal("Alice did not record a role-switch event")
	}
}

func TestBothControlledTieBreakerResolution(t *testing.T) {
	t.Parallel()

	low, err := NewEngine(EngineConfig{
		StreamID: "both-controlled", Role: RoleControlled, TieBreaker: 100,
		LocalCandidates:  []Candidate{priorityCandidate("low-local", 1, CandidateHost, "10.0.0.20", 2000, 2000)},
		RemoteCandidates: []Candidate{priorityCandidate("high-remote", 1, CandidateHost, "10.0.0.30", 3000, 3000)},
	})
	if err != nil {
		t.Fatal(err)
	}
	high, err := NewEngine(EngineConfig{
		StreamID: "both-controlled", Role: RoleControlled, TieBreaker: 200,
		LocalCandidates:  []Candidate{priorityCandidate("high-local", 1, CandidateHost, "10.0.0.30", 3000, 3000)},
		RemoteCandidates: []Candidate{priorityCandidate("low-remote", 1, CandidateHost, "10.0.0.20", 2000, 2000)},
	})
	if err != nil {
		t.Fatal(err)
	}

	highRequest := NewBindingRequest([12]byte{0x10})
	highRequest.AddRoleAttribute(RoleControlled, 200)
	highData, err := highRequest.Encode()
	if err != nil {
		t.Fatal(err)
	}
	lowReply, err := low.HandlePacket(Packet{
		Data: highData, Source: Endpoint{Network: "udp", Address: "10.0.0.30", Port: 3000},
		Destination: Endpoint{Network: "udp", Address: "10.0.0.20", Port: 2000},
	})
	if err != nil {
		t.Fatal(err)
	}
	if lowReply.Type != StunBindingErrorResponse {
		t.Fatalf("lower tie-breaker reply = %#x, want 487 error", lowReply.Type)
	}
	if code, _, _ := lowReply.ErrorCode(); code != 487 {
		t.Fatalf("code = %d, want 487", code)
	}
	if low.Role() != RoleControlled {
		t.Fatalf("lower tie-breaker role = %s, want Controlled", low.Role())
	}

	lowRequest := NewBindingRequest([12]byte{0x20})
	lowRequest.AddRoleAttribute(RoleControlled, 100)
	lowData, err := lowRequest.Encode()
	if err != nil {
		t.Fatal(err)
	}
	highReply, err := high.HandlePacket(Packet{
		Data: lowData, Source: Endpoint{Network: "udp", Address: "10.0.0.20", Port: 2000},
		Destination: Endpoint{Network: "udp", Address: "10.0.0.30", Port: 3000},
	})
	if err != nil {
		t.Fatal(err)
	}
	if highReply.Type != StunBindingSuccessResponse {
		t.Fatalf("higher tie-breaker reply = %#x, want success after switching", highReply.Type)
	}
	if high.Role() != RoleControlling {
		t.Fatalf("higher tie-breaker role = %s, want Controlling", high.Role())
	}
}

func TestMultiComponentRegularNominationConvergence(t *testing.T) {
	t.Parallel()

	network := newSimulationNetwork(t)
	aliceLocal := []Candidate{
		NewCandidate("shared-foundation", "audio", 1, CandidateHost, "10.0.0.10", 1001, 65535),
		NewCandidate("shared-foundation", "audio", 2, CandidateHost, "10.0.0.10", 1002, 65535),
	}
	bobRemote := []Candidate{
		NewCandidate("peer-shared", "audio", 1, CandidateHost, "10.0.1.20", 2001, 65535),
		NewCandidate("peer-shared", "audio", 2, CandidateHost, "10.0.1.20", 2002, 65535),
	}
	bobLocal := []Candidate{
		NewCandidate("peer-shared", "audio", 1, CandidateHost, "10.0.1.20", 2001, 65535),
		NewCandidate("peer-shared", "audio", 2, CandidateHost, "10.0.1.20", 2002, 65535),
	}
	aliceRemote := []Candidate{
		NewCandidate("shared-foundation", "audio", 1, CandidateHost, "10.0.0.10", 1001, 65535),
		NewCandidate("shared-foundation", "audio", 2, CandidateHost, "10.0.0.10", 1002, 65535),
	}

	alice := network.addNode("alice", EngineConfig{
		StreamID: "audio", Role: RoleControlling, TieBreaker: 100,
		LocalCandidates: aliceLocal, RemoteCandidates: bobRemote,
	})
	bob := network.addNode("bob", EngineConfig{
		StreamID: "audio", Role: RoleControlled, TieBreaker: 200,
		LocalCandidates: bobLocal, RemoteCandidates: aliceRemote,
	})
	aliceCL := alice.engine.CheckList()
	bobCL := bob.engine.CheckList()
	aliceP1 := pairIDForComponent(t, aliceCL, 1)
	aliceP2 := pairIDForComponent(t, aliceCL, 2)

	if !network.sendNext("alice") {
		t.Fatal("initial component-1 check missing")
	}
	network.drainInboxes()
	alicePair1, _ := aliceCL.PairByID(aliceP1)
	alicePair2, _ := aliceCL.PairByID(aliceP2)
	if alicePair1.State != PairSucceeded {
		t.Fatalf("component 1 state = %s, want Succeeded", alicePair1.State)
	}
	if alicePair2.State != PairWaiting {
		t.Fatalf("same-foundation component 2 state = %s, want Waiting after unfreeze", alicePair2.State)
	}

	if err := alice.engine.SendRegularNomination(aliceP1); err != nil {
		t.Fatal(err)
	}
	network.drainInboxes()
	if !alicePair1.NominationConfirmed || !alicePair1.Nominated {
		t.Fatal("Alice component 1 regular nomination not confirmed")
	}
	bobP1 := pairIDForComponent(t, bobCL, 1)
	bobPair1, _ := bobCL.PairByID(bobP1)
	if !bobPair1.NominationConfirmed {
		t.Fatal("Bob did not confirm component 1 USE-CANDIDATE")
	}
	if aliceCL.StateValue() != ChecklistRunning || bobCL.StateValue() != ChecklistRunning {
		t.Fatalf("after one component: Alice=%s Bob=%s, want Running", aliceCL.StateValue(), bobCL.StateValue())
	}

	if err := alice.engine.SendCheck(aliceP2); err != nil {
		t.Fatal(err)
	}
	network.drainInboxes()
	if alicePair2.State != PairSucceeded {
		t.Fatalf("component 2 check state = %s, want Succeeded", alicePair2.State)
	}

	if err := alice.engine.SendRegularNomination(aliceP2); err != nil {
		t.Fatal(err)
	}
	network.drainInboxes()
	if aliceCL.StateValue() != ChecklistCompleted {
		t.Fatalf("Alice checklist = %s, want Completed", aliceCL.StateValue())
	}
	if bobCL.StateValue() != ChecklistCompleted {
		t.Fatalf("Bob checklist = %s, want Completed", bobCL.StateValue())
	}
	for _, info := range aliceCL.PairInfos() {
		if !info.NominationConfirmed {
			t.Fatalf("Alice pair %s not nominated", info.ID)
		}
	}
	for _, info := range bobCL.PairInfos() {
		if !info.NominationConfirmed {
			t.Fatalf("Bob pair %s not nominated", info.ID)
		}
	}
}

func TestAggressiveNominationConvergence(t *testing.T) {
	t.Parallel()

	network := newSimulationNetwork(t)
	alice := network.addNode("alice", EngineConfig{
		StreamID: "aggressive", Role: RoleControlling, TieBreaker: 300,
		LocalCandidates:  []Candidate{NewCandidate("a", "aggressive", 1, CandidateHost, "10.0.0.10", 1000, 65535)},
		RemoteCandidates: []Candidate{NewCandidate("b", "aggressive", 1, CandidateHost, "10.0.1.20", 2000, 65535)},
	})
	bob := network.addNode("bob", EngineConfig{
		StreamID: "aggressive", Role: RoleControlled, TieBreaker: 400,
		LocalCandidates:  []Candidate{NewCandidate("b", "aggressive", 1, CandidateHost, "10.0.1.20", 2000, 65535)},
		RemoteCandidates: []Candidate{NewCandidate("a", "aggressive", 1, CandidateHost, "10.0.0.10", 1000, 65535)},
	})

	pairID, err := alice.engine.StartAggressiveNomination()
	if err != nil {
		t.Fatal(err)
	}
	network.drainInboxes()
	if alice.engine.CheckList().StateValue() != ChecklistCompleted {
		t.Fatalf("Alice state = %s, want Completed", alice.engine.CheckList().StateValue())
	}
	if bob.engine.CheckList().StateValue() != ChecklistCompleted {
		t.Fatalf("Bob state = %s, want Completed", bob.engine.CheckList().StateValue())
	}
	info := alice.engine.CheckList().PairInfos()[0]
	if info.ID != pairID || !info.Nominated || !info.NominationConfirmed {
		t.Fatalf("aggressive pair info = %+v, pairID=%s", info, pairID)
	}
}

func TestSymmetricNATMappingIsEndpointDependent(t *testing.T) {
	t.Parallel()

	nat := newSymmetricNAT("203.0.113.10", 40000)
	source := Endpoint{Network: "udp", Address: "10.0.0.10", Port: 1000}
	firstDestination := Endpoint{Network: "udp", Address: "10.0.1.20", Port: 2000}
	secondDestination := Endpoint{Network: "udp", Address: "198.51.100.20", Port: 4000}

	firstMapping := nat.translateOut(source, firstDestination)
	secondMapping := nat.translateOut(source, secondDestination)
	firstMappingAgain := nat.translateOut(source, firstDestination)

	if firstMapping.Port != 40000 || secondMapping.Port != 40001 {
		t.Fatalf("mappings = %d,%d; want 40000,40001", firstMapping.Port, secondMapping.Port)
	}
	if firstMappingAgain.Port != firstMapping.Port {
		t.Fatal("same flow did not reuse its symmetric NAT mapping")
	}
	if internal, ok := nat.resolveIn(firstMapping); !ok || !internal.Equal(source) {
		t.Fatalf("reverse mapping = %+v,%v; want %+v", internal, ok, source)
	}
}

func TestNominationRequiresControllingRole(t *testing.T) {
	t.Parallel()

	sink := &recordedSink{}
	engine, err := NewEngine(EngineConfig{
		StreamID: "role-gate", Role: RoleControlled, TieBreaker: 1, Sink: sink,
		LocalCandidates:  []Candidate{NewCandidate("a", "role-gate", 1, CandidateHost, "10.0.0.10", 1000, 65535)},
		RemoteCandidates: []Candidate{NewCandidate("b", "role-gate", 1, CandidateHost, "10.0.1.20", 2000, 65535)},
	})
	if err != nil {
		t.Fatal(err)
	}
	pairID := engine.CheckList().PairInfos()[0].ID
	if err := engine.SendAggressiveNomination(pairID); err == nil {
		t.Fatal("controlled engine sent USE-CANDIDATE nomination; want role error")
	}
	if len(sink.packets) != 0 {
		t.Fatalf("role-gated nomination emitted %d packets", len(sink.packets))
	}
}
