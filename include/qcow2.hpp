#ifndef QCOW2_QCOW2_HPP
#define QCOW2_QCOW2_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace qcow2 {

inline constexpr uint32_t kMagic = 0x514649FBU;
inline constexpr uint32_t kVersion = 3U;
inline constexpr uint64_t kCopiedFlag = 1ULL << 63U;
inline constexpr uint64_t kCompressedFlag = 1ULL << 62U;
inline constexpr uint64_t kZeroFlag = 1ULL;
inline constexpr uint64_t kOffsetMask = 0x00FFFFFFFFFFFE00ULL;
inline constexpr std::size_t kHeaderSize = 104U;
inline constexpr uint32_t kDefaultRefcountOrder = 4U;
inline constexpr uint32_t QCOW_MAGIC = kMagic;
inline constexpr uint64_t QCOW_OFLAG_COPIED = kCopiedFlag;
inline constexpr uint64_t QCOW_OFLAG_COMPRESSED = kCompressedFlag;
inline constexpr uint64_t QCOW_OFLAG_ZERO = kZeroFlag;
inline constexpr uint64_t QCOW_OFLAG_OFFSET_MASK = kOffsetMask;

class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Header {
    uint32_t magic = kMagic;
    uint32_t version = kVersion;
    uint64_t backing_file_offset = 0;
    uint32_t backing_file_size = 0;
    uint32_t cluster_bits = 16;
    uint64_t size = 0;
    uint32_t crypt_method = 0;
    uint32_t l1_size = 0;
    uint64_t l1_table_offset = 0;
    uint64_t refcount_table_offset = 0;
    uint32_t refcount_table_clusters = 1;
    uint32_t nb_snapshots = 0;
    uint64_t snapshots_offset = 0;
    uint64_t incompatible_features = 0;
    uint64_t compatible_features = 0;
    uint64_t autoclear_features = 0;
    uint32_t refcount_order = kDefaultRefcountOrder;
    uint32_t header_length = static_cast<uint32_t>(kHeaderSize);

    static Header decode(const uint8_t* data, std::size_t size);
    static Header decode(const std::array<uint8_t, kHeaderSize>& data);

    std::array<uint8_t, kHeaderSize> encode() const;
    void validate() const;

    uint64_t clusterSize() const;
    uint64_t l1TableBytes() const;
    uint64_t refcountTableBytes() const;
};

struct CreateOptions {
    uint64_t virtual_size = 0;
    uint32_t cluster_bits = 16;
    uint32_t refcount_order = kDefaultRefcountOrder;
    std::string backing_file;
    uint64_t backing_size = 0;
    uint32_t anticipated_snapshots = 16;
};

struct OpenOptions {
    bool read_only = false;
    bool open_backing_file = true;
    std::string backing_file;
};

struct Snapshot {
    uint32_t id = 0;
    std::string name;
    uint64_t l1_table_offset = 0;
    uint32_t l1_size = 0;
    uint32_t date_sec = 0;
    uint32_t date_nsec = 0;
    uint64_t vm_clock_nsec = 0;
};

struct AuditReport {
    bool ok = true;
    std::vector<std::string> errors;
    uint64_t allocated_clusters = 0;
    uint64_t referenced_clusters = 0;

    std::string summary() const;
};

class Image {
public:
    struct Impl;

    Image();
    ~Image();
    Image(Image&&) noexcept;
    Image& operator=(Image&&) noexcept;
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    static Image create(const std::string& path, const CreateOptions& options);
    static Image open(const std::string& path, const OpenOptions& options = OpenOptions{});

    const std::string& path() const;
    bool readOnly() const;
    Header header() const;
    uint64_t virtualSize() const;
    uint64_t size() const;
    uint64_t clusterSize() const;
    uint32_t clusterBits() const;
    std::string backingFile() const;

    void read(uint64_t offset, void* destination, std::size_t size) const;
    std::vector<uint8_t> read(uint64_t offset, std::size_t size) const;
    void write(uint64_t offset, const void* source, std::size_t size);
    std::vector<uint8_t> readAt(uint64_t offset, std::size_t size) const;
    void readAt(uint64_t offset, void* destination, std::size_t size) const;
    void writeAt(uint64_t offset, const void* source, std::size_t size);
    void writeZeroes(uint64_t offset, std::size_t size);
    void discard(uint64_t offset, std::size_t size);

    Snapshot createSnapshot(const std::string& name);
    std::vector<Snapshot> listSnapshots() const;
    std::vector<Snapshot> snapshots() const;
    Snapshot snapshot(const std::string& name) const;
    void readSnapshot(const Snapshot& snapshot, uint64_t offset, void* destination,
                      std::size_t size) const;
    std::vector<uint8_t> readSnapshot(const Snapshot& snapshot, uint64_t offset,
                                      std::size_t size) const;
    void readSnapshot(uint32_t id, uint64_t offset, void* destination,
                      std::size_t size) const;
    std::vector<uint8_t> readSnapshot(uint32_t id, uint64_t offset,
                                      std::size_t size) const;
    void readSnapshot(const std::string& name, uint64_t offset,
                      void* destination, std::size_t size) const;
    std::vector<uint8_t> readSnapshot(const std::string& name, uint64_t offset,
                                      std::size_t size) const;

    AuditReport audit() const;
    void verify() const;
    void flush();
    void close();

private:
    explicit Image(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

using Qcow2Image = Image;
using Qcow2Header = Header;

}  // namespace qcow2

#endif
