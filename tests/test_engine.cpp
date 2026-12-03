#include "erofsmini/erofsmini.h"
#include "erofsmini/lzcodec.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

using namespace erofsmini;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,      \
                         #cond);                                               \
        }                                                                      \
    } while (0)

struct Rng {
    uint32_t state;
    explicit Rng(uint32_t seed) : state(seed) {}
    uint32_t next() {
        state = state * 1664525u + 1013904223u;
        return state;
    }
    uint8_t byte() { return static_cast<uint8_t>(next() >> 16); }
};

void fillPattern(std::vector<uint8_t>& buf, size_t cluster, uint32_t bs,
                 int mode, Rng& rng) {
    for (size_t i = 0; i < bs; ++i) {
        size_t pos = cluster * bs + i;
        switch (mode) {
        case 0:
            buf[i] = rng.byte();
            break;
        case 1:
            buf[i] = static_cast<uint8_t>('A' + (cluster % 5));
            break;
        case 2: {
            static const char phrase[] =
                "EROFS-fixed-sized-output-compression";
            buf[i] = static_cast<uint8_t>(phrase[i % (sizeof(phrase) - 1)]);
            break;
        }
        case 3:
            buf[i] = static_cast<uint8_t>((pos * 31u + (pos >> 4)) & 0x7F);
            break;
        }
    }
}

// Keep the RNG stream identical between the reference builder and the image
// builder: a hole consumes the same random draws as a data cluster would.
void consumeClusterRng(uint32_t bs, int mode, Rng& rng) {
    if (mode != 0) return;
    for (uint32_t i = 0; i < bs; ++i) (void)rng.byte();
}

class TracingDevice : public IDevice {
public:
    explicit TracingDevice(IDevice* inner) : inner_(inner) {}
    bool readBlock(uint32_t blkaddr, void* dst) override {
        touched_.insert(blkaddr);
        return inner_->readBlock(blkaddr, dst);
    }
    bool writeBlock(uint32_t blkaddr, const void* src) override {
        return inner_->writeBlock(blkaddr, src);
    }
    uint32_t blockCount() const override { return inner_->blockCount(); }
    uint32_t blockSize() const override { return inner_->blockSize(); }
    void reset() { touched_.clear(); }
    const std::set<uint32_t>& touched() const { return touched_; }

private:
    IDevice* inner_;
    std::set<uint32_t> touched_;
};

std::vector<uint8_t> buildReference(uint32_t bs, size_t full_clusters,
                                    size_t tail_len,
                                    const std::vector<bool>& holes, Rng& rng) {
    std::vector<uint8_t> ref(full_clusters * bs + tail_len);
    for (size_t c = 0; c < full_clusters; ++c) {
        if (holes[c]) {
            std::memset(ref.data() + c * bs, 0, bs);
            consumeClusterRng(bs, static_cast<int>(c % 4), rng);
            continue;
        }
        std::vector<uint8_t> tmp(bs);
        fillPattern(tmp, c, bs, static_cast<int>(c % 4), rng);
        std::memcpy(ref.data() + c * bs, tmp.data(), bs);
    }
    for (size_t i = 0; i < tail_len; ++i)
        ref[full_clusters * bs + i] =
            static_cast<uint8_t>('Z' + static_cast<int>(i % 7));
    return ref;
}

BuildResult buildImage(const Options& opts, size_t full_clusters,
                       size_t tail_len, const std::vector<bool>& holes,
                       Rng& rng) {
    ImageBuilder builder(opts);
    for (size_t c = 0; c < full_clusters; ++c) {
        std::vector<uint8_t> cluster(opts.block_size);
        if (!holes[c])
            fillPattern(cluster, c, opts.block_size,
                        static_cast<int>(c % 4), rng);
        else
            consumeClusterRng(opts.block_size, static_cast<int>(c % 4), rng);
        builder.addCluster(cluster.data(), holes[c]);
    }
    if (tail_len > 0) {
        std::vector<uint8_t> tail(tail_len);
        for (size_t i = 0; i < tail_len; ++i)
            tail[i] = static_cast<uint8_t>('Z' + static_cast<int>(i % 7));
        builder.addTail(tail.data(), tail.size());
    }
    return builder.build();
}

} // namespace

namespace {

void testCodecRoundtrip() {
    Rng rng(1234);
    for (uint32_t len : {0u, 1u, 2u, 3u, 16u, 100u, 4095u, 4096u}) {
        std::vector<uint8_t> data(len);
        for (uint32_t i = 0; i < len; ++i) data[i] = rng.byte();
        Compressed c = compressCluster(data.data(), data.size());
        std::vector<uint8_t> out;
        CHECK(decompressFrame(c.frame.data(), c.frame.size(), out));
        CHECK(out == data);
    }
    std::vector<uint8_t> rle(4096, 0xAB);
    Compressed cr = compressCluster(rle.data(), rle.size());
    CHECK(!cr.raw);
    CHECK(cr.frame.size() < rle.size());
    std::vector<uint8_t> out;
    CHECK(decompressFrame(cr.frame.data(), cr.frame.size(), out));
    CHECK(out == rle);

    std::vector<uint8_t> lz;
    const char phrase[] = "deterministic-lightweight-lossless-codec-";
    for (int i = 0; i < 4096; ++i)
        lz.push_back(phrase[i % (sizeof(phrase) - 1)]);
    Compressed cl = compressCluster(lz.data(), lz.size());
    CHECK(!cl.raw);
    CHECK(decompressFrame(cl.frame.data(), cl.frame.size(), out));
    CHECK(out == lz);
}

void testStreamingSlice() {
    std::vector<uint8_t> data;
    for (int i = 0; i < 4096; ++i)
        data.push_back(static_cast<uint8_t>(i * 7));
    Compressed c = compressCluster(data.data(), data.size());
    const size_t skip = 1234;
    const size_t take = 777;
    std::vector<uint8_t> got(take);
    Decoder dec(4096, skip, got.data(), take);
    for (uint8_t b : c.frame)
        CHECK(dec.feed(&b, 1));
    CHECK(dec.finished());
    CHECK(dec.taken() == take);
    CHECK(std::memcmp(got.data(), data.data() + skip, take) == 0);
}

void runFullScenario(const Options& opts, const char* label) {
    Rng rng(99);
    Rng img_rng(99);
    const size_t full_clusters = 10;
    const size_t tail_len = opts.block_size / 3 + 17;
    std::vector<bool> holes(full_clusters, false);
    holes[2] = true;
    holes[6] = true;

    std::vector<uint8_t> reference =
        buildReference(opts.block_size, full_clusters, tail_len, holes, rng);
    BuildResult built =
        buildImage(opts, full_clusters, tail_len, holes, img_rng);

    ImageReader reader;
    std::string error;
    CHECK(reader.open(built.device.get(), &error));
    CHECK(reader.fileSize() == reference.size());
    CHECK(reader.usesFullDescriptors() == opts.full_descriptors);
    CHECK(reader.hasInlineTail() == opts.enable_ztailpacking);

    bool seen_head1 = false, seen_plain = false, seen_hole = false;
    for (const auto& layout : built.clusters) {
        seen_head1 |= layout.desc.head == HeadType::HEAD1;
        seen_plain |= layout.desc.head == HeadType::PLAIN;
        seen_hole |= layout.desc.head == HeadType::HOLE;
    }
    CHECK(seen_head1);
    CHECK(seen_plain);
    CHECK(seen_hole);

    std::vector<uint8_t> whole = reader.readAll();
    CHECK(whole == reference);

    Rng probe(2026);
    for (int iter = 0; iter < 400; ++iter) {
        uint64_t off = probe.next() % (reference.size() + 5);
        size_t len = 1 + probe.next() % (3 * opts.block_size);
        std::vector<uint8_t> got(len, 0xEE);
        size_t n = reader.pread(off, got.data(), len);
        size_t expected_n =
            off >= reference.size()
                ? 0
                : std::min(len, reference.size() - static_cast<size_t>(off));
        CHECK(n == expected_n);
        for (size_t i = 0; i < n; ++i)
            CHECK(got[i] == reference[static_cast<size_t>(off) + i]);
        for (size_t i = n; i < len; ++i) CHECK(got[i] == 0);
    }

    TracingDevice tracer(built.device.get());
    ImageReader traced;
    CHECK(traced.open(&tracer, &error));
    tracer.reset();
    std::vector<uint8_t> zeros(opts.block_size, 0x11);
    size_t n =
        traced.pread(2 * opts.block_size, zeros.data(), opts.block_size);
    CHECK(n == opts.block_size);
    CHECK(std::all_of(zeros.begin(), zeros.end(),
                      [](uint8_t b) { return b == 0; }));
    CHECK(tracer.touched().empty());

    for (size_t k = 0; k < full_clusters; ++k) {
        if (holes[k]) continue;
        tracer.reset();
        std::vector<uint8_t> slice(64);
        uint64_t off = k * opts.block_size + opts.block_size / 2;
        size_t got_n = traced.pread(off, slice.data(), slice.size());
        CHECK(got_n == slice.size());
        const auto& allowed = built.clusters[k].physical_blocks;
        for (uint32_t blk : tracer.touched())
            CHECK(std::find(allowed.begin(), allowed.end(), blk) !=
                  allowed.end());
        CHECK(std::memcmp(slice.data(), reference.data() + off, 64) == 0);
    }

    std::vector<uint8_t> edge(5);
    uint64_t tail_start = full_clusters * opts.block_size;
    CHECK(reader.pread(tail_start - 2, edge.data(), edge.size()) == 5);
    CHECK(std::memcmp(edge.data(), reference.data() + tail_start - 2, 5) == 0);
    CHECK(reader.pread(tail_start, edge.data(), 1) == 1);
    CHECK(edge[0] == reference[tail_start]);
    std::vector<uint8_t> tail_all(tail_len);
    CHECK(reader.pread(tail_start, tail_all.data(), tail_len) == tail_len);
    CHECK(std::memcmp(tail_all.data(), reference.data() + tail_start,
                      tail_len) == 0);

    std::printf("[ok] %s scenario (bs=%u, full=%d, ztail=%d)\n", label,
                opts.block_size, opts.full_descriptors,
                opts.enable_ztailpacking);
}

void testContinuationAndHead2() {
    Options opts;
    opts.block_size = 512;
    opts.full_descriptors = false;
    Rng rng(7);
    Rng img_rng(7);
    const size_t clusters = 24;
    std::vector<bool> holes(clusters, false);
    std::vector<uint8_t> ref =
        buildReference(opts.block_size, clusters, 99, holes, rng);
    BuildResult built = buildImage(opts, clusters, 99, holes, img_rng);

    bool head2 = false;
    bool continuation = false;
    for (const auto& layout : built.clusters) {
        if (layout.desc.head == HeadType::HEAD2) head2 = true;
        if (layout.physical_blocks.size() > 1) continuation = true;
        if (layout.desc.head == HeadType::HEAD2)
            CHECK(layout.desc.clusterofs > 0);
    }
    CHECK(head2);
    CHECK(continuation);

    ImageReader reader;
    CHECK(reader.open(built.device.get()));
    Rng probe(555);
    for (int iter = 0; iter < 300; ++iter) {
        uint64_t off = probe.next() % ref.size();
        size_t len = 1 + probe.next() % (4 * opts.block_size);
        std::vector<uint8_t> got(len);
        size_t n = reader.pread(off, got.data(), len);
        size_t want = std::min(len, ref.size() - static_cast<size_t>(off));
        CHECK(n == want);
        CHECK(std::memcmp(got.data(), ref.data() + off, want) == 0);
    }
    std::printf("[ok] continuation + HEAD2 packing scenario\n");
}

void testBlockSizesAndFormats() {
    for (uint32_t bs : {512u, 1024u, 4096u}) {
        for (bool full : {false, true}) {
            for (bool ztail : {false, true}) {
                Options opts;
                opts.block_size = bs;
                opts.full_descriptors = full;
                opts.enable_ztailpacking = ztail;
                runFullScenario(opts, "matrix");
            }
        }
    }
}

void testFileDeviceRoundtrip() {
    const char* path =
        (std::getenv("TMPDIR") ? std::getenv("TMPDIR") : ".");
    std::string file = std::string(path) + "/erofsmini_test_image.bin";
    Options opts;
    opts.block_size = 1024;
    std::vector<bool> holes(6, false);
    holes[3] = true;
    Rng ref_rng(31);
    Rng img_rng(31);
    std::vector<uint8_t> ref =
        buildReference(opts.block_size, 6, 77, holes, ref_rng);
    BuildResult built = buildImage(opts, 6, 77, holes, img_rng);

    auto writer = FileDevice::create(file, opts.block_size);
    CHECK(writer != nullptr);
    for (uint32_t b = 0; b < built.device->blockCount(); ++b) {
        std::vector<uint8_t> block(opts.block_size);
        CHECK(built.device->readBlock(b, block.data()));
        CHECK(writer->writeBlock(b, block.data()));
    }
    writer.reset();

    auto reader_dev = FileDevice::openReadOnly(file);
    CHECK(reader_dev != nullptr);
    CHECK(reader_dev->blockSize() == opts.block_size);
    ImageReader reader;
    CHECK(reader.open(reader_dev.get()));
    std::vector<uint8_t> got = reader.readAll();
    CHECK(got == ref);
    std::remove(file.c_str());
    std::printf("[ok] file-backed device roundtrip\n");
}

void testEdgeCases() {
    // Empty image: no clusters, no tail.
    {
        ImageBuilder builder(Options{});
        BuildResult built = builder.build();
        ImageReader reader;
        CHECK(reader.open(built.device.get()));
        CHECK(reader.fileSize() == 0);
        CHECK(reader.clusterCount() == 0);
        uint8_t byte = 0x55;
        CHECK(reader.pread(0, &byte, 1) == 0);
        CHECK(byte == 0);
    }

    // File size exactly a multiple of the block size: no inline tail.
    {
        Options opts;
        opts.block_size = 1024;
        Rng a(1), b(1);
        std::vector<bool> holes(4, false);
        holes[1] = true;
        std::vector<uint8_t> ref =
            buildReference(opts.block_size, 4, 0, holes, a);
        BuildResult built = buildImage(opts, 4, 0, holes, b);
        ImageReader reader;
        CHECK(reader.open(built.device.get()));
        CHECK(!reader.hasInlineTail());
        CHECK(reader.readAll() == ref);
    }

    // Continuation cluster reads touch only its own physical block chain.
    {
        Options opts;
        opts.block_size = 512;
        Rng a(7), b(7);
        std::vector<bool> holes(8, false);
        std::vector<uint8_t> ref =
            buildReference(opts.block_size, 8, 0, holes, a);
        BuildResult built = buildImage(opts, 8, 0, holes, b);
        TracingDevice tracer(built.device.get());
        ImageReader reader;
        CHECK(reader.open(&tracer));
        bool tested_span = false;
        for (size_t k = 0; k < 8; ++k) {
            if (built.clusters[k].physical_blocks.size() <= 1) continue;
            tested_span = true;
            tracer.reset();
            std::vector<uint8_t> got(40);
            uint64_t off = k * opts.block_size + 100;
            CHECK(reader.pread(off, got.data(), got.size()) == got.size());
            CHECK(std::memcmp(got.data(), ref.data() + off, got.size()) == 0);
            const auto& allowed = built.clusters[k].physical_blocks;
            CHECK(tracer.touched().size() <= allowed.size());
            for (uint32_t blk : tracer.touched())
                CHECK(std::find(allowed.begin(), allowed.end(), blk) !=
                      allowed.end());
        }
        CHECK(tested_span);
    }

    // Malformed image: tampering the superblock magic must reject open().
    {
        Options opts;
        opts.block_size = 512;
        ImageBuilder builder(opts);
        std::vector<uint8_t> cluster(512, 7);
        builder.addCluster(cluster.data());
        BuildResult built = builder.build();
        std::vector<uint8_t> sb(512);
        CHECK(built.device->readBlock(0, sb.data()));
        sb[0] ^= 0xFF;
        CHECK(built.device->writeBlock(0, sb.data()));
        ImageReader reader;
        CHECK(!reader.open(built.device.get()));
    }

    std::printf("[ok] edge cases (empty, block-aligned, span isolation, "
                "corrupt magic)\n");
}

} // namespace

int main() {
    testCodecRoundtrip();
    testStreamingSlice();
    testContinuationAndHead2();
    testBlockSizesAndFormats();
    testFileDeviceRoundtrip();
    testEdgeCases();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
