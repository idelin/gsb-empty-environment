// Generates small synthetic PST NDB payloads (using the same contract as the
// unit tests) for manual CLI demonstration and engine integration checks.
//
// Usage: pst_ndb_gen_samples [output-directory]   (default: examples)

#include "pst_builder.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

using psttest::BlockHandle;
using psttest::BuiltImage;
using psttest::NbtNode;
using psttest::PstBuilder;

void writeImage(const std::string& directory, const std::string& name,
                const BuiltImage& image) {
    const std::string path = directory + "/" + name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        std::cerr << "cannot write " << path << '\n';
        std::exit(2);
    }
    out.write(reinterpret_cast<const char*>(image.bytes.data()),
              static_cast<std::streamsize>(image.bytes.size()));
    std::cout << "wrote " << path << " (" << image.bytes.size()
              << " bytes)\n";
}

BuiltImage validUnicode() {
    PstBuilder builder = PstBuilder::unicode();
    BlockHandle d1 = builder.writeDataBlock(1001, "PSTDAT-sample-one");
    BlockHandle d2 = builder.writeDataBlock(1002, "PSTDAT-sample-two");
    BlockHandle d3 = builder.writeDataBlock(1003, "PSTDAT-sample-three");
    builder.buildNbt(std::vector<NbtNode>{
        {0x21, d1}, {0x22, d2}, {0x23, d3}});
    builder.buildBbt(std::vector<BlockHandle>{d1, d2, d3});
    return builder.finish();
}

BuiltImage validXxTree() {
    PstBuilder builder = PstBuilder::unicode();
    BlockHandle c1 = builder.writeDataBlock(2001, "sample-X-A1");
    BlockHandle c2 = builder.writeDataBlock(2002, "sample-X-A2");
    BlockHandle x1 = builder.writeXBlock(3001, {c1, c2});
    BlockHandle c3 = builder.writeDataBlock(2003, "sample-X-B1");
    BlockHandle c4 = builder.writeDataBlock(2004, "sample-X-B2");
    BlockHandle x2 = builder.writeXBlock(3002, {c3, c4});
    BlockHandle xx = builder.writeXXBlock(4001, {x1, x2});
    builder.buildNbt(std::vector<NbtNode>{{0x201, c1}, {0x202, c3}});
    builder.buildBbt(std::vector<BlockHandle>{c1, c2, c3, c4, x1, x2, xx});
    return builder.finish();
}

BuiltImage malformedKeyOrder() {
    BuiltImage image = validUnicode();
    const psttest::PageInfo* leaf = image.findPage(0, 0);
    if (leaf != nullptr) {
        image.setId(leaf->off + 2ull * leaf->cbEnt, 0x01ull);
    }
    return image;
}

BuiltImage malformedIndirectCycle() {
    BuiltImage image = validXxTree();
    const BlockHandle* xx = image.block(4001);
    const BlockHandle* x1 = image.block(3001);
    if (xx != nullptr && x1 != nullptr) {
        image.setId(x1->off + 8, xx->bid);
        image.setId(x1->off + 16, xx->off);
    }
    return image;
}

BuiltImage malformedDanglingBid() {
    BuiltImage image = validXxTree();
    const BlockHandle* xx = image.block(4001);
    if (xx != nullptr) {
        image.setId(xx->off + 8, 0xDEADBEEFDEADBEEFull);
    }
    return image;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string directory = (argc >= 2) ? argv[1] : "examples";
    writeImage(directory, "sample_valid_unicode.pst", validUnicode());
    writeImage(directory, "sample_valid_xxblock.pst", validXxTree());
    writeImage(directory, "sample_malformed_key_order.pst",
               malformedKeyOrder());
    writeImage(directory, "sample_malformed_indirect_cycle.pst",
               malformedIndirectCycle());
    writeImage(directory, "sample_malformed_dangling_bid.pst",
               malformedDanglingBid());
    return 0;
}
