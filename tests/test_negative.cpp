// Negative tests: malformed images must be rejected, never trusted.
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "isorr/isorr.hpp"
#include "common.hpp"
#include "susp.hpp"

using namespace isorr;

namespace {
int failures = 0;
void expect(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

WriteNode makeTree() {
    WriteNode root;
    root.type = NodeType::Directory;
    WriteNode f;
    f.name = "long_name_" + std::string(180, 'x');
    f.type = NodeType::File;
    f.content.assign(7, 'a');
    root.children.push_back(std::move(f));
    WriteNode g;
    g.name = "another_long_" + std::string(180, 'y');
    g.type = NodeType::File;
    g.content.assign(9, 'b');
    root.children.push_back(std::move(g));
    return root;
}

MemoryImage buildValid(WriteStats& st) {
    WriteNode root = makeTree();
    WriteOptions o;
    o.maxRecordLen = 64;
    o.maxCeAreaBlocks = 1;
    o.maxCeAreaBytes = 64;
    MemoryImage img;
    std::string err;
    if (!writeImage(root, o, img, st, err)) {
        std::cerr << "setup write failed: " << err << "\n";
        std::exit(2);
    }
    return img;
}
}  // namespace

int main() {
    WriteStats st;
    MemoryImage base = buildValid(st);
    expect(st.ceAreaCount >= 2, "fixture needs a CE chain");

    // 1. CE self-loop: point the record-head CE at its own area repeatedly.
    {
        MemoryImage img = base;
        const uint8_t* pvd = img.data() + 16 * kBlockSize;
        uint32_t rootLba = rd32le(pvd + 156 + 2);
        uint8_t* d = img.mutableData() +
                     static_cast<size_t>(rootLba) * kBlockSize;
        for (size_t pos = 0; pos < kBlockSize && d[pos] != 0; pos += d[pos]) {
            uint8_t len = d[pos];
            uint8_t off = suspAreaOffset(d[pos + 32]);
            for (size_t sp = pos + off; sp + 4u <= pos + len;) {
                uint8_t el = d[sp + 2];
                if (d[sp] == 'C' && d[sp + 1] == 'E' && el == 28) {
                    uint32_t self = rd32le(d + sp + 4);
                    uint8_t* area = img.mutableData() +
                                    static_cast<size_t>(self) * kBlockSize;
                    // Replace the area's first entry with a self-pointing CE.
                    area[0] = 'C';
                    area[1] = 'E';
                    area[2] = 28;
                    area[3] = 1;
                    wr32both(area + 4, self);
                    wr32both(area + 12, 0);
                    wr32both(area + 20, 28);
                }
                sp += el;
            }
        }
        auto dev = std::make_shared<MemoryImage>(std::move(img));
        std::unique_ptr<Image> im;
        std::string err;
        bool opened = Image::open(dev, im, err);
        std::vector<DirEntry> ls;
        bool listed = opened && im->listDir("/", ls);
        expect(!listed, "CE self-loop must be rejected");
    }

    // 2. CE out-of-bounds LBA.
    {
        MemoryImage img = base;
        const uint8_t* pvd = img.data() + 16 * kBlockSize;
        uint32_t rootLba = rd32le(pvd + 156 + 2);
        uint8_t* d = img.mutableData() +
                     static_cast<size_t>(rootLba) * kBlockSize;
        for (size_t pos = 0; pos < kBlockSize && d[pos] != 0; pos += d[pos]) {
            uint8_t len = d[pos];
            uint8_t off = suspAreaOffset(d[pos + 32]);
            for (size_t sp = pos + off; sp + 4u <= pos + len; sp += d[sp + 2]) {
                if (d[sp] == 'C' && d[sp + 1] == 'E') {
                    wr32both(d + sp + 4, 0xFFFFFu);
                    wr32both(d + sp + 20, 64u);
                }
            }
        }
        auto dev = std::make_shared<MemoryImage>(std::move(img));
        std::unique_ptr<Image> im;
        std::string err;
        Image::open(dev, im, err);
        std::vector<DirEntry> ls;
        expect(!(im && im->listDir("/", ls)), "CE OOB must be rejected");
    }

    // 3. PVD both-byte-order mismatch on volume space size.
    {
        MemoryImage img = base;
        uint8_t* pvd = img.mutableData() + 16 * kBlockSize;
        pvd[80] = static_cast<uint8_t>(pvd[80] ^ 0xFFu);
        auto dev = std::make_shared<MemoryImage>(std::move(img));
        std::unique_ptr<Image> im;
        std::string err;
        expect(!Image::open(dev, im, err), "PVD endian mismatch must fail open");
    }

    // 4. Illegal NM containing '/' injected into a CE area.
    {
        MemoryImage img = base;
        for (uint32_t lba : st.ceAreaLbas) {
            uint8_t* area = img.mutableData() +
                            static_cast<size_t>(lba) * kBlockSize;
            for (size_t ap = 0; ap + 8u < kBlockSize; ap += area[ap + 2]) {
                uint8_t el = area[ap + 2];
                if (el < 4) break;
                if (area[ap] == 'N' && area[ap + 1] == 'M' && el > 5) {
                    area[ap + 5] = '/';
                    break;
                }
            }
        }
        auto dev = std::make_shared<MemoryImage>(std::move(img));
        std::unique_ptr<Image> im;
        std::string err;
        Image::open(dev, im, err);
        std::vector<DirEntry> ls;
        expect(!(im && im->listDir("/", ls)), "illegal NM '/' must be rejected");
    }

    // 5. Truncated image: drop the final blocks so a directory read fails.
    {
        MemoryImage img = base;
        std::vector<uint8_t> cut(img.data(),
                                 img.data() + (img.blockCount() - 2) *
                                                  static_cast<ptrdiff_t>(kBlockSize));
        MemoryImage small(std::move(cut));
        auto dev = std::make_shared<MemoryImage>(std::move(small));
        std::unique_ptr<Image> im;
        std::string err;
        expect(!Image::open(dev, im, err), "truncated image must fail open");
    }

    std::cout << "negative failures=" << failures << "\n";
    return failures == 0 ? 0 : 1;
}
