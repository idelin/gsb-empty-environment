#include "cgl/cgl.h"
#include "test_framework.h"

using namespace cgl;

namespace {

Node KernelNode(std::string name, StreamId stream = 1) {
    Node n;
    n.type = NodeType::Kernel;
    n.stream = stream;
    n.kernel.name = std::move(name);
    return n;
}

}  // namespace

CGL_TEST(hot_update_same_topology_parameter_refresh) {
    Graph running;
    NodeId a = running.AddNode(KernelNode("k"));
    MemcpyDesc m{100, 200, 64, MemcpyKind::HostToDevice};
    Node mn;
    mn.type = NodeType::Memcpy;
    mn.stream = 1;
    mn.memcpy = m;
    NodeId b = running.AddNode(std::move(mn));
    running.AddEdge(a, b);

    Graph updated;
    Node ka = KernelNode("k");
    ka.kernel.args.push_back(KernelArg{42});  // parameter change only
    updated.AddNode(std::move(ka));
    MemcpyDesc m2{100, 999, 64, MemcpyKind::HostToDevice};  // new src addr
    Node mn2;
    mn2.type = NodeType::Memcpy;
    mn2.stream = 1;
    mn2.memcpy = m2;
    NodeId b2 = updated.AddNode(std::move(mn2));
    updated.AddEdge(a, b2);

    UpdateResult r = GraphExecUpdate(running, updated);
    CGL_CHECK(!r.error);
    CGL_CHECK(r.isomorphic);
    CGL_CHECK_EQ(r.parameterChangedNodes.size(), 2u);
    CGL_CHECK_EQ(running.nodes[0].kernel.args.size(), 1u);
    CGL_CHECK_EQ(running.nodes[1].memcpy.srcAddr, 999u);
}

CGL_TEST(hot_update_node_type_change_rejected_with_diff) {
    Graph running;
    running.AddNode(KernelNode("k"));
    Graph updated;
    Node ev;
    ev.type = NodeType::EventRecord;
    ev.stream = 1;
    updated.AddNode(std::move(ev));

    UpdateResult r = GraphExecUpdate(running, updated);
    CGL_CHECK_EQ(r.error.status, Status::TopologyChanged);
    CGL_CHECK(!r.isomorphic);
    bool sawTypeChange = false;
    for (const auto& ch : r.changes) {
        if (ch.kind == DiffKind::NodeTypeChanged) sawTypeChange = true;
    }
    CGL_CHECK(sawTypeChange);
}

CGL_TEST(hot_update_edge_change_rejected_with_edge_diff) {
    Graph running;
    NodeId a = running.AddNode(KernelNode("a"));
    NodeId b = running.AddNode(KernelNode("b"));
    NodeId c = running.AddNode(KernelNode("c"));
    running.AddEdge(a, b);
    running.AddEdge(b, c);

    Graph updated;
    NodeId a2 = updated.AddNode(KernelNode("a"));
    NodeId b2 = updated.AddNode(KernelNode("b"));
    NodeId c2 = updated.AddNode(KernelNode("c"));
    updated.AddEdge(a2, b2);
    updated.AddEdge(b2, c2);
    updated.AddEdge(a2, c2);  // new dependency edge

    UpdateResult r = GraphExecUpdate(running, updated);
    CGL_CHECK_EQ(r.error.status, Status::TopologyChanged);
    bool sawEdgeAdded = false;
    for (const auto& ch : r.changes) {
        if (ch.kind == DiffKind::EdgeAdded && ch.a == a2 && ch.b == c2) {
            sawEdgeAdded = true;
        }
    }
    CGL_CHECK(sawEdgeAdded);
}

CGL_TEST(hot_update_node_count_change_rejected) {
    Graph running;
    running.AddNode(KernelNode("a"));
    Graph updated;
    updated.AddNode(KernelNode("a"));
    updated.AddNode(KernelNode("b"));
    UpdateResult r = GraphExecUpdate(running, updated);
    CGL_CHECK_EQ(r.error.status, Status::TopologyChanged);
    bool sawAdd = false;
    for (const auto& ch : r.changes) {
        if (ch.kind == DiffKind::NodeAdded) sawAdd = true;
    }
    CGL_CHECK(sawAdd);
}

CGL_TEST(hot_update_stream_assignment_change_rejected_with_diff) {
    Graph running;
    Node a = KernelNode("a", 1);
    running.AddNode(std::move(a));
    Graph updated;
    Node b = KernelNode("a", 2);
    updated.AddNode(std::move(b));
    UpdateResult r = GraphExecUpdate(running, updated);
    CGL_CHECK_EQ(r.error.status, Status::TopologyChanged);
    bool sawStream = false;
    for (const auto& ch : r.changes) {
        if (ch.kind == DiffKind::NodeStreamChanged) sawStream = true;
    }
    CGL_CHECK(sawStream);
}

CGL_TEST(hot_update_conditional_body_change_rejected) {
    auto build = [](std::size_t bodyNodes) {
        Graph g;
        auto body = std::make_shared<Graph>();
        for (std::size_t i = 0; i < bodyNodes; ++i) {
            body->AddNode(KernelNode("body"));
        }
        ConditionalDesc desc;
        desc.kind = CondKind::If;
        desc.body = body;
        Node cond;
        cond.type = NodeType::Conditional;
        cond.stream = 1;
        cond.cond = desc;
        g.AddNode(std::move(cond));
        return g;
    };
    Graph running = build(1);
    Graph updated = build(2);
    UpdateResult r = GraphExecUpdate(running, updated);
    CGL_CHECK_EQ(r.error.status, Status::TopologyChanged);
    bool sawBody = false;
    for (const auto& ch : r.changes) {
        if (ch.kind == DiffKind::ConditionalBodyChanged) sawBody = true;
    }
    CGL_CHECK(sawBody);
}

CGL_TEST(hot_update_refreshes_parameters_inside_conditional_body) {
    auto build = [](uint64_t arg) {
        Graph g;
        auto body = std::make_shared<Graph>();
        Node kn = KernelNode("body-k");
        kn.kernel.args.push_back(KernelArg{arg});
        body->AddNode(std::move(kn));
        ConditionalDesc desc;
        desc.kind = CondKind::If;
        desc.body = body;
        Node cond;
        cond.type = NodeType::Conditional;
        cond.stream = 1;
        cond.cond = desc;
        g.AddNode(std::move(cond));
        return g;
    };
    Graph running = build(1);
    Graph updated = build(7);
    UpdateResult r = GraphExecUpdate(running, updated);
    CGL_CHECK(!r.error);
    CGL_CHECK(r.isomorphic);
    CGL_CHECK_EQ(
        running.nodes[0].cond.body->nodes[0].kernel.args[0].value, 7u);
}

CGL_TEST(isomorphic_independent_of_node_ordering) {
    Graph a;
    NodeId a0 = a.AddNode(KernelNode("x"));
    NodeId a1 = a.AddNode(KernelNode("y"));
    a.AddEdge(a0, a1);
    Graph b;
    NodeId b0 = b.AddNode(KernelNode("y"));
    NodeId b1 = b.AddNode(KernelNode("x"));
    b.AddEdge(b1, b0);
    CGL_CHECK(Isomorphic(a, b));
}

CGL_TEST(clone_graph_deep_copies_conditional_body) {
    Graph g;
    auto body = std::make_shared<Graph>();
    body->AddNode(KernelNode("inner"));
    ConditionalDesc desc;
    desc.kind = CondKind::If;
    desc.body = body;
    Node cond;
    cond.type = NodeType::Conditional;
    cond.cond = desc;
    g.AddNode(std::move(cond));
    auto cloned = CloneGraph(g);
    CGL_CHECK(cloned->nodes[0].cond.body.get() !=
              g.nodes[0].cond.body.get());
    CGL_CHECK_EQ(cloned->nodes[0].cond.body->nodes.size(), 1u);
}
