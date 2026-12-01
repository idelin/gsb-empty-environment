package pairprescreen

import "math/big"

type edge struct {
	to         int
	rev        int
	cap        *big.Int
	initialCap *big.Int
	cost       int64
}

type flowNetwork struct {
	nodes int
	edges [][]edge
}

func newFlowNetwork(nodes int) *flowNetwork {
	return &flowNetwork{nodes: nodes, edges: make([][]edge, nodes)}
}

func (network *flowNetwork) addEdge(from, to int, cap *big.Int, cost int64) int {
	index := len(network.edges[from])
	reverseIndex := len(network.edges[to])
	network.edges[from] = append(network.edges[from], edge{
		to:         to,
		rev:        reverseIndex,
		cap:        new(big.Int).Set(cap),
		initialCap: new(big.Int).Set(cap),
		cost:       cost,
	})
	network.edges[to] = append(network.edges[to], edge{
		to:         from,
		rev:        index,
		cap:        new(big.Int),
		initialCap: new(big.Int),
		cost:       -cost,
	})
	return index
}

func (network *flowNetwork) maxFlow(source, sink int, target *big.Int) *big.Int {
	flow := new(big.Int)
	for flow.Cmp(target) < 0 {
		level := make([]int, network.nodes)
		for index := range level {
			level[index] = -1
		}
		level[source] = 0
		queue := []int{source}
		for len(queue) > 0 {
			current := queue[0]
			queue = queue[1:]
			for _, candidate := range network.edges[current] {
				if candidate.cap.Sign() > 0 && level[candidate.to] == -1 {
					level[candidate.to] = level[current] + 1
					queue = append(queue, candidate.to)
				}
			}
		}
		if level[sink] == -1 {
			return flow
		}
		iterator := make([]int, network.nodes)
		for flow.Cmp(target) < 0 {
			remaining := new(big.Int).Sub(target, flow)
			bottleneck := network.maxFlowDfs(source, sink, remaining, level, iterator)
			if bottleneck.Sign() == 0 {
				break
			}
			flow.Add(flow, bottleneck)
		}
	}
	return flow
}

func (network *flowNetwork) maxFlowDfs(current, sink int, amount *big.Int, level, iterator []int) *big.Int {
	if current == sink {
		return new(big.Int).Set(amount)
	}
	for ; iterator[current] < len(network.edges[current]); iterator[current]++ {
		candidate := &network.edges[current][iterator[current]]
		if candidate.cap.Sign() == 0 || level[candidate.to] != level[current]+1 {
			continue
		}
		bottleneck := network.maxFlowDfs(candidate.to, sink, minBig(amount, candidate.cap), level, iterator)
		if bottleneck.Sign() == 0 {
			continue
		}
		network.push(current, iterator[current], bottleneck)
		return bottleneck
	}
	return new(big.Int)
}

func (network *flowNetwork) push(node, edgeIndex int, amount *big.Int) {
	forward := &network.edges[node][edgeIndex]
	reverse := &network.edges[forward.to][forward.rev]
	forward.cap.Sub(forward.cap, amount)
	reverse.cap.Add(reverse.cap, amount)
}

type costEdge struct {
	from int
	to   int
	cap  *big.Int
	cost int64
}

func minCostFlow(nodes, source, sink int, items []costEdge, required *big.Int) (*big.Int, []*big.Int, *big.Int) {
	network := newFlowNetwork(nodes)
	locations := make([][2]int, len(items))
	for index, item := range items {
		locations[index] = [2]int{item.from, network.addEdge(item.from, item.to, item.cap, item.cost)}
	}

	potential := make([]int64, nodes)
	flow := new(big.Int)
	totalCost := new(big.Int)
	for flow.Cmp(required) < 0 {
		distance, parent, parentEdge := shortestPaths(network, source, potential)
		if parent[sink] == -1 {
			return flow, extractFlows(network, locations, len(items)), totalCost
		}
		pathCost := distance[sink] + potential[sink] - potential[source]
		for node := range potential {
			if parent[node] != -1 {
				potential[node] += distance[node]
			}
		}
		bottleneck := new(big.Int).Sub(required, flow)
		for current := sink; current != source; {
			previous := parent[current]
			edgeIndex := parentEdge[current]
			bottleneck = minBig(bottleneck, network.edges[previous][edgeIndex].cap)
			current = previous
		}
		for current := sink; current != source; {
			previous := parent[current]
			edgeIndex := parentEdge[current]
			network.push(previous, edgeIndex, bottleneck)
			current = previous
		}
		flow.Add(flow, bottleneck)
		totalCost.Add(totalCost, new(big.Int).Mul(bottleneck, big.NewInt(pathCost)))
	}
	return flow, extractFlows(network, locations, len(items)), totalCost
}

func shortestPaths(network *flowNetwork, source int, potential []int64) ([]int64, []int, []int) {
	const infinity = int64(1) << 62
	distance := make([]int64, network.nodes)
	parent := make([]int, network.nodes)
	parentEdge := make([]int, network.nodes)
	settled := make([]bool, network.nodes)
	for index := range distance {
		distance[index] = infinity
		parent[index] = -1
		parentEdge[index] = -1
	}
	distance[source] = 0

	for iteration := 0; iteration < network.nodes; iteration++ {
		current := -1
		for node := 0; node < network.nodes; node++ {
			if !settled[node] && (current == -1 || distance[node] < distance[current]) {
				current = node
			}
		}
		if current == -1 || distance[current] == infinity {
			break
		}
		settled[current] = true
		for index, candidate := range network.edges[current] {
			if candidate.cap.Sign() == 0 {
				continue
			}
			reducedCost := candidate.cost + potential[current] - potential[candidate.to]
			candidateDistance := distance[current] + reducedCost
			if candidateDistance < distance[candidate.to] {
				distance[candidate.to] = candidateDistance
				parent[candidate.to] = current
				parentEdge[candidate.to] = index
			}
		}
	}
	return distance, parent, parentEdge
}

func extractFlows(network *flowNetwork, locations [][2]int, count int) []*big.Int {
	flows := make([]*big.Int, count)
	for index, location := range locations {
		node, edgeIndex := location[0], location[1]
		forward := network.edges[node][edgeIndex]
		flows[index] = new(big.Int).Sub(forward.initialCap, forward.cap)
	}
	return flows
}

func minBig(left, right *big.Int) *big.Int {
	if left.Cmp(right) <= 0 {
		return new(big.Int).Set(left)
	}
	return new(big.Int).Set(right)
}
