#include <cstdint>
#include <iostream>

#include <sccp/sccp.hpp>

namespace {

// Builds a loop with two header phis:
//   * phiX is loop-invariant (its back edge feeds its own value), so SCCP
//     keeps it constant even though the loop executes;
//   * phiI is a genuine induction variable, which correctly degrades to
//     Bottom because Wegman-Zadeck SCCP does not unroll loops.
sccp::CFG buildProgram() {
    sccp::CFG cfg;
    const sccp::Id entry = cfg.addBlock("entry");
    const sccp::Id header = cfg.addBlock("header");
    const sccp::Id latch = cfg.addBlock("latch");
    const sccp::Id exitBlock = cfg.addBlock("exit");

    const sccp::Id zero = cfg.makeConst(sccp::Ty::i32, 0);
    const sccp::Id one = cfg.makeConst(sccp::Ty::i32, 1);
    const sccp::Id seven = cfg.makeConst(sccp::Ty::i32, 7);
    const sccp::Id limit = cfg.makeConst(sccp::Ty::i32, 4);
    cfg.setJump(entry, header);

    const sccp::Id phiX = cfg.addPhi(header, sccp::Ty::i32, "x");
    const sccp::Id phiI = cfg.addPhi(header, sccp::Ty::i32, "i");
    const sccp::Id cond =
        cfg.addInst(header, sccp::Ty::i1, sccp::Op::Slt, phiI, limit);
    cfg.setBranch(header, cond, latch, exitBlock);

    const sccp::Id nextI = cfg.addInst(
        latch, sccp::Ty::i32, sccp::Op::Add, phiI, one);
    cfg.setJump(latch, header);

    cfg.addPhiInput(phiX, entry, seven);
    cfg.addPhiInput(phiX, latch, phiX);
    cfg.addPhiInput(phiI, entry, zero);
    cfg.addPhiInput(phiI, latch, nextI);

    cfg.setReturn(exitBlock, phiX);
    return cfg;
}

}  // namespace

int main() {
    sccp::CFG cfg = buildProgram();

    sccp::Engine engine(cfg);
    engine.run();
    const sccp::FoldResult result = engine.result();

    std::cout << "constants proven:\n";
    for (const auto &[id, value] : result.constants) {
        std::cout << "  %" << id << " (" << cfg.value(id).name << ") = "
                  << value << '\n';
    }
    std::cout << "folded branches: " << result.foldedBranches.size()
              << '\n';
    std::cout << "unreachable blocks: " << result.unreachableBlocks.size()
              << '\n';
    std::cout << "lattice transitions observed: "
              << engine.transitions().size() << '\n';

    const sccp::ApplyStats stats = sccp::applySccp(cfg, result);
    std::cout << "applied: " << stats.constantsMaterialized
              << " constants, " << stats.branchesFolded
              << " folded branches, " << stats.blocksRemoved
              << " dead blocks\n";
    return 0;
}
