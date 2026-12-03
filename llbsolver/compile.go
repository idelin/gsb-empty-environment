package llbsolver

import (
	"errors"
	"strings"
)

// Vertex is one compiled, content-addressed node of the execution DAG.
// Vertices with equal Digest are the same vertex and share a single run.
type Vertex struct {
	id     string
	meta   string
	inputs []*Vertex
	digest string
	exec   ExecFunc
	slow   SlowChecksum
}

// ID returns the diagnostic label of the vertex.
func (v *Vertex) ID() string { return v.id }

// Meta returns the instruction metadata of the vertex.
func (v *Vertex) Meta() string { return v.meta }

// Inputs returns the compiled upstream vertices in connection order.
func (v *Vertex) Inputs() []*Vertex { return v.inputs }

// Digest returns the recursive fast cache key of the vertex.
func (v *Vertex) Digest() string { return v.digest }

// Graph is a compiled DAG: vertices in dependency-first topological order.
type Graph struct {
	roots    []*Vertex
	order    []*Vertex
	byDigest map[string]*Vertex
}

// Roots returns the compiled root vertices.
func (g *Graph) Roots() []*Vertex { return g.roots }

// Order returns every unique vertex in dependency-first topological order.
func (g *Graph) Order() []*Vertex { return g.order }

// VertexByDigest returns the shared vertex registered for digest, if any.
func (g *Graph) VertexByDigest(digest string) (*Vertex, bool) {
	v, ok := g.byDigest[digest]
	return v, ok
}

// CycleError describes a circular dependency rejected by Compile.
type CycleError struct {
	// Path holds the vertex labels along the cycle, with the repeated
	// vertex repeated again as the final element.
	Path []string
}

func (e *CycleError) Error() string {
	return "llbsolver: circular dependency detected: " + strings.Join(e.Path, " -> ")
}

// Compile performs topological compilation of the op graph reachable from
// roots. It rejects cycles and deduplicates ops with identical recursive
// content into a single shared vertex. The returned graph is ordered so
// that every vertex appears after all of its inputs.
func Compile(roots []*Output) (*Graph, error) {
	g := &Graph{byDigest: make(map[string]*Vertex)}
	const (
		gray  = 1 // on the current DFS stack
		black = 2 // fully expanded
	)
	color := make(map[*Op]int)
	compiled := make(map[*Op]*Vertex)
	var stack []*Op

	var visit func(op *Op) (*Vertex, error)
	visit = func(op *Op) (*Vertex, error) {
		if op == nil {
			return nil, errors.New("llbsolver: nil op in graph")
		}
		if op.Exec == nil {
			return nil, errors.New("llbsolver: op " + op.ID + " has no exec function")
		}
		if v, ok := compiled[op]; ok {
			return v, nil
		}
		switch color[op] {
		case gray:
			// Walk the active DFS stack to reconstruct the cycle path.
			path := []string{}
			seen := false
			for _, stacked := range stack {
				if stacked == op {
					seen = true
				}
				if seen {
					path = append(path, stacked.ID)
				}
			}
			path = append(path, op.ID)
			return nil, &CycleError{Path: path}
		case black:
			return compiled[op], nil
		}
		color[op] = gray
		stack = append(stack, op)

		inputs := make([]*Vertex, 0, len(op.Inputs))
		for _, port := range op.Inputs {
			if port == nil || port.Op == nil {
				return nil, errors.New("llbsolver: op " + op.ID + " has a nil input port")
			}
			in, err := visit(port.Op)
			if err != nil {
				return nil, err
			}
			inputs = append(inputs, in)
		}

		stack = stack[:len(stack)-1]
		color[op] = black

		digest := op.digest()
		if shared, ok := g.byDigest[digest]; ok {
			// Same content as an already compiled vertex: merge onto it.
			compiled[op] = shared
			return shared, nil
		}
		v := &Vertex{
			id:     op.ID,
			meta:   op.Meta,
			inputs: inputs,
			digest: digest,
			exec:   op.Exec,
			slow:   op.Slow,
		}
		compiled[op] = v
		g.byDigest[digest] = v
		g.order = append(g.order, v)
		return v, nil
	}

	seenRoot := make(map[*Vertex]bool)
	for _, port := range roots {
		if port == nil || port.Op == nil {
			return nil, errors.New("llbsolver: nil root output")
		}
		v, err := visit(port.Op)
		if err != nil {
			return nil, err
		}
		if !seenRoot[v] {
			seenRoot[v] = true
			g.roots = append(g.roots, v)
		}
	}
	return g, nil
}
