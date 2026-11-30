package recovery

// EnumerationName identifies one of the required small-model enumerations.
type EnumerationName string

const (
	// ScenarioLostAck: the last acknowledgment may have been lost.
	ScenarioLostAck EnumerationName = "lost_ack"
	// ScenarioSameSlotSwitch: reconnect to a successor line within one slot.
	ScenarioSameSlotSwitch EnumerationName = "same_slot_switch"
	// ScenarioOldCiphertext: durable lookup finds a previously sealed frame.
	ScenarioOldCiphertext EnumerationName = "old_ciphertext"
	// ScenarioSecretEndsEarly: hidden task may finish before the slot fires.
	ScenarioSecretEndsEarly EnumerationName = "secret_ends_early"
	// ScenarioNoCommonFirstMove: each hidden state has a strategy but the
	// joint belief has no common legal first move.
	ScenarioNoCommonFirstMove EnumerationName = "no_common_first_move"
)

// Enumeration is one entry of the small-model catalog.
type Enumeration struct {
	Name   EnumerationName `json:"name"`
	Model  *Model          `json:"model"`
	Expect bool            `json:"expect_feasible"`
	// ExpectWorst is the expected minimized worst-case extra frame count.
	ExpectWorst int `json:"expect_worst"`
}

func goal(binding Binding, secret string, status Delivery, delivered, pending bool) *FrameGoal {
	return &FrameGoal{
		Binding:    binding,
		Secret:     secret,
		Status:     status,
		Delivered:  delivered,
		AckPending: pending,
	}
}

func sealed(binding Binding, nonce, secret string) *SealedFrame {
	frame := &SealedFrame{
		Binding: binding,
		Nonce:   nonce,
		Length:  frameLength(secret),
		Secret:  secret,
	}
	frame.Cipher = bindingDigestCipher(binding, nonce, secret)
	return frame
}

func bindingDigestCipher(b Binding, nonce, secret string) string {
	return hashHex("seal", []byte(joinDigest(b.Digest(), nonce, secret, itoa(int(b.Epoch)))))
}

func world(name string, lines map[LineID]LineState, open LineID, slot SlotID) *World {
	return &World{
		Name:        name,
		OpenLine:    open,
		CurrentSlot: slot,
		Lines:       lines,
		Store:       map[string]*SealedFrame{},
		Required:    map[string]*FrameGoal{},
		Closed:      map[LineID]CloseResult{},
	}
}

// ScenarioCatalog returns the five required small models.
func ScenarioCatalog() []Enumeration {
	return []Enumeration{
		lostAckModel(),
		sameSlotSwitchModel(),
		oldCiphertextModel(),
		secretEndsEarlyModel(),
		noCommonFirstMoveModel(),
	}
}

// ModelByName looks up one catalog entry.
func ModelByName(name EnumerationName) (Enumeration, bool) {
	for _, e := range ScenarioCatalog() {
		if e.Name == name {
			return e, true
		}
	}
	return Enumeration{}, false
}

func lostAckModel() Enumeration {
	binding := Binding{Epoch: 7, Plan: "plan-A", Slot: 3, Tx: "tx-1"}
	const nonce = "n-lost"

	confirmed := world("ack-confirmed",
		map[LineID]LineState{"L1": {Active: true}}, "L1", 3)
	confirmed.Store[nonce] = sealed(binding, nonce, "payload")
	confirmed.Required[nonce] = goal(binding, "payload", DeliveryConfirmed, true, false)

	uncertain := world("ack-uncertain",
		map[LineID]LineState{"L1": {Active: true}}, "L1", 3)
	uncertain.Store[nonce] = sealed(binding, nonce, "payload")
	uncertain.Required[nonce] = goal(binding, "payload", DeliveryUnknown, true, true)

	m := &Model{
		Name:         string(ScenarioLostAck),
		MaxBudget:    4,
		AllowAckLost: true,
		Initial:      []*World{confirmed, uncertain},
	}
	return Enumeration{Name: ScenarioLostAck, Model: m, Expect: true, ExpectWorst: 2}
}

func sameSlotSwitchModel() Enumeration {
	binding := Binding{Epoch: 2, Plan: "plan-B", Slot: 5, Tx: "tx-2"}
	const nonce = "n-switch"
	// The host crashed on L1. L1 may resume on either successor line; both
	// successors carry the same fixed slot 5. The reconnect request is one
	// public move with two possible observation outcomes.
	root := world("disconnected-on-L1",
		map[LineID]LineState{
			"L1": {Active: false, Successors: []LineID{"L2", "L3"}},
			"L2": {Active: false},
			"L3": {Active: false},
		}, "L1", 5)
	root.Required[nonce] = goal(binding, "switch-payload", DeliveryUnknown, false, false)

	m := &Model{
		Name:              string(ScenarioSameSlotSwitch),
		MaxBudget:         6,
		RequireCleanClose: true,
		Initial:           []*World{root},
	}
	// reconnect (0) + transmit (1) + accepted close (0) on the worst branch.
	return Enumeration{Name: ScenarioSameSlotSwitch, Model: m, Expect: true, ExpectWorst: 1}
}

func oldCiphertextModel() Enumeration {
	binding := Binding{Epoch: 4, Plan: "plan-C", Slot: 1, Tx: "tx-3"}
	const nonce = "n-old"

	withOld := world("stored-old",
		map[LineID]LineState{"L1": {Active: true}}, "L1", 1)
	withOld.Store[nonce] = sealed(binding, nonce, "old-payload")
	withOld.Required[nonce] = goal(binding, "old-payload", DeliveryUnknown, false, false)

	fresh := world("no-store",
		map[LineID]LineState{"L1": {Active: true}}, "L1", 1)
	fresh.Required[nonce] = goal(binding, "old-payload", DeliveryUnknown, false, false)

	m := &Model{
		Name:      string(ScenarioOldCiphertext),
		MaxBudget: 4,
		Initial:   []*World{withOld, fresh},
	}
	return Enumeration{Name: ScenarioOldCiphertext, Model: m, Expect: true, ExpectWorst: 1}
}

func secretEndsEarlyModel() Enumeration {
	binding := Binding{Epoch: 1, Plan: "plan-D", Slot: 2, Tx: "tx-4"}
	const nonce = "n-secret"

	ended := world("secret-ended",
		map[LineID]LineState{"L1": {Active: true}}, "L1", 2)
	ended.SecretTaskEnded = true
	ended.Required[nonce] = goal(binding, "secret-payload", DeliveryUnknown, false, false)

	running := world("secret-running",
		map[LineID]LineState{"L1": {Active: true}}, "L1", 2)
	running.Required[nonce] = goal(binding, "secret-payload", DeliveryUnknown, false, false)

	m := &Model{
		Name:      string(ScenarioSecretEndsEarly),
		MaxBudget: 4,
		Initial:   []*World{ended, running},
	}
	return Enumeration{Name: ScenarioSecretEndsEarly, Model: m, Expect: true, ExpectWorst: 1}
}

func noCommonFirstMoveModel() Enumeration {
	binding := Binding{Epoch: 9, Plan: "plan-E", Slot: 4, Tx: "tx-5"}
	const nonce = "n-split"

	sealedWorld := world("already-sealed",
		map[LineID]LineState{"L1": {Active: true}}, "L1", 4)
	sealedWorld.Store[nonce] = sealed(binding, nonce, "split-payload")
	sealedWorld.Required[nonce] = goal(binding, "split-payload", DeliveryUnknown, false, false)

	emptyWorld := world("not-sealed",
		map[LineID]LineState{"L1": {Active: true}}, "L1", 4)
	emptyWorld.Required[nonce] = goal(binding, "split-payload", DeliveryUnknown, false, false)

	m := &Model{
		Name:               string(ScenarioNoCommonFirstMove),
		MaxBudget:          4,
		HideMissingLookups: true,
		Initial:            []*World{sealedWorld, emptyWorld},
	}
	return Enumeration{Name: ScenarioNoCommonFirstMove, Model: m, Expect: false, ExpectWorst: 0}
}
