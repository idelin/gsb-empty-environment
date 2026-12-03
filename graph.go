package sbomguard

import (
	"sort"
	"strings"
)

func (g *unifiedGraph) reachableFromRoots() map[string]bool {
	reachable := make(map[string]bool)
	queue := make([]string, 0, len(g.roots))
	for id := range g.roots {
		if _, exists := g.nodes[id]; exists {
			reachable[id] = true
			queue = append(queue, id)
		}
	}
	sort.Strings(queue)
	for len(queue) > 0 {
		current := queue[0]
		queue = queue[1:]
		targets := make([]string, 0, len(g.edges[current]))
		for target := range g.edges[current] {
			targets = append(targets, target)
		}
		sort.Strings(targets)
		for _, target := range targets {
			if !reachable[target] {
				reachable[target] = true
				queue = append(queue, target)
			}
		}
	}
	return reachable
}

func (g *unifiedGraph) findCycles() [][]string {
	const (
		unvisited = iota
		active
		finished
	)
	color := make(map[string]int, len(g.nodes))
	stack := make([]string, 0, len(g.nodes))
	stackIndex := make(map[string]int, len(g.nodes))
	seenCycles := make(map[string]bool)
	var cycles [][]string

	var visit func(string)
	visit = func(id string) {
		color[id] = active
		stackIndex[id] = len(stack)
		stack = append(stack, id)

		targets := make([]string, 0, len(g.edges[id]))
		for target := range g.edges[id] {
			if _, exists := g.nodes[target]; exists {
				targets = append(targets, target)
			}
		}
		sort.Strings(targets)
		for _, target := range targets {
			switch color[target] {
			case unvisited:
				visit(target)
			case active:
				start := stackIndex[target]
				nodes := append([]string(nil), stack[start:]...)
				canonical := canonicalCycle(nodes)
				if !seenCycles[canonical] {
					seenCycles[canonical] = true
					cycles = append(cycles, append(nodes, target))
				}
			}
		}

		stack = stack[:len(stack)-1]
		delete(stackIndex, id)
		color[id] = finished
	}

	order := append([]string(nil), g.order...)
	sort.Strings(order)
	for _, id := range order {
		if color[id] == unvisited {
			visit(id)
		}
	}
	sort.SliceStable(cycles, func(i, j int) bool {
		return strings.Join(cycles[i], "\x00") < strings.Join(cycles[j], "\x00")
	})
	return cycles
}

func canonicalCycle(nodes []string) string {
	if len(nodes) == 0 {
		return ""
	}
	best := 0
	for i := 1; i < len(nodes); i++ {
		if nodes[i] < nodes[best] {
			best = i
		}
	}
	rotated := make([]string, 0, len(nodes)+1)
	rotated = append(rotated, nodes[best:]...)
	rotated = append(rotated, nodes[:best]...)
	rotated = append(rotated, rotated[0])
	return strings.Join(rotated, "\x00")
}
