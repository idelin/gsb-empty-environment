// Self-contained unit tests for exfat_guard. No external test framework:
// the file builds into a single executable and returns non-zero on failure.

#include "exfat_guard/exfat_guard.hpp"
#include "exfat_micro_image.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

struct TestCase {
    const char* name;
    void (*function)();
};

std::vector<TestCase>& test_registry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*function)()) {
        test_registry().push_back({name, function});
    }
};

#define EXFAT_TEST_CASE(unique_name)                                                          \
    static void unique_name();                                                                \
    static TestRegistrar registrar_##unique_name(#unique_name, unique_name);                  \
    static void unique_name()

#define CHECK_TRUE(condition)                                                                  \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            ++g_failures;                                                                      \
            std::printf("    CHECK_TRUE failed: %s (%s:%d)\n", #condition, __FILE__,           \
                        __LINE__);                                                             \
        }                                                                                      \
    } while (0)

exfat_guard::ScanReport scan_bytes(const std::vector<std::uint8_t>& image,
                                   const exfat_guard::ScanOptions& options = {}) {
    return exfat_guard::scan_image(exfat_guard::ByteView(image.data(), image.size()), options);
}

void print_alerts(const exfat_guard::ScanReport& report) {
    for (const exfat_guard::Alert& alert : report.alerts) {
        std::printf("      [%s/%s] offset=0x%llx cluster=%u path='%s' :: %s\n",
                    exfat_guard::severity_name(alert.severity), alert.code_name.c_str(),
                    static_cast<unsigned long long>(alert.offset), alert.cluster,
                    alert.path.c_str(), alert.message.c_str());
    }
}

void expect_code(const exfat_guard::ScanReport& report, exfat_guard::AlertCode code,
                 const char* context) {
    if (!report.has(code)) {
        ++g_failures;
        std::printf("    expected alert %s for %s; report has %zu alert(s):\n",
                    exfat_guard::alert_code_name(code), context, report.alerts.size());
        print_alerts(report);
    }
}

// IBlockReader backed by an in-memory vector.
class MemoryBlockReader : public exfat_guard::IBlockReader {
public:
    explicit MemoryBlockReader(const std::vector<std::uint8_t>& data) : data_(data) {}

    std::uint64_t size() const override { return static_cast<std::uint64_t>(data_.size()); }

    bool read_at(std::uint64_t offset, void* buffer, std::size_t size) override {
        if (size == 0) {
            return true;
        }
        if (offset >= data_.size() || size > data_.size() - offset) {
            return false;
        }
        std::memcpy(buffer, data_.data() + static_cast<std::size_t>(offset), size);
        return true;
    }

private:
    const std::vector<std::uint8_t>& data_;
};

void write_temp_file(const std::vector<std::uint8_t>& image, std::string& path) {
    const char* temp_directory = std::getenv("TMPDIR");
    path = (temp_directory != nullptr && *temp_directory != '\0') ? temp_directory : ".";
    if (!path.empty() && path.back() != '/') {
        path.push_back('/');
    }
    path += "exfat_guard_unit_valid.img";
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(image.data()),
               static_cast<std::streamsize>(image.size()));
}

} // namespace

// ---------------------------------------------------------------------------
// Baseline: the canonical legal micro image must produce zero alerts through
// both the byte-view and block-reader entry points (and scan_file).
// ---------------------------------------------------------------------------
EXFAT_TEST_CASE(valid_micro_image_zero_false_positives) {
    exfat_test::MicroImage image_builder;
    const exfat_guard::ScanReport report = scan_bytes(image_builder.image);

    CHECK_TRUE(report.completed);
    if (!report.clean()) {
        std::printf("    valid image produced unexpected alerts:\n");
        print_alerts(report);
    }
    CHECK_TRUE(report.clean());
    CHECK_TRUE(report.alerts.empty());
    CHECK_TRUE(report.geometry.geometry_usable);
    CHECK_TRUE(report.geometry.bytes_per_sector == 512);
    CHECK_TRUE(report.geometry.cluster_size == 512);
    CHECK_TRUE(report.geometry.cluster_count == 16);
    CHECK_TRUE(report.geometry.root_cluster == 4);
    CHECK_TRUE(report.geometry.fat_start == 12288);
    CHECK_TRUE(report.geometry.cluster_heap_start == 12800);

    MemoryBlockReader reader(image_builder.image);
    const exfat_guard::ScanReport reader_report = exfat_guard::scan_reader(reader);
    CHECK_TRUE(reader_report.clean());

    std::string path;
    write_temp_file(image_builder.image, path);
    const exfat_guard::ScanReport file_report = exfat_guard::scan_file(path);
    CHECK_TRUE(file_report.clean());
}

EXFAT_TEST_CASE(reader_interface_detects_overlap) {
    exfat_test::MicroImage builder;
    builder.mutate_fat_heap_overlap();
    MemoryBlockReader reader(builder.image);
    const exfat_guard::ScanReport report = exfat_guard::scan_reader(reader);
    expect_code(report, exfat_guard::AlertCode::FatHeapOverlap, "block reader path");
}

EXFAT_TEST_CASE(image_too_small_reported) {
    const std::vector<std::uint8_t> tiny(128, 0);
    const exfat_guard::ScanReport report = scan_bytes(tiny);
    expect_code(report, exfat_guard::AlertCode::ImageTooSmall, "128-byte image");

    const std::vector<std::uint8_t> empty;
    const exfat_guard::ScanReport empty_report = scan_bytes(empty);
    expect_code(empty_report, exfat_guard::AlertCode::ImageTooSmall, "empty image");
}

// ---------------------------------------------------------------------------
// Boot sector / checksum family
// ---------------------------------------------------------------------------
EXFAT_TEST_CASE(boot_signature_and_magic_detected) {
    {
        exfat_test::MicroImage builder;
        builder.mutate_boot_signature_bad();
        const auto report = scan_bytes(builder.image);
        expect_code(report, exfat_guard::AlertCode::BootSignatureInvalid, "bad EXFAT signature");
    }
    {
        exfat_test::MicroImage builder;
        builder.mutate_boot_magic_bad();
        const auto report = scan_bytes(builder.image);
        expect_code(report, exfat_guard::AlertCode::BootMagicInvalid, "bad 0x55AA magic");
    }
}

EXFAT_TEST_CASE(main_boot_checksum_mismatch_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_main_boot_region_byte();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::BootChecksumMismatch, "corrupt boot region byte");
    CHECK_TRUE(report.count(exfat_guard::AlertCode::BackupBootMismatch) == 0);
}

EXFAT_TEST_CASE(checksum_sector_corruption_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_checksum_sector_byte();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::BootChecksumMismatch, "corrupt checksum sector");
}

EXFAT_TEST_CASE(backup_boot_inconsistency_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_backup_boot_byte();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::BackupBootMismatch, "main/backup boot differ");
    expect_code(report, exfat_guard::AlertCode::BackupBootChecksumMismatch,
                "backup checksum stale");
}

// ---------------------------------------------------------------------------
// Geometry / shift / overlap family
// ---------------------------------------------------------------------------
EXFAT_TEST_CASE(fat_cluster_heap_overlap_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_fat_heap_overlap();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::FatHeapOverlap, "FatLength crosses heap offset");
    const auto hits = report.by_code(exfat_guard::AlertCode::FatHeapOverlap);
    CHECK_TRUE(hits.size() == 1);
    if (!hits.empty()) {
        CHECK_TRUE(hits[0]->severity == exfat_guard::Severity::Critical);
        CHECK_TRUE(hits[0]->message.find("overlaps") != std::string::npos);
    }
}

EXFAT_TEST_CASE(bytes_per_sector_shift_out_of_range) {
    exfat_test::MicroImage builder;
    builder.mutate_bytes_per_sector_shift(8); // below 9
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::BytesPerSectorShiftInvalid, "shift=8");
}

EXFAT_TEST_CASE(cluster_size_over_32mb_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_sectors_per_cluster_shift(20); // 9 + 20 = 29 > 25
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::ClusterSizeTooLarge, "shift sum 29");
}

EXFAT_TEST_CASE(root_cluster_out_of_range_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_root_cluster_invalid();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::RootClusterInvalid, "root cluster 99");
}

// ---------------------------------------------------------------------------
// FAT chain family
// ---------------------------------------------------------------------------
EXFAT_TEST_CASE(fat_chain_loop_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_fat_chain_loop();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::FatChainLoop, "8<->9 cycle");
    const auto loops = report.by_code(exfat_guard::AlertCode::FatChainLoop);
    CHECK_TRUE(!loops.empty());
    if (!loops.empty()) {
        CHECK_TRUE(loops[0]->cluster == 8);
        CHECK_TRUE(loops[0]->path == "/hello.txt");
    }
}

EXFAT_TEST_CASE(cross_linked_clusters_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_cross_link();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::CrossLinkedCluster, "inside.bin shares cluster 5");
    const auto hits = report.by_code(exfat_guard::AlertCode::CrossLinkedCluster);
    CHECK_TRUE(!hits.empty());
    if (!hits.empty()) {
        CHECK_TRUE(hits[0]->cluster == 5);
        CHECK_TRUE(hits[0]->path == "/subdir/inside.bin");
        CHECK_TRUE(hits[0]->message.find("/hello.txt") != std::string::npos);
        CHECK_TRUE(hits[0]->severity == exfat_guard::Severity::Critical);
    }
}

EXFAT_TEST_CASE(fat_cluster_out_of_range_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_fat_cluster_out_of_range();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::FatClusterOutOfRange, "cluster 200");
    const auto hits = report.by_code(exfat_guard::AlertCode::FatClusterOutOfRange);
    if (!hits.empty()) {
        CHECK_TRUE(hits[0]->cluster == 200);
    }
}

EXFAT_TEST_CASE(nofat_chain_length_overflow_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_no_fat_chain_overflow();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::NoFatChainLengthOverflow,
                "NoFatChain DataLength past heap");
}

EXFAT_TEST_CASE(fat_cluster_below_minimum_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_fat_cluster_below_minimum();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::FatClusterOutOfRange, "cluster 1");
    const auto hits = report.by_code(exfat_guard::AlertCode::FatClusterOutOfRange);
    CHECK_TRUE(!hits.empty());
    if (!hits.empty()) {
        CHECK_TRUE(hits[0]->cluster == 1);
    }
}

// ---------------------------------------------------------------------------
// Directory entry set family
// ---------------------------------------------------------------------------
EXFAT_TEST_CASE(directory_entry_set_truncated_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_entry_set_truncated();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::DirectoryEntrySetTruncated,
                "SecondaryCount=255 past directory chain");
}

EXFAT_TEST_CASE(secondary_count_mismatch_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_secondary_count_mismatch();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::SecondaryCountMismatch,
                "declared 4 secondaries but types diverge");
    CHECK_TRUE(report.count(exfat_guard::AlertCode::SecondaryCountMismatch) >= 1);
}

EXFAT_TEST_CASE(secondary_count_zero_is_safe_and_reported) {
    exfat_test::MicroImage builder;
    builder.mutate_secondary_count_zero();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::SecondaryCountMismatch,
                "SecondaryCount=0");
    // The detector must complete and return a structured report.
    CHECK_TRUE(report.completed);
    CHECK_TRUE(!report.alerts.empty());
}

EXFAT_TEST_CASE(file_name_capacity_overflow_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_name_length_overflow();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::FileNameCapacityConflict,
                "NameLength=255 with one name entry");
    // The set checksum was re-sealed, so no checksum alert should mask it.
    CHECK_TRUE(!report.has(exfat_guard::AlertCode::EntrySetChecksumMismatch));
}

EXFAT_TEST_CASE(entry_set_checksum_mismatch_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_entry_set_bad_checksum();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::EntrySetChecksumMismatch,
                "flipped name byte without re-sealing");
}

EXFAT_TEST_CASE(directory_tree_cycle_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_directory_tree_cycle();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::DirectoryTreeCycle,
                "/subdir points at root cluster 4");
    const auto cycles = report.by_code(exfat_guard::AlertCode::DirectoryTreeCycle);
    CHECK_TRUE(!cycles.empty());
    if (!cycles.empty()) {
        CHECK_TRUE(cycles[0]->cluster == exfat_test::kRootCluster);
        CHECK_TRUE(cycles[0]->path == "/subdir");
    }
}

// ---------------------------------------------------------------------------
// Allocation bitmap family
// ---------------------------------------------------------------------------
EXFAT_TEST_CASE(allocation_bitmap_too_small_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_bitmap_too_small();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::AllocationBitmapTooSmall,
                "DataLength=1 for 16 clusters");
}

EXFAT_TEST_CASE(allocation_bitmap_overflow_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_bitmap_overflow();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::AllocationBitmapOverflow,
                "bitmap DataLength huge");
}

EXFAT_TEST_CASE(allocation_bitmap_conflict_detected) {
    exfat_test::MicroImage builder;
    builder.mutate_bitmap_conflict();
    const auto report = scan_bytes(builder.image);
    expect_code(report, exfat_guard::AlertCode::AllocationBitmapConflict,
                "cluster 5 used but bitmap bit clear");
    const auto hits = report.by_code(exfat_guard::AlertCode::AllocationBitmapConflict);
    CHECK_TRUE(!hits.empty());
    if (!hits.empty()) {
        CHECK_TRUE(hits[0]->cluster == exfat_test::kHelloCluster);
        CHECK_TRUE(hits[0]->path == "/hello.txt");
    }
}

// ---------------------------------------------------------------------------
// Report shape / option behavior
// ---------------------------------------------------------------------------
EXFAT_TEST_CASE(alert_structured_fields_and_codes) {
    exfat_test::MicroImage builder;
    builder.mutate_cross_link();
    const auto report = scan_bytes(builder.image);
    CHECK_TRUE(!report.alerts.empty());
    for (const exfat_guard::Alert& alert : report.alerts) {
        CHECK_TRUE(!alert.code_name.empty());
        CHECK_TRUE(alert.code_name == exfat_guard::alert_code_name(alert.code));
        CHECK_TRUE(alert.severity == exfat_guard::default_severity(alert.code));
        CHECK_TRUE(!alert.message.empty());
    }
    CHECK_TRUE(report.count(exfat_guard::AlertCode::CrossLinkedCluster) >= 1);
    CHECK_TRUE(report.by_severity(exfat_guard::Severity::Critical).size() >= 1);
}

EXFAT_TEST_CASE(disabled_checks_are_skipped) {
    exfat_test::MicroImage builder;
    builder.mutate_main_boot_region_byte();
    exfat_guard::ScanOptions options;
    options.verify_boot_checksum = false;
    options.verify_backup_boot = false;
    const auto report = scan_bytes(builder.image, options);
    CHECK_TRUE(!report.has(exfat_guard::AlertCode::BootChecksumMismatch));
    CHECK_TRUE(!report.has(exfat_guard::AlertCode::BackupBootChecksumMismatch));
    // Directory/FAT analysis still runs and the image is otherwise clean.
    CHECK_TRUE(report.clean());
}

int main() {
    int failed_cases = 0;
    const auto& registry = test_registry();
    std::printf("exfat_guard unit tests: %zu case(s)\n", registry.size());
    for (const TestCase& test_case : registry) {
        g_failures = 0;
        std::printf("[ RUN  ] %s\n", test_case.name);
        test_case.function();
        if (g_failures != 0) {
            ++failed_cases;
            std::printf("[ FAIL ] %s (%d assertion failure(s))\n", test_case.name, g_failures);
        } else {
            std::printf("[  OK  ] %s\n", test_case.name);
        }
    }
    if (failed_cases != 0) {
        std::printf("exfat_guard: %d test case(s) FAILED\n", failed_cases);
        return 1;
    }
    std::printf("exfat_guard: all tests passed\n");
    return 0;
}
