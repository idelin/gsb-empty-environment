package epaxos

import "sort"

// TarjanSCC returns strongly connected components of a directed graph.
//
// Edges are represented as dependsOn[u] containing vertices reachable by the
// dependency edge u -> dependency. Vertices and adjacency lists are traversed
// in CompareInstanceID order so the algorithm's internal stack and emitted
// groups are deterministic. The returned groups are sorted internally but
// their emission order is not assumed by the execution planner; the planner
// performs an explicit deterministic condensation sort.
func TarjanSCC(nodes []InstanceID, dependsOn map[InstanceID][]InstanceID) [][]InstanceID {
	orderedNodes := append([]InstanceID(nil), nodes...)
	sort.Slice(orderedNodes, func(i, j int) bool {
		return CompareInstanceID(orderedNodes[i], orderedNodes[j]) < 0
	})

	index := make(map[InstanceID]int, len(orderedNodes))
	low := make(map[InstanceID]int, len(orderedNodes))
	onStack := make(map[InstanceID]bool, len(orderedNodes))
	stack := make([]InstanceID, 0, len(orderedNodes))
	sccs := make([][]InstanceID, 0)
	nextIndex := 0

	var visit func(InstanceID)
	visit = func(vertex InstanceID) {
		index[vertex] = nextIndex
		low[vertex] = nextIndex
		nextIndex++
		stack = append(stack, vertex)
		onStack[vertex] = true

		neighbors := append([]InstanceID(nil), dependsOn[vertex]...)
		sort.Slice(neighbors, func(i, j int) bool {
			return CompareInstanceID(neighbors[i], neighbors[j]) < 0
		})

		for _, neighbor := range neighbors {
			if _, seen := index[neighbor]; !seen {
				visit(neighbor)
				if low[neighbor] < low[vertex] {
					low[vertex] = low[neighbor]
				}
			} else if onStack[neighbor] && index[neighbor] < low[vertex] {
				low[vertex] = index[neighbor]
			}
		}

		if low[vertex] != index[vertex] {
			return
		}

		component := make([]InstanceID, 0)
		for {
			top := stack[len(stack)-1]
			stack = stack[:len(stack)-1]
			onStack[top] = false
			component = append(component, top)
			if instanceIDsEqual(top, vertex) {
				break
			}
		}
		sort.Slice(component, func(i, j int) bool {
			return CompareInstanceID(component[i], component[j]) < 0
		})
		sccs = append(sccs, component)
	}

	for _, node := range orderedNodes {
		if _, seen := index[node]; !seen {
			visit(node)
		}
	}
	return sccs
}
