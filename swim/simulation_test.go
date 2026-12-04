package swim_test

import (
	"fmt"
	"math/rand"
	"strings"
	"testing"
	"time"

	"prescreen.local/ps-627e9fc3d1/swim"
	"prescreen.local/ps-627e9fc3d1/swim/sim"
)

func fastDogpile() swim.DogpileConfig {
	return swim.DogpileConfig{
		MinTimeout:              60 * time.Millisecond,
		MaxTimeout:              300 * time.Millisecond,
		SaturationConfirmations: 4,
	}
}

func slowDogpile() swim.DogpileConfig {
	return swim.DogpileConfig{
		MinTimeout:              500 * time.Millisecond,
		MaxTimeout:              2 * time.Second,
		SaturationConfirmations: 8,
	}
}

func setupWorld(t *testing.T, nodes int, mutate func(*swim.Config)) *sim.World {
	t.Helper()
	world := sim.NewWorld(20261205)
	for i := 0; i < nodes; i++ {
		id := fmt.Sprintf("node-%d", i)
		cfg := swim.DefaultConfig(id)
		cfg.RNG = rand.New(rand.NewSource(int64(1000 + i*37)))
		cfg.TickInterval = time.Millisecond
		cfg.ProbeInterval = 25 * time.Millisecond
		cfg.ProbeTimeout = 10 * time.Millisecond
		cfg.IndirectTimeout = 10 * time.Millisecond
		cfg.ProbeK = 2
		cfg.PiggybackBatch = 16
		cfg.BroadcastLambda = 2
		cfg.BroadcastLogBase = 2
		cfg.Dogpile = fastDogpile()
		cfg.Health = swim.DefaultHealthConfig()
		cfg.Health.LateProbeThreshold = 5 * time.Millisecond
		if mutate != nil {
			mutate(&cfg)
		}
		if _, err := world.AddNode(id, cfg, int64(2000+i)); err != nil {
			t.Fatalf("add %s: %v", id, err)
		}
	}
	world.AddMeshPeers()
	return world
}

func waitForCondition(t *testing.T, world *sim.World, timeout time.Duration, condition func() bool, message string) {
	t.Helper()
	if world.RunUntil(func(time.Time) bool { return condition() }, timeout) {
		return
	}
	t.Fatalf("condition not met: %s\n%s", message, formatWorld(world))
}

func allNodesInState(world *sim.World, state swim.State) bool {
	for _, engine := range world.Nodes {
		for _, member := range engine.Snapshot() {
			if member.State != state {
				return false
			}
		}
	}
	return true
}

func formatWorld(world *sim.World) string {
	var builder strings.Builder
	for _, id := range world.Order {
		engine := world.Nodes[id]
		fmt.Fprintf(&builder, "%s health=%.2f/%.2fx stats=%+v\n", id,
			mustHealth(engine), mustMultiplier(engine), engine.Stats())
		for _, member := range engine.Snapshot() {
			fmt.Fprintf(&builder, "  %-8s inc=%d state=%s\n", member.ID, member.Incarnation, member.State)
		}
	}
	return builder.String()
}

func mustHealth(engine *swim.Engine) float64 {
	score, _ := engine.Health()
	return score
}

func mustMultiplier(engine *swim.Engine) float64 {
	_, multiplier := engine.Health()
	return multiplier
}

func TestSimulationSelfRefutationIncreasesIncarnation(t *testing.T) {
	world := setupWorld(t, 4, nil)
	world.Boot()

	rumor := &swim.Message{
		Type: swim.MessageGossip,
		From: "node-1",
		To:   "node-0",
		Updates: []swim.Update{{
			ID:          "node-0",
			Incarnation: 0,
			State:       swim.StateSuspect,
			Reporter:    "node-1",
		}},
	}
	if err := world.Net.Send(rumor); err != nil {
		t.Fatal(err)
	}
	world.Run(5 * time.Millisecond)

	self := world.Nodes["node-0"]
	member, ok := self.MemberByID("node-0")
	if !ok {
		t.Fatal("self member missing")
	}
	if member.State != swim.StateAlive || member.Incarnation != 1 {
		t.Fatalf("self refutation did not produce Alive incarnation 1: %+v", member)
	}
	if stats := self.Stats(); stats.SelfRefutations != 1 {
		t.Fatalf("SelfRefutations=%d, want 1", stats.SelfRefutations)
	}

	waitForCondition(t, world, 2*time.Second, func() bool {
		for _, engine := range world.Nodes {
			member, ok := engine.MemberByID("node-0")
			if !ok || member.State != swim.StateAlive || member.Incarnation < 1 {
				return false
			}
		}
		return true
	}, "Alive higher-incarnation refutation should spread")
}

func TestSimulationPartitionRecoveryConvergesToAlive(t *testing.T) {
	world := setupWorld(t, 6, func(cfg *swim.Config) {
		cfg.Dogpile = slowDogpile()
	})
	groupA := []string{"node-0", "node-1", "node-2"}
	groupB := []string{"node-3", "node-4", "node-5"}
	for _, a := range groupA {
		for _, b := range groupB {
			world.Net.SetPartition(a, b, true)
		}
	}
	world.Boot()
	world.Run(150 * time.Millisecond)

	sawCrossSuspect := false
	for _, id := range world.Order {
		engine := world.Nodes[id]
		for _, member := range engine.Snapshot() {
			if member.State == swim.StateDead {
				t.Fatalf("node %s declared %s Dead during short partition:\n%s", id, member.ID, formatWorld(world))
			}
			cross := contains(groupA, member.ID) != contains(groupA, id)
			if cross && member.State == swim.StateSuspect {
				sawCrossSuspect = true
			}
		}
	}
	if !sawCrossSuspect {
		t.Fatalf("partition did not create cross-group Suspect state:\n%s", formatWorld(world))
	}

	for _, a := range groupA {
		for _, b := range groupB {
			world.Net.SetPartition(a, b, false)
		}
	}
	waitForCondition(t, world, 3*time.Second, func() bool {
		return allNodesInState(world, swim.StateAlive)
	}, "partition healed and all members reconverged to Alive")
}

func TestSimulationGracefulLeaveAndRejoin(t *testing.T) {
	world := setupWorld(t, 3, nil)
	world.Boot()
	leaverID := "node-2"
	leaver := world.Nodes[leaverID]

	leave := leaver.AnnounceLeave(world.Clock.Now())
	if leave.State != swim.StateLeft || leave.Incarnation != 0 {
		t.Fatalf("unexpected leave update: %+v", leave)
	}
	waitForCondition(t, world, time.Second, func() bool {
		for _, engine := range world.Nodes {
			member, ok := engine.MemberByID(leaverID)
			if !ok || member.State != swim.StateLeft {
				return false
			}
		}
		return true
	}, "graceful Left rumor should propagate")

	rejoin := leaver.Rejoin(world.Clock.Now())
	if rejoin.State != swim.StateAlive || rejoin.Incarnation != 1 {
		t.Fatalf("unexpected rejoin update: %+v", rejoin)
	}
	waitForCondition(t, world, 2*time.Second, func() bool {
		for _, engine := range world.Nodes {
			member, ok := engine.MemberByID(leaverID)
			if !ok || member.State != swim.StateAlive || member.Incarnation < 1 {
				return false
			}
		}
		return true
	}, "higher-incarnation Rejoin should override Left")
}

func TestSimulationLocalStallLHASuppressesFalseKills(t *testing.T) {
	world := setupWorld(t, 4, func(cfg *swim.Config) {
		cfg.Dogpile = slowDogpile()
		cfg.Health.LateProbeThreshold = 5 * time.Millisecond
	})
	stalledID := "node-0"
	stalled := world.Nodes[stalledID]

	world.Boot()
	world.Pause(stalledID)
	world.Run(200 * time.Millisecond)
	world.Resume(stalledID)
	world.StepNode(stalledID)

	stats := stalled.Stats()
	score, multiplier := stalled.Health()
	if stats.LateProbes == 0 {
		t.Fatalf("expected late Probe accounting after stall, stats=%+v", stats)
	}
	if multiplier < 1.5 {
		t.Fatalf("LHA multiplier=%.3f score=%.3f after stall; expected proportional stretch", multiplier, score)
	}
	if stats.SuspectDeclared != 0 || stats.DeadDeclared != 0 {
		t.Fatalf("stalled node falsely convicted healthy peers immediately after resume: %+v\n%s", stats, formatWorld(world))
	}

	world.Run(1500 * time.Millisecond)
	stats = stalled.Stats()
	if stats.SuspectDeclared != 0 || stats.DeadDeclared != 0 {
		t.Fatalf("LHA node declared false failures during recovery: %+v\n%s", stats, formatWorld(world))
	}
	waitForCondition(t, world, 2*time.Second, func() bool {
		return allNodesInState(world, swim.StateAlive)
	}, "stalled node refuted and cluster recovered")
}

func TestSimulationDogpileIndependentConfirmationsConvergeDead(t *testing.T) {
	world := setupWorld(t, 5, func(cfg *swim.Config) {
		cfg.Dogpile = swim.DogpileConfig{
			MinTimeout:              80 * time.Millisecond,
			MaxTimeout:              500 * time.Millisecond,
			SaturationConfirmations: 4,
		}
	})
	target := "node-4"
	observers := []string{"node-0", "node-1", "node-2", "node-3"}
	for _, observer := range observers {
		world.Net.SetPartition(target, observer, true)
	}
	world.Boot()

	reachedDead := world.RunUntil(func(time.Time) bool {
		member, ok := world.Nodes["node-0"].MemberByID(target)
		return ok && member.State == swim.StateDead
	}, 3*time.Second)
	if !reachedDead {
		t.Fatalf("node-0 did not declare isolated target Dead:\n%s", formatWorld(world))
	}

	waitForCondition(t, world, 2*time.Second, func() bool {
		for _, id := range observers {
			member, ok := world.Nodes[id].MemberByID(target)
			if !ok || member.State != swim.StateDead {
				return false
			}
		}
		return true
	}, "independent observers converged on Dead")
}

func TestSimulationDogpileConfirmationSequenceShortensTimeout(t *testing.T) {
	world := sim.NewWorld(99)
	cfg := swim.DefaultConfig("node-0")
	cfg.RNG = rand.New(rand.NewSource(99))
	cfg.ProbeInterval = time.Second
	cfg.Dogpile = swim.DogpileConfig{
		MinTimeout:              80 * time.Millisecond,
		MaxTimeout:              500 * time.Millisecond,
		SaturationConfirmations: 4,
	}
	var confirmations []swim.Event
	cfg.OnEvent = func(event swim.Event) {
		if event.Type == swim.EventSuspectConfirmed && event.NodeID == "victim" {
			confirmations = append(confirmations, event)
		}
	}
	engine, err := world.AddNode("node-0", cfg, 99)
	if err != nil {
		t.Fatal(err)
	}
	world.Boot()

	for _, reporter := range []string{"node-1", "node-2", "node-3"} {
		message := &swim.Message{
			Type: swim.MessageGossip,
			From: reporter,
			To:   "node-0",
			Updates: []swim.Update{{
				ID:          "victim",
				Incarnation: 0,
				State:       swim.StateSuspect,
				Reporter:    reporter,
			}},
		}
		if err := world.Net.Send(message); err != nil {
			t.Fatal(err)
		}
	}
	world.Run(5 * time.Millisecond)

	if len(confirmations) != 3 {
		t.Fatalf("confirmation events=%d, want 3: %+v", len(confirmations), confirmations)
	}
	reporters := make(map[string]struct{})
	previousTimeout := time.Duration(0)
	for _, event := range confirmations {
		reporters[event.Reporter] = struct{}{}
		if previousTimeout != 0 && event.Timeout >= previousTimeout {
			t.Fatalf("logarithmic timeout did not shorten: %s then %s (count=%d)",
				previousTimeout, event.Timeout, event.Confirmers)
		}
		if event.Timeout < cfg.Dogpile.MinTimeout || event.Timeout > cfg.Dogpile.MaxTimeout {
			t.Fatalf("timeout %s outside dogpile bounds", event.Timeout)
		}
		previousTimeout = event.Timeout
	}
	if len(reporters) != 3 {
		t.Fatalf("independent reporters=%v, want 3", reporters)
	}

	world.Run(300 * time.Millisecond)
	member, ok := engine.MemberByID("victim")
	if !ok || member.State != swim.StateDead {
		t.Fatalf("victim state=%+v ok=%v; want Dead after accelerated timeout", member, ok)
	}
}

func contains(values []string, want string) bool {
	for _, value := range values {
		if value == want {
			return true
		}
	}
	return false
}
