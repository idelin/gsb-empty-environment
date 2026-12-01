#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace extsort {

// Opaque identifier of a block inside an IBlockStore.
using BlockId = std::uint64_t;

// Write handle for a single block. Implementations buffer at most one
// `page_size` byte page in memory, so the engine's memory budget can be
// reasoned about in whole pages.
class IBlockWriter {
public:
    virtual ~IBlockWriter() = default;
    virtual void append(const void* data, std::size_t size) = 0;
    // Flush any buffered page and release in-memory resources.
    virtual void finish() = 0;
};

// Sequential read handle for a single block. Reads are served from a
// one-page buffer.
class IBlockReader {
public:
    virtual ~IBlockReader() = default;
    // Reads exactly size bytes into out; returns false at clean EOF before
    // any byte was consumed, throws on truncated blocks.
    virtual bool read(void* out, std::size_t size) = 0;
    virtual void close() = 0;
};

// Injectable block storage abstraction. A store owns a collection of
// independently readable/writable blocks and must be able to delete blocks
// eagerly so intermediate merge artifacts never accumulate.
class IBlockStore {
public:
    virtual ~IBlockStore() = default;

    virtual BlockId create_block() = 0;
    virtual std::unique_ptr<IBlockWriter> open_writer(BlockId id,
                                                      std::size_t page_size) = 0;
    virtual std::unique_ptr<IBlockReader> open_reader(BlockId id,
                                                      std::size_t page_size) = 0;
    virtual std::uint64_t block_size(BlockId id) const = 0;
    virtual void remove_block(BlockId id) = 0;
};

// Block store backed by temporary files inside `base_dir` (defaults to the
// TMPDIR/TEMP/TMP environment or "/tmp"). The directory and every block file
// are removed on destruction, even when exceptions escape, so no temporary
// files are ever left behind.
class TempFileBlockStore final : public IBlockStore {
public:
    explicit TempFileBlockStore(std::string base_dir = {});
    ~TempFileBlockStore() override;

    TempFileBlockStore(const TempFileBlockStore&) = delete;
    TempFileBlockStore& operator=(const TempFileBlockStore&) = delete;

    BlockId create_block() override;
    std::unique_ptr<IBlockWriter> open_writer(BlockId id,
                                              std::size_t page_size) override;
    std::unique_ptr<IBlockReader> open_reader(BlockId id,
                                              std::size_t page_size) override;
    std::uint64_t block_size(BlockId id) const override;
    void remove_block(BlockId id) override;

    const std::string& directory() const noexcept { return dir_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string dir_;
};

// Fully in-memory block store; handy for tests and for embedding the engine
// in processes without a filesystem.
class InMemoryBlockStore final : public IBlockStore {
public:
    InMemoryBlockStore();
    ~InMemoryBlockStore() override;

    BlockId create_block() override;
    std::unique_ptr<IBlockWriter> open_writer(BlockId id,
                                              std::size_t page_size) override;
    std::unique_ptr<IBlockReader> open_reader(BlockId id,
                                              std::size_t page_size) override;
    std::uint64_t block_size(BlockId id) const override;
    void remove_block(BlockId id) override;

    std::size_t total_bytes() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace extsort
