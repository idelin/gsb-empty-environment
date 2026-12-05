// Full round-trip and negative tests for the ISO 9660 + Rock Ridge library.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "isorr/isorr.hpp"

using namespace isorr;

namespace {
int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& msg) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::cerr << "FAIL: " << msg << "\n";
    }
}

WriteNode makeFile(const std::string& name, const std::string& fill,
                   uint32_t repeats, uint32_t mode = 0444) {
    WriteNode n;
    n.name = name;
    n.type = NodeType::File;
    n.mode = mode;
    n.content.resize(fill.size() * repeats);
    for (uint32_t i = 0; i < repeats; ++i) {
        std::memcpy(n.content.data() + i * fill.size(), fill.data(),
                    fill.size());
    }
    return n;
}

WriteNode makeSymlink(const std::string& name, const std::string& target) {
    WriteNode n;
    n.name = name;
    n.type = NodeType::Symlink;
    n.mode = 0777;
    n.symlinkTarget = target;
    return n;
}

WriteNode makeDir(const std::string& name) {
    WriteNode n;
    n.name = name;
    n.type = NodeType::Directory;
    n.mode = 0555;
    return n;
}
}  // namespace

int main() {
    WriteNode root;
    root.type = NodeType::Directory;
    root.name = "";
    root.mode = 0555;

    // 1. Ordinary and long, case-sensitive names.
    root.children.push_back(makeFile("README.txt", "hello\n", 1));
    std::string longName(200, 'L');
    root.children.push_back(makeFile(longName, "x", 3));
    root.children.push_back(makeFile("MixedCase.Name", "m", 2));

    // 2. Symlinks exercising all SL component flags + multi-SL splitting.
    root.children.push_back(makeSymlink("rel_abs", "/a/b/c"));
    root.children.push_back(makeSymlink("rel_dot", "a/./../b"));
    root.children.push_back(makeSymlink("rel_parent", "../top/next"));
    std::string longLink;
    for (int i = 0; i < 30; ++i) {
        if (i) longLink += "/";
        longLink += "component_" + std::to_string(i);
    }
    root.children.push_back(makeSymlink("rel_long", longLink));

    // 3. Multi-extent large file: 11 blocks with a 4-block split threshold.
    root.children.push_back(
        makeFile("big.bin", std::string(kBlockSize, 'Z'), 11));

    // 4. Deep directory chain: 12 levels forces relocation past depth 8.
    WriteNode* level = &root;
    std::string deepPath;
    std::vector<WriteNode*> chain;
    for (int i = 1; i <= 12; ++i) {
        WriteNode d = makeDir("level" + std::to_string(i));
        deepPath += "/level" + std::to_string(i);
        if (i == 12) {
            d.children.push_back(makeFile("deep_file.txt", "deep", 1));
        }
        level->children.push_back(std::move(d));
        chain.push_back(&level->children.back());
        level = chain.back();
    }

    // 5. A subdirectory with its own files.
    WriteNode docs = makeDir("docs");
    docs.children.push_back(makeFile("guide.md", "guide", 4));
    root.children.push_back(std::move(docs));

    WriteOptions options;
    options.volumeId = "RRTEST";
    options.maxRecordLen = 64;       // Force CE areas aggressively.
    options.maxCeAreaBlocks = 1;     // Force multi-hop CE chains.
    options.maxCeAreaBytes = 128;    // Chain several CE areas per record.
    options.extentSplitBytes = 4u * kBlockSize;

    MemoryImage image;
    WriteStats stats;
    std::string err;
    bool ok = writeImage(root, options, image, stats, err);
    check(ok, "writeImage failed: " + err);
    if (!ok) return 1;

    std::cout << "image blocks=" << stats.volumeBlocks
              << " ceAreas=" << stats.ceAreaCount
              << " multiExtentFiles=" << stats.multiExtentFileCount
              << " extentRecords=" << stats.extentRecordCount
              << " relocated=" << stats.relocatedDirectoryCount << "\n";
    check(stats.ceAreaCount >= 2, "expected a multi-hop CE chain");
    check(stats.multiExtentFileCount == 1, "expected one multi-extent file");
    check(stats.extentRecordCount >= 3, "expected >=3 extent records");
    check(stats.relocatedDirectoryCount >= 1, "expected relocated directories");

    auto device = std::make_shared<MemoryImage>(std::move(image));
    std::unique_ptr<Image> img;
    ok = Image::open(device, img, err);
    check(ok, "Image::open failed: " + err);
    if (!ok) { std::cerr << "OPEN ERR: " << err << "\n"; return 1; }


    // Root listing must hide the relocated RE placeholders' physical copies
    // but expose rr_moved only when present (it itself is not RE-tagged).
    std::vector<DirEntry> listing;
    check(img->listDir("/", listing), "listDir /");
    bool sawMoved = false;
    for (const DirEntry& e : listing) {
        if (e.name == "rr_moved") sawMoved = true;
    }
    check(sawMoved, "rr_moved should be listed");

    // rr_moved's children are RE-tagged and must be hidden.
    std::vector<DirEntry> moved;
    check(img->listDir("/rr_moved", moved), "listDir rr_moved");
    check(moved.empty(), "relocated entries under rr_moved must be hidden");

    // Long/case-sensitive names.
    Stat st;
    check(img->stat("/" + longName, st), "long name lookup");
    check(st.type == NodeType::File && st.size == 3, "long name size");
    check(img->stat("/MixedCase.Name", st), "mixed case lookup");
    check(!img->stat("/mixedcase.name", st), "names must be case-sensitive");

    // POSIX metadata round trip.
    check(img->stat("/README.txt", st), "README lookup");
    check((st.mode & 0777) == 0444, "file mode round trip");
    check(st.nlink == 1, "file nlink");
    check(img->stat("/docs", st), "docs lookup");
    check((st.mode & 0000777) == 0555, "dir mode round trip");

    // File content round trip including an offset read.
    std::vector<uint8_t> data;
    check(img->readFile("/README.txt", data), "read README");
    check(std::string(data.begin(), data.end()) == "hello\n", "README content");
    check(img->readFile("/docs/guide.md", data), "read guide");
    check(std::string(data.begin(), data.end()) == "guideguideguideguide",
          "guide content");

    // Multi-extent large file: size, full content and range reads.
    check(img->stat("/big.bin", st), "big.bin stat");
    check(st.size == 11u * kBlockSize, "big.bin size");
    check(img->readFile("/big.bin", data), "read big.bin");
    bool allZ = true;
    for (uint8_t c : data) if (c != 'Z') allZ = false;
    check(allZ && data.size() == 11u * kBlockSize, "big.bin content");
    uint8_t chunk[128];
    uint32_t got = 0;
    check(img->readFileRange("/big.bin", 5u * kBlockSize + 17, chunk,
                             sizeof(chunk), got),
          "range read");
    check(got == sizeof(chunk), "range read length");
    bool chunkZ = true;
    for (uint8_t c : chunk) if (c != 'Z') chunkZ = false;
    check(chunkZ, "range content");

    // Symlinks.
    std::string target;
    check(img->readLink("/rel_abs", target) && target == "/a/b/c",
          "absolute SL: " + target);
    check(img->readLink("/rel_dot", target) && target == "a/./../b",
          "dot SL: " + target);
    check(img->readLink("/rel_parent", target) && target == "../top/next",
          "parent SL: " + target);
    check(img->readLink("/rel_long", target) && target == longLink,
          "long SL round trip");

    // Deep relocation: transparent traversal beyond 8 levels.
    check(img->stat(deepPath, st), "deep dir lookup");
    check(st.type == NodeType::Directory, "deep dir type");
    check(img->stat(deepPath + "/deep_file.txt", st), "deep file lookup");
    check(st.size == 4, "deep file size");
    check(img->readFile(deepPath + "/deep_file.txt", data), "deep file read");
    check(std::string(data.begin(), data.end()) == "deep", "deep content");

    // Deep directory listing works through the CL placeholder.
    std::vector<DirEntry> deepList;
    check(img->listDir(deepPath, deepList), "deep listdir");
    check(deepList.size() == 1 && deepList[0].name == "deep_file.txt",
          "deep listing content");

    // Parser exercised CE chains and multi-extent merges.
    const ReaderStats& rs = img->stats();
    std::cout << "CE followed=" << rs.ceEntriesFollowed
              << " maxDepth=" << rs.maxCeChainDepth
              << " merges=" << rs.multiExtentMerges
              << " SP=" << rs.suspSpSeen << "\n";
    check(rs.ceEntriesFollowed >= 2, "CE chains were followed");
    check(rs.maxCeChainDepth >= 2, "CE chain depth >= 2");
    check(rs.multiExtentMerges >= 1, "multi-extent merge observed");
    check(rs.suspSpSeen >= 1, "SP entry observed");

    // Persist and reopen via FileImage to exercise the file-backed device.
    const char* tmpPath = std::getenv("ISORR_TEST_IMAGE");
    std::string path = tmpPath != nullptr ? tmpPath : "test_roundtrip.iso";
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(device->data()),
                  static_cast<std::streamsize>(device->sizeBytes()));
    }
    std::unique_ptr<FileImage> fdev;
    check(FileImage::open(path, fdev, err), "FileImage open: " + err);
    if (fdev) {
        std::unique_ptr<Image> img2;
        check(Image::open(std::move(fdev), img2, err), "reopen image");
        if (img2) {
            check(img2->stat(deepPath + "/deep_file.txt", st),
                  "reopen deep lookup");
        }
    }

    std::cout << "checks=" << g_checks << " failures=" << g_failures << "\n";
    return g_failures == 0 ? 0 : 1;
}
