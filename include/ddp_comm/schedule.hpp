#pragma once

#include <string>
#include <vector>

#include "ddp_comm/partition.hpp"
#include "ddp_comm/types.hpp"

namespace ddp {

enum class InstrKind : int {
    Send = 0,  // blocking/channel send of one block
    Recv = 1,  // channel receive of one block
    Reduce = 2,  // combine scratch block into accumulator block
    Scale = 3,   // multiply accumulator block by a scalar
};

enum class RecvTarget : int {
    Scratch = 0,  // received payload lands in the per-block scratch buffer
    Accumulator = 1,  // received payload overwrites the accumulator
};

struct Instr {
    InstrKind kind = InstrKind::Send;
    int peer = -1;        // Send: destination rank; Recv: source rank
    int tag = -1;          // unique pairing tag shared by send/recv
    int block = -1;        // Block id in Schedule::partition
    ReduceOp op = ReduceOp::Sum;  // Reduce combine operator
    RecvTarget target = RecvTarget::Scratch;
    float factor = 1.0f;  // Scale factor
};

struct RankProgram {
    int rank = -1;
    std::vector<Instr> instrs;
};

struct Schedule {
    int worldSize = 0;
    std::string algorithm;
    Partition partition;
    ReduceOp op = ReduceOp::Sum;
    std::vector<RankProgram> programs;  // indexed by global rank

    int transferCount() const;
    int instructionCount() const;
    bool valid() const;
};

// Cross-check that every tagged transfer has exactly one send and one recv
// with matching endpoints and block id.
bool validateSchedulePairing(const Schedule& schedule);

// Uniform node grouping for hierarchical collectives.  `nodes[k]` lists the
// global ranks belonging to node k; the first member is the node leader.
struct NodeTopology {
    int worldSize = 0;
    std::vector<std::vector<int>> nodes;
    std::vector<int> nodeOfRank;
    std::vector<int> leaders;

    static NodeTopology makeUniform(int world, int ranksPerNode);
    static NodeTopology makeExplicit(int world, std::vector<std::vector<int>> nodes);
};

// Ring AllReduce = Ring Reduce-Scatter followed by Ring AllGather, with
// micro-blocks of partition.chunkSize elements and a pipelined block stream.
Schedule buildRingAllReduce(const Partition& partition, int worldSize, ReduceOp op);

// Double Binary Tree AllReduce: two fixed balanced binary trees with distinct
// rank orderings; the micro-block stream is split between the trees.  Each
// tree runs an up-tree reduction followed by a down-tree broadcast.
Schedule buildDoubleTreeAllReduce(const Partition& partition, int worldSize, ReduceOp op);

// Single fixed binary tree AllReduce over a permutation of all ranks using
// heap layout (root is orderedRanks[0]).  The fixed child combination order
// makes the floating-point association deterministic and reproducible.
Schedule buildBinaryTreeAllReduce(const Partition& partition,
                                  const std::vector<int>& orderedRanks,
                                  ReduceOp op);

// Hierarchical AllReduce:
//   1. intra-node fixed-tree reduction to each node leader,
//   2. inter-node Ring AllReduce among leaders,
//   3. intra-node fixed-tree broadcast from leaders to all members.
Schedule buildHierarchicalAllReduce(const Partition& partition,
                                     const NodeTopology& topology,
                                     ReduceOp op);

// Deterministic fixed binary tree over an ordered participant list (heap
// layout).  Exposed for tests that verify the exact reduction association.
struct TreeTopology {
    std::vector<int> order;   // global rank at each heap position
    std::vector<int> parent;  // parent position per position (-1 for root)
    std::vector<std::vector<int>> children;  // child positions per position
    int rootPosition = 0;
};

TreeTopology makeBinaryTree(const std::vector<int>& orderedRanks);

}  // namespace ddp
