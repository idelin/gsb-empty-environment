// Cross-sector directory record boundary and multi-extent ordering tests.
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "isorr/isorr.hpp"

using namespace isorr;

namespace {
int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}
}  // namespace

int main() {
    WriteNode root;
    root.type = NodeType::Directory;
    // Enough entries to force the root directory stream across multiple
    // 2048-byte sectors, exercising zero-padding boundary jumps.
    for (int i = 0; i < 120; ++i) {
        WriteNode f;
        f.name = "file_number_" + std::to_string(i) + "_with_padding.dat";
        f.type = NodeType::File;
        f.mode = 0444;
        f.content.assign(1 + (i % 5), static_cast<uint8_t>('a' + (i % 26)));
        root.children.push_back(std::move(f));
    }

    WriteOptions options;
    options.maxRecordLen = 254;
    options.maxCeAreaBlocks = 2;
    options.extentSplitBytes = 2u * kBlockSize;

    MemoryImage image;
    WriteStats stats;
    std::string err;
    check(writeImage(root, options, image, stats, err), "write: " + err);

    auto device = std::make_shared<MemoryImage>(std::move(image));
    std::unique_ptr<Image> img;
    check(Image::open(device, img, err), "open: " + err);

    std::vector<DirEntry> listing;
    check(img->listDir("/", listing), "multi-sector listDir");
    check(listing.size() == 120, "expected 120 entries, got " +
                                      std::to_string(listing.size()));

    // Every name must resolve and content round-trip exactly.
    for (int i = 0; i < 120; ++i) {
        std::string name =
            "file_number_" + std::to_string(i) + "_with_padding.dat";
        Stat st;
        if (!img->stat("/" + name, st)) {
            check(false, "missing " + name);
            continue;
        }
        check(st.size == static_cast<uint64_t>(1 + (i % 5)),
              "size mismatch " + name);
        std::vector<uint8_t> data;
        check(img->readFile("/" + name, data), "read " + name);
        uint8_t expect = static_cast<uint8_t>('a' + (i % 26));
        bool ok = data.size() == st.size;
        for (uint8_t c : data) ok = ok && (c == expect);
        check(ok, "content mismatch " + name);
    }

    // A zero-length file still resolves with an empty payload.
    WriteNode emptyRoot;
    emptyRoot.type = NodeType::Directory;
    WriteNode empty;
    empty.name = "empty.bin";
    empty.type = NodeType::File;
    emptyRoot.children.push_back(std::move(empty));
    MemoryImage eimg;
    WriteStats est;
    check(writeImage(emptyRoot, WriteOptions{}, eimg, est, err), "write empty");
    auto edev = std::make_shared<MemoryImage>(std::move(eimg));
    std::unique_ptr<Image> eim;
    check(Image::open(edev, eim, err), "open empty");
    std::vector<uint8_t> edata;
    check(eim->readFile("/empty.bin", edata), "read empty");
    check(edata.empty(), "empty payload");

    std::cout << "boundary failures=" << failures << "\n";
    return failures == 0 ? 0 : 1;
}
