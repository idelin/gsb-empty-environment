#include "erofsmini/erofsmini.h"
#include "erofsmini/lzcodec.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace erofsmini {

namespace {

constexpr uint32_t MAGIC = 0x454D4952; // "ERIM" little-endian
constexpr uint32_t VERSION = 1;
constexpr uint32_t SUPER_BLOCKS = 1;
constexpr uint32_t INODE_HEADER_SIZE = 64;
constexpr uint32_t INVALID_ADDR = 0xFFFFFFFFu;
constexpr uint32_t FEATURE_ZTAILPACKING = 0x1;

constexpr uint32_t MIN_BLOCK_SIZE = 512;
constexpr uint32_t MAX_BLOCK_SIZE = 65536;
constexpr uint32_t MAX_CLUSTEROFS = (1u << 11) - 1;

uint32_t loadU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t loadU64(const uint8_t* p) {
    uint64_t lo = loadU32(p);
    uint64_t hi = loadU32(p + 4);
    return lo | (hi << 32);
}

void storeU32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

void storeU64(uint8_t* p, uint64_t v) {
    storeU32(p, static_cast<uint32_t>(v & 0xFFFFFFFFull));
    storeU32(p + 4, static_cast<uint32_t>(v >> 32));
}

HeadType headFromCode(uint8_t code) {
    if (code > 3) return HeadType::HOLE;
    return static_cast<HeadType>(code);
}

} // namespace

const char* headTypeName(HeadType t) noexcept {
    switch (t) {
    case HeadType::HEAD1: return "HEAD1";
    case HeadType::HEAD2: return "HEAD2";
    case HeadType::PLAIN: return "PLAIN";
    case HeadType::HOLE: return "HOLE";
    }
    return "?";
}

// ---------------------------------------------------------------------------
// MemoryDevice
// ---------------------------------------------------------------------------

MemoryDevice::MemoryDevice(uint32_t block_size) : block_size_(block_size) {}

bool MemoryDevice::readBlock(uint32_t blkaddr, void* dst) {
    if (blkaddr >= blocks_.size()) return false;
    std::memcpy(dst, blocks_[blkaddr].data(), block_size_);
    return true;
}

bool MemoryDevice::writeBlock(uint32_t blkaddr, const void* src) {
    if (blkaddr == INVALID_ADDR) return false;
    if (blocks_.size() <= blkaddr) blocks_.resize(static_cast<size_t>(blkaddr) + 1);
    blocks_[blkaddr].resize(block_size_);
    std::memcpy(blocks_[blkaddr].data(), src, block_size_);
    return true;
}

const uint8_t* MemoryDevice::blockData(uint32_t blkaddr) const {
    if (blkaddr >= blocks_.size()) return nullptr;
    return blocks_[blkaddr].data();
}

// ---------------------------------------------------------------------------
// FileDevice
// ---------------------------------------------------------------------------

std::unique_ptr<FileDevice> FileDevice::create(const std::string& path,
                                               uint32_t block_size) {
    auto dev = std::unique_ptr<FileDevice>(new FileDevice());
#if defined(_WIN32)
    if (fopen_s(&dev->fp_, path.c_str(), "wb+") != 0) return nullptr;
#else
    dev->fp_ = std::fopen(path.c_str(), "wb+");
    if (!dev->fp_) return nullptr;
#endif
    dev->block_size_ = block_size;
    return dev;
}

std::unique_ptr<FileDevice> FileDevice::openReadOnly(const std::string& path) {
    auto dev = std::unique_ptr<FileDevice>(new FileDevice());
#if defined(_WIN32)
    if (fopen_s(&dev->fp_, path.c_str(), "rb") != 0) return nullptr;
#else
    dev->fp_ = std::fopen(path.c_str(), "rb");
    if (!dev->fp_) return nullptr;
#endif
    if (std::fseek(dev->fp_, 0, SEEK_END) != 0) return nullptr;
    long size = std::ftell(dev->fp_);
    if (size < 64) return nullptr;
    std::rewind(dev->fp_);
    uint8_t sb[64];
    if (std::fread(sb, 1, sizeof(sb), dev->fp_) != sizeof(sb)) return nullptr;
    if (loadU32(sb) != MAGIC) return nullptr;
    uint32_t bs = loadU32(sb + 8);
    if (bs < MIN_BLOCK_SIZE || bs > MAX_BLOCK_SIZE ||
        (bs & (bs - 1)) != 0 || (size % bs) != 0)
        return nullptr;
    dev->block_size_ = bs;
    dev->block_count_ = static_cast<uint32_t>(size / bs);
    std::rewind(dev->fp_);
    return dev;
}

FileDevice::~FileDevice() {
    if (fp_) std::fclose(fp_);
}

bool FileDevice::readBlock(uint32_t blkaddr, void* dst) {
    if (!fp_) return false;
    long off = static_cast<long>(static_cast<uint64_t>(blkaddr) * block_size_);
    if (std::fseek(fp_, off, SEEK_SET) != 0) return false;
    if (std::fread(dst, 1, block_size_, fp_) != block_size_) return false;
    return true;
}

bool FileDevice::writeBlock(uint32_t blkaddr, const void* src) {
    if (!fp_) return false;
    long off = static_cast<long>(static_cast<uint64_t>(blkaddr) * block_size_);
    if (std::fseek(fp_, off, SEEK_SET) != 0) return false;
    if (std::fwrite(src, 1, block_size_, fp_) != block_size_) return false;
    std::fflush(fp_);
    block_count_ = std::max(block_count_, blkaddr + 1);
    return true;
}

} // namespace erofsmini

// ---------------------------------------------------------------------------
// Descriptor serialization
//
// Compact (8 bytes):
//   word0: clusterofs[0:10] | inline[11] | head[12:13]
//   word1: blkaddr (INVALID_ADDR for holes)
// Full (16 bytes):
//   word0: clusterofs[0:10] | inline[11] | head[12:13]
//   word1: blkaddr
//   word2: tail_len / reserved
//   word3: reserved
// ---------------------------------------------------------------------------

namespace erofsmini {
namespace {

void encodeFlags(uint8_t* p, const Descriptor& d) {
    uint32_t flags = (static_cast<uint32_t>(d.clusterofs) & 0x7FFu) |
                     ((d.inline_tail ? 1u : 0u) << 11) |
                     (static_cast<uint32_t>(d.head) << 12);
    storeU32(p, flags);
}

Descriptor decodeFlags(uint32_t flags, uint32_t blkaddr) {
    Descriptor d;
    d.clusterofs = static_cast<uint16_t>(flags & 0x7FFu);
    d.inline_tail = ((flags >> 11) & 1u) != 0;
    d.head = headFromCode(static_cast<uint8_t>((flags >> 12) & 0x3u));
    d.blkaddr = blkaddr;
    // An inline tail legitimately carries no physical address; only a
    // non-inline descriptor with an invalid address is a sparse hole.
    if (blkaddr == INVALID_ADDR && !d.inline_tail) d.head = HeadType::HOLE;
    return d;
}

void serializeCompact(uint8_t* p, const Descriptor& d) {
    encodeFlags(p, d);
    storeU32(p + 4, d.head == HeadType::HOLE ? INVALID_ADDR : d.blkaddr);
}

Descriptor parseCompact(const uint8_t* p) {
    return decodeFlags(loadU32(p), loadU32(p + 4));
}

void serializeFull(uint8_t* p, const Descriptor& d) {
    encodeFlags(p, d);
    storeU32(p + 4, d.head == HeadType::HOLE ? INVALID_ADDR : d.blkaddr);
    storeU32(p + 8, d.tail_len);
    storeU32(p + 12, 0);
}

Descriptor parseFull(const uint8_t* p) {
    Descriptor d = decodeFlags(loadU32(p), loadU32(p + 4));
    d.tail_len = loadU32(p + 8);
    return d;
}

bool validateOptions(const Options& o) {
    if (o.block_size < MIN_BLOCK_SIZE || o.block_size > MAX_BLOCK_SIZE)
        return false;
    if ((o.block_size & (o.block_size - 1)) != 0) return false;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// ImageBuilder
// ---------------------------------------------------------------------------

struct ImageBuilder::Impl {
    Options opts;
    std::vector<std::vector<uint8_t>> clusters;
    std::vector<bool> holes;
    std::vector<uint8_t> tail;
    bool has_tail = false;

    explicit Impl(Options o) : opts(std::move(o)) {}

    BuildResult run() {
        BuildResult result;
        // Data blocks are packed first into a staging device at addresses
        // 0..N-1, then shifted down by the metadata size so block 0 remains
        // the superblock. Two phases avoid metadata overwriting payload.
        auto staging = std::make_shared<MemoryDevice>(opts.block_size);
        auto& dev = staging;
        std::vector<ClusterLayout> layouts;
        layouts.reserve(clusters.size() + (has_tail ? 1 : 0));

        std::vector<uint8_t> scratch(opts.block_size, 0);
        uint32_t open_blk = INVALID_ADDR;
        uint32_t open_used = 0;

        auto flushOpen = [&]() {
            if (open_blk != INVALID_ADDR) {
                dev->writeBlock(open_blk, scratch.data());
                open_blk = INVALID_ADDR;
                open_used = 0;
                std::fill(scratch.begin(), scratch.end(), uint8_t{0});
            }
        };

        for (size_t ci = 0; ci < clusters.size(); ++ci) {
            ClusterLayout layout;
            if (holes[ci]) {
                Descriptor d;
                d.head = HeadType::HOLE;
                d.blkaddr = INVALID_ADDR;
                layout.desc = d;
                layouts.push_back(layout);
                continue;
            }

            Compressed c =
                compressCluster(clusters[ci].data(), clusters[ci].size());

            if (c.raw && c.frame.size() <= opts.block_size) {
                // Incompressible cluster whose payload fits one block: store
                // it as a 1:1 zero-padded PLAIN physical block.
                flushOpen();
                uint32_t blk = dev->blockCount();
                std::vector<uint8_t> raw(opts.block_size, 0);
                std::memcpy(raw.data(), clusters[ci].data(),
                            std::min<size_t>(clusters[ci].size(), opts.block_size));
                dev->writeBlock(blk, raw.data());
                Descriptor d;
                d.head = HeadType::PLAIN;
                d.clusterofs = 0;
                d.blkaddr = blk;
                layout.desc = d;
                layout.physical_blocks.push_back(blk);
                layouts.push_back(layout);
                continue;
            }
            // Compressed frame, or a raw frame whose 5-byte header pushes it
            // past one block: both use HEAD1 (+ continuation pclusters).

            const size_t frame_len = c.frame.size();
            if (open_blk != INVALID_ADDR &&
                open_used + frame_len <= opts.block_size) {
                // HEAD2: pack this compressed cluster into the pcluster tail.
                std::memcpy(scratch.data() + open_used, c.frame.data(), frame_len);
                Descriptor d;
                d.head = HeadType::HEAD2;
                d.clusterofs = static_cast<uint16_t>(open_used);
                d.blkaddr = open_blk;
                layout.desc = d;
                layout.physical_blocks.push_back(open_blk);
                layouts.push_back(layout);
                open_used += static_cast<uint32_t>(frame_len);
                flushOpen();
                continue;
            }

            // HEAD1 at the start of a fresh pcluster.
            flushOpen();
            uint32_t blk = dev->blockCount();
            open_blk = blk;
            open_used = 0;
            size_t chunk = std::min(frame_len, static_cast<size_t>(opts.block_size));
            std::memcpy(scratch.data(), c.frame.data(), chunk);
            open_used = static_cast<uint32_t>(chunk);

            Descriptor d;
            d.head = HeadType::HEAD1;
            d.clusterofs = 0;
            d.blkaddr = blk;
            layout.desc = d;
            layout.physical_blocks.push_back(blk);

            size_t off = chunk;
            bool spanned = false;
            while (off < frame_len) {
                // Continuation across additional pclusters.
                spanned = true;
                dev->writeBlock(blk, scratch.data());
                std::fill(scratch.begin(), scratch.end(), uint8_t{0});
                blk = dev->blockCount();
                chunk = std::min(frame_len - off,
                                 static_cast<size_t>(opts.block_size));
                std::memcpy(scratch.data(), c.frame.data() + off, chunk);
                open_blk = blk;
                open_used = static_cast<uint32_t>(chunk);
                layout.physical_blocks.push_back(blk);
                off += chunk;
            }
            // A frame that used continuation pclusters must leave every
            // touched block sealed: the last block has a non-zero origin, so
            // it is never eligible for HEAD2 packing.
            if (spanned || open_used == opts.block_size) flushOpen();
            layouts.push_back(layout);
        }
        flushOpen();

        // Trailing partial cluster (ztailpacking or padded PLAIN block).
        if (has_tail) {
            ClusterLayout layout;
            Descriptor d;
            if (opts.enable_ztailpacking) {
                d.head = HeadType::PLAIN;
                d.clusterofs = 0;
                d.blkaddr = INVALID_ADDR;
                d.inline_tail = true;
                d.tail_len = static_cast<uint32_t>(tail.size());
            } else {
                uint32_t blk = dev->blockCount();
                std::vector<uint8_t> raw(opts.block_size, 0);
                std::memcpy(raw.data(), tail.data(), tail.size());
                dev->writeBlock(blk, raw.data());
                d.head = HeadType::PLAIN;
                d.blkaddr = blk;
                d.tail_len = static_cast<uint32_t>(tail.size());
                layout.physical_blocks.push_back(blk);
            }
            layout.desc = d;
            layouts.push_back(layout);
        }

        const uint32_t desc_size = opts.full_descriptors ? 16u : 8u;
        const uint32_t per_block = opts.block_size / desc_size;
        const uint32_t extent_blocks =
            (static_cast<uint32_t>(layouts.size()) + per_block - 1) / per_block;
        const uint32_t inline_bytes =
            (has_tail && opts.enable_ztailpacking)
                ? static_cast<uint32_t>(tail.size())
                : 0;
        const uint32_t inode_blocks =
            (INODE_HEADER_SIZE + inline_bytes + opts.block_size - 1) /
            opts.block_size;

        const uint32_t inode_block = SUPER_BLOCKS;
        const uint32_t extent_block = inode_block + inode_blocks;
        const uint32_t meta_blocks = extent_block + extent_blocks;
        const uint32_t data_blocks = dev->blockCount();
        const uint32_t total_blocks = meta_blocks + data_blocks;

        // Shift every packed data block down by meta_blocks and patch the
        // descriptor physical addresses accordingly.
        auto final_dev = std::make_shared<MemoryDevice>(opts.block_size);
        std::vector<uint8_t> moved(opts.block_size);
        for (uint32_t b = 0; b < data_blocks; ++b) {
            std::memcpy(moved.data(), dev->blockData(b), opts.block_size);
            final_dev->writeBlock(meta_blocks + b, moved.data());
        }
        for (auto& layout : layouts) {
            for (auto& pb : layout.physical_blocks) pb += meta_blocks;
            if (layout.desc.head != HeadType::HOLE &&
                !layout.desc.inline_tail)
                layout.desc.blkaddr += meta_blocks;
        }
        dev = final_dev;

        // Inode block(s), with inline tail immediately after the header.
        std::vector<uint8_t> inode(inode_blocks * opts.block_size, 0);
        storeU32(inode.data() + 0, MAGIC);
        storeU32(inode.data() + 4, VERSION);
        storeU64(inode.data() + 8,
                 clusters.size() * static_cast<uint64_t>(opts.block_size) +
                     tail.size());
        storeU32(inode.data() + 16, opts.block_size);
        storeU32(inode.data() + 20, extent_block);
        storeU32(inode.data() + 24, static_cast<uint32_t>(layouts.size()));
        storeU32(inode.data() + 28, opts.full_descriptors ? 1u : 0u);
        storeU32(inode.data() + 32,
                 opts.enable_ztailpacking ? FEATURE_ZTAILPACKING : 0u);
        storeU32(inode.data() + 36, inode_blocks);
        storeU32(inode.data() + 40, inline_bytes);
        storeU32(inode.data() + 44, INODE_HEADER_SIZE);
        if (inline_bytes > 0)
            std::memcpy(inode.data() + INODE_HEADER_SIZE, tail.data(),
                        inline_bytes);
        for (uint32_t i = 0; i < inode_blocks; ++i)
            dev->writeBlock(inode_block + i,
                            inode.data() + static_cast<size_t>(i) * opts.block_size);

        // Extent table.
        std::vector<uint8_t> table(extent_blocks * opts.block_size, 0);
        for (uint32_t i = 0; i < layouts.size(); ++i) {
            uint8_t* slot = table.data() + static_cast<size_t>(i) * desc_size;
            if (opts.full_descriptors)
                serializeFull(slot, layouts[i].desc);
            else
                serializeCompact(slot, layouts[i].desc);
        }
        for (uint32_t i = 0; i < extent_blocks; ++i)
            dev->writeBlock(extent_block + i,
                            table.data() + static_cast<size_t>(i) * opts.block_size);

        // Superblock.
        std::vector<uint8_t> sb(opts.block_size, 0);
        storeU32(sb.data() + 0, MAGIC);
        storeU32(sb.data() + 4, VERSION);
        storeU32(sb.data() + 8, opts.block_size);
        storeU32(sb.data() + 12, total_blocks);
        storeU32(sb.data() + 16, inode_block);
        storeU32(sb.data() + 20, extent_block);
        storeU32(sb.data() + 24, static_cast<uint32_t>(layouts.size()));
        storeU32(sb.data() + 28, opts.full_descriptors ? 1u : 0u);
        storeU32(sb.data() + 32,
                 opts.enable_ztailpacking ? FEATURE_ZTAILPACKING : 0u);
        storeU32(sb.data() + 36, desc_size);
        storeU64(sb.data() + 40,
                 clusters.size() * static_cast<uint64_t>(opts.block_size) +
                     tail.size());
        dev->writeBlock(0, sb.data());

        result.device = dev;
        result.clusters = std::move(layouts);
        result.inode_block = inode_block;
        result.total_blocks = total_blocks;
        return result;
    }
};

ImageBuilder::ImageBuilder(Options opts) {
    if (!validateOptions(opts))
        opts.block_size = 4096;
    impl_ = std::make_unique<Impl>(std::move(opts));
}

ImageBuilder::~ImageBuilder() = default;

void ImageBuilder::addCluster(const uint8_t* data, bool all_zero) {
    std::vector<uint8_t> c(impl_->opts.block_size);
    if (data)
        std::memcpy(c.data(), data, impl_->opts.block_size);
    impl_->clusters.push_back(std::move(c));
    impl_->holes.push_back(all_zero);
}

void ImageBuilder::addTail(const uint8_t* data, size_t len) {
    if (len == 0 || len >= impl_->opts.block_size) return;
    impl_->tail.assign(data, data + len);
    impl_->has_tail = true;
}

BuildResult ImageBuilder::build() { return impl_->run(); }

} // namespace erofsmini

namespace erofsmini {

// ---------------------------------------------------------------------------
// ImageReader
// ---------------------------------------------------------------------------

bool ImageReader::open(IDevice* dev, std::string* error) {
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    if (!dev) return fail("null device");
    dev_ = dev;
    block_size_ = dev->blockSize();
    if (block_size_ < MIN_BLOCK_SIZE || block_size_ > MAX_BLOCK_SIZE ||
        (block_size_ & (block_size_ - 1)) != 0)
        return fail("invalid block size");

    std::vector<uint8_t> sb(block_size_);
    if (!dev_->readBlock(0, sb.data())) return fail("cannot read superblock");
    if (loadU32(sb.data()) != MAGIC) return fail("bad magic");
    if (loadU32(sb.data() + 4) != VERSION) return fail("unsupported version");
    if (loadU32(sb.data() + 8) != block_size_) return fail("block size mismatch");

    uint32_t inode_block = loadU32(sb.data() + 16);
    extent_block_ = loadU32(sb.data() + 20);
    extent_count_ = loadU32(sb.data() + 24);
    full_desc_ = loadU32(sb.data() + 28) != 0;
    file_size_ = loadU64(sb.data() + 40);

    inode_block_ = inode_block;

    inode_block_cache_.assign(block_size_, 0);
    if (!dev_->readBlock(inode_block_, inode_block_cache_.data()))
        return fail("cannot read inode");
    if (loadU32(inode_block_cache_.data()) != MAGIC)
        return fail("bad inode magic");

    uint32_t inode_blocks = loadU32(inode_block_cache_.data() + 36);
    if (inode_blocks > 1) {
        // Grow cache to cover all inode blocks (inline tail may span a block).
        inode_block_cache_.resize(static_cast<size_t>(inode_blocks) * block_size_);
        for (uint32_t i = 1; i < inode_blocks; ++i) {
            if (!dev_->readBlock(inode_block_ + i,
                                 inode_block_cache_.data() +
                                     static_cast<size_t>(i) * block_size_))
                return fail("cannot read inode continuation");
        }
    }
    uint32_t inline_bytes = loadU32(inode_block_cache_.data() + 40);
    inline_tail_ = inline_bytes > 0;

    const uint32_t desc_size = full_desc_ ? 16u : 8u;
    const uint32_t per_block = block_size_ / desc_size;
    descs_.resize(extent_count_);
    std::vector<uint8_t> table_block(block_size_);
    for (uint32_t i = 0; i < extent_count_; ++i) {
        uint32_t table_idx = i / per_block;
        uint32_t slot = i % per_block;
        if (!dev_->readBlock(extent_block_ + table_idx, table_block.data()))
            return fail("cannot read extent table");
        const uint8_t* p = table_block.data() +
                           static_cast<size_t>(slot) * desc_size;
        descs_[i] = full_desc_ ? parseFull(p) : parseCompact(p);
        if (descs_[i].clusterofs > MAX_CLUSTEROFS ||
            descs_[i].clusterofs >= block_size_)
            return fail("clusterofs out of range");
        const Descriptor& dd = descs_[i];
        if (dd.head != HeadType::HOLE && !dd.inline_tail) {
            if (dd.blkaddr == INVALID_ADDR || dd.blkaddr >= dev_->blockCount())
                return fail("descriptor block out of range");
            if (dd.head == HeadType::PLAIN && dd.clusterofs != 0)
                return fail("plain cluster must have zero clusterofs");
        }
    }
    return true;
}

bool ImageReader::decodeCluster(size_t index, uint64_t offset_in_cluster,
                                uint8_t* dst, size_t len,
                                std::string* error) {
    const Descriptor& d = descs_[index];

    if (d.head == HeadType::HOLE) {
        std::memset(dst, 0, len);
        return true;
    }

    if (d.inline_tail) {
        // Payload follows the inode header directly (ztailpacking).
        uint32_t header_size = loadU32(inode_block_cache_.data() + 44);
        const uint8_t* payload = inode_block_cache_.data() + header_size;
        // Compact descriptors do not carry tail_len; derive it from the
        // overall file size (the inline tail is always the final cluster).
        uint32_t tail_len = d.tail_len;
        if (tail_len == 0)
            tail_len = static_cast<uint32_t>(file_size_ % block_size_);
        if (tail_len == 0 && file_size_ > 0) tail_len = block_size_;
        if (offset_in_cluster + len > tail_len) {
            if (error) *error = "inline tail overrun";
            return false;
        }
        std::memcpy(dst, payload + offset_in_cluster, len);
        return true;
    }

    if (d.head == HeadType::PLAIN) {
        std::vector<uint8_t> block(block_size_);
        if (!dev_->readBlock(d.blkaddr, block.data())) {
            if (error) *error = "plain block read failed";
            return false;
        }
        if (offset_in_cluster + len > block_size_) return false;
        std::memcpy(dst, block.data() + offset_in_cluster, len);
        return true;
    }

    // HEAD1 / HEAD2: stream the compressed frame starting at clusterofs.
    Decoder dec(block_size_, static_cast<size_t>(offset_in_cluster), dst, len);
    std::vector<uint8_t> block(block_size_);
    uint32_t blk = d.blkaddr;
    uint32_t start = d.clusterofs;

    // A partial slice is complete as soon as the requested bytes were copied;
    // the decoder may still be mid-frame (no EOS consumed), which is fine.
    while (!dec.finished() && dec.taken() < len) {
        if (!dev_->readBlock(blk, block.data())) {
            if (error) *error = "compressed block read failed";
            return false;
        }
        if (!dec.feed(block.data() + start, block_size_ - start)) {
            if (error) *error = "decompression error";
            return false;
        }
        start = 0;
        ++blk;
        if (blk > dev_->blockCount() && dec.taken() < len) {
            if (error) *error = "frame runs past image";
            return false;
        }
    }
    if (dec.taken() != len) {
        if (error) *error = "short decompressed slice";
        return false;
    }
    return true;
}

size_t ImageReader::pread(uint64_t offset, void* dstv, size_t len) {
    if (!dev_ || len == 0) return 0;
    uint8_t* dst = static_cast<uint8_t*>(dstv);
    std::memset(dst, 0, len);

    if (offset >= file_size_) return 0;
    uint64_t end = std::min<uint64_t>(file_size_, offset + len);
    uint64_t remaining = end - offset;
    size_t done = 0;

    while (remaining > 0) {
        uint64_t cluster_index = offset / block_size_;
        uint64_t in_cluster = offset % block_size_;
        uint64_t avail = block_size_ - in_cluster;
        size_t chunk = static_cast<size_t>(std::min<uint64_t>(avail, remaining));

        if (cluster_index >= descs_.size()) {
            // Past EOF region: keep zero fill.
            break;
        }
        std::string error;
        if (!decodeCluster(static_cast<size_t>(cluster_index), in_cluster,
                           dst + done, chunk, &error))
            return done;
        offset += chunk;
        remaining -= chunk;
        done += chunk;
    }
    return done;
}

std::vector<uint8_t> ImageReader::readAll() {
    std::vector<uint8_t> out(static_cast<size_t>(file_size_));
    if (file_size_ > 0) {
        size_t got = pread(0, out.data(), out.size());
        out.resize(got);
    }
    return out;
}

} // namespace erofsmini
