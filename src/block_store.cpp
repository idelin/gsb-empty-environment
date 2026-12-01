#include "extsort/block_store.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <random>
#include <stdexcept>
#include <unordered_map>
#include <filesystem>

namespace extsort {

namespace {

// Writes through a single-page buffer; payloads larger than a page are
// streamed in page-sized chunks so an oversized record never forces a
// matching-sized allocation.
class BufferedFileWriter final : public IBlockWriter {
public:
    BufferedFileWriter(const std::string& path, std::size_t page_size)
        : stream_(path, std::ios::binary | std::ios::trunc),
          buf_(page_size, '\0') {
        if (!stream_) throw std::runtime_error("extsort: cannot open block");
    }

    ~BufferedFileWriter() override {
        try { finish(); } catch (...) { /* destructor stays noexcept */ }
    }

    void append(const void* data, std::size_t size) override {
        const auto* bytes = static_cast<const char*>(data);
        while (size > 0) {
            const std::size_t room = buf_.size() - used_;
            if (room == 0) flush();
            const std::size_t take = std::min(size, buf_.size() - used_);
            std::copy(bytes, bytes + take, buf_.begin() +
                                              static_cast<std::ptrdiff_t>(used_));
            used_ += take;
            bytes += take;
            size -= take;
            if (used_ == buf_.size()) flush();
        }
    }

    void finish() override {
        if (finished_) return;
        flush();
        stream_.close();
        finished_ = true;
    }

private:
    void flush() {
        if (used_ == 0) return;
        stream_.write(buf_.data(), static_cast<std::streamsize>(used_));
        if (!stream_) throw std::runtime_error("extsort: block write failed");
        written_ += used_;
        used_ = 0;
    }

    std::ofstream stream_;
    std::string buf_;
    std::size_t used_ = 0;
    std::size_t written_ = 0;
    bool finished_ = false;
};

class BufferedFileReader final : public IBlockReader {
public:
    BufferedFileReader(const std::string& path, std::size_t page_size)
        : stream_(path, std::ios::binary), buf_(page_size, '\0') {
        if (!stream_) throw std::runtime_error("extsort: cannot open block");
    }

    bool read(void* out, std::size_t size) override {
        auto* dst = static_cast<char*>(out);
        while (size > 0) {
            if (pos_ == avail_) {
                stream_.read(buf_.data(),
                             static_cast<std::streamsize>(buf_.size()));
                avail_ = static_cast<std::size_t>(stream_.gcount());
                pos_ = 0;
                if (avail_ == 0) {
                    if (size == 0) return true;
                    return dst != out; // clean EOF only before any byte
                }
            }
            const std::size_t take = std::min(size, avail_ - pos_);
            std::copy(buf_.begin() + static_cast<std::ptrdiff_t>(pos_),
                      buf_.begin() +
                          static_cast<std::ptrdiff_t>(pos_ + take),
                      dst);
            pos_ += take;
            dst += take;
            size -= take;
        }
        return true;
    }

    void close() override { stream_.close(); }

private:
    std::ifstream stream_;
    std::string buf_;
    std::size_t pos_ = 0;
    std::size_t avail_ = 0;
};

std::string default_temp_dir() {
    for (const char* var : {"TMPDIR", "TEMP", "TMP"}) {
        if (const char* v = std::getenv(var); v != nullptr && *v != '\0') {
            return v;
        }
    }
    return "/tmp";
}

} // namespace

struct TempFileBlockStore::Impl {
    std::unordered_map<BlockId, std::uint64_t> sizes;
    BlockId next_id = 1;
};

TempFileBlockStore::TempFileBlockStore(std::string base_dir)
    : impl_(std::make_unique<Impl>()) {
    if (base_dir.empty()) base_dir = default_temp_dir();
    const auto seed = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    std::mt19937_64 rng(seed ^
                        static_cast<std::uint64_t>(
                            reinterpret_cast<std::uintptr_t>(this)));
    std::uniform_int_distribution<std::uint64_t> dist;

    namespace fs = std::filesystem;
    const fs::path base(base_dir);
    std::error_code ec;
    fs::create_directories(base, ec);
    for (int attempt = 0; attempt < 64; ++attempt) {
        fs::path candidate =
            base / ("extsort-" + std::to_string(dist(rng)));
        if (fs::create_directory(candidate, ec) && !ec) {
            dir_ = candidate.string();
            return;
        }
        ec.clear();
    }
    throw std::runtime_error("extsort: cannot create temp directory");
}

TempFileBlockStore::~TempFileBlockStore() {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!dir_.empty()) fs::remove_all(dir_, ec);
}

BlockId TempFileBlockStore::create_block() {
    const BlockId id = impl_->next_id++;
    impl_->sizes.emplace(id, 0);
    return id;
}

std::unique_ptr<IBlockWriter>
TempFileBlockStore::open_writer(BlockId id, std::size_t page_size) {
    if (!impl_->sizes.count(id))
        throw std::invalid_argument("extsort: unknown block id");
    const std::string path =
        dir_ + "/block-" + std::to_string(id) + ".tmp";
    return std::make_unique<BufferedFileWriter>(path, page_size);
}

std::unique_ptr<IBlockReader>
TempFileBlockStore::open_reader(BlockId id, std::size_t page_size) {
    if (!impl_->sizes.count(id))
        throw std::invalid_argument("extsort: unknown block id");
    const std::string path =
        dir_ + "/block-" + std::to_string(id) + ".tmp";
    return std::make_unique<BufferedFileReader>(path, page_size);
}

std::uint64_t TempFileBlockStore::block_size(BlockId id) const {
    auto it = impl_->sizes.find(id);
    if (it == impl_->sizes.end()) return 0;
    std::error_code ec;
    const auto sz = std::filesystem::file_size(
        dir_ + "/block-" + std::to_string(id) + ".tmp", ec);
    return ec ? 0 : static_cast<std::uint64_t>(sz);
}

void TempFileBlockStore::remove_block(BlockId id) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::remove(dir_ + "/block-" + std::to_string(id) + ".tmp", ec);
    impl_->sizes.erase(id);
}

// ---------------------------------------------------------------------------

namespace {

class MemoryBlockWriter final : public IBlockWriter {
public:
    explicit MemoryBlockWriter(std::string& target) : target_(target) {}
    void append(const void* data, std::size_t size) override {
        target_.append(static_cast<const char*>(data), size);
    }
    void finish() override {}

private:
    std::string& target_;
};

class MemoryBlockReader final : public IBlockReader {
public:
    explicit MemoryBlockReader(const std::string& data) : data_(data) {}
    bool read(void* out, std::size_t size) override {
        if (pos_ + size > data_.size()) return false;
        std::copy(data_.begin() + static_cast<std::ptrdiff_t>(pos_),
                  data_.begin() +
                      static_cast<std::ptrdiff_t>(pos_ + size),
                  static_cast<char*>(out));
        pos_ += size;
        return true;
    }
    void close() override {}

private:
    const std::string& data_;
    std::size_t pos_ = 0;
};

} // namespace

struct InMemoryBlockStore::Impl {
    std::unordered_map<BlockId, std::string> blocks;
    BlockId next_id = 1;
};

InMemoryBlockStore::InMemoryBlockStore() = default;
InMemoryBlockStore::~InMemoryBlockStore() = default;

BlockId InMemoryBlockStore::create_block() {
    if (!impl_) impl_ = std::make_unique<Impl>();
    const BlockId id = impl_->next_id++;
    impl_->blocks.emplace(id, std::string{});
    return id;
}

std::unique_ptr<IBlockWriter>
InMemoryBlockStore::open_writer(BlockId id, std::size_t) {
    if (!impl_ || !impl_->blocks.count(id))
        throw std::invalid_argument("extsort: unknown block id");
    return std::make_unique<MemoryBlockWriter>(impl_->blocks[id]);
}

std::unique_ptr<IBlockReader>
InMemoryBlockStore::open_reader(BlockId id, std::size_t) {
    if (!impl_ || !impl_->blocks.count(id))
        throw std::invalid_argument("extsort: unknown block id");
    return std::make_unique<MemoryBlockReader>(impl_->blocks[id]);
}

std::uint64_t InMemoryBlockStore::block_size(BlockId id) const {
    if (!impl_) return 0;
    auto it = impl_->blocks.find(id);
    return it == impl_->blocks.end()
               ? 0
               : static_cast<std::uint64_t>(it->second.size());
}

void InMemoryBlockStore::remove_block(BlockId id) {
    if (impl_) impl_->blocks.erase(id);
}

std::size_t InMemoryBlockStore::total_bytes() const noexcept {
    if (!impl_) return 0;
    std::size_t total = 0;
    for (const auto& [id, data] : impl_->blocks) total += data.size();
    return total;
}

} // namespace extsort
