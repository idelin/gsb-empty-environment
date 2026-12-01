#include <cstddef>
#include <map>
#include <set>
#include <vector>

#include "ddp_comm/ddp_comm.hpp"
#include "test_framework.hpp"
#include "test_util.hpp"

using namespace ddp;
using namespace ddp_test;

TEST_CASE(deterministic_trace_pairs_and_buffer_bounds) {
    const int ranks = 6;
    const std::size_t length = 512;
    const std::size_t chunk = 13;
    const Partition partition = makePartition(length, ranks, chunk);
    const TensorSet inputs = ddp_test::randomInputs(ranks, length, 606U);
    const Schedule schedule = buildRingAllReduce(partition, ranks, ReduceOp::Sum);

    DeterministicConfig config;
    config.capacityBytes = 256;
    config.maxMessages = 2;
    config.halfDuplex = true;
    const DeterministicResult result = runDeterministic(schedule, inputs, config);

    std::map<int, int> sendBytesByTag;
    std::map<int, int> recvBytesByTag;
    std::set<int> tags;
    for (const TraceEvent& event : result.trace) {
        tags.insert(event.tag);
        CHECK(event.edgeQueuedBytes <= config.capacityBytes);
        CHECK(event.edgeQueuedMessages <= config.maxMessages);
        if (event.kind == InstrKind::Send) {
            CHECK(sendBytesByTag.find(event.tag) == sendBytesByTag.end());
            sendBytesByTag[event.tag] = static_cast<int>(event.bytes);
        } else {
            CHECK(recvBytesByTag.find(event.tag) == recvBytesByTag.end());
            recvBytesByTag[event.tag] = static_cast<int>(event.bytes);
        }
    }
    CHECK_EQ(sendBytesByTag.size(), recvBytesByTag.size());
    CHECK_EQ(static_cast<int>(tags.size()), schedule.transferCount());
    for (const auto& entry : sendBytesByTag) {
        auto recv = recvBytesByTag.find(entry.first);
        CHECK(recv != recvBytesByTag.end());
        CHECK_EQ(entry.second, recv->second);
    }
    CHECK_EQ(result.stats.messagesSent, static_cast<std::uint64_t>(schedule.transferCount()));
    CHECK_EQ(result.stats.messagesRecv, static_cast<std::uint64_t>(schedule.transferCount()));
    CHECK(result.rounds > 0);
}

TEST_CASE(deterministic_runs_are_identical_including_trace) {
    const int ranks = 4;
    const Partition partition = makePartition(200, ranks, 7);
    const TensorSet inputs = ddp_test::randomInputs(ranks, 200, 808U);
    const Schedule ring = buildRingAllReduce(partition, ranks, ReduceOp::Avg);
    const Schedule tree = buildDoubleTreeAllReduce(partition, ranks, ReduceOp::Sum);

    for (const Schedule* schedule : {&ring, &tree}) {
        const DeterministicResult first = runDeterministic(*schedule, inputs);
        const DeterministicResult second = runDeterministic(*schedule, inputs);
        CHECK_EQ(first.trace.size(), second.trace.size());
        CHECK_EQ(first.rounds, second.rounds);
        for (std::size_t rank = 0; rank < inputs.size(); ++rank) {
            CHECK(bitwiseEqual(first.outputs[rank], second.outputs[rank]));
        }
        for (std::size_t i = 0; i < first.trace.size(); ++i) {
            const TraceEvent& a = first.trace[i];
            const TraceEvent& b = second.trace[i];
            CHECK_EQ(a.round, b.round);
            CHECK_EQ(a.rank, b.rank);
            CHECK_EQ(a.kind, b.kind);
            CHECK_EQ(a.peer, b.peer);
            CHECK_EQ(a.tag, b.tag);
            CHECK_EQ(a.block, b.block);
        }
    }
}

TEST_CASE(deterministic_detects_cyclic_deadlock) {
    const int ranks = 2;
    const Partition partition = makePartition(2, ranks, 1);
    const TensorSet inputs = ddp_test::randomInputs(ranks, 2, 1U);

    // Both ranks only wait for a receive that no one ever sends: a cyclic
    // wait with zero progress must be reported as DeadlockError.
    Schedule broken;
    broken.worldSize = ranks;
    broken.algorithm = "broken";
    broken.partition = partition;
    broken.programs.resize(static_cast<std::size_t>(ranks));
    broken.programs[0].rank = 0;
    broken.programs[1].rank = 1;
    Instr recvAtZero;
    recvAtZero.kind = InstrKind::Recv;
    recvAtZero.peer = 1;
    recvAtZero.tag = 100;
    recvAtZero.block = 0;
    broken.programs[0].instrs.push_back(recvAtZero);
    Instr recvAtOne;
    recvAtOne.kind = InstrKind::Recv;
    recvAtOne.peer = 0;
    recvAtOne.tag = 100;
    recvAtOne.block = 0;
    broken.programs[1].instrs.push_back(recvAtOne);

    CHECK_THROWS(runDeterministic(broken, inputs), DeadlockError);
}

TEST_CASE(deterministic_rejects_undersized_capacity) {
    const Partition partition = makePartition(64, 4, 16);  // blocks of 64 bytes
    const TensorSet inputs = ddp_test::randomInputs(4, 64, 3U);
    const Schedule schedule = buildRingAllReduce(partition, 4, ReduceOp::Sum);
    DeterministicConfig config;
    config.capacityBytes = 32;  // smaller than a 64-byte block
    CHECK_THROWS(runDeterministic(schedule, inputs, config), DdpError);
}

TEST_CASE(deterministic_half_duplex_completes_for_all_protocols) {
    const int ranks = 6;
    const NodeTopology topology = NodeTopology::makeUniform(ranks, 3);
    const Partition partition = makePartition(300, ranks, 9);
    const TensorSet inputs = ddp_test::randomInputs(ranks, 300, 909U);

    DeterministicConfig config;
    config.capacityBytes = 128;
    config.maxMessages = 1;
    config.halfDuplex = true;

    for (const Schedule& schedule : {
             buildRingAllReduce(partition, ranks, ReduceOp::Sum),
             buildDoubleTreeAllReduce(partition, ranks, ReduceOp::Avg),
             buildHierarchicalAllReduce(partition, topology, ReduceOp::Max)}) {
        const DeterministicResult result = runDeterministic(schedule, inputs, config);
        const std::vector<Float> reference = referenceAllReduce(inputs, schedule.op);
        for (int rank = 0; rank < ranks; ++rank) {
            CHECK(tensorsNear(result.outputs[static_cast<std::size_t>(rank)], reference,
                              1.0e-4F));
        }
    }
}
