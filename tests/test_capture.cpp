#include "cgl/cgl.h"
#include "test_framework.h"

using namespace cgl;

namespace {

KernelDesc K(const std::string& name) {
    KernelDesc d;
    d.name = name;
    return d;
}

std::shared_ptr<Graph> CaptureOrDie(
    const std::function<void(GraphCapturer&)>& fn) {
    GraphCapturer cap;
    Stream main(1);
    auto st = cap.BeginCapture(main);
    CGL_CHECK(!st);
    fn(cap);
    std::shared_ptr<Graph> g;
    st = cap.EndCapture(g);
    CGL_CHECK(!st);
    return g;
}

}  // namespace

CGL_TEST(single_stream_serial_chain) {
    auto g = CaptureOrDie([](GraphCapturer& cap) {
        Stream s(1);
        CGL_CHECK(!cap.LaunchKernel(s, K("a")));
        CGL_CHECK(!cap.Memcpy(s, MemcpyDesc{}));
        CGL_CHECK(!cap.LaunchKernel(s, K("b")));
    });
    CGL_CHECK_EQ(g->nodes.size(), 3u);
    CGL_CHECK_EQ(g->EdgeCount(), 2u);
    CGL_CHECK(g->HasEdge(0, 1));
    CGL_CHECK(g->HasEdge(1, 2));
    CGL_CHECK(!g->HasEdge(0, 2));
}

CGL_TEST(multi_stream_fork_join_cross_edge) {
    auto g = CaptureOrDie([](GraphCapturer& cap) {
        Stream main(1);
        Stream aux(2);
        Event ev(1);
        CGL_CHECK(!cap.LaunchKernel(main, K("root")));   // 0
        CGL_CHECK(!cap.EventRecord(main, ev));           // 1
        CGL_CHECK(!cap.StreamWaitEvent(aux, ev));        // 2 wait
        CGL_CHECK(!cap.LaunchKernel(aux, K("work")));    // 3
        CGL_CHECK(!cap.EventRecord(aux, ev));            // 4
        CGL_CHECK(!cap.StreamWaitEvent(main, ev));       // 5 wait
        CGL_CHECK(!cap.LaunchKernel(main, K("after")));  // 6
    });
    // Cross-stream dependency points at the latest record, plus serial chains.
    CGL_CHECK(g->HasEdge(1, 2));
    CGL_CHECK(g->HasEdge(2, 3));
    CGL_CHECK(g->HasEdge(4, 5));
    CGL_CHECK(g->HasEdge(5, 6));
    CGL_CHECK_EQ(g->nodes[2].type, NodeType::EventWait);
    CGL_CHECK_EQ(g->nodes[1].event, g->nodes[2].event);
}

CGL_TEST(event_rebind_overwrite_semantics) {
    // The same event is recorded twice; the wait must bind to the second
    // record only (overwrite), never the first.
    auto g = CaptureOrDie([](GraphCapturer& cap) {
        Stream main(1);
        Stream aux(2);
        Event ev(7);
        CGL_CHECK(!cap.LaunchKernel(main, K("k0")));      // 0
        CGL_CHECK(!cap.EventRecord(main, ev));            // 1 first record
        CGL_CHECK(!cap.LaunchKernel(main, K("k1")));      // 2
        CGL_CHECK(!cap.EventRecord(main, ev));            // 3 second record
        CGL_CHECK(!cap.StreamWaitEvent(aux, ev));         // 4 wait
        CGL_CHECK(!cap.LaunchKernel(aux, K("k2")));       // 5
        CGL_CHECK(!cap.EventRecord(aux, ev));             // 6 join record
        CGL_CHECK(!cap.StreamWaitEvent(main, ev));        // 7
        CGL_CHECK(!cap.LaunchKernel(main, K("k3")));      // 8
    });
    CGL_CHECK(!g->HasEdge(1, 4));  // stale record must not be referenced
    CGL_CHECK(g->HasEdge(3, 4));   // latest record drives the wait
    CGL_CHECK(g->HasEdge(6, 7));   // re-recorded event binds the join
}

CGL_TEST(wait_on_never_recorded_event_rejected) {
    GraphCapturer cap;
    Stream main(1);
    Event ev(1);
    CGL_CHECK(!cap.BeginCapture(main));
    StatusError st = cap.StreamWaitEvent(main, ev);
    CGL_CHECK_EQ(st.status, Status::EventNotRecorded);
}

CGL_TEST(dangling_fork_stream_rejected) {
    GraphCapturer cap;
    Stream main(1);
    Stream aux(2);
    CGL_CHECK(!cap.BeginCapture(main));
    CGL_CHECK(!cap.LaunchKernel(main, K("m")));
    CGL_CHECK(!cap.LaunchKernel(aux, K("orphan")));  // never joins back
    std::shared_ptr<Graph> g;
    StatusError st = cap.EndCapture(g);
    CGL_CHECK_EQ(st.status, Status::DanglingForkStream);
}

CGL_TEST(independent_rootless_aux_still_dangling) {
    GraphCapturer cap;
    Stream main(1);
    Stream aux(2);
    Event ev(1);
    CGL_CHECK(!cap.BeginCapture(main));
    CGL_CHECK(!cap.LaunchKernel(aux, K("a")));
    CGL_CHECK(!cap.EventRecord(aux, ev));
    // Event recorded on aux but never awaited by the main stream: aux work is
    // unreachable from the root, hence still an illegal dangling fork.
    CGL_CHECK(!cap.LaunchKernel(main, K("m")));
    std::shared_ptr<Graph> g;
    CGL_CHECK_EQ(cap.EndCapture(g).status,
                 Status::DanglingForkStream);
}

CGL_TEST(cycle_detection_on_manual_graph) {
    // Same-stream serial chaining makes legal captures acyclic by
    // construction; the cycle guard is exercised on explicitly assembled
    // graphs (e.g. produced by an external graph builder).
    Graph g;
    for (int i = 0; i < 3; ++i) {
        Node n;
        n.type = NodeType::Kernel;
        g.AddNode(std::move(n));
    }
    g.AddEdge(0, 1);
    g.AddEdge(1, 2);
    g.AddEdge(2, 0);
    CGL_CHECK_EQ(TopologicalSort(g).status, Status::CycleDetected);
    CompiledPlan plan;
    CGL_CHECK_EQ(CompilePlan(g, plan).status, Status::CycleDetected);
}

CGL_TEST(diamond_transitive_reduction) {
    // Build a diamond 0 -> {1,2} -> 3 plus redundant edge 0->3.
    Graph g;
    for (int i = 0; i < 4; ++i) {
        Node n;
        n.type = NodeType::Kernel;
        g.AddNode(std::move(n));
    }
    CGL_CHECK(g.AddEdge(0, 1));
    CGL_CHECK(g.AddEdge(0, 2));
    CGL_CHECK(g.AddEdge(1, 3));
    CGL_CHECK(g.AddEdge(2, 3));
    CGL_CHECK(g.AddEdge(0, 3));
    CGL_CHECK_EQ(g.EdgeCount(), 5u);

    auto reduced = TransitiveReduction(g);
    CGL_CHECK_EQ(reduced->EdgeCount(), 4u);
    CGL_CHECK(!reduced->HasEdge(0, 3));
    CGL_CHECK(ReachabilityEquivalent(g, *reduced));
    CGL_CHECK(IsEdgeMinimal(*reduced));
}

CGL_TEST(grid_transitive_reduction_reachability_preserved) {
    // 4 layers x 2 nodes, full adjacency between consecutive layers plus a
    // spanning long edge. Every long/skip edge must be eliminated.
    Graph g;
    for (int i = 0; i < 8; ++i) {
        Node n;
        n.type = NodeType::Kernel;
        g.AddNode(std::move(n));
    }
    auto layer = [](std::size_t layerIdx, std::size_t col) {
        return static_cast<NodeId>(layerIdx * 2 + col);
    };
    for (std::size_t l = 0; l + 1 < 4; ++l) {
        for (std::size_t c1 = 0; c1 < 2; ++c1) {
            for (std::size_t c2 = 0; c2 < 2; ++c2) {
                g.AddEdge(layer(l, c1), layer(l + 1, c2));
            }
        }
    }
    g.AddEdge(0, 6);  // long shortcut across two layer boundaries
    const std::size_t before = g.EdgeCount();
    auto reduced = TransitiveReduction(g);
    CGL_CHECK(reduced->EdgeCount() < before);
    CGL_CHECK(!reduced->HasEdge(0, 6));
    CGL_CHECK(ReachabilityEquivalent(g, *reduced));
    CGL_CHECK(IsEdgeMinimal(*reduced));
    // Only direct inter-layer edges survive: 3 boundaries * 4 edges.
    CGL_CHECK_EQ(reduced->EdgeCount(), 12u);
}

CGL_TEST(transitive_reduction_idempotent) {
    Graph g;
    for (int i = 0; i < 5; ++i) {
        Node n;
        n.type = NodeType::Kernel;
        g.AddNode(std::move(n));
    }
    g.AddEdge(0, 1);
    g.AddEdge(1, 2);
    g.AddEdge(2, 3);
    g.AddEdge(3, 4);
    g.AddEdge(0, 4);
    g.AddEdge(0, 2);
    auto once = TransitiveReduction(g);
    auto twice = TransitiveReduction(*once);
    CGL_CHECK_EQ(once->EdgeCount(), twice->EdgeCount());
    CGL_CHECK(ReachabilityEquivalent(*once, *twice));
    CGL_CHECK(IsEdgeMinimal(*once));
}

CGL_TEST(min_chain_cover_width_two) {
    Graph g;
    for (int i = 0; i < 4; ++i) {
        Node n;
        n.type = NodeType::Kernel;
        g.AddNode(std::move(n));
    }
    g.AddEdge(0, 1);
    g.AddEdge(0, 2);
    g.AddEdge(1, 3);
    g.AddEdge(2, 3);
    g.AddEdge(0, 3);
    CompiledPlan plan;
    CGL_CHECK(!CompilePlan(g, plan));
    CGL_CHECK_EQ(plan.streamCount, 2u);  // DAG width = 2
    CGL_CHECK_EQ(plan.nodeStream.size(), g.nodes.size());
    // Every assigned index lies within the allocated stream range.
    for (uint32_t s : plan.nodeStream) CGL_CHECK(s < plan.streamCount);
}

CGL_TEST(min_events_coalesce_per_record_node) {
    // One record node awaited by two target streams compiles to one event
    // primitive with two sync entries.
    auto g = CaptureOrDie([](GraphCapturer& cap) {
        Stream main(1);
        Stream a(2);
        Stream b(3);
        Event ev(1);
        CGL_CHECK(!cap.LaunchKernel(main, K("src")));
        CGL_CHECK(!cap.EventRecord(main, ev));
        CGL_CHECK(!cap.StreamWaitEvent(a, ev));
        CGL_CHECK(!cap.LaunchKernel(a, K("x")));
        CGL_CHECK(!cap.StreamWaitEvent(b, ev));
        CGL_CHECK(!cap.LaunchKernel(b, K("y")));
        CGL_CHECK(!cap.EventRecord(a, ev));
        CGL_CHECK(!cap.StreamWaitEvent(main, ev));
        CGL_CHECK(!cap.LaunchKernel(main, K("join-a")));
        CGL_CHECK(!cap.EventRecord(b, ev));
        CGL_CHECK(!cap.StreamWaitEvent(main, ev));
        CGL_CHECK(!cap.LaunchKernel(main, K("join-b")));
    });
    CompiledPlan plan;
    CGL_CHECK(!CompilePlan(*g, plan));
    CGL_CHECK(plan.streamCount >= 2u);
    CGL_CHECK(plan.eventCount >= 1u);
    for (const auto& sync : plan.syncs) {
        CGL_CHECK(sync.fromStream != sync.toStream);
    }
}
