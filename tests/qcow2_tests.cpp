#include "qcow2.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

class TestFailure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

void check(bool condition, const std::string& message)
{
    if (!condition) {
        throw TestFailure(message);
    }
}

template <typename Function>
void expectError(Function&& function, const std::string& message)
{
    bool threw = false;
    try {
        function();
    } catch (const qcow2::Error&) {
        threw = true;
    }
    check(threw, message);
}

class TempDirectory {
public:
    TempDirectory()
    {
        const char* base = std::getenv("TMPDIR");
        check(base != nullptr, "TMPDIR is not set");
        const auto stamp = static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        path_ = std::filesystem::path(base) /
                ("qcow2-tests-" + std::to_string(stamp));
        std::filesystem::create_directories(path_);
    }

    ~TempDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    std::string file(const std::string& name) const
    {
        return (path_ / name).string();
    }

private:
    std::filesystem::path path_;
};

std::vector<uint8_t> patternedBytes(std::size_t size, uint32_t seed)
{
    std::vector<uint8_t> bytes(size);
    uint32_t state = seed;
    for (uint8_t& byte : bytes) {
        state = state * 1664525U + 1013904223U;
        byte = static_cast<uint8_t>(state >> 24U);
    }
    return bytes;
}

void writeRawFile(const std::string& path, const std::vector<uint8_t>& bytes)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    check(stream.is_open(), "cannot create raw file");
    stream.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    check(stream.good(), "cannot write raw file");
}

std::vector<uint8_t> readFile(const std::string& path)
{
    std::ifstream stream(path, std::ios::binary);
    check(stream.is_open(), "cannot open file");
    stream.seekg(0, std::ios::end);
    const std::streampos end = stream.tellg();
    check(end >= std::streampos(0), "cannot determine file size");
    std::vector<uint8_t> bytes(static_cast<std::size_t>(end));
    stream.seekg(0, std::ios::beg);
    stream.read(reinterpret_cast<char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    return bytes;
}

void writeBytesAt(const std::string& path, uint64_t offset,
                  const std::vector<uint8_t>& bytes)
{
    std::fstream stream(path, std::ios::binary | std::ios::in | std::ios::out);
    check(stream.is_open(), "cannot open file for mutation");
    stream.seekp(static_cast<std::streamoff>(offset), std::ios::beg);
    stream.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    check(stream.good(), "cannot mutate file");
}

std::array<uint8_t, 4U> be32(uint32_t value)
{
    return {static_cast<uint8_t>(value >> 24U),
            static_cast<uint8_t>(value >> 16U),
            static_cast<uint8_t>(value >> 8U),
            static_cast<uint8_t>(value)};
}

std::array<uint8_t, 8U> be64(uint64_t value)
{
    return {static_cast<uint8_t>(value >> 56U),
            static_cast<uint8_t>(value >> 48U),
            static_cast<uint8_t>(value >> 40U),
            static_cast<uint8_t>(value >> 32U),
            static_cast<uint8_t>(value >> 24U),
            static_cast<uint8_t>(value >> 16U),
            static_cast<uint8_t>(value >> 8U),
            static_cast<uint8_t>(value)};
}

void mutate32(const std::string& path, uint64_t offset, uint32_t value)
{
    const auto raw = be32(value);
    writeBytesAt(path, offset, std::vector<uint8_t>(raw.begin(), raw.end()));
}

void mutate64(const std::string& path, uint64_t offset, uint64_t value)
{
    const auto raw = be64(value);
    writeBytesAt(path, offset, std::vector<uint8_t>(raw.begin(), raw.end()));
}

void mutate16(const std::string& path, uint64_t offset, uint16_t value)
{
    const std::array<uint8_t, 2U> raw{
        static_cast<uint8_t>(value >> 8U), static_cast<uint8_t>(value)};
    writeBytesAt(path, offset, std::vector<uint8_t>(raw.begin(), raw.end()));
}

void verifyAudit(const qcow2::Image& image, const std::string& context)
{
    const qcow2::AuditReport report = image.audit();
    check(report.ok, context + ": " + report.summary());
}

void testHeaderRoundTripAndValidation(const TempDirectory& temp)
{
    qcow2::Header header;
    header.cluster_bits = 9U;
    header.size = 65536U;
    header.l1_size = 2U;
    header.l1_table_offset = 1024U;
    header.refcount_table_offset = 512U;
    header.refcount_table_clusters = 1U;
    header.backing_file_offset = 104U;
    header.backing_file_size = 4U;
    header.validate();

    const auto encoded = header.encode();
    const qcow2::Header decoded = qcow2::Header::decode(encoded);
    check(decoded.magic == qcow2::kMagic, "magic mismatch");
    check(decoded.version == 3U, "version mismatch");
    check(decoded.clusterSize() == 512U, "cluster size mismatch");
    check(decoded.l1_table_offset == header.l1_table_offset,
          "L1 offset mismatch");

    auto bad = encoded;
    bad[0] = 0U;
    expectError([&] { (void)qcow2::Header::decode(bad); }, "bad magic accepted");

    bad = encoded;
    bad[20U] = 8U;
    bad[21U] = 0U;
    bad[22U] = 0U;
    bad[23U] = 0U;
    expectError([&] { (void)qcow2::Header::decode(bad); },
                "cluster_bits below minimum accepted");

    bad = encoded;
    bad[23U] = 22U;
    expectError([&] { (void)qcow2::Header::decode(bad); },
                "cluster_bits above maximum accepted");

    bad = encoded;
    bad[99U] = 3U;
    expectError([&] { (void)qcow2::Header::decode(bad); },
                "unsupported refcount_order accepted");

    const std::string path = temp.file("header.qcow2");
    qcow2::CreateOptions options;
    options.virtual_size = 4096U;
    options.cluster_bits = 9U;
    (void)qcow2::Image::create(path, options);

    mutate64(path, 40U, 513U);
    expectError([&] { (void)qcow2::Image::open(path); },
                "unaligned L1 offset accepted");

    (void)qcow2::Image::create(path, options);
    mutate64(path, 48U, 513U);
    expectError([&] { (void)qcow2::Image::open(path); },
                "unaligned refcount table offset accepted");

    (void)qcow2::Image::create(path, options);
    mutate64(path, 8U, std::numeric_limits<uint64_t>::max());
    mutate32(path, 16U, 1U);
    expectError([&] { (void)qcow2::Image::open(path); },
                "overflowing backing range accepted");

    (void)qcow2::Image::create(path, options);
    mutate32(path, 60U, 1U);
    mutate64(path, 64U, 513U);
    expectError([&] { (void)qcow2::Image::open(path); },
                "unaligned snapshot table accepted");
}

void testCrossClusterWriteAndAudit(const TempDirectory& temp)
{
    const std::string path = temp.file("cross.qcow2");
    qcow2::CreateOptions options;
    options.virtual_size = 8192U;
    options.cluster_bits = 9U;
    auto image = qcow2::Image::create(path, options);
    verifyAudit(image, "fresh image");

    const std::vector<uint8_t> first = patternedBytes(3500U, 9U);
    image.write(200U, first.data(), first.size());
    const std::vector<uint8_t> active = image.read(0U, 8192U);
    for (std::size_t index = 0U; index < active.size(); ++index) {
        const uint8_t expected =
            index >= 200U && index < 3700U ? first[index - 200U] : 0U;
        check(active[index] == expected, "cross-cluster write mismatch");
    }

    const std::vector<uint8_t> patch = patternedBytes(600U, 17U);
    image.write(1000U, patch.data(), patch.size());
    const std::vector<uint8_t> second = image.read(900U, 900U);
    for (std::size_t index = 0U; index < second.size(); ++index) {
        const uint64_t absolute = 900U + index;
        const uint8_t expected = absolute >= 1000U && absolute < 1600U
                                     ? patch[index - 100U]
                                     : first[absolute - 200U];
        check(second[index] == expected, "overlapping patch mismatch");
    }
    verifyAudit(image, "cross-cluster write");
}

void testSupportedClusterSizes(const TempDirectory& temp)
{
    for (uint32_t bits : {9U, 16U, 21U}) {
        const std::string path =
            temp.file("cluster-" + std::to_string(bits) + ".qcow2");
        qcow2::CreateOptions options;
        options.cluster_bits = bits;
        const uint64_t cluster_size = uint64_t{1} << bits;
        options.virtual_size = cluster_size * 3U;
        auto image = qcow2::Image::create(path, options);
        const std::vector<uint8_t> bytes = patternedBytes(
            static_cast<std::size_t>(cluster_size + 123U), bits);
        const uint64_t offset = cluster_size / 2U;
        image.write(offset, bytes.data(), bytes.size());
        const std::vector<uint8_t> actual = image.read(
            offset, static_cast<std::size_t>(bytes.size()));
        check(actual == bytes, "cluster size write mismatch");
        verifyAudit(image, "cluster size " + std::to_string(bits));

        const qcow2::Snapshot snapshot =
            image.createSnapshot("size-" + std::to_string(bits));
        const std::vector<uint8_t> replacement =
            patternedBytes(97U, bits + 1U);
        image.write(offset + 11U, replacement.data(), replacement.size());
        check(image.readSnapshot(snapshot, offset,
                                 static_cast<std::size_t>(bytes.size())) ==
                  bytes,
              "cluster size snapshot mismatch");
        verifyAudit(image, "cluster size snapshot " + std::to_string(bits));
    }
}

void testBackingFallbackAndZeroMasking(const TempDirectory& temp)
{
    const std::string backing_path = temp.file("backing.raw");
    const std::vector<uint8_t> backing = patternedBytes(8192U, 123U);
    writeRawFile(backing_path, backing);

    const std::string path = temp.file("backed.qcow2");
    qcow2::CreateOptions options;
    options.virtual_size = 8192U;
    options.cluster_bits = 9U;
    options.backing_file = backing_path;
    options.backing_size = backing.size();
    auto image = qcow2::Image::create(path, options);

    const std::vector<uint8_t> fallback = image.read(0U, 8192U);
    check(fallback == backing, "unallocated clusters did not fall back");

    const std::vector<uint8_t> patch = patternedBytes(20U, 7U);
    image.write(100U, patch.data(), patch.size());
    const std::vector<uint8_t> partial = image.read(0U, 512U);
    for (std::size_t index = 0U; index < partial.size(); ++index) {
        const uint8_t expected = index >= 100U && index < 120U
                                     ? patch[index - 100U]
                                     : backing[index];
        check(partial[index] == expected,
              "partial write did not preserve backing bytes");
    }

    const qcow2::Snapshot before_zero =
        image.createSnapshot("backing-before-zero");
    image.writeZeroes(512U, 512U);
    const std::vector<uint8_t> zero_cluster = image.read(512U, 512U);
    check(std::all_of(zero_cluster.begin(), zero_cluster.end(),
                      [](uint8_t value) { return value == 0U; }),
          "zero cluster exposed backing data");
    check(image.readSnapshot(before_zero, 512U, 512U) ==
              std::vector<uint8_t>(backing.begin() + 512,
                                   backing.begin() + 1024),
          "zero flag leaked into an older snapshot");

    image.writeZeroes(1100U, 10U);
    const std::vector<uint8_t> partial_zero = image.read(1024U, 512U);
    for (std::size_t index = 0U; index < partial_zero.size(); ++index) {
        const uint64_t absolute = 1024U + index;
        const uint8_t expected =
            absolute >= 1100U && absolute < 1110U ? 0U : backing[absolute];
        check(partial_zero[index] == expected,
              "partial zeroing did not preserve backing bytes");
    }
    verifyAudit(image, "backing fallback");

    auto reopened = qcow2::Image::open(path);
    check(reopened.read(512U, 512U) == zero_cluster,
          "zero cluster changed after reopen");
    verifyAudit(reopened, "backing reopen");
}

void testQcow2BackingChain(const TempDirectory& temp)
{
    const std::string base_path = temp.file("base.qcow2");
    qcow2::CreateOptions base_options;
    base_options.virtual_size = 4096U;
    base_options.cluster_bits = 9U;
    auto base = qcow2::Image::create(base_path, base_options);
    const std::vector<uint8_t> base_bytes = patternedBytes(4096U, 200U);
    base.write(0U, base_bytes.data(), base_bytes.size());
    base.flush();
    verifyAudit(base, "qcow2 backing base");

    const std::string overlay_path = temp.file("overlay.qcow2");
    qcow2::CreateOptions overlay_options;
    overlay_options.virtual_size = 4096U;
    overlay_options.cluster_bits = 9U;
    overlay_options.backing_file =
        std::filesystem::path(base_path).filename().string();
    auto overlay = qcow2::Image::create(overlay_path, overlay_options);
    check(overlay.read(0U, 4096U) == base_bytes,
          "qcow2 backing chain read mismatch");

    const std::vector<uint8_t> patch = patternedBytes(300U, 201U);
    overlay.write(900U, patch.data(), patch.size());
    const std::vector<uint8_t> expected = [&] {
        std::vector<uint8_t> bytes = base_bytes;
        std::copy(patch.begin(), patch.end(),
                  bytes.begin() + static_cast<std::ptrdiff_t>(900U));
        return bytes;
    }();
    check(overlay.read(0U, 4096U) == expected,
          "qcow2 overlay active read mismatch");
    check(base.read(0U, 4096U) == base_bytes,
          "qcow2 backing file was modified");
    verifyAudit(overlay, "qcow2 backing overlay");
}

void testSnapshotCowIsolation(const TempDirectory& temp)
{
    const std::string path = temp.file("cow.qcow2");
    qcow2::CreateOptions options;
    options.virtual_size = 4096U;
    options.cluster_bits = 9U;
    auto image = qcow2::Image::create(path, options);

    const std::vector<uint8_t> original = patternedBytes(1500U, 30U);
    image.write(300U, original.data(), original.size());
    const qcow2::Snapshot snapshot = image.createSnapshot("before");
    verifyAudit(image, "after snapshot creation");

    const std::vector<uint8_t> replacement = patternedBytes(900U, 31U);
    image.write(700U, replacement.data(), replacement.size());
    const std::vector<uint8_t> active = image.read(0U, 4096U);
    for (std::size_t index = 0U; index < active.size(); ++index) {
        uint8_t expected = 0U;
        if (index >= 300U && index < 1800U) {
            expected = original[index - 300U];
        }
        if (index >= 700U && index < 1600U) {
            expected = replacement[index - 700U];
        }
        check(active[index] == expected, "active data after COW mismatch");
    }

    const std::vector<uint8_t> old = image.readSnapshot(snapshot, 0U, 4096U);
    for (std::size_t index = 0U; index < old.size(); ++index) {
        const uint8_t expected = index >= 300U && index < 1800U
                                     ? original[index - 300U]
                                     : 0U;
        check(old[index] == expected, "snapshot data was silently overwritten");
    }
    verifyAudit(image, "snapshot COW");
}

void testMultiGenerationSnapshots(const TempDirectory& temp)
{
    const std::string path = temp.file("multi.qcow2");
    constexpr std::size_t size = 8192U;
    qcow2::CreateOptions options;
    options.virtual_size = size;
    options.cluster_bits = 9U;
    auto image = qcow2::Image::create(path, options);

    std::vector<uint8_t> expected(size, 0U);
    std::vector<qcow2::Snapshot> snapshots;
    std::vector<std::vector<uint8_t>> snapshot_data;

    const std::vector<uint8_t> initial = patternedBytes(3000U, 40U);
    image.write(0U, initial.data(), initial.size());
    std::copy(initial.begin(), initial.end(), expected.begin());

    for (uint32_t generation = 0U; generation < 4U; ++generation) {
        snapshots.push_back(
            image.createSnapshot("generation-" + std::to_string(generation)));
        snapshot_data.push_back(expected);

        const std::size_t offset = 256U + generation * 700U;
        const std::size_t length = 1800U + generation * 100U;
        const std::vector<uint8_t> bytes =
            patternedBytes(length, 100U + generation);
        image.write(offset, bytes.data(), bytes.size());
        std::copy(bytes.begin(), bytes.end(), expected.begin() +
                                                   static_cast<std::ptrdiff_t>(
                                                       offset));
        verifyAudit(image, "multi-generation active write");
    }

    check(image.read(0U, size) == expected, "active generation mismatch");
    for (std::size_t index = 0U; index < snapshots.size(); ++index) {
        check(image.readSnapshot(snapshots[index], 0U, size) ==
                  snapshot_data[index],
              "snapshot generation mismatch");
    }
    verifyAudit(image, "multi-generation snapshots");

    auto reopened = qcow2::Image::open(path);
    for (std::size_t index = 0U; index < snapshots.size(); ++index) {
        const qcow2::Snapshot restored =
            reopened.snapshot("generation-" + std::to_string(index));
        check(reopened.readSnapshot(restored, 0U, size) ==
                  snapshot_data[index],
              "snapshot lost after reopen");
    }
    verifyAudit(reopened, "multi-generation reopen");
}

std::size_t countRefcountBlocks(const std::string& path)
{
    const std::vector<uint8_t> bytes = readFile(path);
    check(bytes.size() >= qcow2::kHeaderSize, "image header missing");
    const qcow2::Header header = qcow2::Header::decode(bytes.data(),
                                                      bytes.size());
    const uint64_t end = header.refcount_table_offset +
                         header.refcountTableBytes();
    check(end <= bytes.size(), "refcount table outside file");
    std::size_t count = 0U;
    for (uint64_t offset = header.refcount_table_offset; offset < end;
         offset += 8U) {
        const std::size_t index = static_cast<std::size_t>(offset);
        const uint64_t entry =
            (static_cast<uint64_t>(bytes[index]) << 56U) |
            (static_cast<uint64_t>(bytes[index + 1U]) << 48U) |
            (static_cast<uint64_t>(bytes[index + 2U]) << 40U) |
            (static_cast<uint64_t>(bytes[index + 3U]) << 32U) |
            (static_cast<uint64_t>(bytes[index + 4U]) << 24U) |
            (static_cast<uint64_t>(bytes[index + 5U]) << 16U) |
            (static_cast<uint64_t>(bytes[index + 6U]) << 8U) |
            static_cast<uint64_t>(bytes[index + 7U]);
        if (entry != 0U) {
            ++count;
        }
    }
    return count;
}

uint64_t readBe64At(const std::vector<uint8_t>& bytes, uint64_t offset)
{
    check(offset <= bytes.size() && bytes.size() - offset >= 8U,
          "read past end of file");
    const std::size_t index = static_cast<std::size_t>(offset);
    return (static_cast<uint64_t>(bytes[index]) << 56U) |
           (static_cast<uint64_t>(bytes[index + 1U]) << 48U) |
           (static_cast<uint64_t>(bytes[index + 2U]) << 40U) |
           (static_cast<uint64_t>(bytes[index + 3U]) << 32U) |
           (static_cast<uint64_t>(bytes[index + 4U]) << 24U) |
           (static_cast<uint64_t>(bytes[index + 5U]) << 16U) |
           (static_cast<uint64_t>(bytes[index + 6U]) << 8U) |
           static_cast<uint64_t>(bytes[index + 7U]);
}

void testCopiedFlags(const TempDirectory& temp)
{
    const std::string path = temp.file("copied.qcow2");
    qcow2::CreateOptions options;
    options.virtual_size = 4096U;
    options.cluster_bits = 9U;
    auto image = qcow2::Image::create(path, options);
    const std::vector<uint8_t> bytes = patternedBytes(1024U, 71U);
    image.write(0U, bytes.data(), bytes.size());
    image.flush();

    qcow2::Header header = qcow2::Header::decode(readFile(path).data(),
                                                 qcow2::kHeaderSize);
    uint64_t l1_entry = readBe64At(readFile(path), header.l1_table_offset);
    check((l1_entry & qcow2::kCopiedFlag) != 0U,
          "new L2 table is missing COPIED");

    (void)image.createSnapshot("clear-copied");
    image.flush();
    l1_entry = readBe64At(readFile(path), header.l1_table_offset);
    check((l1_entry & qcow2::kCopiedFlag) == 0U,
          "snapshot did not clear L1 COPIED");
    const uint64_t l2_offset = l1_entry & qcow2::kOffsetMask;
    const uint64_t l2_entry = readBe64At(readFile(path), l2_offset);
    check((l2_entry & qcow2::kCopiedFlag) == 0U,
          "snapshot did not clear L2 COPIED");

    image.write(0U, bytes.data(), bytes.size());
    image.flush();
    l1_entry = readBe64At(readFile(path), header.l1_table_offset);
    check((l1_entry & qcow2::kCopiedFlag) != 0U,
          "COW did not restore L1 COPIED");
    const uint64_t new_l2_offset = l1_entry & qcow2::kOffsetMask;
    const uint64_t new_l2_entry = readBe64At(readFile(path), new_l2_offset);
    check((new_l2_entry & qcow2::kCopiedFlag) != 0U,
          "COW did not restore L2 COPIED");
    verifyAudit(image, "COPIED flags");
}

void testRefcountBlockBootstrapAndReuse(const TempDirectory& temp)
{
    const std::string path = temp.file("bootstrap.qcow2");
    constexpr uint64_t cluster_size = 512U;
    constexpr std::size_t clusters = 800U;
    qcow2::CreateOptions options;
    options.virtual_size = cluster_size * clusters;
    options.cluster_bits = 9U;
    auto image = qcow2::Image::create(path, options);

    const std::vector<uint8_t> data = patternedBytes(
        static_cast<std::size_t>(options.virtual_size), 88U);
    image.write(0U, data.data(), data.size());
    verifyAudit(image, "refcount block bootstrap");
    check(countRefcountBlocks(path) > 1U,
          "test did not cross refcount block coverage");

    image.writeZeroes(0U, cluster_size * 300U);
    verifyAudit(image, "refcount block release");
    const uint64_t size_before = std::filesystem::file_size(path);

    const std::vector<uint8_t> rewritten = patternedBytes(
        static_cast<std::size_t>(cluster_size * 300U), 99U);
    image.write(0U, rewritten.data(), rewritten.size());
    verifyAudit(image, "refcount block reuse");
    const uint64_t size_after = std::filesystem::file_size(path);
    check(size_after <= size_before + 65536U,
          "freed clusters were not reused");
}

void testSnapshotTablePersistenceAndReadOnly(const TempDirectory& temp)
{
    const std::string path = temp.file("persist.qcow2");
    qcow2::CreateOptions options;
    options.virtual_size = 2048U;
    options.cluster_bits = 9U;
    auto image = qcow2::Image::create(path, options);
    const std::vector<uint8_t> bytes = patternedBytes(2048U, 55U);
    image.write(0U, bytes.data(), bytes.size());
    const qcow2::Snapshot first = image.createSnapshot("first");
    const qcow2::Snapshot second = image.createSnapshot("second");
    check(first.id != second.id, "snapshot ids are not unique");
    verifyAudit(image, "snapshot table persistence");

    qcow2::OpenOptions read_only;
    read_only.read_only = true;
    auto reopened = qcow2::Image::open(path, read_only);
    check(reopened.readOnly(), "read-only flag was not retained");
    check(reopened.listSnapshots().size() == 2U, "snapshot count mismatch");
    check(reopened.readSnapshot("first", 0U, 2048U) == bytes,
          "snapshot read after reopen mismatch");
    expectError([&] { reopened.write(0U, bytes.data(), bytes.size()); },
                "write to read-only image was accepted");
    verifyAudit(reopened, "read-only audit");
}

void testRandomizedConsistency(const TempDirectory& temp)
{
    const std::string path = temp.file("random.qcow2");
    constexpr std::size_t size = 24576U;
    qcow2::CreateOptions options;
    options.virtual_size = size;
    options.cluster_bits = 9U;
    auto image = qcow2::Image::create(path, options);

    std::vector<uint8_t> expected(size, 0U);
    uint64_t state = 0x123456789abcdef0ULL;
    auto next = [&state]() {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return state;
    };

    std::vector<qcow2::Snapshot> snapshots;
    std::vector<std::vector<uint8_t>> snapshot_data;
    for (uint32_t generation = 0U; generation < 3U; ++generation) {
        snapshots.push_back(
            image.createSnapshot("random-" + std::to_string(generation)));
        snapshot_data.push_back(expected);
        for (uint32_t operation = 0U; operation < 70U; ++operation) {
            const std::size_t offset =
                static_cast<std::size_t>(next() % (size - 2048U));
            const std::size_t length =
                static_cast<std::size_t>(1U + next() % 1800U);
            if ((next() & 1U) == 0U) {
                const std::vector<uint8_t> bytes =
                    patternedBytes(length, static_cast<uint32_t>(next()));
                image.write(offset, bytes.data(), bytes.size());
                std::copy(bytes.begin(), bytes.end(),
                          expected.begin() +
                              static_cast<std::ptrdiff_t>(offset));
            } else {
                image.writeZeroes(offset, length);
                std::fill(expected.begin() +
                              static_cast<std::ptrdiff_t>(offset),
                          expected.begin() +
                              static_cast<std::ptrdiff_t>(offset + length),
                          0U);
            }
        }
        check(image.read(0U, size) == expected,
              "randomized active data mismatch");
        verifyAudit(image, "randomized generation");
    }

    for (std::size_t index = 0U; index < snapshots.size(); ++index) {
        check(image.readSnapshot(snapshots[index], 0U, size) ==
                  snapshot_data[index],
              "randomized snapshot mismatch");
    }
    verifyAudit(image, "randomized final");

    auto reopened = qcow2::Image::open(path);
    check(reopened.read(0U, size) == expected,
          "randomized active data mismatch after reopen");
    verifyAudit(reopened, "randomized reopen");
}

void testAuditDetectsReferenceMismatch(const TempDirectory& temp)
{
    const std::string path = temp.file("audit-mismatch.qcow2");
    qcow2::CreateOptions options;
    options.virtual_size = 4096U;
    options.cluster_bits = 9U;
    auto image = qcow2::Image::create(path, options);
    const std::vector<uint8_t> bytes = patternedBytes(1024U, 1234U);
    image.write(0U, bytes.data(), bytes.size());
    image.flush();
    verifyAudit(image, "audit mismatch baseline");

    const std::vector<uint8_t> disk = readFile(path);
    const qcow2::Header header = qcow2::Header::decode(disk.data(),
                                                       disk.size());
    const uint64_t l1_entry = readBe64At(disk, header.l1_table_offset);
    const uint64_t l2_offset = l1_entry & qcow2::kOffsetMask;
    const uint64_t data_entry = readBe64At(disk, l2_offset);
    const uint64_t data_cluster =
        (data_entry & qcow2::kOffsetMask) / header.clusterSize();
    const uint64_t refcounts_per_block = header.clusterSize() / 2U;
    const uint64_t group = data_cluster / refcounts_per_block;
    const uint64_t block_offset =
        readBe64At(disk, header.refcount_table_offset + group * 8U);
    const uint64_t refcount_offset =
        block_offset + (data_cluster % refcounts_per_block) * 2U;

    mutate16(path, refcount_offset, 2U);
    const qcow2::AuditReport report = image.audit();
    check(!report.ok, "audit did not detect a reference count mismatch");
}

void testVirtualRangeEdges(const TempDirectory& temp)
{
    const std::string path = temp.file("ranges.qcow2");
    qcow2::CreateOptions options;
    options.virtual_size = 1000U;
    options.cluster_bits = 9U;
    auto image = qcow2::Image::create(path, options);
    const std::vector<uint8_t> tail = patternedBytes(100U, 88U);
    image.write(900U, tail.data(), tail.size());
    check(image.read(900U, 100U) == tail, "unaligned disk tail mismatch");
    check(image.read(0U, 900U) == std::vector<uint8_t>(900U, 0U),
          "unallocated prefix mismatch");
    expectError([&] { image.write(901U, tail.data(), tail.size()); },
                "out-of-range write accepted");
    expectError([&] { (void)image.read(901U, tail.size()); },
                "out-of-range read accepted");
    expectError([&] { image.write(std::numeric_limits<uint64_t>::max(),
                                  tail.data(), 2U); },
                "overflowing write offset accepted");
    verifyAudit(image, "virtual range edges");

    qcow2::CreateOptions empty_options;
    empty_options.virtual_size = 0U;
    empty_options.cluster_bits = 9U;
    auto empty = qcow2::Image::create(temp.file("empty.qcow2"), empty_options);
    verifyAudit(empty, "empty image");
    const qcow2::Snapshot empty_snapshot = empty.createSnapshot("empty");
    check(empty.readSnapshot(empty_snapshot, 0U, 0U).empty(),
          "empty snapshot read failed");
    verifyAudit(empty, "empty image snapshot");
}

}  // namespace

int main()
{
    try {
        TempDirectory temp;
        testHeaderRoundTripAndValidation(temp);
        std::cout << "header round-trip and validation: ok\n";
        testCrossClusterWriteAndAudit(temp);
        std::cout << "cross-cluster writes: ok\n";
        testSupportedClusterSizes(temp);
        std::cout << "supported cluster sizes: ok\n";
        testBackingFallbackAndZeroMasking(temp);
        std::cout << "backing fallback and zero masking: ok\n";
        testQcow2BackingChain(temp);
        std::cout << "qcow2 backing chain: ok\n";
        testSnapshotCowIsolation(temp);
        std::cout << "snapshot COW isolation: ok\n";
        testCopiedFlags(temp);
        std::cout << "two-level COPIED flags: ok\n";
        testMultiGenerationSnapshots(temp);
        std::cout << "multi-generation snapshots: ok\n";
        testRefcountBlockBootstrapAndReuse(temp);
        std::cout << "refcount bootstrap and reuse: ok\n";
        testSnapshotTablePersistenceAndReadOnly(temp);
        std::cout << "snapshot persistence and read-only: ok\n";
        testRandomizedConsistency(temp);
        std::cout << "randomized consistency: ok\n";
        testAuditDetectsReferenceMismatch(temp);
        std::cout << "audit mismatch detection: ok\n";
        testVirtualRangeEdges(temp);
        std::cout << "virtual range edges: ok\n";
        std::cout << "all tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "test failure: " << error.what() << "\n";
        return 1;
    }
}
