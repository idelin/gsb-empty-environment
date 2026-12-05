#include "common.hpp"

#include <cstdio>
#include <fstream>

namespace isorr {

bool MemoryImage::readBlocks(uint32_t lba, uint32_t n, uint8_t* dst) const {
    if (n == 0) return true;
    uint64_t start = static_cast<uint64_t>(lba) * kBlockSize;
    uint64_t end = start + static_cast<uint64_t>(n) * kBlockSize;
    if (end > data_.size()) return false;
    std::memcpy(dst, data_.data() + start, static_cast<size_t>(end - start));
    return true;
}

struct FileImage::Impl {
    std::ifstream in;
};

FileImage::~FileImage() = default;

bool FileImage::open(const std::string& path, std::unique_ptr<FileImage>& out,
                     std::string& err) {
    auto img = std::unique_ptr<FileImage>(new FileImage());
    img->impl_ = std::make_unique<Impl>();
    img->impl_->in.open(path, std::ios::binary | std::ios::ate);
    if (!img->impl_->in) {
        err = "cannot open image: " + path;
        return false;
    }
    std::streamoff len = img->impl_->in.tellg();
    if (len < 0 || (len % kBlockSize) != 0) {
        err = "image size is not a multiple of 2048";
        return false;
    }
    img->blocks_ = narrow<uint32_t>(static_cast<uint64_t>(len) / kBlockSize);
    out = std::move(img);
    return true;
}

bool FileImage::readBlocks(uint32_t lba, uint32_t n, uint8_t* dst) const {
    if (n == 0) return true;
    uint64_t start = static_cast<uint64_t>(lba) * kBlockSize;
    uint64_t end = start + static_cast<uint64_t>(n) * kBlockSize;
    if (end > static_cast<uint64_t>(blocks_) * kBlockSize) return false;
    impl_->in.clear();
    impl_->in.seekg(static_cast<std::streamoff>(start));
    impl_->in.read(reinterpret_cast<char*>(dst),
                   static_cast<std::streamsize>(static_cast<uint64_t>(n) * kBlockSize));
    return impl_->in.good() || impl_->in.eof();
}

// --- common.hpp string/date helpers ---

std::string trimField(const uint8_t* p, uint8_t len) {
    size_t end = len;
    while (end > 0 && (p[end - 1] == ' ' || p[end - 1] == 0)) --end;
    return std::string(reinterpret_cast<const char*>(p), end);
}

void fillField(uint8_t* dst, uint8_t cap, const std::string& value) {
    size_t n = value.size() > cap ? cap : value.size();
    for (size_t i = 0; i < n; ++i) dst[i] = narrow<uint8_t>(value[i]);
    for (size_t i = n; i < cap; ++i) dst[i] = ' ';
}

// 1900-based year for the 7-byte dir record date.
void encodeDirDate(uint8_t* p) {
    p[0] = narrow<uint8_t>(kFixedYear - 1900);
    p[1] = 1;
    p[2] = 1;
    p[3] = 0;
    p[4] = 0;
    p[5] = 0;
    p[6] = 15;  // UTC offset in 15-minute units; 15 == 0 offset.
}

// 17-byte PVD date: ASCII "YYYYMMDDHHMMSSCCO" where O is GMT offset quarter.
void encodePvdDate(uint8_t* p) {
    static const char kText[16] = {'2', '0', '2', '6', '0', '1', '0', '1',
                                   '0', '0', '0', '0', '0', '0', '0', '0'};
    for (size_t i = 0; i < 16; ++i) p[i] = narrow<uint8_t>(kText[i]);
    p[16] = 0;
}

}  // namespace isorr
