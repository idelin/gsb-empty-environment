package crdt_test

import (
	"math/rand"
	"reflect"
	"testing"

	"prescreen.local/ps-f7bb950eae"
)

const simulationReplicas = 5

type orMessage struct {
	from  int
	to    int
	state crdt.ORSetState
}

type rgaMessage struct {
	from  int
	to    int
	state crdt.RGAState
}

func TestORSetRandomPartitionConvergence(t *testing.T) {
	for seed := int64(0); seed < 20; seed++ {
		t.Run("seed", func(t *testing.T) {
			runORSetPartitionSimulation(t, seed)
		})
	}
}

func runORSetPartitionSimulation(t *testing.T, seed int64) {
	t.Helper()
	rng := rand.New(rand.NewSource(seed))
	replicas := make([]*crdt.ORSet, simulationReplicas)
	for i := range replicas {
		replicas[i] = crdt.NewORSet(crdt.ReplicaID(string(rune('A' + i))))
	}
	groups := make([]int, simulationReplicas)
	repartition(rng, groups, 3)

	values := []string{"x", "y", "z", "w"}
	var queue []orMessage

	for step := 0; step < 140; step++ {
		if step%17 == 0 {
			repartition(rng, groups, 1+rng.Intn(3))
		}

		replicaIndex := rng.Intn(len(replicas))
		replica := replicas[replicaIndex]
		value := values[rng.Intn(len(values))]
		if rng.Float64() < 0.65 {
			replica.Add(value)
		} else {
			replica.Remove(value)
		}

		if rng.Float64() < 0.05 {
			replica.GC(orActive(replicas...))
		}

		for sends := rng.Intn(4); sends > 0; sends-- {
			from := rng.Intn(len(replicas))
			to := rng.Intn(len(replicas))
			if from == to || groups[from] != groups[to] {
				continue
			}
			var state crdt.ORSetState
			if rng.Float64() < 0.8 {
				state = replicas[from].Delta(replicas[to].Context())
			} else {
				state = replicas[from].State()
			}
			queue = append(queue, orMessage{from: from, to: to, state: state})
			if rng.Float64() < 0.35 {
				queue = append(queue, orMessage{from: from, to: to, state: state})
			}
		}

		for deliveries := rng.Intn(5); deliveries > 0 && len(queue) > 0; deliveries-- {
			message, remaining := popRandomORMessage(rng, queue)
			queue = remaining
			if groups[message.from] != groups[message.to] {
				continue
			}
			if err := replicas[message.to].ApplyDelta(message.state); err != nil {
				t.Fatal(err)
			}
		}
	}

	// Heal every partition and run full anti-entropy until all replicas have
	// identical state. Link failures earlier may have dropped messages, so full
	// snapshots are used here while ordinary traffic above uses deltas.
	for i := range groups {
		groups[i] = 0
	}
	for round := 0; round < 6 && !orReplicasConverged(replicas); round++ {
		for from := range replicas {
			for to := range replicas {
				if from == to {
					continue
				}
				queue = append(queue, orMessage{from: from, to: to, state: replicas[from].State()})
			}
		}
		for len(queue) > 0 {
			message, remaining := popRandomORMessage(rng, queue)
			queue = remaining
			if err := replicas[message.to].ApplyDelta(message.state); err != nil {
				t.Fatal(err)
			}
		}
	}

	if !orReplicasConverged(replicas) {
		for i, replica := range replicas {
			t.Fatalf("seed %d: replica %d did not converge: values=%v state=%+v",
				seed, i, replica.Values(), replica.State())
		}
	}
}

func TestRGARandomPartitionConvergence(t *testing.T) {
	for seed := int64(0); seed < 20; seed++ {
		t.Run("seed", func(t *testing.T) {
			runRGAPartitionSimulation(t, seed)
		})
	}
}

func runRGAPartitionSimulation(t *testing.T, seed int64) {
	t.Helper()
	rng := rand.New(rand.NewSource(seed))
	replicas := make([]*crdt.RGA, simulationReplicas)
	for i := range replicas {
		replicas[i] = crdt.NewRGA(crdt.ReplicaID(string(rune('A' + i))))
	}
	groups := make([]int, simulationReplicas)
	repartition(rng, groups, 3)

	values := []string{"a", "b", "c", "d"}
	var queue []rgaMessage

	for step := 0; step < 140; step++ {
		if step%17 == 0 {
			repartition(rng, groups, 1+rng.Intn(3))
		}

		replicaIndex := rng.Intn(len(replicas))
		replica := replicas[replicaIndex]
		if rng.Float64() < 0.7 || replica.Len() == 0 {
			value := values[rng.Intn(len(values))]
			if _, err := replica.Insert(rng.Intn(replica.Len()+1), value); err != nil {
				t.Fatal(err)
			}
		} else {
			if _, err := replica.Delete(rng.Intn(replica.Len())); err != nil {
				t.Fatal(err)
			}
		}

		if rng.Float64() < 0.05 {
			replica.GC(rgaActive(replicas...))
		}

		for sends := rng.Intn(4); sends > 0; sends-- {
			from := rng.Intn(len(replicas))
			to := rng.Intn(len(replicas))
			if from == to || groups[from] != groups[to] {
				continue
			}
			var state crdt.RGAState
			if rng.Float64() < 0.8 {
				state = replicas[from].Delta(replicas[to].Context())
			} else {
				state = replicas[from].State()
			}
			queue = append(queue, rgaMessage{from: from, to: to, state: state})
			if rng.Float64() < 0.35 {
				queue = append(queue, rgaMessage{from: from, to: to, state: state})
			}
		}

		for deliveries := rng.Intn(5); deliveries > 0 && len(queue) > 0; deliveries-- {
			message, remaining := popRandomRGAMessage(rng, queue)
			queue = remaining
			if groups[message.from] != groups[message.to] {
				continue
			}
			if err := replicas[message.to].ApplyDelta(message.state); err != nil {
				t.Fatal(err)
			}
		}
	}

	for i := range groups {
		groups[i] = 0
	}
	for round := 0; round < 6 && !rgaReplicasConverged(replicas); round++ {
		for from := range replicas {
			for to := range replicas {
				if from == to {
					continue
				}
				queue = append(queue, rgaMessage{from: from, to: to, state: replicas[from].State()})
			}
		}
		for len(queue) > 0 {
			message, remaining := popRandomRGAMessage(rng, queue)
			queue = remaining
			if err := replicas[message.to].ApplyDelta(message.state); err != nil {
				t.Fatal(err)
			}
		}
	}

	if !rgaReplicasConverged(replicas) {
		for i, replica := range replicas {
			t.Fatalf("seed %d: replica %d did not converge: values=%v state=%+v",
				seed, i, replica.Values(), replica.State())
		}
	}
}

func repartition(rng *rand.Rand, groups []int, groupCount int) {
	if groupCount < 1 {
		groupCount = 1
	}
	for i := range groups {
		groups[i] = rng.Intn(groupCount)
	}
}

func popRandomORMessage(rng *rand.Rand, queue []orMessage) (orMessage, []orMessage) {
	index := rng.Intn(len(queue))
	message := queue[index]
	queue[index] = queue[len(queue)-1]
	return message, queue[:len(queue)-1]
}

func popRandomRGAMessage(rng *rand.Rand, queue []rgaMessage) (rgaMessage, []rgaMessage) {
	index := rng.Intn(len(queue))
	message := queue[index]
	queue[index] = queue[len(queue)-1]
	return message, queue[:len(queue)-1]
}

func orReplicasConverged(replicas []*crdt.ORSet) bool {
	first := replicas[0].State()
	for _, replica := range replicas[1:] {
		if !reflect.DeepEqual(first, replica.State()) {
			return false
		}
	}
	return true
}

func rgaReplicasConverged(replicas []*crdt.RGA) bool {
	first := replicas[0].State()
	for _, replica := range replicas[1:] {
		if !reflect.DeepEqual(first, replica.State()) {
			return false
		}
	}
	return true
}
