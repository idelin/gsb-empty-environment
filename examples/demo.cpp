// End-to-end walkthrough: multi-stream capture -> reduction -> minimum
// stream/event compile -> conditional execution -> hot update.
#include <cstdio>

#include "cgl/cgl.h"

using namespace cgl;

int main() {
    // 1. Capture a fork/join pattern across two streams.
    GraphCapturer cap;
    Stream main(1);
    Stream aux(2);
    Event ev(1);
    if (auto st = cap.BeginCapture(main)) {
        std::printf("capture failed: %s\n", st.message.c_str());
        return 1;
    }
    KernelDesc root;
    root.name = "root";
    cap.LaunchKernel(main, root);
    cap.EventRecord(main, ev);
    cap.StreamWaitEvent(aux, ev);
    KernelDesc work;
    work.name = "aux-work";
    cap.LaunchKernel(aux, work);
    cap.EventRecord(aux, ev);
    cap.StreamWaitEvent(main, ev);
    KernelDesc after;
    after.name = "after-join";
    cap.LaunchKernel(main, after);

    std::shared_ptr<Graph> captured;
    if (auto st = cap.EndCapture(captured)) {
        std::printf("end capture failed: %s\n", st.message.c_str());
        return 1;
    }
    std::printf("captured: %zu nodes, %zu edges\n",
                captured->nodes.size(), captured->EdgeCount());

    // 2. Transitive reduction + minimum stream/event compilation.
    CompiledPlan plan;
    if (auto st = CompilePlan(*captured, plan)) {
        std::printf("compile failed: %s\n", st.message.c_str());
        return 1;
    }
    std::printf("reduced edges: %zu, streams: %u, cross-stream events: %u\n",
                plan.graph->EdgeCount(), plan.streamCount, plan.eventCount);

    // 3. Execute the captured DAG.
    Runtime runtime;
    ExecResult run = runtime.Execute(*captured);
    if (run.error) {
        std::printf("execute failed: %s\n", run.error.message.c_str());
        return 1;
    }
    std::printf("executed %zu top-level nodes, max parallelism %u\n",
                run.nodeRuns.size(), run.maxObservedParallelism);

    // 4. Hot update with changed kernel parameters (same topology).
    Graph updatedGraph = *captured;
    updatedGraph.nodes[0].kernel.args.push_back(KernelArg{0xDEADBEEFull});
    UpdateResult ur = GraphExecUpdate(*captured, updatedGraph);
    std::printf("hot update: %s, changed nodes %zu\n",
                ur.error ? StatusName(ur.error.status) : "OK",
                ur.parameterChangedNodes.size());
    return 0;
}
