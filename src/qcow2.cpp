#include "qcow2.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>

namespace qcow2 {
namespace {

uint16_t loadBe16(const uint8_t* data) noexcept
{
    return static_cast<uint16_t>((static_cast<uint16_t>(data[0]) << 8U) |
                                 static_cast<uint16_t>(data[1]));
}

uint32_t loadBe32(const uint8_t* data) noexcept
{
    return (static_cast<uint32_t>(data[0]) << 24U) |
           (static_cast<uint32_t>(data[1]) << 16U) |
           (static_cast<uint32_t>(data[2]) << 8U) |
           static_cast<uint32_t>(data[3]);
}

uint64_t loadBe64(const uint8_t* data) noexcept
{
    return (static_cast<uint64_t>(data[0]) << 56U) |
           (static_cast<uint64_t>(data[1]) << 48U) |
           (static_cast<uint64_t>(data[2]) << 40U) |
           (static_cast<uint64_t>(data[3]) << 32U) |
           (static_cast<uint64_t>(data[4]) << 24U) |
           (static_cast<uint64_t>(data[5]) << 16U) |
           (static_cast<uint64_t>(data[6]) << 8U) |
           static_cast<uint64_t>(data[7]);
}

void storeBe16(uint8_t* data, uint16_t value) noexcept
{
    data[0] = static_cast<uint8_t>(value >> 8U);
    data[1] = static_cast<uint8_t>(value);
}

void storeBe32(uint8_t* data, uint32_t value) noexcept
{
    data[0] = static_cast<uint8_t>(value >> 24U);
    data[1] = static_cast<uint8_t>(value >> 16U);
    data[2] = static_cast<uint8_t>(value >> 8U);
    data[3] = static_cast<uint8_t>(value);
}

void storeBe64(uint8_t* data, uint64_t value) noexcept
{
    data[0] = static_cast<uint8_t>(value >> 56U);
    data[1] = static_cast<uint8_t>(value >> 48U);
    data[2] = static_cast<uint8_t>(value >> 40U);
    data[3] = static_cast<uint8_t>(value >> 32U);
    data[4] = static_cast<uint8_t>(value >> 24U);
    data[5] = static_cast<uint8_t>(value >> 16U);
    data[6] = static_cast<uint8_t>(value >> 8U);
    data[7] = static_cast<uint8_t>(value);
}

uint64_t checkedAdd(uint64_t left, uint64_t right, const char* context)
{
    if (right > std::numeric_limits<uint64_t>::max() - left) {
        throw Error(std::string(context) + ": 64-bit addition overflow");
    }
    return left + right;
}

uint64_t checkedMul(uint64_t left, uint64_t right, const char* context)
{
    if (left != 0U && right > std::numeric_limits<uint64_t>::max() / left) {
        throw Error(std::string(context) + ": 64-bit multiplication overflow");
    }
    return left * right;
}

uint64_t checkedDivRoundUp(uint64_t value, uint64_t divisor, const char* context)
{
    if (divisor == 0U) {
        throw Error(std::string(context) + ": division by zero");
    }
    return value / divisor + (value % divisor == 0U ? 0U : 1U);
}

uint64_t checkedRoundUp(uint64_t value, uint64_t alignment, const char* context)
{
    if (alignment == 0U) {
        throw Error(std::string(context) + ": zero alignment");
    }
    const uint64_t remainder = value % alignment;
    if (remainder == 0U) {
        return value;
    }
    return checkedAdd(value, alignment - remainder, context);
}

uint64_t checkedToU64(std::size_t value, const char* context)
{
    if (value > std::numeric_limits<uint64_t>::max()) {
        throw Error(std::string(context) + ": size does not fit in 64 bits");
    }
    return static_cast<uint64_t>(value);
}

std::size_t checkedToSize(uint64_t value, const char* context)
{
    if (value > std::numeric_limits<std::size_t>::max()) {
        throw Error(std::string(context) + ": value does not fit in size_t");
    }
    return static_cast<std::size_t>(value);
}

uint64_t requireNonZeroCluster(uint64_t value, uint64_t cluster_size, const char* context)
{
    if (value == 0U) {
        throw Error(std::string(context) + ": offset must not be zero");
    }
    if (value % cluster_size != 0U) {
        throw Error(std::string(context) + ": offset is not cluster aligned");
    }
    if (value > kOffsetMask) {
        throw Error(std::string(context) + ": offset is not representable");
    }
    return value;
}

void validateClusterBits(uint32_t cluster_bits)
{
    if (cluster_bits < 9U || cluster_bits > 21U) {
        throw Error("cluster_bits must be in the range 9..21");
    }
}

uint64_t clusterSizeFromBits(uint32_t cluster_bits)
{
    validateClusterBits(cluster_bits);
    return uint64_t{1} << cluster_bits;
}

class File {
public:
    File(const std::string& path, bool read_only, bool create_new)
        : path_(path), read_only_(read_only)
    {
        std::ios::openmode mode = std::ios::binary;
        if (read_only) {
            mode |= std::ios::in;
        } else if (create_new) {
            mode |= std::ios::in | std::ios::out | std::ios::trunc;
        } else {
            mode |= std::ios::in | std::ios::out;
        }

        stream_.open(path, mode);
        if (!stream_.is_open()) {
            throw Error("cannot open image file: " + path);
        }
        size_ = querySize();
    }

    ~File()
    {
        try {
            close();
        } catch (...) {
        }
    }

    File(const File&) = delete;
    File& operator=(const File&) = delete;

    const std::string& path() const noexcept { return path_; }
    bool readOnly() const noexcept { return read_only_; }
    uint64_t size() const noexcept { return size_; }

    void readExact(uint64_t offset, void* destination, std::size_t size)
    {
        readAt(offset, destination, size, true);
    }

    void readOrZero(uint64_t offset, void* destination, std::size_t size)
    {
        readAt(offset, destination, size, false);
    }

    void write(uint64_t offset, const void* source, std::size_t size)
    {
        if (read_only_) {
            throw Error("image file is read-only: " + path_);
        }
        if (size == 0U) {
            return;
        }
        checkedAdd(offset, checkedToU64(size, "write size"), "write range");

        const auto* bytes = static_cast<const uint8_t*>(source);
        std::size_t written = 0U;
        while (written < size) {
            const uint64_t current = checkedAdd(
                offset, checkedToU64(written, "write offset"), "write offset");
            const std::size_t chunk = std::min<std::size_t>(
                size - written,
                static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max()));
            stream_.clear();
            stream_.seekp(static_cast<std::streamoff>(current), std::ios::beg);
            if (!stream_) {
                throw Error("cannot seek image file: " + path_);
            }
            stream_.write(reinterpret_cast<const char*>(bytes + written),
                          static_cast<std::streamsize>(chunk));
            if (!stream_) {
                throw Error("cannot write image file: " + path_);
            }
            written += chunk;
        }
        size_ = std::max(size_, checkedAdd(offset, checkedToU64(size, "write size"),
                                           "write end"));
    }

    void writeZeros(uint64_t offset, uint64_t size)
    {
        static const std::array<uint8_t, 65536U> zeros{};
        uint64_t remaining = size;
        uint64_t current = offset;
        while (remaining != 0U) {
            const std::size_t chunk = static_cast<std::size_t>(
                std::min<uint64_t>(remaining, zeros.size()));
            write(current, zeros.data(), chunk);
            current = checkedAdd(current, chunk, "zero fill offset");
            remaining -= chunk;
        }
    }

    void resize(uint64_t new_size)
    {
        if (read_only_) {
            throw Error("image file is read-only: " + path_);
        }
        if (new_size == size_) {
            return;
        }
        stream_.flush();
        std::error_code error;
        std::filesystem::resize_file(path_, static_cast<std::uintmax_t>(new_size),
                                     error);
        if (error) {
            throw Error("cannot resize image file: " + path_ + ": " + error.message());
        }
        size_ = new_size;
    }

    void flush()
    {
        if (!read_only_) {
            stream_.flush();
            if (!stream_) {
                throw Error("cannot flush image file: " + path_);
            }
        }
    }

    void close()
    {
        if (stream_.is_open()) {
            if (!read_only_) {
                stream_.flush();
            }
            stream_.close();
        }
    }

private:
    uint64_t querySize()
    {
        stream_.clear();
        stream_.seekg(0, std::ios::end);
        const std::streampos end = stream_.tellg();
        if (end < std::streampos(0)) {
            throw Error("cannot determine image size: " + path_);
        }
        const auto value = static_cast<std::uintmax_t>(end);
        if (value > std::numeric_limits<uint64_t>::max()) {
            throw Error("image file is too large: " + path_);
        }
        stream_.clear();
        return static_cast<uint64_t>(value);
    }

    void readAt(uint64_t offset, void* destination, std::size_t size, bool exact)
    {
        auto* bytes = static_cast<uint8_t*>(destination);
        if (size == 0U) {
            return;
        }
        if (exact && size > size_ - std::min(size_, offset)) {
            throw Error("unexpected end of image file: " + path_);
        }

        std::size_t completed = 0U;
        while (completed < size) {
            if (completed > size_ - std::min(size_, offset)) {
                break;
            }
            const uint64_t current = checkedAdd(
                offset, checkedToU64(completed, "read offset"), "read offset");
            if (current >= size_) {
                break;
            }
            const std::size_t available = checkedToSize(size_ - current, "read length");
            const std::size_t chunk = std::min<std::size_t>(
                std::min<std::size_t>(size - completed, available),
                static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max()));
            stream_.clear();
            stream_.seekg(static_cast<std::streamoff>(current), std::ios::beg);
            if (!stream_) {
                throw Error("cannot seek image file: " + path_);
            }
            stream_.read(reinterpret_cast<char*>(bytes + completed),
                         static_cast<std::streamsize>(chunk));
            const std::streamsize got = stream_.gcount();
            if (got <= 0) {
                break;
            }
            completed += static_cast<std::size_t>(got);
            if (static_cast<std::size_t>(got) < chunk) {
                break;
            }
        }

        if (completed < size) {
            if (exact) {
                throw Error("unexpected end of image file: " + path_);
            }
            std::memset(bytes + completed, 0, size - completed);
        }
    }

    std::string path_;
    bool read_only_ = false;
    std::fstream stream_;
    uint64_t size_ = 0U;
};

}  // namespace

Header Header::decode(const uint8_t* data, std::size_t size)
{
    if (data == nullptr || size < kHeaderSize) {
        throw Error("QCOW2 header is shorter than 104 bytes");
    }
    Header header;
    header.magic = loadBe32(data + 0U);
    header.version = loadBe32(data + 4U);
    header.backing_file_offset = loadBe64(data + 8U);
    header.backing_file_size = loadBe32(data + 16U);
    header.cluster_bits = loadBe32(data + 20U);
    header.size = loadBe64(data + 24U);
    header.crypt_method = loadBe32(data + 32U);
    header.l1_size = loadBe32(data + 36U);
    header.l1_table_offset = loadBe64(data + 40U);
    header.refcount_table_offset = loadBe64(data + 48U);
    header.refcount_table_clusters = loadBe32(data + 56U);
    header.nb_snapshots = loadBe32(data + 60U);
    header.snapshots_offset = loadBe64(data + 64U);
    header.incompatible_features = loadBe64(data + 72U);
    header.compatible_features = loadBe64(data + 80U);
    header.autoclear_features = loadBe64(data + 88U);
    header.refcount_order = loadBe32(data + 96U);
    header.header_length = loadBe32(data + 100U);
    header.validate();
    return header;
}

Header Header::decode(const std::array<uint8_t, kHeaderSize>& data)
{
    return decode(data.data(), data.size());
}

std::array<uint8_t, kHeaderSize> Header::encode() const
{
    std::array<uint8_t, kHeaderSize> data{};
    storeBe32(data.data() + 0U, magic);
    storeBe32(data.data() + 4U, version);
    storeBe64(data.data() + 8U, backing_file_offset);
    storeBe32(data.data() + 16U, backing_file_size);
    storeBe32(data.data() + 20U, cluster_bits);
    storeBe64(data.data() + 24U, size);
    storeBe32(data.data() + 32U, crypt_method);
    storeBe32(data.data() + 36U, l1_size);
    storeBe64(data.data() + 40U, l1_table_offset);
    storeBe64(data.data() + 48U, refcount_table_offset);
    storeBe32(data.data() + 56U, refcount_table_clusters);
    storeBe32(data.data() + 60U, nb_snapshots);
    storeBe64(data.data() + 64U, snapshots_offset);
    storeBe64(data.data() + 72U, incompatible_features);
    storeBe64(data.data() + 80U, compatible_features);
    storeBe64(data.data() + 88U, autoclear_features);
    storeBe32(data.data() + 96U, refcount_order);
    storeBe32(data.data() + 100U, header_length);
    return data;
}

uint64_t Header::clusterSize() const
{
    return clusterSizeFromBits(cluster_bits);
}

uint64_t Header::l1TableBytes() const
{
    return checkedMul(l1_size, sizeof(uint64_t), "L1 table size");
}

uint64_t Header::refcountTableBytes() const
{
    return checkedMul(refcount_table_clusters, clusterSize(),
                      "refcount table size");
}

void Header::validate() const
{
    if (magic != kMagic) {
        throw Error("invalid QCOW2 magic");
    }
    if (version != kVersion) {
        throw Error("unsupported QCOW2 version");
    }
    validateClusterBits(cluster_bits);
    const uint64_t cluster_size = uint64_t{1} << cluster_bits;
    if (refcount_order != kDefaultRefcountOrder) {
        throw Error("only 16-bit refcounts (refcount_order = 4) are supported");
    }
    if (crypt_method != 0U) {
        throw Error("encrypted QCOW2 images are not supported");
    }
    if (header_length < kHeaderSize || header_length > cluster_size) {
        throw Error("header_length is outside the header cluster");
    }
    if (incompatible_features != 0U) {
        throw Error("unsupported incompatible QCOW2 features");
    }
    if (refcount_table_clusters == 0U) {
        throw Error("refcount_table_clusters must not be zero");
    }

    const uint64_t l2_entries = cluster_size / sizeof(uint64_t);
    const uint64_t bytes_per_l1_entry =
        checkedMul(cluster_size, l2_entries, "L1 coverage");
    const uint64_t minimum_l1_size =
        checkedDivRoundUp(size, bytes_per_l1_entry, "L1 entry count");
    if (static_cast<uint64_t>(l1_size) < minimum_l1_size) {
        throw Error("l1_size does not cover the virtual disk size");
    }
    if (l1_size > 0U) {
        (void)requireNonZeroCluster(l1_table_offset, cluster_size,
                                    "l1_table_offset");
        const uint64_t l1_bytes = l1TableBytes();
        (void)checkedAdd(l1_table_offset, l1_bytes, "L1 table range");
    } else if (l1_table_offset != 0U) {
        throw Error("empty L1 table must use a zero offset");
    }

    (void)requireNonZeroCluster(refcount_table_offset, cluster_size,
                                "refcount_table_offset");
    const uint64_t refcount_bytes = refcountTableBytes();
    (void)checkedAdd(refcount_table_offset, refcount_bytes,
                     "refcount table range");

    if (backing_file_size != 0U) {
        if (backing_file_offset == 0U) {
            throw Error("backing_file_offset is zero with a non-empty name");
        }
        (void)checkedAdd(backing_file_offset, backing_file_size,
                         "backing file range");
    } else if (backing_file_offset != 0U) {
        throw Error("backing_file_offset is set with an empty name");
    }
    if (nb_snapshots != 0U) {
        (void)requireNonZeroCluster(snapshots_offset, cluster_size,
                                    "snapshots_offset");
    } else if (snapshots_offset != 0U) {
        throw Error("snapshots_offset is set without snapshots");
    }
}

std::string AuditReport::summary() const
{
    if (ok) {
        std::ostringstream stream;
        stream << "consistent: " << allocated_clusters
               << " allocated clusters, " << referenced_clusters
               << " referenced clusters";
        return stream.str();
    }

    std::ostringstream stream;
    stream << "inconsistent: " << errors.size() << " error(s)";
    for (const std::string& error : errors) {
        stream << "\n" << error;
    }
    return stream.str();
}

namespace {

constexpr std::size_t kSnapshotHeaderSize = 40U;

std::string snapshotIdString(uint32_t id)
{
    return std::to_string(id);
}

uint64_t snapshotRecordBytes(const Snapshot& snapshot)
{
    const uint64_t id_size = checkedToU64(snapshotIdString(snapshot.id).size(),
                                          "snapshot id");
    const uint64_t name_size = checkedToU64(snapshot.name.size(),
                                            "snapshot name");
    const uint64_t raw = checkedAdd(kSnapshotHeaderSize,
                                    checkedAdd(id_size, name_size,
                                               "snapshot record"),
                                    "snapshot record");
    return checkedRoundUp(raw, 8U, "snapshot record alignment");
}

uint64_t snapshotTableBytes(const std::vector<Snapshot>& snapshots)
{
    uint64_t bytes = 0U;
    for (const Snapshot& snapshot : snapshots) {
        bytes = checkedAdd(bytes, snapshotRecordBytes(snapshot),
                           "snapshot table");
    }
    return bytes;
}

std::vector<uint8_t> serializeSnapshots(const std::vector<Snapshot>& snapshots)
{
    std::vector<uint8_t> bytes;
    bytes.reserve(checkedToSize(snapshotTableBytes(snapshots),
                                "snapshot table"));

    for (const Snapshot& snapshot : snapshots) {
        const std::string id = snapshotIdString(snapshot.id);
        if (id.size() > std::numeric_limits<uint16_t>::max()) {
            throw Error("snapshot id is too long");
        }
        if (snapshot.name.size() > std::numeric_limits<uint16_t>::max()) {
            throw Error("snapshot name is too long");
        }
        if (snapshot.l1_size != 0U) {
            if (snapshot.l1_table_offset == 0U) {
                throw Error("snapshot L1 offset is zero");
            }
        }

        const std::size_t start = bytes.size();
        bytes.resize(start + kSnapshotHeaderSize);
        uint8_t* header = bytes.data() + start;
        storeBe64(header + 0U, snapshot.l1_table_offset);
        storeBe32(header + 8U, snapshot.l1_size);
        storeBe16(header + 12U, static_cast<uint16_t>(id.size()));
        storeBe16(header + 14U, static_cast<uint16_t>(snapshot.name.size()));
        storeBe32(header + 16U, snapshot.date_sec);
        storeBe32(header + 20U, snapshot.date_nsec);
        storeBe64(header + 24U, snapshot.vm_clock_nsec);
        storeBe32(header + 32U, 0U);
        storeBe32(header + 36U, 0U);
        bytes.insert(bytes.end(), id.begin(), id.end());
        bytes.insert(bytes.end(), snapshot.name.begin(), snapshot.name.end());
        const std::size_t aligned = checkedToSize(
            checkedRoundUp(checkedToU64(bytes.size(), "snapshot table"),
                           8U, "snapshot table alignment"),
            "snapshot table");
        bytes.resize(aligned, 0U);
    }
    return bytes;
}

uint32_t parseSnapshotId(const std::string& text, uint32_t fallback)
{
    if (text.empty()) {
        return fallback;
    }
    uint32_t value = 0U;
    const char* begin = text.data();
    const char* end = begin + text.size();
    const std::from_chars_result result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end) {
        return fallback;
    }
    return value;
}

std::string resolveBackingPath(const std::string& image_path,
                               const std::string& backing_path)
{
    const std::filesystem::path path(backing_path);
    if (path.is_absolute()) {
        return path.lexically_normal().string();
    }
    const std::filesystem::path base =
        std::filesystem::path(image_path).parent_path();
    return (base / path).lexically_normal().string();
}

uint64_t fileSizeOf(const std::string& path)
{
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(path, error);
    if (error) {
        throw Error("cannot stat backing file: " + path + ": " + error.message());
    }
    if (size > std::numeric_limits<uint64_t>::max()) {
        throw Error("backing file is too large: " + path);
    }
    return static_cast<uint64_t>(size);
}

}  // namespace

struct Image::Impl {
    std::string path_;
    Header header_;
    std::unique_ptr<File> file_;
    bool read_only_ = false;
    uint64_t cluster_size_ = 0U;
    uint64_t l2_entries_ = 0U;
    uint64_t refcounts_per_block_ = 0U;
    std::vector<uint64_t> l1_;
    std::vector<uint64_t> refcount_table_;
    std::vector<Snapshot> snapshots_;
    uint64_t snapshot_table_bytes_ = 0U;
    uint64_t search_hint_ = 1U;
    std::string backing_path_;
    uint64_t backing_size_ = 0U;
    std::unique_ptr<File> backing_file_;
    std::unique_ptr<Image> backing_image_;

    uint64_t tableEntryCount() const
    {
        return checkedDivRoundUp(header_.refcountTableBytes(), sizeof(uint64_t),
                                 "refcount table entry count");
    }

    uint64_t maxClusterCount() const
    {
        return kOffsetMask / cluster_size_ + 1U;
    }

    uint64_t clusterOffset(uint64_t cluster) const
    {
        if (cluster >= maxClusterCount()) {
            throw Error("physical cluster index is not representable");
        }
        return checkedMul(cluster, cluster_size_, "physical cluster offset");
    }

    uint64_t l1ClusterCount() const
    {
        return checkedDivRoundUp(header_.l1TableBytes(), cluster_size_,
                                 "L1 cluster count");
    }

    std::vector<uint64_t> readL1Table(uint64_t offset, uint32_t l1_size) const
    {
        std::vector<uint64_t> entries;
        entries.reserve(checkedToSize(l1_size, "L1 entry count"));
        for (uint64_t index = 0U; index < l1_size; ++index) {
            std::array<uint8_t, 8U> raw{};
            file_->readExact(checkedAdd(offset,
                                        checkedMul(index, sizeof(uint64_t),
                                                   "L1 entry offset"),
                                        "L1 entry offset"),
                             raw.data(), raw.size());
            entries.push_back(loadBe64(raw.data()));
        }
        return entries;
    }

    void loadL1()
    {
        l1_ = readL1Table(header_.l1_table_offset, header_.l1_size);
        for (uint64_t entry : l1_) {
            if (entry == 0U) {
                continue;
            }
            if ((entry & ~(kOffsetMask | kCopiedFlag)) != 0U) {
                throw Error("L1 entry contains unsupported flags");
            }
            (void)requireNonZeroCluster(entry & kOffsetMask, cluster_size_,
                                        "L1 entry");
        }
    }

    void loadRefcountTable()
    {
        const uint64_t entries = tableEntryCount();
        refcount_table_.clear();
        refcount_table_.reserve(checkedToSize(entries,
                                              "refcount table entry count"));
        for (uint64_t index = 0U; index < entries; ++index) {
            std::array<uint8_t, 8U> raw{};
            file_->readExact(checkedAdd(
                                 header_.refcount_table_offset,
                                 checkedMul(index, sizeof(uint64_t),
                                            "refcount table entry offset"),
                                 "refcount table entry offset"),
                             raw.data(), raw.size());
            const uint64_t value = loadBe64(raw.data());
            if (value != 0U) {
                (void)requireNonZeroCluster(value, cluster_size_,
                                            "refcount block offset");
            }
            refcount_table_.push_back(value);
        }
    }

    void writeHeader()
    {
        const std::array<uint8_t, kHeaderSize> bytes = header_.encode();
        file_->write(0U, bytes.data(), bytes.size());
    }

    void writeRefcountTableEntry(uint64_t index, uint64_t value)
    {
        if (index >= refcount_table_.size()) {
            throw Error("refcount table index is out of range");
        }
        refcount_table_[checkedToSize(index, "refcount table index")] = value;
        std::array<uint8_t, 8U> raw{};
        storeBe64(raw.data(), value);
        file_->write(checkedAdd(
                         header_.refcount_table_offset,
                         checkedMul(index, sizeof(uint64_t),
                                    "refcount table entry offset"),
                         "refcount table entry offset"),
                     raw.data(), raw.size());
    }

    uint16_t refcountForCluster(uint64_t cluster) const
    {
        const uint64_t group = cluster / refcounts_per_block_;
        if (group >= refcount_table_.size()) {
            throw Error("cluster is outside the refcount table");
        }
        const uint64_t block_offset =
            refcount_table_[checkedToSize(group, "refcount block index")];
        if (block_offset == 0U) {
            return 0U;
        }
        const uint64_t index = cluster % refcounts_per_block_;
        std::array<uint8_t, 2U> raw{};
        file_->readExact(checkedAdd(
                             block_offset,
                             checkedMul(index, 2U, "refcount entry offset"),
                             "refcount entry offset"),
                         raw.data(), raw.size());
        return loadBe16(raw.data());
    }

    void writeRefcountForCluster(uint64_t cluster, uint16_t value)
    {
        const uint64_t group = cluster / refcounts_per_block_;
        if (group >= refcount_table_.size()) {
            throw Error("cluster is outside the refcount table");
        }
        if (refcount_table_[checkedToSize(group, "refcount block index")] == 0U) {
            if (value == 0U) {
                return;
            }
            ensureRefcountBlock(group);
        }
        const uint64_t block_offset =
            refcount_table_[checkedToSize(group, "refcount block index")];
        const uint64_t index = cluster % refcounts_per_block_;
        std::array<uint8_t, 2U> raw{};
        storeBe16(raw.data(), value);
        file_->write(checkedAdd(
                         block_offset,
                         checkedMul(index, 2U, "refcount entry offset"),
                         "refcount entry offset"),
                     raw.data(), raw.size());
    }

    void incrementRefcount(uint64_t cluster)
    {
        const uint16_t current = refcountForCluster(cluster);
        if (current == 0U) {
            throw Error("mapped cluster has refcount zero");
        }
        if (current == std::numeric_limits<uint16_t>::max()) {
            throw Error("refcount overflow");
        }
        writeRefcountForCluster(cluster, static_cast<uint16_t>(current + 1U));
    }

    void decrementRefcount(uint64_t cluster)
    {
        const uint16_t current = refcountForCluster(cluster);
        if (current == 0U) {
            throw Error("refcount underflow");
        }
        writeRefcountForCluster(cluster, static_cast<uint16_t>(current - 1U));
        search_hint_ = std::min(search_hint_, cluster);
    }

    void ensureRefcountBlock(uint64_t group)
    {
        if (group >= refcount_table_.size()) {
            throw Error("refcount block index is outside the refcount table");
        }
        if (refcount_table_[checkedToSize(group, "refcount block index")] != 0U) {
            return;
        }
        const uint64_t block_cluster =
            checkedMul(group, refcounts_per_block_, "refcount block cluster");
        const uint64_t block_offset = clusterOffset(block_cluster);
        file_->writeZeros(block_offset, cluster_size_);
        writeRefcountTableEntry(group, block_offset);
        writeRefcountForCluster(block_cluster, 1U);
    }

    std::vector<uint64_t> allocateRun(uint64_t count)
    {
        if (count == 0U) {
            return {};
        }
        const uint64_t max_clusters = maxClusterCount();
        if (count > max_clusters) {
            throw Error("allocation request is too large");
        }

        uint64_t start = std::max<uint64_t>(1U, search_hint_);
        while (start <= max_clusters - count) {
            bool restart = false;
            uint64_t checked = 0U;
            while (checked < count) {
                const uint64_t candidate = start + checked;
                const uint64_t group = candidate / refcounts_per_block_;
                if (group >= refcount_table_.size()) {
                    throw Error("no refcount table capacity for allocation");
                }
                if (refcount_table_[checkedToSize(group, "refcount block index")] ==
                    0U) {
                    ensureRefcountBlock(group);
                    restart = true;
                    break;
                }
                if (refcountForCluster(candidate) != 0U) {
                    start = candidate + 1U;
                    restart = true;
                    break;
                }
                ++checked;
            }
            if (restart) {
                continue;
            }

            std::vector<uint64_t> clusters;
            clusters.reserve(checkedToSize(count, "allocation count"));
            for (uint64_t index = 0U; index < count; ++index) {
                const uint64_t cluster = start + index;
                writeRefcountForCluster(cluster, 1U);
                clusters.push_back(cluster);
            }
            search_hint_ = start + count;
            return clusters;
        }
        throw Error("no free physical clusters are available");
    }

    uint64_t allocateCluster()
    {
        return allocateRun(1U).front();
    }

    void releaseClusters(const std::vector<uint64_t>& clusters)
    {
        for (uint64_t cluster : clusters) {
            decrementRefcount(cluster);
        }
    }

    void releaseClusterRange(uint64_t first_cluster, uint64_t count)
    {
        for (uint64_t index = 0U; index < count; ++index) {
            decrementRefcount(checkedAdd(first_cluster, index,
                                         "cluster release index"));
        }
    }

    void copyCluster(uint64_t source_offset, uint64_t destination_offset)
    {
        std::vector<uint8_t> data(checkedToSize(cluster_size_, "cluster size"));
        file_->readExact(source_offset, data.data(), data.size());
        file_->write(destination_offset, data.data(), data.size());
    }

    void readBacking(uint64_t offset, uint8_t* destination, std::size_t size) const
    {
        std::memset(destination, 0, size);
        if (size == 0U || offset >= backing_size_) {
            return;
        }
        const uint64_t available = backing_size_ - offset;
        const std::size_t chunk = checkedToSize(
            std::min<uint64_t>(available, checkedToU64(size, "backing read")),
            "backing read");
        if (backing_image_) {
            backing_image_->read(offset, destination, chunk);
        } else if (backing_file_) {
            backing_file_->readOrZero(offset, destination, chunk);
        }
    }

    void readMappedCluster(const std::vector<uint64_t>& l1,
                           uint64_t virtual_cluster, uint8_t* destination) const
    {
        const uint64_t l1_index = virtual_cluster / l2_entries_;
        if (l1_index >= l1.size()) {
            readBacking(checkedMul(virtual_cluster, cluster_size_,
                                   "backing cluster offset"),
                        destination, checkedToSize(cluster_size_, "cluster size"));
            return;
        }
        const uint64_t l2_offset = l1[checkedToSize(l1_index, "L1 index")] &
                                   kOffsetMask;
        if (l2_offset == 0U) {
            readBacking(checkedMul(virtual_cluster, cluster_size_,
                                   "backing cluster offset"),
                        destination, checkedToSize(cluster_size_, "cluster size"));
            return;
        }
        const uint64_t l2_index = virtual_cluster % l2_entries_;
        std::array<uint8_t, 8U> raw{};
        file_->readExact(checkedAdd(
                             l2_offset,
                             checkedMul(l2_index, sizeof(uint64_t),
                                        "L2 entry offset"),
                             "L2 entry offset"),
                         raw.data(), raw.size());
        const uint64_t entry = loadBe64(raw.data());
        if ((entry & kCompressedFlag) != 0U) {
            throw Error("compressed QCOW2 clusters are not supported");
        }
        const uint64_t data_offset = entry & kOffsetMask;
        if ((entry & kZeroFlag) != 0U) {
            if (data_offset != 0U) {
                throw Error("L2 entry has both zero flag and an offset");
            }
            std::memset(destination, 0, checkedToSize(cluster_size_,
                                                      "cluster size"));
            return;
        }
        if (data_offset == 0U) {
            readBacking(checkedMul(virtual_cluster, cluster_size_,
                                   "backing cluster offset"),
                        destination, checkedToSize(cluster_size_, "cluster size"));
            return;
        }
        (void)requireNonZeroCluster(data_offset, cluster_size_, "data cluster");
        file_->readExact(data_offset, destination,
                         checkedToSize(cluster_size_, "cluster size"));
    }

    void readRange(const std::vector<uint64_t>& l1, uint64_t offset,
                   uint8_t* destination, std::size_t size) const
    {
        if (size == 0U) {
            return;
        }
        if (destination == nullptr) {
            throw Error("read destination is null");
        }
        if (offset > header_.size ||
            checkedToU64(size, "read size") > header_.size - offset) {
            throw Error("read exceeds the virtual disk size");
        }

        std::vector<uint8_t> cluster(checkedToSize(cluster_size_, "cluster size"));
        std::size_t completed = 0U;
        while (completed < size) {
            const uint64_t current = offset + checkedToU64(completed,
                                                           "read offset");
            const uint64_t virtual_cluster = current / cluster_size_;
            const std::size_t in_cluster =
                checkedToSize(current % cluster_size_, "cluster offset");
            const std::size_t chunk = std::min<std::size_t>(
                size - completed,
                checkedToSize(cluster_size_ - in_cluster, "cluster remainder"));
            readMappedCluster(l1, virtual_cluster, cluster.data());
            std::memcpy(destination + completed, cluster.data() + in_cluster,
                        chunk);
            completed += chunk;
        }
    }

    uint64_t ensureL2(uint64_t l1_index)
    {
        uint64_t offset = l1_[checkedToSize(l1_index, "L1 index")] & kOffsetMask;
        if (offset != 0U) {
            return offset;
        }
        const uint64_t cluster = allocateCluster();
        offset = clusterOffset(cluster);
        file_->writeZeros(offset, cluster_size_);
        l1_[checkedToSize(l1_index, "L1 index")] = offset | kCopiedFlag;
        std::array<uint8_t, 8U> raw{};
        storeBe64(raw.data(), offset | kCopiedFlag);
        file_->write(checkedAdd(
                         header_.l1_table_offset,
                         checkedMul(l1_index, sizeof(uint64_t),
                                    "L1 entry offset"),
                         "L1 entry offset"),
                     raw.data(), raw.size());
        return offset;
    }

    uint64_t copySharedL2(uint64_t l1_index, uint64_t l2_offset)
    {
        const uint64_t l1_entry =
            l1_[checkedToSize(l1_index, "L1 index")];
        const uint16_t references =
            refcountForCluster(l2_offset / cluster_size_);
        if (references == 0U) {
            throw Error("L2 table has refcount zero");
        }
        if (references == 1U && (l1_entry & kCopiedFlag) != 0U) {
            return l2_offset;
        }

        const uint64_t new_cluster = allocateCluster();
        const uint64_t new_offset = clusterOffset(new_cluster);
        copyCluster(l2_offset, new_offset);
        l1_[checkedToSize(l1_index, "L1 index")] = new_offset | kCopiedFlag;
        std::array<uint8_t, 8U> raw{};
        storeBe64(raw.data(), new_offset | kCopiedFlag);
        file_->write(checkedAdd(
                         header_.l1_table_offset,
                         checkedMul(l1_index, sizeof(uint64_t),
                                    "L1 entry offset"),
                         "L1 entry offset"),
                     raw.data(), raw.size());
        decrementRefcount(l2_offset / cluster_size_);
        return new_offset;
    }

    uint64_t readL2Entry(uint64_t l2_offset, uint64_t l2_index) const
    {
        std::array<uint8_t, 8U> raw{};
        file_->readExact(checkedAdd(
                             l2_offset,
                             checkedMul(l2_index, sizeof(uint64_t),
                                        "L2 entry offset"),
                             "L2 entry offset"),
                         raw.data(), raw.size());
        return loadBe64(raw.data());
    }

    void writeL2Entry(uint64_t l2_offset, uint64_t l2_index, uint64_t value)
    {
        std::array<uint8_t, 8U> raw{};
        storeBe64(raw.data(), value);
        file_->write(checkedAdd(
                         l2_offset,
                         checkedMul(l2_index, sizeof(uint64_t),
                                    "L2 entry offset"),
                         "L2 entry offset"),
                     raw.data(), raw.size());
    }

    void writeSegment(uint64_t cluster_index, std::size_t in_cluster,
                      std::size_t chunk, const uint8_t* source, bool zero_fill)
    {
        const uint64_t l1_index = cluster_index / l2_entries_;
        const uint64_t l2_index = cluster_index % l2_entries_;
        if (l1_index >= l1_.size()) {
            throw Error("write exceeds the active L1 table");
        }

        uint64_t l2_offset = ensureL2(l1_index);
        l2_offset = copySharedL2(l1_index, l2_offset);
        uint64_t entry = readL2Entry(l2_offset, l2_index);
        if ((entry & kCompressedFlag) != 0U) {
            throw Error("compressed QCOW2 clusters are not supported");
        }
        uint64_t data_offset = entry & kOffsetMask;
        const bool zero_entry = (entry & kZeroFlag) != 0U;
        if (zero_entry && data_offset != 0U) {
            throw Error("L2 entry has both zero flag and an offset");
        }
        if (data_offset != 0U) {
            (void)requireNonZeroCluster(data_offset, cluster_size_, "data cluster");
        }

        const bool full_cluster = in_cluster == 0U && chunk == cluster_size_;
        bool allocate_new = data_offset == 0U || zero_entry;
        if (data_offset != 0U && !zero_entry) {
            const uint16_t references =
                refcountForCluster(data_offset / cluster_size_);
            if (references == 0U) {
                throw Error("allocated data cluster has refcount zero");
            }
            if (references > 1U || (entry & kCopiedFlag) == 0U) {
                allocate_new = true;
            }
        }

        if (!allocate_new) {
            std::vector<uint8_t> bytes(chunk);
            if (zero_fill) {
                std::memset(bytes.data(), 0, bytes.size());
            } else {
                std::memcpy(bytes.data(), source, bytes.size());
            }
            file_->write(checkedAdd(data_offset,
                                    checkedToU64(in_cluster, "cluster offset"),
                                    "data write offset"),
                         bytes.data(), bytes.size());
            return;
        }

        std::vector<uint8_t> cluster(checkedToSize(cluster_size_, "cluster size"),
                                     0U);
        if (data_offset != 0U) {
            file_->readExact(data_offset, cluster.data(), cluster.size());
        } else if (!zero_entry && !full_cluster) {
            readBacking(checkedMul(cluster_index, cluster_size_,
                                   "backing cluster offset"),
                        cluster.data(), cluster.size());
        }
        if (zero_fill) {
            std::memset(cluster.data() + in_cluster, 0, chunk);
        } else {
            std::memcpy(cluster.data() + in_cluster, source, chunk);
        }

        const uint64_t new_cluster = allocateCluster();
        const uint64_t new_offset = clusterOffset(new_cluster);
        file_->write(new_offset, cluster.data(), cluster.size());
        writeL2Entry(l2_offset, l2_index, new_offset | kCopiedFlag);
        if (data_offset != 0U) {
            decrementRefcount(data_offset / cluster_size_);
        }
    }

    void writeRange(uint64_t offset, const uint8_t* source, std::size_t size,
                    bool zero_fill)
    {
        if (read_only_) {
            throw Error("image is read-only");
        }
        if (size == 0U) {
            return;
        }
        if (source == nullptr && !zero_fill) {
            throw Error("write source is null");
        }
        if (offset > header_.size ||
            checkedToU64(size, "write size") > header_.size - offset) {
            throw Error("write exceeds the virtual disk size");
        }

        std::size_t completed = 0U;
        while (completed < size) {
            const uint64_t current = offset + checkedToU64(completed,
                                                           "write offset");
            const uint64_t cluster_index = current / cluster_size_;
            const std::size_t in_cluster =
                checkedToSize(current % cluster_size_, "cluster offset");
            const std::size_t chunk = std::min<std::size_t>(
                size - completed,
                checkedToSize(cluster_size_ - in_cluster, "cluster remainder"));
            writeSegment(cluster_index, in_cluster, chunk,
                         source == nullptr ? nullptr : source + completed,
                         zero_fill);
            completed += chunk;
        }
    }

    void zeroFullCluster(uint64_t cluster_index)
    {
        const uint64_t l1_index = cluster_index / l2_entries_;
        const uint64_t l2_index = cluster_index % l2_entries_;
        if (l1_index >= l1_.size()) {
            throw Error("zeroing exceeds the active L1 table");
        }
        uint64_t l2_offset = ensureL2(l1_index);
        l2_offset = copySharedL2(l1_index, l2_offset);
        const uint64_t entry = readL2Entry(l2_offset, l2_index);
        if ((entry & kCompressedFlag) != 0U) {
            throw Error("compressed QCOW2 clusters are not supported");
        }
        const uint64_t data_offset = entry & kOffsetMask;
        if ((entry & kZeroFlag) != 0U) {
            if (data_offset != 0U) {
                throw Error("L2 entry has both zero flag and an offset");
            }
            return;
        }
        if (data_offset != 0U) {
            (void)requireNonZeroCluster(data_offset, cluster_size_, "data cluster");
            if (refcountForCluster(data_offset / cluster_size_) == 0U) {
                throw Error("allocated data cluster has refcount zero");
            }
        }
        writeL2Entry(l2_offset, l2_index, kZeroFlag);
        if (data_offset != 0U) {
            decrementRefcount(data_offset / cluster_size_);
        }
    }

    void writeZeroes(uint64_t offset, std::size_t size)
    {
        if (read_only_) {
            throw Error("image is read-only");
        }
        if (size == 0U) {
            return;
        }
        if (offset > header_.size ||
            checkedToU64(size, "zero size") > header_.size - offset) {
            throw Error("zeroing exceeds the virtual disk size");
        }

        std::vector<uint8_t> zeros;
        std::size_t completed = 0U;
        while (completed < size) {
            const uint64_t current = offset + checkedToU64(completed,
                                                           "zero offset");
            const uint64_t cluster_index = current / cluster_size_;
            const std::size_t in_cluster =
                checkedToSize(current % cluster_size_, "cluster offset");
            const std::size_t chunk = std::min<std::size_t>(
                size - completed,
                checkedToSize(cluster_size_ - in_cluster, "cluster remainder"));
            if (in_cluster == 0U && chunk == cluster_size_) {
                zeroFullCluster(cluster_index);
            } else {
                if (zeros.size() < chunk) {
                    zeros.assign(chunk, 0U);
                }
                writeSegment(cluster_index, in_cluster, chunk, zeros.data(), true);
            }
            completed += chunk;
        }
    }

    std::vector<uint64_t> readSnapshotL1(const Snapshot& snapshot) const
    {
        if (snapshot.l1_size == 0U) {
            return {};
        }
        (void)requireNonZeroCluster(snapshot.l1_table_offset, cluster_size_,
                                    "snapshot L1 offset");
        return readL1Table(snapshot.l1_table_offset, snapshot.l1_size);
    }
};

using Impl = Image::Impl;

namespace {

std::string readBackingName(const Header& header, File& file)
{
    if (header.backing_file_size == 0U) {
        return {};
    }
    std::vector<uint8_t> bytes(header.backing_file_size);
    file.readExact(header.backing_file_offset, bytes.data(), bytes.size());
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::vector<Snapshot> readSnapshots(const Header& header, File& file,
                                    uint64_t& table_bytes)
{
    if (header.nb_snapshots != 0U) {
        if (header.snapshots_offset > file.size()) {
            throw Error("snapshot table starts beyond the image file");
        }
        const uint64_t available = file.size() - header.snapshots_offset;
        if (static_cast<uint64_t>(header.nb_snapshots) >
            available / kSnapshotHeaderSize) {
            throw Error("snapshot count does not fit in the image file");
        }
    }
    std::vector<Snapshot> snapshots;
    snapshots.reserve(header.nb_snapshots);
    uint64_t position = header.snapshots_offset;
    for (uint32_t index = 0U; index < header.nb_snapshots; ++index) {
        if (position > std::numeric_limits<uint64_t>::max() -
                           kSnapshotHeaderSize) {
            throw Error("snapshot table offset overflow");
        }
        std::array<uint8_t, kSnapshotHeaderSize> raw{};
        file.readExact(position, raw.data(), raw.size());

        Snapshot snapshot;
        snapshot.l1_table_offset = loadBe64(raw.data() + 0U);
        snapshot.l1_size = loadBe32(raw.data() + 8U);
        const uint16_t id_size = loadBe16(raw.data() + 12U);
        const uint16_t name_size = loadBe16(raw.data() + 14U);
        snapshot.date_sec = loadBe32(raw.data() + 16U);
        snapshot.date_nsec = loadBe32(raw.data() + 20U);
        snapshot.vm_clock_nsec = loadBe64(raw.data() + 24U);
        const uint32_t extra_size = loadBe32(raw.data() + 36U);

        uint64_t cursor = checkedAdd(position, kSnapshotHeaderSize,
                                     "snapshot extra data offset");
        cursor = checkedAdd(cursor, extra_size, "snapshot extra data offset");
        std::string id_text(id_size, '\0');
        if (id_size != 0U) {
            file.readExact(cursor, id_text.data(), id_text.size());
        }
        cursor = checkedAdd(cursor, id_size, "snapshot id offset");
        snapshot.name.assign(name_size, '\0');
        if (name_size != 0U) {
            file.readExact(cursor, snapshot.name.data(), snapshot.name.size());
        }
        cursor = checkedAdd(cursor, name_size, "snapshot name offset");
        if (cursor > file.size()) {
            throw Error("snapshot record extends beyond the image file");
        }
        position = checkedRoundUp(cursor, 8U, "snapshot table alignment");

        snapshot.id = parseSnapshotId(id_text, index + 1U);
        if (snapshot.l1_size != 0U) {
            (void)requireNonZeroCluster(snapshot.l1_table_offset,
                                        header.clusterSize(),
                                        "snapshot L1 offset");
            const uint64_t l1_bytes = checkedMul(snapshot.l1_size,
                                                 sizeof(uint64_t),
                                                 "snapshot L1 size");
            const uint64_t l1_end = checkedAdd(snapshot.l1_table_offset,
                                               l1_bytes,
                                               "snapshot L1 range");
            if (l1_end > file.size()) {
                throw Error("snapshot L1 table extends beyond the image file");
            }
        } else if (snapshot.l1_table_offset != 0U) {
            throw Error("empty snapshot L1 table has a non-zero offset");
        }
        snapshots.push_back(std::move(snapshot));
    }
    table_bytes = header.nb_snapshots == 0U
                      ? 0U
                      : position - header.snapshots_offset;
    return snapshots;
}

thread_local uint32_t backing_depth = 0U;

class BackingDepthGuard {
public:
    BackingDepthGuard()
    {
        if (backing_depth >= 64U) {
            throw Error("backing file chain is too deep or cyclic");
        }
        ++backing_depth;
    }

    ~BackingDepthGuard() { --backing_depth; }

    BackingDepthGuard(const BackingDepthGuard&) = delete;
    BackingDepthGuard& operator=(const BackingDepthGuard&) = delete;
};

void configureBacking(Impl& impl, const OpenOptions& options,
                      const std::string& header_name)
{
    if (!options.open_backing_file) {
        return;
    }
    const std::string& requested =
        options.backing_file.empty() ? header_name : options.backing_file;
    if (requested.empty()) {
        return;
    }
    const BackingDepthGuard depth_guard;
    impl.backing_path_ = resolveBackingPath(impl.path_, requested);

    std::error_code error;
    const bool same_file =
        std::filesystem::equivalent(impl.path_, impl.backing_path_, error);
    if (!error && same_file) {
        throw Error("backing file refers to the image itself");
    }

    File probe(impl.backing_path_, true, false);
    std::array<uint8_t, 4U> magic{};
    probe.readOrZero(0U, magic.data(), magic.size());
    if (loadBe32(magic.data()) == kMagic) {
        OpenOptions backing_options;
        backing_options.read_only = true;
        backing_options.open_backing_file = true;
        impl.backing_image_ = std::make_unique<Image>(
            Image::open(impl.backing_path_, backing_options));
        impl.backing_size_ = impl.backing_image_->virtualSize();
    } else {
        impl.backing_file_ =
            std::make_unique<File>(impl.backing_path_, true, false);
        impl.backing_size_ = impl.backing_file_->size();
    }
}

std::unique_ptr<Impl> openImpl(const std::string& path,
                               const OpenOptions& options)
{
    auto impl = std::make_unique<Impl>();
    impl->path_ = path;
    impl->read_only_ = options.read_only;
    impl->file_ = std::make_unique<File>(path, options.read_only, false);

    std::array<uint8_t, kHeaderSize> header_bytes{};
    impl->file_->readExact(0U, header_bytes.data(), header_bytes.size());
    impl->header_ = Header::decode(header_bytes);
    impl->cluster_size_ = impl->header_.clusterSize();
    impl->l2_entries_ = impl->cluster_size_ / sizeof(uint64_t);
    impl->refcounts_per_block_ = impl->cluster_size_ / sizeof(uint16_t);

    if (impl->file_->size() < impl->cluster_size_) {
        throw Error("image file is shorter than one cluster");
    }
    if (impl->header_.l1_size != 0U) {
        const uint64_t l1_end = checkedAdd(impl->header_.l1_table_offset,
                                           impl->header_.l1TableBytes(),
                                           "L1 table range");
        if (l1_end > impl->file_->size()) {
            throw Error("L1 table extends beyond the image file");
        }
    }
    const uint64_t refcount_end = checkedAdd(
        impl->header_.refcount_table_offset,
        impl->header_.refcountTableBytes(), "refcount table range");
    if (refcount_end > impl->file_->size()) {
        throw Error("refcount table extends beyond the image file");
    }
    if (impl->header_.backing_file_size != 0U) {
        const uint64_t backing_end = checkedAdd(
            impl->header_.backing_file_offset,
            impl->header_.backing_file_size, "backing file range");
        if (backing_end > impl->file_->size()) {
            throw Error("backing file name extends beyond the image file");
        }
    }

    impl->loadL1();
    impl->loadRefcountTable();
    for (uint64_t block_offset : impl->refcount_table_) {
        if (block_offset == 0U) {
            continue;
        }
        const uint64_t block_end = checkedAdd(block_offset,
                                              impl->cluster_size_,
                                              "refcount block range");
        if (block_end > impl->file_->size()) {
            throw Error("refcount block extends beyond the image file");
        }
    }
    impl->snapshots_ = readSnapshots(impl->header_, *impl->file_,
                                     impl->snapshot_table_bytes_);

    const std::string backing_name =
        readBackingName(impl->header_, *impl->file_);
    configureBacking(*impl, options, backing_name);
    return impl;
}

uint32_t chooseRefcountTableClusters(const CreateOptions& options,
                                     uint64_t cluster_size,
                                     uint64_t l2_entries)
{
    const uint64_t virtual_clusters =
        checkedDivRoundUp(options.virtual_size, cluster_size,
                          "virtual cluster count");
    const uint64_t l2_clusters =
        checkedDivRoundUp(virtual_clusters, l2_entries, "L2 cluster count");
    const uint64_t generations =
        static_cast<uint64_t>(std::max<uint32_t>(1U,
                                                 options.anticipated_snapshots)) +
        1U;
    uint64_t estimated_clusters = checkedAdd(
        checkedMul(virtual_clusters, generations, "physical cluster estimate"),
        checkedMul(l2_clusters, generations, "L2 cluster estimate"),
        "physical cluster estimate");
    estimated_clusters = checkedAdd(estimated_clusters, 64U,
                                    "physical cluster estimate");

    const uint64_t refcounts_per_block = cluster_size / sizeof(uint16_t);
    uint64_t table_clusters = 1U;
    for (uint32_t iteration = 0U; iteration < 8U; ++iteration) {
        const uint64_t estimated_blocks =
            checkedDivRoundUp(checkedAdd(estimated_clusters, table_clusters,
                                         "refcount estimate"),
                              refcounts_per_block,
                              "refcount block estimate") +
            4U;
        const uint64_t table_bytes =
            checkedMul(estimated_blocks, sizeof(uint64_t),
                       "refcount table estimate");
        const uint64_t needed =
            checkedDivRoundUp(table_bytes, cluster_size,
                              "refcount table cluster estimate");
        const uint64_t next = std::max<uint64_t>(1U, needed);
        if (next == table_clusters) {
            break;
        }
        table_clusters = next;
    }
    if (table_clusters > std::numeric_limits<uint32_t>::max()) {
        throw Error("refcount table is too large");
    }
    return static_cast<uint32_t>(table_clusters);
}

std::unique_ptr<Impl> createImpl(const std::string& path,
                                 const CreateOptions& options)
{
    validateClusterBits(options.cluster_bits);
    if (options.refcount_order != kDefaultRefcountOrder) {
        throw Error("only 16-bit refcounts (refcount_order = 4) are supported");
    }

    const uint64_t cluster_size = uint64_t{1} << options.cluster_bits;
    const uint64_t l2_entries = cluster_size / sizeof(uint64_t);
    const uint64_t bytes_per_l1_entry =
        checkedMul(cluster_size, l2_entries, "L1 coverage");
    const uint64_t l1_size =
        checkedDivRoundUp(options.virtual_size, bytes_per_l1_entry,
                          "L1 entry count");
    if (l1_size > std::numeric_limits<uint32_t>::max()) {
        throw Error("virtual disk requires too many L1 entries");
    }

    std::string backing_name = options.backing_file;
    uint64_t backing_size = options.backing_size;
    if (!backing_name.empty()) {
        if (backing_name.size() > std::numeric_limits<uint32_t>::max()) {
            throw Error("backing file name is too long");
        }
        if (backing_name.size() > cluster_size - kHeaderSize) {
            throw Error("backing file name does not fit in the header cluster");
        }
        if (backing_size == 0U) {
            backing_size = fileSizeOf(resolveBackingPath(path, backing_name));
        }
    } else if (backing_size != 0U) {
        throw Error("backing_size was provided without a backing file");
    }

    const uint32_t table_clusters =
        chooseRefcountTableClusters(options, cluster_size, l2_entries);
    const uint64_t table_bytes =
        checkedMul(table_clusters, cluster_size, "refcount table size");
    const uint64_t table_entries = table_bytes / sizeof(uint64_t);
    const uint64_t refcounts_per_block = cluster_size / sizeof(uint16_t);
    const uint64_t l1_clusters =
        checkedDivRoundUp(checkedMul(l1_size, sizeof(uint64_t), "L1 size"),
                          cluster_size, "L1 cluster count");
    const uint64_t l1_start_cluster =
        checkedAdd(1U, table_clusters, "L1 start cluster");
    const uint64_t max_clusters = kOffsetMask / cluster_size + 1U;

    std::set<uint64_t> used;
    used.insert(0U);
    for (uint64_t index = 0U; index < table_clusters; ++index) {
        used.insert(checkedAdd(1U, index, "refcount table cluster"));
    }
    for (uint64_t index = 0U; index < l1_clusters; ++index) {
        const uint64_t cluster = checkedAdd(l1_start_cluster, index,
                                            "L1 cluster index");
        if (cluster >= max_clusters) {
            throw Error("metadata exceeds the representable image size");
        }
        used.insert(cluster);
    }

    std::map<uint64_t, uint64_t> refcount_blocks;
    for (uint32_t guard = 0U; guard < 4096U; ++guard) {
        std::set<uint64_t> missing;
        for (uint64_t cluster : used) {
            const uint64_t group = cluster / refcounts_per_block;
            if (refcount_blocks.find(group) == refcount_blocks.end()) {
                missing.insert(group);
            }
        }
        if (missing.empty()) {
            break;
        }
        for (uint64_t group : missing) {
            if (refcount_blocks.size() >= table_entries) {
                throw Error("refcount table capacity is too small");
            }
            uint64_t chosen = std::numeric_limits<uint64_t>::max();
            const uint64_t group_start =
                checkedMul(group, refcounts_per_block,
                           "refcount block group start");
            for (uint64_t index = 0U; index < refcounts_per_block; ++index) {
                const uint64_t candidate = checkedAdd(group_start, index,
                                                      "refcount block candidate");
                if (candidate >= max_clusters) {
                    break;
                }
                if (used.find(candidate) == used.end()) {
                    chosen = candidate;
                    break;
                }
            }
            if (chosen == std::numeric_limits<uint64_t>::max()) {
                for (uint64_t candidate = 1U; candidate < max_clusters;
                     ++candidate) {
                    if (used.find(candidate) == used.end()) {
                        chosen = candidate;
                        break;
                    }
                }
            }
            if (chosen == std::numeric_limits<uint64_t>::max()) {
                throw Error("cannot place a refcount block");
            }
            used.insert(chosen);
            refcount_blocks[group] = chosen;
        }
        if (guard == 4095U) {
            throw Error("refcount block bootstrap did not converge");
        }
    }

    Header header;
    header.magic = kMagic;
    header.version = kVersion;
    header.backing_file_offset = backing_name.empty() ? 0U : kHeaderSize;
    header.backing_file_size = static_cast<uint32_t>(backing_name.size());
    header.cluster_bits = options.cluster_bits;
    header.size = options.virtual_size;
    header.crypt_method = 0U;
    header.l1_size = static_cast<uint32_t>(l1_size);
    header.l1_table_offset =
        l1_size == 0U ? 0U : checkedMul(l1_start_cluster, cluster_size,
                                        "L1 table offset");
    header.refcount_table_offset = cluster_size;
    header.refcount_table_clusters = table_clusters;
    header.nb_snapshots = 0U;
    header.snapshots_offset = 0U;
    header.incompatible_features = 0U;
    header.compatible_features = 0U;
    header.autoclear_features = 0U;
    header.refcount_order = options.refcount_order;
    header.header_length = static_cast<uint32_t>(kHeaderSize);
    header.validate();
    (void)backing_size;

    {
        File file(path, false, true);
        file.resize(cluster_size);
        file.writeZeros(0U, cluster_size);
        const auto header_bytes = header.encode();
        file.write(0U, header_bytes.data(), header_bytes.size());
        if (!backing_name.empty()) {
            file.write(kHeaderSize, backing_name.data(), backing_name.size());
        }

        file.writeZeros(header.refcount_table_offset, table_bytes);
        for (const auto& item : refcount_blocks) {
            std::array<uint8_t, 8U> raw{};
            storeBe64(raw.data(),
                      checkedMul(item.second, cluster_size,
                                 "refcount block offset"));
            file.write(checkedAdd(header.refcount_table_offset,
                                  checkedMul(item.first, sizeof(uint64_t),
                                             "refcount table entry offset"),
                                  "refcount table entry offset"),
                       raw.data(), raw.size());
        }

        if (l1_clusters != 0U) {
            file.writeZeros(header.l1_table_offset,
                            checkedMul(l1_clusters, cluster_size,
                                       "L1 table length"));
        }

        for (const auto& item : refcount_blocks) {
            const uint64_t block_offset =
                checkedMul(item.second, cluster_size, "refcount block offset");
            file.writeZeros(block_offset, cluster_size);
            for (uint64_t cluster : used) {
                if (cluster / refcounts_per_block != item.first) {
                    continue;
                }
                std::array<uint8_t, 2U> raw{};
                storeBe16(raw.data(), 1U);
                const uint64_t index = cluster % refcounts_per_block;
                file.write(checkedAdd(
                               block_offset,
                               checkedMul(index, sizeof(uint16_t),
                                          "refcount entry offset"),
                               "refcount entry offset"),
                           raw.data(), raw.size());
            }
        }
        file.flush();
    }

    OpenOptions open_options;
    open_options.read_only = false;
    open_options.open_backing_file = true;
    return openImpl(path, open_options);
}

Snapshot createSnapshotImpl(Impl& impl, const std::string& name)
{
    if (impl.read_only_) {
        throw Error("image is read-only");
    }
    if (name.empty()) {
        throw Error("snapshot name must not be empty");
    }
    if (name.size() > std::numeric_limits<uint16_t>::max()) {
        throw Error("snapshot name is too long");
    }
    for (const Snapshot& existing : impl.snapshots_) {
        if (existing.name == name) {
            throw Error("snapshot name already exists: " + name);
        }
    }
    if (impl.snapshots_.size() >= std::numeric_limits<uint32_t>::max()) {
        throw Error("too many snapshots");
    }

    uint32_t next_id = 1U;
    for (const Snapshot& existing : impl.snapshots_) {
        if (existing.id >= next_id) {
            if (existing.id == std::numeric_limits<uint32_t>::max()) {
                throw Error("snapshot id overflow");
            }
            next_id = existing.id + 1U;
        }
    }

    Snapshot snapshot;
    snapshot.id = next_id;
    snapshot.name = name;
    snapshot.l1_size = impl.header_.l1_size;
    const auto now = std::chrono::system_clock::now();
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch())
            .count();
    const auto nanoseconds =
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            now.time_since_epoch())
            .count();
    if (seconds < 0 || seconds > std::numeric_limits<uint32_t>::max()) {
        throw Error("system clock is outside the snapshot timestamp range");
    }
    snapshot.date_sec = static_cast<uint32_t>(seconds);
    const int64_t subsecond = nanoseconds % 1000000000LL;
    snapshot.date_nsec = static_cast<uint32_t>(subsecond < 0 ? 0 : subsecond);

    if (impl.header_.l1_size != 0U) {
        const uint64_t snapshot_l1_clusters = impl.l1ClusterCount();
        const std::vector<uint64_t> l1_clusters =
            impl.allocateRun(snapshot_l1_clusters);
        snapshot.l1_table_offset =
            impl.clusterOffset(l1_clusters.front());
    }

    for (std::size_t l1_index = 0U; l1_index < impl.l1_.size(); ++l1_index) {
        uint64_t l1_entry = impl.l1_[l1_index];
        const uint64_t l2_offset = l1_entry & kOffsetMask;
        if (l2_offset == 0U) {
            continue;
        }
        (void)requireNonZeroCluster(l2_offset, impl.cluster_size_,
                                    "shared L2 table");
        impl.incrementRefcount(l2_offset / impl.cluster_size_);
        if ((l1_entry & kCopiedFlag) != 0U) {
            l1_entry &= ~kCopiedFlag;
            impl.l1_[l1_index] = l1_entry;
            std::array<uint8_t, 8U> raw{};
            storeBe64(raw.data(), l1_entry);
            impl.file_->write(checkedAdd(
                                  impl.header_.l1_table_offset,
                                  checkedMul(l1_index, sizeof(uint64_t),
                                             "L1 entry offset"),
                                  "L1 entry offset"),
                              raw.data(), raw.size());
        }
        for (uint64_t l2_index = 0U; l2_index < impl.l2_entries_; ++l2_index) {
            uint64_t entry = impl.readL2Entry(l2_offset, l2_index);
            if ((entry & kCompressedFlag) != 0U) {
                throw Error("snapshots of compressed clusters are not supported");
            }
            const uint64_t data_offset = entry & kOffsetMask;
            if ((entry & kZeroFlag) != 0U) {
                if (data_offset != 0U) {
                    throw Error("L2 entry has both zero flag and an offset");
                }
                continue;
            }
            if (data_offset == 0U) {
                continue;
            }
            (void)requireNonZeroCluster(data_offset, impl.cluster_size_,
                                        "shared data cluster");
            impl.incrementRefcount(data_offset / impl.cluster_size_);
            if ((entry & kCopiedFlag) != 0U) {
                entry &= ~kCopiedFlag;
                impl.writeL2Entry(l2_offset, l2_index, entry);
            }
        }
    }

    if (impl.header_.l1_size != 0U) {
        std::vector<uint8_t> l1_bytes(
            checkedToSize(impl.header_.l1TableBytes(), "L1 table size"));
        for (std::size_t index = 0U; index < impl.l1_.size(); ++index) {
            storeBe64(l1_bytes.data() + index * sizeof(uint64_t),
                      impl.l1_[index] & ~kCopiedFlag);
        }
        impl.file_->write(snapshot.l1_table_offset, l1_bytes.data(),
                          l1_bytes.size());
    }

    const uint64_t old_table_clusters = checkedDivRoundUp(
        impl.snapshot_table_bytes_, impl.cluster_size_,
        "snapshot table clusters");
    const uint64_t old_snapshots_offset = impl.header_.snapshots_offset;
    impl.snapshots_.push_back(snapshot);
    const std::vector<uint8_t> table = serializeSnapshots(impl.snapshots_);
    const uint64_t new_table_clusters = checkedDivRoundUp(
        checkedToU64(table.size(), "snapshot table size"), impl.cluster_size_,
        "snapshot table clusters");
    const std::vector<uint64_t> table_run =
        impl.allocateRun(new_table_clusters);
    const uint64_t new_snapshots_offset =
        impl.clusterOffset(table_run.front());
    impl.file_->writeZeros(new_snapshots_offset,
                           checkedMul(new_table_clusters, impl.cluster_size_,
                                      "snapshot table length"));
    impl.file_->write(new_snapshots_offset, table.data(), table.size());
    impl.snapshot_table_bytes_ = checkedToU64(table.size(),
                                              "snapshot table size");

    impl.header_.nb_snapshots =
        static_cast<uint32_t>(impl.snapshots_.size());
    impl.header_.snapshots_offset = new_snapshots_offset;
    impl.writeHeader();
    if (old_table_clusters != 0U) {
        impl.releaseClusterRange(old_snapshots_offset / impl.cluster_size_,
                                 old_table_clusters);
    }
    impl.file_->flush();
    return snapshot;
}

void addExpected(std::map<uint64_t, uint32_t>& expected, uint64_t cluster,
                 const char* context)
{
    auto iterator = expected.find(cluster);
    if (iterator == expected.end()) {
        expected.emplace(cluster, 1U);
        return;
    }
    if (iterator->second == std::numeric_limits<uint32_t>::max()) {
        throw Error(std::string(context) + ": reference count overflow");
    }
    ++iterator->second;
}

void addAuditError(AuditReport& report, const std::string& message)
{
    if (report.errors.size() < 1000U) {
        report.errors.push_back(message);
    }
    report.ok = false;
}

void countL1References(const Impl& impl, const std::vector<uint64_t>& l1,
                       const char* context,
                       std::map<uint64_t, uint32_t>& expected,
                       AuditReport& report)
{
    for (std::size_t index = 0U; index < l1.size(); ++index) {
        const uint64_t raw = l1[index];
        if (raw == 0U) {
            continue;
        }
        if ((raw & ~(kOffsetMask | kCopiedFlag)) != 0U) {
            addAuditError(report,
                          std::string(context) + " L1 entry contains flags at " +
                              std::to_string(index));
        }
        const uint64_t l2_offset = raw & kOffsetMask;
        if (l2_offset == 0U) {
            continue;
        }
        if (l2_offset % impl.cluster_size_ != 0U) {
            addAuditError(report,
                          std::string(context) +
                              " L1 entry is not cluster aligned at " +
                              std::to_string(index));
            continue;
        }
        const uint64_t l2_cluster = l2_offset / impl.cluster_size_;
        try {
            addExpected(expected, l2_cluster, "L2 table");
        } catch (const Error& error) {
            addAuditError(report, error.what());
        }

        for (uint64_t l2_index = 0U; l2_index < impl.l2_entries_; ++l2_index) {
            uint64_t entry = 0U;
            try {
                entry = impl.readL2Entry(l2_offset, l2_index);
            } catch (const Error& error) {
                addAuditError(report, error.what());
                break;
            }
            if ((entry & kCompressedFlag) != 0U) {
                addAuditError(report,
                              std::string(context) +
                                  " contains a compressed L2 entry");
                continue;
            }
            const uint64_t data_offset = entry & kOffsetMask;
            if ((entry & kZeroFlag) != 0U) {
                if (data_offset != 0U) {
                    addAuditError(report,
                                  std::string(context) +
                                      " L2 entry has zero flag and offset");
                }
                continue;
            }
            if (data_offset == 0U) {
                continue;
            }
            if (data_offset % impl.cluster_size_ != 0U) {
                addAuditError(report,
                              std::string(context) +
                                  " data entry is not cluster aligned");
                continue;
            }
            try {
                addExpected(expected, data_offset / impl.cluster_size_,
                            "data cluster");
            } catch (const Error& error) {
                addAuditError(report, error.what());
            }
        }
    }
}

AuditReport auditImpl(const Impl& impl)
{
    AuditReport report;
    std::map<uint64_t, uint32_t> expected;

    try {
        addExpected(expected, 0U, "header cluster");
        const uint64_t table_clusters = impl.header_.refcountTableBytes() /
                                        impl.cluster_size_;
        const uint64_t table_start =
            impl.header_.refcount_table_offset / impl.cluster_size_;
        for (uint64_t index = 0U; index < table_clusters; ++index) {
            addExpected(expected, table_start + index,
                        "refcount table cluster");
        }

        const uint64_t l1_clusters = impl.l1ClusterCount();
        const uint64_t l1_start =
            impl.header_.l1_table_offset / impl.cluster_size_;
        for (uint64_t index = 0U; index < l1_clusters; ++index) {
            addExpected(expected, l1_start + index, "active L1 cluster");
        }

        const uint64_t snapshot_table_clusters = checkedDivRoundUp(
            impl.snapshot_table_bytes_, impl.cluster_size_,
            "snapshot table clusters");
        if (snapshot_table_clusters != 0U) {
            const uint64_t snapshot_table_start =
                impl.header_.snapshots_offset / impl.cluster_size_;
            for (uint64_t index = 0U; index < snapshot_table_clusters; ++index) {
                addExpected(expected, snapshot_table_start + index,
                            "snapshot table cluster");
            }
        }

        for (const Snapshot& snapshot : impl.snapshots_) {
            if (snapshot.l1_size != 0U) {
                const uint64_t snapshot_l1_start =
                    snapshot.l1_table_offset / impl.cluster_size_;
                const uint64_t snapshot_l1_clusters = checkedDivRoundUp(
                    checkedMul(snapshot.l1_size, sizeof(uint64_t),
                               "snapshot L1 size"),
                    impl.cluster_size_, "snapshot L1 clusters");
                for (uint64_t index = 0U; index < snapshot_l1_clusters;
                     ++index) {
                    addExpected(expected, snapshot_l1_start + index,
                                "snapshot L1 cluster");
                }
            }
        }

        for (uint64_t block_offset : impl.refcount_table_) {
            if (block_offset != 0U) {
                addExpected(expected, block_offset / impl.cluster_size_,
                            "refcount block");
            }
        }

        countL1References(impl, impl.l1_, "active L1", expected, report);
        for (const Snapshot& snapshot : impl.snapshots_) {
            std::vector<uint64_t> snapshot_l1;
            try {
                snapshot_l1 = impl.readSnapshotL1(snapshot);
            } catch (const Error& error) {
                addAuditError(report, error.what());
                continue;
            }
            countL1References(impl, snapshot_l1, "snapshot L1", expected,
                              report);
        }
    } catch (const Error& error) {
        addAuditError(report, error.what());
    }

    std::set<uint64_t> block_offsets;
    for (uint64_t group = 0U; group < impl.refcount_table_.size(); ++group) {
        const uint64_t block_offset = impl.refcount_table_[
            checkedToSize(group, "refcount block index")];
        if (block_offset == 0U) {
            continue;
        }
        if (!block_offsets.insert(block_offset).second) {
            addAuditError(report, "duplicate refcount block offset " +
                                      std::to_string(block_offset));
        }
        try {
            for (uint64_t index = 0U; index < impl.refcounts_per_block_;
                 ++index) {
                std::array<uint8_t, 2U> raw{};
                impl.file_->readExact(
                    checkedAdd(block_offset,
                               checkedMul(index, sizeof(uint16_t),
                                          "refcount entry offset"),
                               "refcount entry offset"),
                    raw.data(), raw.size());
                const uint16_t actual = loadBe16(raw.data());
                const uint64_t cluster =
                    checkedAdd(checkedMul(group, impl.refcounts_per_block_,
                                          "refcount cluster"),
                               index, "refcount cluster");
                const auto expected_iterator = expected.find(cluster);
                const uint32_t wanted = expected_iterator == expected.end()
                                            ? 0U
                                            : expected_iterator->second;
                if (static_cast<uint32_t>(actual) != wanted) {
                    addAuditError(
                        report,
                        "cluster " + std::to_string(cluster) + " has refcount " +
                            std::to_string(actual) + ", expected " +
                            std::to_string(wanted));
                }
                if (actual != 0U) {
                    ++report.allocated_clusters;
                }
            }
        } catch (const Error& error) {
            addAuditError(report, error.what());
        }
    }

    for (const auto& item : expected) {
        const uint64_t group = item.first / impl.refcounts_per_block_;
        if (group >= impl.refcount_table_.size() ||
            impl.refcount_table_[checkedToSize(group, "refcount block index")] ==
                0U) {
            addAuditError(report,
                          "cluster " + std::to_string(item.first) +
                              " is missing its refcount block");
        }
    }
    report.referenced_clusters = static_cast<uint64_t>(expected.size());
    if (report.errors.empty()) {
        report.ok = true;
    }
    return report;
}

}  // namespace

Image::Image() = default;

Image::Image(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Image::~Image() = default;

Image::Image(Image&&) noexcept = default;

Image& Image::operator=(Image&&) noexcept = default;

Image Image::create(const std::string& path, const CreateOptions& options)
{
    return Image(createImpl(path, options));
}

Image Image::open(const std::string& path, const OpenOptions& options)
{
    return Image(openImpl(path, options));
}

const std::string& Image::path() const
{
    if (!impl_) {
        throw Error("image is not open");
    }
    return impl_->path_;
}

bool Image::readOnly() const
{
    if (!impl_) {
        throw Error("image is not open");
    }
    return impl_->read_only_;
}

Header Image::header() const
{
    if (!impl_) {
        throw Error("image is not open");
    }
    return impl_->header_;
}

uint64_t Image::virtualSize() const
{
    return header().size;
}

uint64_t Image::size() const
{
    return virtualSize();
}

uint64_t Image::clusterSize() const
{
    if (!impl_) {
        throw Error("image is not open");
    }
    return impl_->cluster_size_;
}

uint32_t Image::clusterBits() const
{
    return header().cluster_bits;
}

std::string Image::backingFile() const
{
    if (!impl_) {
        throw Error("image is not open");
    }
    return impl_->backing_path_;
}

void Image::read(uint64_t offset, void* destination, std::size_t size) const
{
    if (!impl_) {
        throw Error("image is not open");
    }
    impl_->readRange(impl_->l1_, offset, static_cast<uint8_t*>(destination), size);
}

std::vector<uint8_t> Image::read(uint64_t offset, std::size_t size) const
{
    std::vector<uint8_t> bytes(size);
    read(offset, bytes.data(), bytes.size());
    return bytes;
}

void Image::write(uint64_t offset, const void* source, std::size_t size)
{
    if (!impl_) {
        throw Error("image is not open");
    }
    impl_->writeRange(offset, static_cast<const uint8_t*>(source), size, false);
}

std::vector<uint8_t> Image::readAt(uint64_t offset, std::size_t size) const
{
    return read(offset, size);
}

void Image::readAt(uint64_t offset, void* destination, std::size_t size) const
{
    read(offset, destination, size);
}

void Image::writeAt(uint64_t offset, const void* source, std::size_t size)
{
    write(offset, source, size);
}

void Image::writeZeroes(uint64_t offset, std::size_t size)
{
    if (!impl_) {
        throw Error("image is not open");
    }
    impl_->writeZeroes(offset, size);
}

void Image::discard(uint64_t offset, std::size_t size)
{
    writeZeroes(offset, size);
}

Snapshot Image::createSnapshot(const std::string& name)
{
    if (!impl_) {
        throw Error("image is not open");
    }
    return createSnapshotImpl(*impl_, name);
}

std::vector<Snapshot> Image::listSnapshots() const
{
    if (!impl_) {
        throw Error("image is not open");
    }
    return impl_->snapshots_;
}

std::vector<Snapshot> Image::snapshots() const
{
    return listSnapshots();
}

Snapshot Image::snapshot(const std::string& name) const
{
    if (!impl_) {
        throw Error("image is not open");
    }
    for (const Snapshot& snapshot_value : impl_->snapshots_) {
        if (snapshot_value.name == name) {
            return snapshot_value;
        }
    }
    throw Error("snapshot not found: " + name);
}

void Image::readSnapshot(const Snapshot& snapshot, uint64_t offset,
                         void* destination, std::size_t size) const
{
    if (!impl_) {
        throw Error("image is not open");
    }
    const std::vector<uint64_t> l1 = impl_->readSnapshotL1(snapshot);
    impl_->readRange(l1, offset, static_cast<uint8_t*>(destination), size);
}

std::vector<uint8_t> Image::readSnapshot(const Snapshot& snapshot,
                                         uint64_t offset,
                                         std::size_t size) const
{
    std::vector<uint8_t> bytes(size);
    readSnapshot(snapshot, offset, bytes.data(), bytes.size());
    return bytes;
}

std::vector<uint8_t> Image::readSnapshot(const std::string& name,
                                         uint64_t offset,
                                         std::size_t size) const
{
    return readSnapshot(snapshot(name), offset, size);
}

void Image::readSnapshot(const std::string& name, uint64_t offset,
                         void* destination, std::size_t size) const
{
    readSnapshot(snapshot(name), offset, destination, size);
}

void Image::readSnapshot(uint32_t id, uint64_t offset, void* destination,
                         std::size_t size) const
{
    if (!impl_) {
        throw Error("image is not open");
    }
    for (const Snapshot& snapshot_value : impl_->snapshots_) {
        if (snapshot_value.id == id) {
            readSnapshot(snapshot_value, offset, destination, size);
            return;
        }
    }
    throw Error("snapshot not found: " + std::to_string(id));
}

std::vector<uint8_t> Image::readSnapshot(uint32_t id, uint64_t offset,
                                         std::size_t size) const
{
    std::vector<uint8_t> bytes(size);
    readSnapshot(id, offset, bytes.data(), bytes.size());
    return bytes;
}

AuditReport Image::audit() const
{
    if (!impl_) {
        throw Error("image is not open");
    }
    return auditImpl(*impl_);
}

void Image::verify() const
{
    const AuditReport report = audit();
    if (!report.ok) {
        throw Error(report.summary());
    }
}

void Image::flush()
{
    if (!impl_) {
        throw Error("image is not open");
    }
    impl_->file_->flush();
}

void Image::close()
{
    if (impl_ && impl_->file_) {
        impl_->file_->close();
    }
}

}  // namespace qcow2
