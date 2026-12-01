#include "ddp_comm/schedule.hpp"

#include <algorithm>
#include <numeric>
#include <unordered_map>
#include <utility>

namespace ddp {

int Schedule::transferCount() const {
    int count = 0;
    for (const RankProgram& program : programs) {
        for (const Instr& instr : program.instrs) {
            if (instr.kind == InstrKind::Send) {
                ++count;
            }
        }
    }
    return count;
}

int Schedule::instructionCount() const {
    int count = 0;
    for (const RankProgram& program : programs) {
        count += static_cast<int>(program.instrs.size());
    }
    return count;
}

bool Schedule::valid() const {
    return worldSize > 0 &&
           static_cast<int>(programs.size()) == worldSize &&
           partition.shardCount == worldSize &&
           validateSchedulePairing(*this);
}

bool validateSchedulePairing(const Schedule& schedule) {
    if (static_cast<int>(schedule.programs.size()) != schedule.worldSize) {
        return false;
    }

    struct PairInfo {
        int sendRank = -1;
        int sendPeer = -1;
        int recvRank = -1;
        int recvPeer = -1;
        int block = -1;
        bool hasSend = false;
        bool hasRecv = false;
    };

    std::unordered_map<int, PairInfo> pairs;
    pairs.reserve(static_cast<std::size_t>(schedule.transferCount()) * 2u);

    for (int rank = 0; rank < schedule.worldSize; ++rank) {
        const RankProgram& program = schedule.programs[static_cast<std::size_t>(rank)];
        if (program.rank != rank) {
            return false;
        }
        for (const Instr& instr : program.instrs) {
            if (instr.kind == InstrKind::Send) {
                PairInfo& info = pairs[instr.tag];
                if (info.hasSend) {
                    return false;  // duplicate send tag
                }
                info.hasSend = true;
                info.sendRank = rank;
                info.sendPeer = instr.peer;
                info.block = instr.block;
            } else if (instr.kind == InstrKind::Recv) {
                PairInfo& info = pairs[instr.tag];
                if (info.hasRecv) {
                    return false;  // duplicate recv tag
                }
                info.hasRecv = true;
                info.recvRank = rank;
                info.recvPeer = instr.peer;
                if (info.block == -1) {
                    info.block = instr.block;
                } else if (info.block != instr.block) {
                    return false;
                }
            }
        }
    }

    for (const auto& entry : pairs) {
        const PairInfo& info = entry.second;
        if (!info.hasSend || !info.hasRecv) {
            return false;
        }
        if (info.sendPeer != info.recvRank || info.recvPeer != info.sendRank) {
            return false;
        }
        if (info.block < 0 || info.block >= schedule.partition.blockCount()) {
            return false;
        }
    }
    return true;
}

NodeTopology NodeTopology::makeUniform(int world, int ranksPerNode) {
    if (world <= 0 || ranksPerNode <= 0) {
        throw DdpError("NodeTopology::makeUniform: invalid arguments");
    }
    NodeTopology topology;
    topology.worldSize = world;
    topology.nodeOfRank.assign(static_cast<std::size_t>(world), -1);

    int nodeCount = 0;
    for (int base = 0; base < world; base += ranksPerNode) {
        const int end = std::min(world, base + ranksPerNode);
        std::vector<int> members;
        members.reserve(static_cast<std::size_t>(end - base));
        for (int rank = base; rank < end; ++rank) {
            members.push_back(rank);
            topology.nodeOfRank[static_cast<std::size_t>(rank)] = nodeCount;
        }
        topology.nodes.push_back(std::move(members));
        ++nodeCount;
    }
    topology.leaders.reserve(topology.nodes.size());
    for (const std::vector<int>& members : topology.nodes) {
        topology.leaders.push_back(members.front());
    }
    return topology;
}

NodeTopology NodeTopology::makeExplicit(int world, std::vector<std::vector<int>> nodes) {
    if (world <= 0 || nodes.empty()) {
        throw DdpError("NodeTopology::makeExplicit: invalid topology");
    }
    NodeTopology topology;
    topology.worldSize = world;
    topology.nodeOfRank.assign(static_cast<std::size_t>(world), -1);

    std::vector<bool> seen(static_cast<std::size_t>(world), false);
    for (int node = 0; node < static_cast<int>(nodes.size()); ++node) {
        const std::vector<int>& members = nodes[static_cast<std::size_t>(node)];
        if (members.empty()) {
            throw DdpError("NodeTopology::makeExplicit: empty node");
        }
        for (int rank : members) {
            if (rank < 0 || rank >= world || seen[static_cast<std::size_t>(rank)]) {
                throw DdpError("NodeTopology::makeExplicit: rank coverage error");
            }
            seen[static_cast<std::size_t>(rank)] = true;
            topology.nodeOfRank[static_cast<std::size_t>(rank)] = node;
        }
    }
    for (bool wasSeen : seen) {
        if (!wasSeen) {
            throw DdpError("NodeTopology::makeExplicit: rank not assigned to any node");
        }
    }
    topology.nodes = std::move(nodes);
    topology.leaders.reserve(topology.nodes.size());
    for (const std::vector<int>& members : topology.nodes) {
        topology.leaders.push_back(members.front());
    }
    return topology;
}

TreeTopology makeBinaryTree(const std::vector<int>& orderedRanks) {
    TreeTopology tree;
    tree.order = orderedRanks;
    const int positions = static_cast<int>(tree.order.size());
    tree.parent.assign(static_cast<std::size_t>(positions), -1);
    tree.children.assign(static_cast<std::size_t>(positions), {});
    for (int position = 1; position < positions; ++position) {
        const int parent = (position - 1) / 2;
        tree.parent[static_cast<std::size_t>(position)] = parent;
        tree.children[static_cast<std::size_t>(parent)].push_back(position);
    }
    tree.rootPosition = 0;
    return tree;
}

namespace {

class ScheduleBuilder {
public:
    Schedule schedule;
    int nextTag = 0;

    ScheduleBuilder(int worldSize, Partition partition, ReduceOp op, std::string algorithm) {
        schedule.worldSize = worldSize;
        schedule.partition = std::move(partition);
        schedule.op = op;
        schedule.algorithm = std::move(algorithm);
        schedule.programs.resize(static_cast<std::size_t>(worldSize));
        for (int rank = 0; rank < worldSize; ++rank) {
            schedule.programs[static_cast<std::size_t>(rank)].rank = rank;
        }
    }

    int allocateTag() { return nextTag++; }

    void addSend(int src, int dst, int tag, int block) {
        Instr instr;
        instr.kind = InstrKind::Send;
        instr.peer = dst;
        instr.tag = tag;
        instr.block = block;
        schedule.programs[static_cast<std::size_t>(src)].instrs.push_back(instr);
    }

    void addRecv(int rank, int peer, int tag, int block, RecvTarget target) {
        Instr instr;
        instr.kind = InstrKind::Recv;
        instr.peer = peer;
        instr.tag = tag;
        instr.block = block;
        instr.target = target;
        schedule.programs[static_cast<std::size_t>(rank)].instrs.push_back(instr);
    }

    void addReduce(int rank, int block, ReduceOp op) {
        Instr instr;
        instr.kind = InstrKind::Reduce;
        instr.block = block;
        instr.op = op;
        schedule.programs[static_cast<std::size_t>(rank)].instrs.push_back(instr);
    }

    void addScale(int rank, int block, Float factor) {
        Instr instr;
        instr.kind = InstrKind::Scale;
        instr.block = block;
        instr.factor = factor;
        schedule.programs[static_cast<std::size_t>(rank)].instrs.push_back(instr);
    }

    void finalizeAverage(int worldSize) {
        if (schedule.op != ReduceOp::Avg) {
            return;
        }
        const Float factor = Float{1.0} / static_cast<Float>(worldSize);
        const int blocks = schedule.partition.blockCount();
        for (int rank = 0; rank < worldSize; ++rank) {
            for (int block = 0; block < blocks; ++block) {
                addScale(rank, block, factor);
            }
        }
    }
};

ReduceOp combineOperator(ReduceOp op) {
    return op == ReduceOp::Avg ? ReduceOp::Sum : op;
}

void emitRingAllReduce(ScheduleBuilder& builder, const std::vector<int>& group,
                       const Partition& partition, ReduceOp combineOp,
                       const std::vector<int>* homeOverride) {
    const int participants = static_cast<int>(group.size());
    const int blocks = partition.blockCount();
    if (participants <= 1 || blocks == 0) {
        return;
    }

    auto homeOf = [&](int block) -> int {
        int home = homeOverride != nullptr
                       ? (*homeOverride)[static_cast<std::size_t>(block)]
                       : partition.blocks[static_cast<std::size_t>(block)].home;
        if (home < 0 || home >= participants) {
            throw ScheduleError("ring schedule: block home index out of range");
        }
        return home;
    };

    // Reduce-Scatter: every micro-block circulates clockwise through all
    // participants for participants-1 hops; each receiver folds the incoming
    // partial into its accumulator in fixed hop order.
    for (int block = 0; block < blocks; ++block) {
        const int home = homeOf(block);
        for (int hop = 0; hop < participants - 1; ++hop) {
            const int src = group[(home + hop) % participants];
            const int dst = group[(home + hop + 1) % participants];
            const int tag = builder.allocateTag();
            builder.addSend(src, dst, tag, block);
            builder.addRecv(dst, src, tag, block, RecvTarget::Scratch);
            builder.addReduce(dst, block, combineOp);
        }
    }

    // All-Gather: the fully reduced block at its final owner circulates the
    // same ring direction until every participant holds it.  Receives
    // overwrite the accumulator with the finalized payload.
    for (int block = 0; block < blocks; ++block) {
        const int home = homeOf(block);
        const int ownerPosition = (home + participants - 1) % participants;
        for (int hop = 0; hop < participants - 1; ++hop) {
            const int src = group[(ownerPosition + hop) % participants];
            const int dst = group[(ownerPosition + hop + 1) % participants];
            const int tag = builder.allocateTag();
            builder.addSend(src, dst, tag, block);
            builder.addRecv(dst, src, tag, block, RecvTarget::Accumulator);
        }
    }
}

void emitTreeReduce(ScheduleBuilder& builder, const std::vector<int>& order,
                    const std::vector<int>& blockIds, ReduceOp combineOp) {
    const int positions = static_cast<int>(order.size());
    if (positions <= 1 || blockIds.empty()) {
        return;
    }
    for (int block : blockIds) {
        // Descending position order guarantees every child edge is emitted
        // before the edge carrying the node's accumulated result upward.
        for (int position = positions - 1; position >= 1; --position) {
            const int child = order[static_cast<std::size_t>(position)];
            const int parent = order[static_cast<std::size_t>((position - 1) / 2)];
            const int tag = builder.allocateTag();
            builder.addSend(child, parent, tag, block);
            builder.addRecv(parent, child, tag, block, RecvTarget::Scratch);
            builder.addReduce(parent, block, combineOp);
        }
    }
}

void emitTreeBroadcast(ScheduleBuilder& builder, const std::vector<int>& order,
                        const std::vector<int>& blockIds) {
    const int positions = static_cast<int>(order.size());
    if (positions <= 1 || blockIds.empty()) {
        return;
    }
    for (int block : blockIds) {
        // Ascending position order emits parent edges before child edges.
        for (int position = 1; position < positions; ++position) {
            const int parent = order[static_cast<std::size_t>((position - 1) / 2)];
            const int child = order[static_cast<std::size_t>(position)];
            const int tag = builder.allocateTag();
            builder.addSend(parent, child, tag, block);
            builder.addRecv(child, parent, tag, block, RecvTarget::Accumulator);
        }
    }
}

std::vector<int> allBlockIds(const Partition& partition) {
    std::vector<int> ids(static_cast<std::size_t>(partition.blockCount()));
    std::iota(ids.begin(), ids.end(), 0);
    return ids;
}

}  // namespace

Schedule buildRingAllReduce(const Partition& partition, int worldSize, ReduceOp op) {
    if (worldSize <= 0) {
        throw DdpError("buildRingAllReduce: worldSize must be positive");
    }
    if (partition.shardCount != worldSize) {
        throw DdpError("buildRingAllReduce: partition shard count must equal world size");
    }
    ScheduleBuilder builder(worldSize, partition, op, "ring-allreduce");
    std::vector<int> group(static_cast<std::size_t>(worldSize));
    std::iota(group.begin(), group.end(), 0);
    emitRingAllReduce(builder, group, builder.schedule.partition, combineOperator(op), nullptr);
    builder.finalizeAverage(worldSize);
    if (!validateSchedulePairing(builder.schedule)) {
        throw ScheduleError("buildRingAllReduce: internal pairing validation failed");
    }
    return std::move(builder.schedule);
}

Schedule buildDoubleTreeAllReduce(const Partition& partition, int worldSize, ReduceOp op) {
    if (worldSize <= 0) {
        throw DdpError("buildDoubleTreeAllReduce: worldSize must be positive");
    }
    if (partition.shardCount != worldSize) {
        throw DdpError("buildDoubleTreeAllReduce: partition shard count must equal world size");
    }
    ScheduleBuilder builder(worldSize, partition, op, "double-binary-tree-allreduce");

    std::vector<int> orderZero(static_cast<std::size_t>(worldSize));
    std::iota(orderZero.begin(), orderZero.end(), 0);
    std::vector<int> orderOne(static_cast<std::size_t>(worldSize));
    for (int position = 0; position < worldSize; ++position) {
        orderOne[static_cast<std::size_t>(position)] = worldSize - 1 - position;
    }

    const int blocks = partition.blockCount();
    const int middle = blocks / 2;
    std::vector<int> treeZeroBlocks;
    std::vector<int> treeOneBlocks;
    treeZeroBlocks.reserve(static_cast<std::size_t>(middle));
    treeOneBlocks.reserve(static_cast<std::size_t>(blocks - middle));
    for (int block = 0; block < middle; ++block) {
        treeZeroBlocks.push_back(block);
    }
    for (int block = middle; block < blocks; ++block) {
        treeOneBlocks.push_back(block);
    }

    const ReduceOp combineOp = combineOperator(op);
    emitTreeReduce(builder, orderZero, treeZeroBlocks, combineOp);
    emitTreeBroadcast(builder, orderZero, treeZeroBlocks);
    emitTreeReduce(builder, orderOne, treeOneBlocks, combineOp);
    emitTreeBroadcast(builder, orderOne, treeOneBlocks);

    builder.finalizeAverage(worldSize);
    if (!validateSchedulePairing(builder.schedule)) {
        throw ScheduleError("buildDoubleTreeAllReduce: internal pairing validation failed");
    }
    return std::move(builder.schedule);
}

Schedule buildBinaryTreeAllReduce(const Partition& partition,
                                  const std::vector<int>& orderedRanks,
                                  ReduceOp op) {
    const int worldSize = partition.shardCount;
    if (worldSize <= 0 || static_cast<int>(orderedRanks.size()) != worldSize) {
        throw DdpError("buildBinaryTreeAllReduce: orderedRanks must permute all ranks");
    }
    std::vector<int> sorted = orderedRanks;
    std::sort(sorted.begin(), sorted.end());
    for (int rank = 0; rank < worldSize; ++rank) {
        if (sorted[static_cast<std::size_t>(rank)] != rank) {
            throw DdpError("buildBinaryTreeAllReduce: orderedRanks must be a permutation of 0..N-1");
        }
    }

    ScheduleBuilder builder(worldSize, partition, op, "binary-tree-allreduce");
    const std::vector<int> blocks = allBlockIds(partition);
    const ReduceOp combineOp = combineOperator(op);
    emitTreeReduce(builder, orderedRanks, blocks, combineOp);
    emitTreeBroadcast(builder, orderedRanks, blocks);
    builder.finalizeAverage(worldSize);
    if (!validateSchedulePairing(builder.schedule)) {
        throw ScheduleError("buildBinaryTreeAllReduce: internal pairing validation failed");
    }
    return std::move(builder.schedule);
}

Schedule buildHierarchicalAllReduce(const Partition& partition,
                                     const NodeTopology& topology,
                                     ReduceOp op) {
    if (topology.worldSize <= 0 || topology.nodes.empty()) {
        throw DdpError("buildHierarchicalAllReduce: invalid topology");
    }
    if (partition.shardCount != topology.worldSize) {
        throw DdpError("buildHierarchicalAllReduce: partition shard count must equal topology world size");
    }
    if (static_cast<int>(topology.leaders.size()) != static_cast<int>(topology.nodes.size())) {
        throw DdpError("buildHierarchicalAllReduce: leader list mismatch");
    }

    ScheduleBuilder builder(topology.worldSize, partition, op, "hierarchical-allreduce");
    const ReduceOp combineOp = combineOperator(op);
    const std::vector<int> blocks = allBlockIds(partition);

    // Phase 1: intra-node fixed-tree reduction to each node leader.
    for (const std::vector<int>& members : topology.nodes) {
        emitTreeReduce(builder, members, blocks, combineOp);
    }

    // Phase 2: inter-node Ring AllReduce among leaders.  Reuse the shared
    // micro-block stream with a balanced home assignment over leader count.
    const int leaders = static_cast<int>(topology.leaders.size());
    std::vector<int> homeOverride(static_cast<std::size_t>(partition.blockCount()), 0);
    if (partition.blockCount() > 0 && leaders > 0) {
        for (int block = 0; block < partition.blockCount(); ++block) {
            homeOverride[static_cast<std::size_t>(block)] =
                static_cast<int>(static_cast<std::uint64_t>(block) *
                                 static_cast<std::uint64_t>(leaders) /
                                 static_cast<std::uint64_t>(partition.blockCount()));
        }
    }
    emitRingAllReduce(builder, topology.leaders, builder.schedule.partition,
                      combineOp, &homeOverride);

    // Phase 3: intra-node fixed-tree broadcast from leaders to members.
    for (const std::vector<int>& members : topology.nodes) {
        emitTreeBroadcast(builder, members, blocks);
    }

    builder.finalizeAverage(topology.worldSize);
    if (!validateSchedulePairing(builder.schedule)) {
        throw ScheduleError("buildHierarchicalAllReduce: internal pairing validation failed");
    }
    return std::move(builder.schedule);
}

}  // namespace ddp
