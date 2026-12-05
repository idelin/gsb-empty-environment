#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "exfat/allocator.hpp"
#include "exfat/bitmap.hpp"
#include "exfat/checksum.hpp"
#include "exfat/device.hpp"
#include "exfat/directory.hpp"
#include "exfat/fat.hpp"
#include "exfat/upcase.hpp"
#include "exfat/volume.hpp"

namespace {

int g_failures = 0;

void report_failure(const char* file, int line, const std::string& what) {
    std::cerr << file << ':' << line << ": check failed: " << what << '\n';
    ++g_failures;
}

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            report_failure(__FILE__, __LINE__, #condition);                  \
        }                                                                    \
    } while (false)

#define CHECK_OK(expression)                                                 \
    do {                                                                     \
        const auto& result_value = (expression);                             \
        if (!result_value.ok()) {                                            \
            report_failure(                                                  \
                __FILE__, __LINE__,                                          \
                std::string("unexpected error: ") +                          \
                    exfat::error_message(result_value.error()));             \
        }                                                                    \
    } while (false)

#define REQUIRE_OK(expression)                                               \
    do {                                                                     \
        const auto& result_value = (expression);                             \
        if (!result_value.ok()) {                                            \
            report_failure(                                                  \
                __FILE__, __LINE__,                                          \
                std::string("unexpected error: ") +                          \
                    exfat::error_message(result_value.error()));             \
            return;                                                          \
        }                                                                    \
    } while (false)

std::u16string ascii_name(const std::string& text) {
    std::u16string result;
    result.reserve(text.size());
    for (const char ch : text) {
        result.push_back(static_cast<char16_t>(
            static_cast<unsigned char>(ch)));
    }
    return result;
}

void test_bitmap_and_fat_basics() {
    exfat::AllocationBitmap bitmap(10u);
    CHECK(bitmap.cluster_count() == 10u);
    CHECK(bitmap.allocated_count() == 0u);
    CHECK(bitmap.free_count() == 10u);

    exfat::ClusterRun run{};
    CHECK(bitmap.allocate_run(3u, 2u, &run) == exfat::Error::None);
    CHECK(run.first == 2u && run.count == 3u);
    CHECK(bitmap.is_allocated(2u));
    CHECK(bitmap.is_allocated(4u));
    CHECK(!bitmap.is_allocated(5u));
    CHECK(bitmap.allocated_count() == 3u);
    CHECK(bitmap.is_range_free(5u, 2u));
    CHECK(!bitmap.is_range_free(4u, 2u));

    const std::vector<std::uint8_t> bytes = bitmap.to_bytes();
    CHECK(bytes.size() == 2u);
    CHECK((bytes[1] & 0xFCu) == 0xFCu); // padding bits are marked allocated
    exfat::Result<exfat::AllocationBitmap> restored =
        exfat::AllocationBitmap::from_bytes(10u, bytes);
    CHECK_OK(restored);
    CHECK(restored.value().is_allocated(2u));
    CHECK(restored.value().allocated_count() == 3u);
    CHECK(bitmap.free_at(2u, 3u) == exfat::Error::None);
    CHECK(bitmap.free_count() == 10u);

    // A wrapped search may use a run whose start is before the hint but
    // whose end extends past it.
    exfat::AllocationBitmap whole(10u);
    exfat::Result<exfat::ClusterRun> wrapped =
        whole.find_free_run(10u, 3u);
    CHECK_OK(wrapped);
    CHECK(wrapped.value().first == 2u);
    CHECK(wrapped.value().count == 10u);

    exfat::FatTable fat(10u);
    CHECK(fat.get(2u) == exfat::kFatFree);
    CHECK(fat.write_chain({2u, 3u, 4u}) == exfat::Error::None);
    CHECK(fat.get(2u) == 3u);
    CHECK(fat.get(3u) == 4u);
    CHECK(fat.get(4u) == exfat::kFatEof);
    exfat::Result<exfat::ChainWalk> walk = fat.walk(2u, 3u);
    CHECK_OK(walk);
    CHECK(walk.value().reached_eof);
    CHECK(walk.value().clusters.size() == 3u);
    CHECK(walk.value().clusters[2] == 4u);
    CHECK(fat.walk(2u, 2u).error() ==
          exfat::Error::ChainLengthMismatch);

    // A cycle is reported instead of being followed forever.
    CHECK(fat.set_entry(4u, 2u) == exfat::Error::None);
    CHECK(fat.walk(2u, 3u).error() == exfat::Error::ChainCycle);
    CHECK(fat.set_entry(4u, exfat::kFatEof) == exfat::Error::None);

    // An invalid update rejects the whole transaction; no prefix is applied.
    const std::vector<exfat::FatUpdate> bad_updates{
        {2u, 3u}, {100u, exfat::kFatEof}};
    CHECK(fat.apply_updates_atomic(bad_updates) == exfat::Error::FatCorrupt);
    CHECK(fat.get(2u) == 3u);

    exfat::FatTable fresh(10u);
    CHECK(fresh.write_chain({2u, 3u, 100u}) == exfat::Error::FatCorrupt);
    CHECK(fresh.get(2u) == exfat::kFatFree);
    CHECK(fresh.get(3u) == exfat::kFatFree);
    CHECK(fresh.write_chain({2u, 3u, 2u}) == exfat::Error::ChainCycle);
    CHECK(fresh.get(2u) == exfat::kFatFree);

    exfat::FatTable serialized_table(4u);
    CHECK(serialized_table.write_chain({2u, 3u}) == exfat::Error::None);
    std::vector<std::uint8_t> table_bytes = serialized_table.to_bytes();
    // Reserved FAT[0] media byte must not break deserialization.
    exfat::write_le32(table_bytes.data(), 0xFFFFFFF8u);
    exfat::Result<exfat::FatTable> loaded_table =
        exfat::FatTable::from_bytes(4u, table_bytes);
    CHECK_OK(loaded_table);
    CHECK(loaded_table.value().get(2u) == 3u);
    CHECK(loaded_table.value().get(3u) == exfat::kFatEof);
}

void test_contiguous_to_fragmented_backfill() {
    exfat::AllocationBitmap bitmap(16u);
    exfat::FatTable fat(16u);
    exfat::ClusterAllocator allocator(bitmap, fat);

    exfat::Result<exfat::ClusterAllocator::Allocation> file =
        allocator.create(4u, exfat::kFirstCluster);
    REQUIRE_OK(file);
    CHECK(file.value().first_cluster == 2u);
    CHECK(file.value().cluster_count == 4u);
    CHECK(file.value().no_fat_chain);
    CHECK(bitmap.allocated_count() == 4u);
    for (std::uint32_t cluster = 2u; cluster <= 5u; ++cluster) {
        CHECK(fat.get(cluster) == exfat::kFatFree);
    }

    // Occupy the physical cluster immediately following the file.
    exfat::Result<exfat::ClusterAllocator::Allocation> blocker =
        allocator.create(1u, exfat::kFirstCluster);
    REQUIRE_OK(blocker);
    CHECK(blocker.value().first_cluster == 6u);

    exfat::ClusterAllocator::Allocation allocation = file.value();
    exfat::ClusterAllocator::GrowInfo grow_info;
    const exfat::Error grow_error =
        allocator.grow(allocation, 5u, &grow_info);
    CHECK(grow_error == exfat::Error::None);
    CHECK(!allocation.no_fat_chain);
    CHECK(allocation.cluster_count == 5u);
    CHECK(allocation.first_cluster == 2u);
    CHECK(grow_info.transitioned_to_fat_chain);
    CHECK(grow_info.previous_cluster_count == 4u);
    CHECK(grow_info.added_clusters == 1u);

    // The old [2..5] interval was backfilled as a complete chain. The
    // blocker at 6 remains untouched and the new cluster is 7.
    CHECK(fat.get(2u) == 3u);
    CHECK(fat.get(3u) == 4u);
    CHECK(fat.get(4u) == 5u);
    CHECK(fat.get(5u) == 7u);
    CHECK(fat.get(6u) == exfat::kFatFree);
    CHECK(fat.get(7u) == exfat::kFatEof);
    exfat::Result<std::vector<std::uint32_t>> chain =
        allocator.materialize(allocation);
    CHECK_OK(chain);
    const std::vector<std::uint32_t> expected{2u, 3u, 4u, 5u, 7u};
    CHECK(chain.value() == expected);

    // Extending an already-chained file into an adjacent cluster preserves
    // the FAT chain and appends correctly.
    exfat::ClusterAllocator::GrowInfo second_grow;
    CHECK(allocator.grow(allocation, 6u, &second_grow,
                         exfat::kFirstCluster) == exfat::Error::None);
    CHECK(!allocation.no_fat_chain);
    CHECK(fat.get(7u) == 8u);
    CHECK(fat.get(8u) == exfat::kFatEof);
    CHECK(!second_grow.transitioned_to_fat_chain);
}

void test_failed_backfill_is_not_published() {
    // Bitmap is intentionally larger than FAT so the new fragment is
    // allocatable but cannot be represented in FAT.
    exfat::AllocationBitmap bitmap(16u);
    exfat::FatTable fat(8u);
    exfat::ClusterAllocator allocator(bitmap, fat);

    exfat::Result<exfat::ClusterAllocator::Allocation> file =
        allocator.create(4u, exfat::kFirstCluster);
    REQUIRE_OK(file);
    exfat::Result<exfat::ClusterAllocator::Allocation> blocker =
        allocator.create(4u, exfat::kFirstCluster);
    REQUIRE_OK(blocker);
    CHECK(file.value().first_cluster == 2u);
    CHECK(blocker.value().first_cluster == 6u);

    exfat::ClusterAllocator::Allocation allocation = file.value();
    exfat::ClusterAllocator::GrowInfo grow_info;
    const exfat::Error error = allocator.grow(allocation, 5u, &grow_info);
    CHECK(error == exfat::Error::FatCorrupt);

    // No prefix of the old chain may be published, the new bitmap bit must
    // be rolled back, and the file remains contiguous/NoFatChain.
    CHECK(allocation.no_fat_chain);
    CHECK(allocation.cluster_count == 4u);
    CHECK(allocation.first_cluster == 2u);
    CHECK(bitmap.is_free(10u));
    CHECK(bitmap.allocated_count() == 8u);
    for (std::uint32_t cluster = 2u; cluster <= 5u; ++cluster) {
        CHECK(fat.get(cluster) == exfat::kFatFree);
    }
}

void test_directory_checksum_and_name_hash() {
    exfat::UpCaseTable upcase = exfat::UpCaseTable::standard();
    exfat::FileEntryInfo info;
    info.name = ascii_name("readme.txt");
    info.attributes = 0x20u;
    info.data_length = 0u;
    info.valid_data_length = 0u;
    info.first_cluster = 0u;
    info.no_fat_chain = true;

    exfat::Result<exfat::DirectoryEntrySet> set =
        exfat::DirectoryEntrySet::create(info, upcase);
    REQUIRE_OK(set);
    CHECK(set.value().slot_count() == 3u);
    CHECK(set.value().info().name_hash == 0x78A3u);
    CHECK(set.value().compute_checksum() == 0x6256u);
    CHECK(set.value().stored_checksum() == 0x6256u);
    CHECK(set.value().verify_checksum());
    CHECK(exfat::name_hash(info.name, upcase) == 0x78A3u);

    exfat::Result<exfat::DirectoryEntrySet> decoded =
        exfat::DirectoryEntrySet::decode(set.value().bytes().data(),
                                         set.value().bytes().size(), upcase);
    CHECK_OK(decoded);
    CHECK(decoded.value().info().name == info.name);
    CHECK(decoded.value().info().attributes == 0x20u);
    CHECK(decoded.value().verify_checksum());
    CHECK(exfat::names_equal_ci(info.name, ascii_name("README.TXT"), upcase));
    CHECK(exfat::name_hash(ascii_name("README.TXT"), upcase) == 0x78A3u);

    // A stale checksum (as left by an interrupted directory-entry update)
    // must be rejected before any field is trusted.
    std::vector<std::uint8_t> corrupted = set.value().bytes();
    corrupted[32u + 24u] = static_cast<std::uint8_t>(
        corrupted[32u + 24u] ^ 0x01u);
    CHECK(exfat::DirectoryEntrySet::decode(corrupted.data(),
                                           corrupted.size(), upcase)
              .error() == exfat::Error::ChecksumMismatch);

    // Half of a set (File + Stream Extension, no File Name entry) cannot
    // pass the secondary-count/layout check.
    std::vector<std::uint8_t> half(set.value().bytes().begin(),
                                   set.value().bytes().begin() + 64);
    CHECK(exfat::DirectoryEntrySet::decode(half.data(), half.size(), upcase)
              .error() == exfat::Error::EntryLayoutMismatch);

    // Even a self-consistent checksum cannot hide a wrong NameHash.
    std::vector<std::uint8_t> bad_hash = set.value().bytes();
    bad_hash[64u + 2u] = 0x58u; // replace 'r' with 'X'
    exfat::write_le16(bad_hash.data() + 2u,
                      exfat::directory_set_checksum(bad_hash.data(),
                                                   set.value().slot_count()));
    CHECK(exfat::DirectoryEntrySet::decode(bad_hash.data(), bad_hash.size(),
                                           upcase)
              .error() == exfat::Error::NameHashMismatch);

    // ValidDataLength > DataLength is rejected after checksum validation.
    std::vector<std::uint8_t> bad_lengths = set.value().bytes();
    exfat::write_le64(bad_lengths.data() + 32u + 8u, 1u);
    exfat::write_le64(bad_lengths.data() + 32u + 24u, 0u);
    exfat::write_le16(
        bad_lengths.data() + 2u,
        exfat::directory_set_checksum(bad_lengths.data(),
                                      set.value().slot_count()));
    CHECK(exfat::DirectoryEntrySet::decode(bad_lengths.data(),
                                           bad_lengths.size(), upcase)
              .error() == exfat::Error::ValidDataLengthExceedsDataLength);

    exfat::DirectoryEntrySet deleted = set.value();
    deleted.mark_deleted();
    CHECK(deleted.is_deleted());
    CHECK((deleted.bytes()[0] & 0x80u) == 0u);
    CHECK(exfat::DirectoryEntrySet::decode(deleted.bytes().data(),
                                           deleted.bytes().size(), upcase)
              .error() == exfat::Error::EntryDeleted);

    exfat::FileEntryInfo allocated;
    allocated.name = ascii_name("payload.bin");
    allocated.data_length = 1234u;
    allocated.valid_data_length = 1000u;
    allocated.first_cluster = 9u;
    allocated.no_fat_chain = false;
    exfat::Result<exfat::DirectoryEntrySet> allocated_set =
        exfat::DirectoryEntrySet::create(allocated, upcase);
    REQUIRE_OK(allocated_set);
    CHECK(allocated_set.value().info().no_fat_chain == false);
    CHECK(exfat::DirectoryEntrySet::decode(
              allocated_set.value().bytes().data(),
              allocated_set.value().bytes().size(), upcase)
              .value()
              .info()
              .first_cluster == 9u);

    std::u16string long_name(255u, u'a');
    exfat::FileEntryInfo long_info;
    long_info.name = long_name;
    exfat::Result<exfat::DirectoryEntrySet> long_set =
        exfat::DirectoryEntrySet::create(long_info, upcase);
    CHECK_OK(long_set);
    CHECK(long_set.value().slot_count() == 19u);
    std::u16string too_long(256u, u'a');
    exfat::FileEntryInfo too_long_info;
    too_long_info.name = too_long;
    CHECK(exfat::DirectoryEntrySet::create(too_long_info, upcase).error() ==
          exfat::Error::NameTooLong);
    exfat::FileEntryInfo invalid_info;
    invalid_info.name = u"a/b";
    CHECK(exfat::DirectoryEntrySet::create(invalid_info, upcase).error() ==
          exfat::Error::InvalidName);
}

void test_upcase_table_roundtrip() {
    exfat::UpCaseTable table = exfat::UpCaseTable::standard();
    const std::vector<std::uint8_t> bytes = table.to_table_bytes();
    exfat::Result<exfat::UpCaseTable> loaded =
        exfat::UpCaseTable::from_table_bytes(bytes);
    CHECK_OK(loaded);
    CHECK(loaded.value().to_upper(static_cast<std::uint16_t>(u'a')) ==
          static_cast<std::uint16_t>(u'A'));
    CHECK(loaded.value().to_upper(0x00E9u) == 0x00C9u);
    CHECK(loaded.value().to_upper(0x03C2u) == 0x03A3u);
    CHECK(loaded.value().to_upper(0x0430u) == 0x0410u);
    CHECK(loaded.value().to_upper(0xFF41u) == 0xFF21u);
    CHECK(loaded.value().to_upper(0x4E2Du) == 0x4E2Du);

    std::vector<std::uint8_t> broken = bytes;
    broken[0] = static_cast<std::uint8_t>(broken[0] ^ 0x01u);
    CHECK(exfat::UpCaseTable::from_table_bytes(broken).error() ==
          exfat::Error::ChecksumMismatch);

    // Spec example shape: an identity run, three explicit mappings, then
    // an identity run through U+FFFF.
    const std::vector<std::uint16_t> compressed{
        0xFFFFu, 97u, 0x0041u, 0x0042u, 0x0043u, 0xFFFFu, 65436u};
    std::vector<std::uint8_t> compressed_bytes(4u + compressed.size() * 2u,
                                               0u);
    for (std::size_t i = 0u; i < compressed.size(); ++i) {
        exfat::write_le16(compressed_bytes.data() + 4u + (i * 2u),
                          compressed[i]);
    }
    exfat::write_le32(
        compressed_bytes.data(),
        exfat::checksum32_bytes(compressed_bytes.data() + 4u,
                                compressed_bytes.size() - 4u));
    exfat::Result<exfat::UpCaseTable> compressed_table =
        exfat::UpCaseTable::from_table_bytes(compressed_bytes);
    CHECK_OK(compressed_table);
    CHECK(compressed_table.value().to_upper(0x0061u) == 0x0041u);
    CHECK(compressed_table.value().to_upper(0x0062u) == 0x0042u);
    CHECK(compressed_table.value().to_upper(0x0063u) == 0x0043u);
    CHECK(compressed_table.value().to_upper(0x0060u) == 0x0060u);
    CHECK(compressed_table.value().to_upper(0x0041u) == 0x0041u);
}

void test_valid_data_length_zero_read() {
    auto device = std::make_shared<exfat::MemoryClusterDevice>(64u, 64u);
    exfat::ExFatVolume volume(device);
    const std::u16string name = ascii_name("sparse.bin");

    CHECK(volume.create(name, 192u, 0u) == exfat::Error::None);
    exfat::Result<exfat::ExFatVolume::FileInfo> created = volume.info(name);
    REQUIRE_OK(created);
    CHECK(created.value().data_length == 192u);
    CHECK(created.value().valid_data_length == 0u);
    CHECK(created.value().cluster_count == 3u);

    // Poison every allocated cluster. A read of the invalid region must not
    // touch the device at all.
    device->fill_cluster(2u, 0xAAu);
    device->fill_cluster(3u, 0xAAu);
    device->fill_cluster(4u, 0xAAu);
    device->reset_io_counters();
    std::vector<std::uint8_t> output(192u, 0xEEu);
    std::size_t actual = 0u;
    CHECK(volume.read(name, 0u, output.data(), output.size(), &actual) ==
          exfat::Error::None);
    CHECK(actual == 192u);
    for (std::size_t i = 0u; i < output.size(); ++i) {
        CHECK(output[i] == 0u);
    }
    CHECK(device->cluster_reads() == 0u);

    // Initialize only the first 70 bytes, poison the rest, and confirm the
    // boundary between ValidDataLength and DataLength is synthesized.
    const std::u16string partial = ascii_name("partial.bin");
    CHECK(volume.create(partial, 192u, 0u) == exfat::Error::None);
    std::vector<std::uint8_t> pattern(70u);
    for (std::size_t i = 0u; i < pattern.size(); ++i) {
        pattern[i] = static_cast<std::uint8_t>(i & 0xFFu);
    }
    CHECK(volume.write(partial, 0u, pattern.data(), pattern.size()) ==
          exfat::Error::None);
    exfat::Result<exfat::ExFatVolume::FileInfo> partial_info =
        volume.info(partial);
    REQUIRE_OK(partial_info);
    CHECK(partial_info.value().data_length == 192u);
    CHECK(partial_info.value().valid_data_length == 70u);
    REQUIRE_OK(volume.chain(partial));
    const std::vector<std::uint32_t> partial_chain =
        volume.chain(partial).value();
    CHECK(partial_chain.size() == 3u);
    // The tail of the second cluster is still inside [0, ValidDataLength).
    // Poison only the uninitialized remainder of it, plus the whole third
    // cluster.
    std::vector<std::uint8_t> second =
        device->snapshot_cluster(partial_chain[1]);
    for (std::size_t i = 70u; i < second.size(); ++i) {
        second[i] = 0xAAu;
    }
    CHECK(device->write_cluster(partial_chain[1], second.data()) ==
          exfat::Error::None);
    device->fill_cluster(partial_chain[2], 0xAAu);

    device->reset_io_counters();
    std::vector<std::uint8_t> full(192u, 0xEEu);
    CHECK(volume.read(partial, 0u, full.data(), full.size(), &actual) ==
          exfat::Error::None);
    CHECK(actual == 192u);
    for (std::size_t i = 0u; i < pattern.size(); ++i) {
        CHECK(full[i] == pattern[i]);
    }
    for (std::size_t i = pattern.size(); i < full.size(); ++i) {
        CHECK(full[i] == 0u);
    }
    CHECK(device->cluster_reads() == 2u); // two clusters hold valid bytes

    device->reset_io_counters();
    std::vector<std::uint8_t> tail(122u, 0xEEu);
    CHECK(volume.read(partial, 70u, tail.data(), tail.size(), &actual) ==
          exfat::Error::None);
    CHECK(actual == 122u);
    for (std::size_t i = 0u; i < tail.size(); ++i) {
        CHECK(tail[i] == 0u);
    }
    CHECK(device->cluster_reads() == 0u);

    // A write beyond EOF with a hole makes the hole explicitly zero and
    // advances both lengths.
    const std::u16string hole = ascii_name("hole.bin");
    CHECK(volume.create(hole) == exfat::Error::None);
    std::vector<std::uint8_t> tail_pattern(10u, 0x5Au);
    CHECK(volume.write(hole, 100u, tail_pattern.data(),
                       tail_pattern.size()) == exfat::Error::None);
    exfat::Result<exfat::ExFatVolume::FileInfo> hole_info = volume.info(hole);
    REQUIRE_OK(hole_info);
    CHECK(hole_info.value().data_length == 110u);
    CHECK(hole_info.value().valid_data_length == 110u);
    std::vector<std::uint8_t> hole_data(110u, 0xEEu);
    CHECK(volume.read(hole, 0u, hole_data.data(), hole_data.size(), &actual) ==
          exfat::Error::None);
    CHECK(actual == 110u);
    for (std::size_t i = 0u; i < 100u; ++i) {
        CHECK(hole_data[i] == 0u);
    }
    for (std::size_t i = 100u; i < 110u; ++i) {
        CHECK(hole_data[i] == 0x5Au);
    }
}

void test_volume_fragmentation_and_zero_leak_delete() {
    auto device = std::make_shared<exfat::MemoryClusterDevice>(32u, 32u);
    exfat::ExFatVolume volume(device);
    const std::u16string name_a = ascii_name("a.bin");
    const std::u16string name_b = ascii_name("b.bin");

    CHECK(volume.create(name_a, 64u, 0u) == exfat::Error::None);
    exfat::Result<exfat::ExFatVolume::FileInfo> info_a = volume.info(name_a);
    REQUIRE_OK(info_a);
    CHECK(info_a.value().first_cluster == 2u);
    CHECK(info_a.value().cluster_count == 2u);
    CHECK(info_a.value().no_fat_chain);
    CHECK(volume.fat().get(2u) == exfat::kFatFree);
    CHECK(volume.fat().get(3u) == exfat::kFatFree);

    // b.bin gets cluster 4, immediately after a.bin's contiguous range.
    CHECK(volume.create(name_b, 32u, 0u) == exfat::Error::None);
    exfat::Result<exfat::ExFatVolume::FileInfo> info_b = volume.info(name_b);
    REQUIRE_OK(info_b);
    CHECK(info_b.value().first_cluster == 4u);

    std::vector<std::uint8_t> extra(32u, 0x5Au);
    CHECK(volume.append(name_a, extra.data(), extra.size()) ==
          exfat::Error::None);
    info_a = volume.info(name_a);
    REQUIRE_OK(info_a);
    CHECK(info_a.value().data_length == 96u);
    CHECK(info_a.value().valid_data_length == 96u);
    CHECK(info_a.value().cluster_count == 3u);
    CHECK(!info_a.value().no_fat_chain);

    // The historical contiguous range 2..3 was backfilled and linked to the
    // fragment at 5. The intervening blocker at 4 is untouched.
    CHECK(volume.fat().get(2u) == 3u);
    CHECK(volume.fat().get(3u) == 5u);
    CHECK(volume.fat().get(4u) == exfat::kFatFree);
    CHECK(volume.fat().get(5u) == exfat::kFatEof);
    REQUIRE_OK(volume.chain(name_a));
    CHECK(volume.chain(name_a).value() ==
          (std::vector<std::uint32_t>{2u, 3u, 5u}));

    // The updated directory entry set must retain a valid checksum.
    const std::vector<std::uint8_t>& slot = volume.directory_slots()[0];
    exfat::Result<exfat::DirectoryEntrySet> decoded =
        exfat::DirectoryEntrySet::decode(slot.data(), slot.size(),
                                         volume.upcase());
    CHECK_OK(decoded);
    CHECK(decoded.value().info().data_length == 96u);
    CHECK(decoded.value().info().valid_data_length == 96u);
    CHECK(decoded.value().info().first_cluster == 2u);
    CHECK(!decoded.value().info().no_fat_chain);
    CHECK(decoded.value().verify_checksum());

    exfat::ExFatVolume::DeleteInfo deleted_a;
    CHECK(volume.remove(name_a, &deleted_a) == exfat::Error::None);
    CHECK(deleted_a.released_clusters == 3u);
    CHECK(volume.allocated_clusters() == 1u);
    CHECK(volume.free_clusters() == 31u);
    CHECK(volume.fat().get(2u) == exfat::kFatFree);
    CHECK(volume.fat().get(3u) == exfat::kFatFree);
    CHECK(volume.fat().get(5u) == exfat::kFatFree);
    CHECK(volume.fat().get(4u) == exfat::kFatFree); // b.bin is NoFatChain
    CHECK((volume.directory_slots()[0][0] & 0x80u) == 0u);
    CHECK(exfat::DirectoryEntrySet::decode(
              volume.directory_slots()[0].data(),
              volume.directory_slots()[0].size(), volume.upcase())
              .error() == exfat::Error::EntryDeleted);

    exfat::ExFatVolume::DeleteInfo deleted_b;
    CHECK(volume.remove(name_b, &deleted_b) == exfat::Error::None);
    CHECK(deleted_b.released_clusters == 1u);
    CHECK(volume.allocated_clusters() == 0u);
    CHECK(volume.free_clusters() == 32u);
    CHECK(volume.fat().get(4u) == exfat::kFatFree);
    CHECK((volume.directory_slots()[1][0] & 0x80u) == 0u);

    // A multi-cluster NoFatChain=1 file is reclaimed purely from the Bitmap;
    // its FAT entries must never have been touched.
    const std::u16string name_c = ascii_name("c.bin");
    CHECK(volume.create(name_c, 192u, 0u) == exfat::Error::None);
    exfat::Result<exfat::ExFatVolume::FileInfo> info_c = volume.info(name_c);
    REQUIRE_OK(info_c);
    CHECK(info_c.value().cluster_count == 6u);
    CHECK(info_c.value().no_fat_chain);
    for (std::uint32_t cluster = 2u; cluster <= 7u; ++cluster) {
        CHECK(volume.fat().get(cluster) == exfat::kFatFree);
    }
    exfat::ExFatVolume::DeleteInfo deleted_c;
    CHECK(volume.remove(name_c, &deleted_c) == exfat::Error::None);
    CHECK(deleted_c.released_clusters == 6u);
    CHECK(volume.allocated_clusters() == 0u);
    CHECK(volume.free_clusters() == 32u);
    for (std::uint32_t cluster = 2u; cluster <= 33u; ++cluster) {
        CHECK(volume.fat().get(cluster) == exfat::kFatFree);
    }
    CHECK((volume.directory_slots()[2][0] & 0x80u) == 0u);
}

void test_delete_cycle_detection() {
    exfat::AllocationBitmap bitmap(8u);
    exfat::FatTable fat(8u);
    exfat::ClusterAllocator allocator(bitmap, fat);
    CHECK(bitmap.allocate_at(2u, 2u) == exfat::Error::None);
    CHECK(fat.set_entry(2u, 3u) == exfat::Error::None);
    CHECK(fat.set_entry(3u, 2u) == exfat::Error::None);

    exfat::ClusterAllocator::Allocation allocation;
    allocation.first_cluster = 2u;
    allocation.cluster_count = 2u;
    allocation.no_fat_chain = false;
    CHECK(fat.walk(2u, 2u).error() == exfat::Error::ChainCycle);
    CHECK(allocator.release(allocation) == exfat::Error::ChainCycle);
    CHECK(bitmap.allocated_count() == 2u); // no partial free

    CHECK(fat.set_entry(3u, exfat::kFatEof) == exfat::Error::None);
    CHECK(allocator.release(allocation) == exfat::Error::None);
    CHECK(bitmap.allocated_count() == 0u);
    CHECK(fat.get(2u) == exfat::kFatFree);
    CHECK(fat.get(3u) == exfat::kFatFree);
}

struct TestCase {
    const char* name;
    void (*function)();
};

} // namespace

int main() {
    const std::vector<TestCase> tests{
        {"bitmap and FAT basics", test_bitmap_and_fat_basics},
        {"contiguous-to-fragmented FAT backfill",
         test_contiguous_to_fragmented_backfill},
        {"failed backfill is not published",
         test_failed_backfill_is_not_published},
        {"directory checksum and NameHash",
         test_directory_checksum_and_name_hash},
        {"up-case table roundtrip", test_upcase_table_roundtrip},
        {"ValidDataLength read-zero protection",
         test_valid_data_length_zero_read},
        {"fragmented delete has zero leak",
         test_volume_fragmentation_and_zero_leak_delete},
        {"delete cycle detection", test_delete_cycle_detection},
    };

    for (const TestCase& test : tests) {
        const int before = g_failures;
        test.function();
        if (g_failures == before) {
            std::cout << "PASS " << test.name << '\n';
        } else {
            std::cout << "FAIL " << test.name << '\n';
        }
    }
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
