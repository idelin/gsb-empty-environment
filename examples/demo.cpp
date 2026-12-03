#include "erofsmini/erofsmini.h"

#include <cstdio>
#include <vector>

using namespace erofsmini;

int main() {
    constexpr uint32_t kBlock = 1024;
    Options opts;
    opts.block_size = kBlock;
    opts.full_descriptors = false;

    ImageBuilder builder(opts);

    std::vector<uint8_t> compressed_cluster(kBlock);
    for (uint32_t i = 0; i < kBlock; ++i)
        compressed_cluster[i] = static_cast<uint8_t>("lz77-rle"[i % 8]);
    builder.addCluster(compressed_cluster.data());

    std::vector<uint8_t> hole(kBlock, 0);
    builder.addCluster(hole.data(), true);

    const char tail[] = "short inline tail (ztailpacking)";
    builder.addTail(reinterpret_cast<const uint8_t*>(tail), sizeof(tail) - 1);

    BuildResult image = builder.build();
    std::printf("image blocks: %u\n", image.total_blocks);

    ImageReader reader;
    if (!reader.open(image.device.get())) {
        std::fprintf(stderr, "open failed\n");
        return 1;
    }

    // Random read straddling the compressed cluster, the hole and the tail.
    uint64_t offset = kBlock - 8;
    std::vector<uint8_t> buf(16 + kBlock + sizeof(tail));
    size_t n = reader.pread(offset, buf.data(), buf.size());
    std::printf("pread@%llu returned %zu bytes; hole bytes are zero: %d\n",
                static_cast<unsigned long long>(offset), n,
                buf[8 + 123] == 0);
    return 0;
}
