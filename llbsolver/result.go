package llbsolver

// Result is the resolved output of a vertex together with the complete
// cache provenance chain covering the vertex and every input vertex.
type Result struct {
	// Vertex is the vertex that produced the result.
	Vertex *Vertex
	// Output is the produced output port payload.
	Output *Output
	// Provenance is the ordered, fully expanded cache-key chain. Input
	// links come first (recursively) and the vertex's own link is last.
	Provenance []CacheKey
}
