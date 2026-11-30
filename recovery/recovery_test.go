package recovery

import (
	"encoding/json"
	"errors"
	"strings"
	"testing"
)

func TestEnumeration(t *testing.T) {
	catalog := ScenarioCatalog()
	if len(catalog) != 5 {
		t.Fatalf("expected 5 small models, got %d", len(catalog))
	}

	for _, entry := range catalog {
		t.Run(string(entry.Name), func(t *testing.T) {
			res := Solve(entry.Model)
			if res.Feasible != entry.Expect {
				t.Fatalf("feasible=%v want %v", res.Feasible, entry.Expect)
			}
			if res.Feasible {
				if res.Worst != entry.ExpectWorst {
					t.Fatalf("worst=%d want %d", res.Worst, entry.ExpectWorst)
				}
				cert, err := BuildCertificate(entry.Model, res)
				if err != nil {
					t.Fatalf("build cert: %v", err)
				}
				if err := entry.Model.Verify(cert); err != nil {
					t.Fatalf("verify: %v", err)
				}
				if cert.WorstFrames != entry.ExpectWorst {
					t.Fatalf("cert worst=%d want %d", cert.WorstFrames, entry.ExpectWorst)
				}
			} else {
				if res.Witness == nil {
					t.Fatal("infeasible result must carry a witness")
				}
				cert, err := BuildCertificate(entry.Model, res)
				if err != nil {
					t.Fatalf("build infeasible cert: %v", err)
				}
				if err := entry.Model.Verify(cert); err != nil {
					t.Fatalf("witness verify: %v", err)
				}
			}
		})
	}
}

func TestNonceReuseRejected(t *testing.T) {
	entry, _ := ModelByName(ScenarioOldCiphertext)
	withOld := entry.Model.Initial[0]
	goal := withOld.Required["n-old"]

	fresh := Action{
		Kind:   ActTransmit,
		Line:   "L1",
		Slot:   goal.Binding.Slot,
		Epoch:  goal.Binding.Epoch,
		Plan:   goal.Binding.Plan,
		Tx:     goal.Binding.Tx,
		Nonce:  "n-old",
		Secret: "different-content",
	}
	if _, err := entry.Model.Apply(withOld, fresh); !errors.Is(err, ErrNonceReuse) {
		t.Fatalf("fresh seal under used nonce: got %v want ErrNonceReuse", err)
	}

	resend := Action{
		Kind:  ActResend,
		Line:  "L1",
		Slot:  goal.Binding.Slot,
		Epoch: goal.Binding.Epoch,
		Plan:  goal.Binding.Plan,
		Tx:    goal.Binding.Tx,
		Nonce: "n-old",
	}
	trs, err := entry.Model.Apply(withOld, resend)
	if err != nil {
		t.Fatalf("retransmit sealed frame: %v", err)
	}
	for _, tr := range trs {
		if tr.World.Store["n-old"].Secret != "old-payload" {
			t.Fatal("retransmit must keep the identical sealed content")
		}
	}
}

func TestResendWithoutFrameRejected(t *testing.T) {
	entry, _ := ModelByName(ScenarioOldCiphertext)
	empty := entry.Model.Initial[1]
	resend := Action{
		Kind:  ActResend,
		Line:  "L1",
		Slot:  1,
		Epoch: 4,
		Plan:  "plan-C",
		Tx:    "tx-3",
		Nonce: "n-old",
	}
	if _, err := entry.Model.Apply(empty, resend); !errors.Is(err, ErrNoSealedFrame) {
		t.Fatalf("resend without frame: got %v want ErrNoSealedFrame", err)
	}
}

func TestPublicObservationsHideSecret(t *testing.T) {
	entry, _ := ModelByName(ScenarioSecretEndsEarly)
	root := NewBelief(entry.Model.Initial)
	for _, outcome := range entry.Model.LegalActions(root) {
		for _, branch := range outcome.Branches {
			data, err := json.Marshal(branch.Obs)
			if err != nil {
				t.Fatal(err)
			}
			if strings.Contains(string(data), "secret-payload") {
				t.Fatalf("observation leaks secret payload: %s", data)
			}
		}
	}

	res := Solve(entry.Model)
	cert, err := BuildCertificate(entry.Model, res)
	if err != nil {
		t.Fatal(err)
	}
	data, err := cert.MarshalJSON()
	if err != nil {
		t.Fatal(err)
	}
	if strings.Contains(string(data), "secret-payload") {
		t.Fatalf("certificate leaks secret payload: %s", data)
	}
}

func TestCertificateRoundTrip(t *testing.T) {
	for _, entry := range ScenarioCatalog() {
		res := Solve(entry.Model)
		cert, err := BuildCertificate(entry.Model, res)
		if err != nil {
			t.Fatal(err)
		}
		data, err := cert.MarshalJSON()
		if err != nil {
			t.Fatal(err)
		}
		parsed, err := UnmarshalCertificate(data)
		if err != nil {
			t.Fatalf("%s: unmarshal: %v", entry.Name, err)
		}
		if err := entry.Model.Verify(parsed); err != nil {
			t.Fatalf("%s: verify after round trip: %v", entry.Name, err)
		}
	}
}

func TestTamperedCertificateRejected(t *testing.T) {
	entry, _ := ModelByName(ScenarioLostAck)
	res := Solve(entry.Model)
	cert, err := BuildCertificate(entry.Model, res)
	if err != nil {
		t.Fatal(err)
	}

	t.Run("wrong model digest", func(t *testing.T) {
		c := cloneCert(t, cert)
		c.ModelDigest = "deadbeef"
		if err := entry.Model.Verify(c); !errors.Is(err, ErrCertModelMismatch) {
			t.Fatalf("got %v want ErrCertModelMismatch", err)
		}
	})

	t.Run("tampered node action", func(t *testing.T) {
		c := cloneCert(t, cert)
		node := c.Nodes[c.RootDigest]
		node.Action.Kind = ActTransmit
		if err := entry.Model.Verify(c); err == nil {
			t.Fatal("tampered action was accepted")
		}
	})

	t.Run("tampered nonce claim", func(t *testing.T) {
		c := cloneCert(t, cert)
		c.NonceClaims["n-lost"] = "forged-binding"
		if err := entry.Model.Verify(c); !errors.Is(err, ErrCertNonce) {
			t.Fatalf("got %v want ErrCertNonce", err)
		}
	})

	t.Run("dropped node", func(t *testing.T) {
		c := cloneCert(t, cert)
		delete(c.Nodes, c.RootDigest)
		if err := entry.Model.Verify(c); !errors.Is(err, ErrCertMissingNode) {
			t.Fatalf("got %v want ErrCertMissingNode", err)
		}
	})
}

func TestSameSlotSwitchBranches(t *testing.T) {
	entry, _ := ModelByName(ScenarioSameSlotSwitch)
	res := Solve(entry.Model)
	if !res.Feasible {
		t.Fatalf("expected feasible: %+v", res.Witness)
	}
	cert, err := BuildCertificate(entry.Model, res)
	if err != nil {
		t.Fatal(err)
	}
	rootNode := cert.Nodes[cert.RootDigest]
	if rootNode.Action.Kind != ActReconnect {
		t.Fatalf("root move = %s want reconnect", rootNode.Action.Kind)
	}
	if len(rootNode.Edges) != 2 {
		t.Fatalf("reconnect edges = %d want 2 successor lines", len(rootNode.Edges))
	}
	got := map[LineID]bool{}
	for _, edge := range rootNode.Edges {
		got[edge.Observation.To] = true
	}
	if !got["L2"] || !got["L3"] {
		t.Fatalf("successor lines = %v want L2 and L3", got)
	}
	if err := entry.Model.Verify(cert); err != nil {
		t.Fatal(err)
	}
}

func TestNoCommonFirstMoveWitness(t *testing.T) {
	entry, _ := ModelByName(ScenarioNoCommonFirstMove)
	res := Solve(entry.Model)
	if res.Feasible {
		t.Fatal("joint belief must be infeasible")
	}
	w := res.Witness
	if w == nil || w.BeliefSize != 2 {
		t.Fatalf("bad witness: %+v", w)
	}
	if len(w.SoloWorldsSolvable) != 2 {
		t.Fatalf("solo solvable = %v want both hidden states", w.SoloWorldsSolvable)
	}

	seesReuse := false
	seesMissing := false
	for _, move := range w.BlockedMoves {
		for _, reason := range move.IllegalWorlds {
			if reason == ErrNonceReuse.Error() {
				seesReuse = true
			}
			if reason == ErrNoSealedFrame.Error() {
				seesMissing = true
			}
		}
	}
	if !seesReuse || !seesMissing {
		t.Fatalf("witness missing nonce conflict classes: reuse=%v missing=%v",
			seesReuse, seesMissing)
	}

	cert, err := BuildCertificate(entry.Model, res)
	if err != nil {
		t.Fatal(err)
	}
	if err := entry.Model.Verify(cert); err != nil {
		t.Fatalf("witness certificate: %v", err)
	}
}

func TestLostAckWorstCase(t *testing.T) {
	entry, _ := ModelByName(ScenarioLostAck)
	res := Solve(entry.Model)
	if !res.Feasible || res.Worst != 2 {
		t.Fatalf("got feasible=%v worst=%d", res.Feasible, res.Worst)
	}

	// Both ack-loss outcomes must share one identical public observation, so
	// the strategy cannot distinguish them and still completes both.
	root := NewBelief(entry.Model.Initial)
	var resends []ActionOutcome
	for _, outcome := range entry.Model.LegalActions(root) {
		if outcome.Action.Kind == ActResend {
			resends = append(resends, outcome)
		}
	}
	if len(resends) != 1 {
		t.Fatalf("resend candidates = %d want 1", len(resends))
	}
	seen := map[Observation]int{}
	for _, branch := range resends[0].Branches {
		seen[branch.Obs]++
	}
	if len(seen) != 1 {
		t.Fatalf("ack-loss produced distinct observations: %d", len(seen))
	}
}

func cloneCert(t *testing.T, c *Certificate) *Certificate {
	t.Helper()
	data, err := c.MarshalJSON()
	if err != nil {
		t.Fatal(err)
	}
	out, err := UnmarshalCertificate(data)
	if err != nil {
		t.Fatal(err)
	}
	return out
}
