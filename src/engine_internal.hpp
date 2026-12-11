#pragma once

#include "gsb/graph.hpp"

namespace gsb {

CanonicalResult solveConnected(const Graph& graph,
                               const SolveOptions& options);

CanonicalResult solveTree(const Graph& graph);

CanonicalResult solveCycle(const Graph& graph);

CanonicalResult solveHypercube(const Graph& graph);

CanonicalResult solveGrid(const Graph& graph);

CanonicalResult solveTwinContracted(const Graph& graph,
                                     const SolveOptions& options);

CanonicalResult solveGeneral(const Graph& graph,
                             const SolveOptions& options);

BigUint countGeneralAutomorphisms(const Graph& graph,
                                  const SolveOptions& options);

CanonicalResult finishCanonicalResult(
    const Graph& graph,
    std::vector<VertexId> canonicalOrder,
    BigUint automorphismOrder,
    std::uint64_t searchNodes,
    std::uint64_t leafCount,
    double elapsedSeconds);

}  // namespace gsb
