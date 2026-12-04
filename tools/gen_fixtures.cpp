// Generates a corpus of spec-conformant and malformed SPIR-V fixtures into a
// directory (default: ./fixtures). Used by the CLI end-to-end smoke test and
// handy for manual admission checks.

#include "spv_scenarios.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>

namespace {

void writeFixture(const std::string& directory, const std::string& name,
                  const std::vector<std::uint8_t>& bytes) {
    std::string path = directory + "/" + name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        std::cerr << "failed to write " << path << "\n";
        std::exit(2);
    }
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    std::cout << "wrote " << path << " (" << bytes.size() << " bytes)\n";
}

template <typename BuilderFn>
void generate(const std::string& directory, const std::string& name,
              BuilderFn build) {
    spvtest::SpvBuilder builder;
    build(builder);
    writeFixture(directory, name, builder.bytesLittleEndian());
}

} // namespace

int main(int argc, char** argv) {
    std::string directory = argc > 1 ? argv[1] : "fixtures";
    mkdir(directory.c_str(), 0755);

    generate(directory, "valid_canonical.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildCanonicalValid(b); });
    generate(directory, "valid_minimal.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildMinimalValid(b); });
    generate(directory, "valid_access_chain.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildAccessChainValid(b); });

    generate(directory, "bad_magic.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildBadMagic(b); });
    {
        spvtest::SpvBuilder b(0x00020000u);
        spvtest::buildBadVersion(b);
        writeFixture(directory, "bad_version.spv", b.bytesLittleEndian());
    }
    generate(directory, "bound_too_large.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildBoundTooLarge(b); });
    generate(directory, "wordcount_zero.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildWordCountZero(b); });
    generate(directory, "truncated.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildTruncatedInstruction(b); });
    generate(directory, "cycle_self.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildCycleSelf(b); });
    generate(directory, "cycle_struct_pointer.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildCycleStructPointer(b); });
    generate(directory, "merge_not_label.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildSelectionMergeNonLabel(b); });
    generate(directory, "merge_placement.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildMergePlacementViolation(b); });
    generate(directory, "loop_bad_continue.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildLoopBadContinue(b); });
    generate(directory, "illegal_backedge.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildIllegalBackEdge(b); });
    generate(directory, "unreachable_block.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildUnreachableBlock(b); });
    generate(directory, "access_oob.spv",
             [](spvtest::SpvBuilder& b) { spvtest::buildAccessChainOob(b); });

    {
        spvtest::SpvBuilder b;
        spvtest::buildMinimalValid(b);
        std::vector<std::uint8_t> bytes = b.bytesLittleEndian();
        bytes.push_back(0x00); // break word alignment
        writeFixture(directory, "unaligned.spv", bytes);
    }

    return 0;
}
