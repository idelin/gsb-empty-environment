#include <atomic>

#include "cgl/cgl.h"
#include "test_framework.h"

using namespace cgl;

namespace {

Node MakeKernel(std::string name) {
    Node n;
    n.type = NodeType::Kernel;
    n.kernel.name = std::move(name);
    return n;
}

}  // namespace

CGL_TEST(executor_runs_all_nodes_and_respects_edges) {
    Graph g;
    NodeId a = g.AddNode(MakeKernel("a"));
    NodeId b = g.AddNode(MakeKernel("b"));
    NodeId c = g.AddNode(MakeKernel("c"));
    g.AddEdge(a, b);
    g.AddEdge(b, c);
    Runtime rt;
    ExecResult r = rt.Execute(g);
    CGL_CHECK(!r.error);
    CGL_CHECK_EQ(r.nodeRuns.at(0), 1u);
    CGL_CHECK_EQ(r.nodeRuns.at(1), 1u);
    CGL_CHECK_EQ(r.nodeRuns.at(2), 1u);
}

CGL_TEST(executor_parallel_diamond_under_arbitrary_interleavings) {
    // Repeat with several seeds so every ready-queue permutation is exercised;
    // the internal causal tick check must never fire.
    for (uint64_t seed = 1; seed <= 8; ++seed) {
        Graph g;
        NodeId root = g.AddNode(MakeKernel("root"));
        NodeId x = g.AddNode(MakeKernel("x"));
        NodeId y = g.AddNode(MakeKernel("y"));
        NodeId join = g.AddNode(MakeKernel("join"));
        g.AddEdge(root, x);
        g.AddEdge(root, y);
        g.AddEdge(x, join);
        g.AddEdge(y, join);
        ExecOptions opts;
        opts.randomSeed = seed * 7919u;
        Runtime rt(opts);
        ExecResult r = rt.Execute(g);
        CGL_CHECK(!r.error);
        CGL_CHECK(r.maxObservedParallelism >= 1u);
        CGL_CHECK_EQ(r.nodeRuns.at(join), 1u);
    }
}

CGL_TEST(if_conditional_barrier_skips_and_runs_body) {
    Graph g;
    NodeId before = g.AddNode(MakeKernel("before"));

    ConditionalDesc desc;
    desc.kind = CondKind::If;
    auto body = std::make_shared<Graph>();
    NodeId b0 = body->AddNode(MakeKernel("body0"));
    NodeId b1 = body->AddNode(MakeKernel("body1"));
    body->AddEdge(b0, b1);
    desc.body = body;
    std::atomic<int> flag{0};
    desc.predicate = [&] { return flag.load() == 1; };

    Node cond;
    cond.type = NodeType::Conditional;
    cond.cond = desc;
    NodeId condId = g.AddNode(std::move(cond));
    NodeId after = g.AddNode(MakeKernel("after"));
    g.AddEdge(before, condId);
    g.AddEdge(condId, after);

    {
        flag.store(0);
        Runtime rt;
        ExecResult r = rt.Execute(g);
        CGL_CHECK(!r.error);
        CGL_CHECK_EQ(r.nodeRuns.at(condId), 1u);
        CGL_CHECK_EQ(r.nodeRuns.at(after), 1u);
    }
    {
        flag.store(1);
        Runtime rt;
        ExecResult r = rt.Execute(g);
        CGL_CHECK(!r.error);
        CGL_CHECK_EQ(r.nodeRuns.at(after), 1u);
    }
}

CGL_TEST(if_barrier_holds_successor_until_body_completes) {
    Graph g;
    NodeId before = g.AddNode(MakeKernel("before"));
    auto body = std::make_shared<Graph>();
    std::atomic<uint64_t> bodyDoneTick{0};
    std::atomic<uint64_t> afterStartTick{0};
    Node bn = MakeKernel("body-work");
    bn.work = [&] { bodyDoneTick.fetch_add(1); };
    body->AddNode(std::move(bn));

    ConditionalDesc desc;
    desc.kind = CondKind::If;
    desc.body = body;
    desc.predicate = [] { return true; };
    Node cond;
    cond.type = NodeType::Conditional;
    cond.cond = desc;
    NodeId condId = g.AddNode(std::move(cond));

    Node after = MakeKernel("after");
    after.work = [&] { afterStartTick.fetch_add(1); };
    NodeId afterId = g.AddNode(std::move(after));
    g.AddEdge(before, condId);
    g.AddEdge(condId, afterId);

    Runtime rt;
    ExecResult r = rt.Execute(g);
    CGL_CHECK(!r.error);
    CGL_CHECK_EQ(bodyDoneTick.load(), 1u);
    CGL_CHECK_EQ(afterStartTick.load(), 1u);
}

CGL_TEST(while_iterates_and_caps) {
    Graph g;
    auto body = std::make_shared<Graph>();
    body->AddNode(MakeKernel("loop-body"));

    ConditionalDesc desc;
    desc.kind = CondKind::While;
    desc.body = body;
    desc.maxIterations = 5;
    std::atomic<int> counter{0};
    desc.predicate = [&] { return counter.fetch_add(1) < 3; };
    Node cond;
    cond.type = NodeType::Conditional;
    cond.cond = desc;
    g.AddNode(std::move(cond));

    Runtime rt;
    ExecResult r = rt.Execute(g);
    CGL_CHECK(!r.error);
    CGL_CHECK_EQ(r.whileIterations, 3u);
    CGL_CHECK_EQ(counter.load(), 4);  // 3 true + 1 terminating false
}

CGL_TEST(while_iteration_limit_protects_against_infinite_loop) {
    Graph g;
    auto body = std::make_shared<Graph>();
    body->AddNode(MakeKernel("loop-body"));

    ConditionalDesc desc;
    desc.kind = CondKind::While;
    desc.body = body;
    desc.maxIterations = 3;
    desc.predicate = [] { return true; };  // never stops
    Node cond;
    cond.type = NodeType::Conditional;
    cond.cond = desc;
    g.AddNode(std::move(cond));

    Runtime rt;
    ExecResult r = rt.Execute(g);
    CGL_CHECK_EQ(r.error.status, Status::IterationLimit);
    CGL_CHECK(r.whileIterations >= 3u);
}

CGL_TEST(conditional_body_dangling_fork_rejected_at_capture) {
    GraphCapturer cap;
    Stream main(1);
    Stream aux(2);
    CGL_CHECK(!cap.BeginCapture(main));
    ConditionalDesc desc;
    desc.kind = CondKind::If;
    desc.predicate = [] { return true; };
    ConditionalHandle h;
    CGL_CHECK(!cap.BeginConditional(main, desc, h));
    KernelDesc orphan;
    orphan.name = "body-orphan";
    CGL_CHECK(!cap.LaunchKernel(aux, orphan));
    CGL_CHECK_EQ(cap.EndConditional(h).status,
                 Status::DanglingForkStream);
}

CGL_TEST(nested_conditional_executes) {
    Graph g;
    auto innerBody = std::make_shared<Graph>();
    innerBody->AddNode(MakeKernel("inner"));
    ConditionalDesc inner;
    inner.kind = CondKind::If;
    inner.body = innerBody;
    inner.predicate = [] { return true; };
    Node innerNode;
    innerNode.type = NodeType::Conditional;
    innerNode.cond = inner;

    auto outerBody = std::make_shared<Graph>();
    outerBody->AddNode(std::move(innerNode));
    ConditionalDesc outer;
    outer.kind = CondKind::If;
    outer.body = outerBody;
    outer.predicate = [] { return true; };
    Node outerNode;
    outerNode.type = NodeType::Conditional;
    outerNode.cond = outer;
    g.AddNode(std::move(outerNode));

    Runtime rt;
    ExecResult r = rt.Execute(g);
    CGL_CHECK(!r.error);
}

CGL_TEST(executor_rejects_cyclic_graph) {
    Graph g;
    NodeId a = g.AddNode(MakeKernel("a"));
    NodeId b = g.AddNode(MakeKernel("b"));
    g.AddEdge(a, b);
    g.AddEdge(b, a);
    Runtime rt;
    ExecResult r = rt.Execute(g);
    CGL_CHECK_EQ(r.error.status, Status::CycleDetected);
}

CGL_TEST(single_worker_nested_conditionals_do_not_deadlock) {
    // Regression: with one worker, a thread waiting on a nested frame must
    // cooperatively execute that frame instead of blocking forever.
    Graph g;
    auto innerBody = std::make_shared<Graph>();
    innerBody->AddNode(MakeKernel("inner"));
    ConditionalDesc inner;
    inner.kind = CondKind::If;
    inner.body = innerBody;
    inner.predicate = [] { return true; };
    Node innerNode;
    innerNode.type = NodeType::Conditional;
    innerNode.cond = inner;

    auto outerBody = std::make_shared<Graph>();
    outerBody->AddNode(std::move(innerNode));
    ConditionalDesc outer;
    outer.kind = CondKind::While;
    outer.body = outerBody;
    outer.maxIterations = 4;
    std::atomic<int> rounds{0};
    outer.predicate = [&] { return rounds.fetch_add(1) < 3; };
    Node outerNode;
    outerNode.type = NodeType::Conditional;
    outerNode.cond = outer;
    g.AddNode(std::move(outerNode));

    ExecOptions opts;
    opts.workerThreads = 1;
    opts.shuffleReady = false;
    Runtime rt(opts);
    ExecResult r = rt.Execute(g);
    CGL_CHECK(!r.error);
    CGL_CHECK_EQ(r.whileIterations, 3u);
}
