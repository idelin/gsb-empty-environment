#include <atomic>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "mergetree/table.hh"

using namespace mergetree;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void check_eq(int64_t actual, int64_t expected, const std::string& message) {
    check(actual == expected,
          message + " (expected " + std::to_string(expected) + ", got " +
              std::to_string(actual) + ")");
}

void check_eq(size_t actual, size_t expected, const std::string& message) {
    check(actual == expected,
          message + " (expected " + std::to_string(expected) + ", got " +
              std::to_string(actual) + ")");
}

void check_eq(const std::string& actual, const std::string& expected,
              const std::string& message) {
    check(actual == expected,
          message + " (expected " + expected + ", got " + actual + ")");
}

// Collapsing 表：id, version, sign, payload，排序键 (id, version)。
Table make_collapsing_table(size_t granularity = 4) {
    Schema schema(
        {
            {"id", ColumnType::Int64},
            {"version", ColumnType::Int64},
            {"sign", ColumnType::Int64},
            {"payload", ColumnType::String},
        },
        {0, 1});
    return Table(std::move(schema), EngineConfig::collapsing(2, 1),
                 granularity);
}

Row crow(int64_t id, int64_t version, int64_t sign,
         const std::string& payload) {
    return Row(std::vector<Value>{id, version, sign, payload});
}

void test_collapsing_out_of_order() {
    Table table = make_collapsing_table();

    // 部件 A：-1 先于 +1 到达（乱序），同一 (id, version) 仍须抵消。
    table.insert({
        crow(1, 10, -1, "cancel"),
        crow(1, 10, 1, "state"),
    });
    // 跨部件的 +1/-1 对（+1 在部件 B，-1 在部件 C）。
    table.insert({crow(2, 7, 1, "alive")});
    table.insert({crow(2, 7, -1, "cancel")});

    SelectOptions plain;
    check_eq(table.select(plain).rows.size(), static_cast<size_t>(4),
             "plain read must not collapse");

    SelectOptions final_read;
    final_read.final = true;
    check_eq(table.select(final_read).rows.size(), static_cast<size_t>(0),
             "out-of-order and cross-part pairs must collapse");

    // 保留一条未配对行，避免整部件折叠为空。
    table.insert({crow(3, 1, 1, "solo")});
    const PartPtr merged = table.merge_parts();
    check_eq(static_cast<int64_t>(merged->level()), 1,
             "merged part level is 1");
    check_eq(merged->min_block(), 1, "merged min block is 1");
    check_eq(merged->max_block(), 4, "merged max block is 4");
    check_eq(merged->row_count(), static_cast<size_t>(1),
             "only the unpaired row survives merge");
    check_eq(merged->rows()[0][0].as_int64(), 3, "survivor is id=3");
    check_eq(merged->rows()[0][2].as_int64(), 1, "survivor sign is +1");
    check_eq(merged->name(), std::string("1_4_1"),
             "merged part name encodes min_max_level");
}

void test_collapsing_cross_version_and_surplus() {
    Table table = make_collapsing_table();

    // 同 key 不同 version：v10 的 -1 绝不能与 v11 的 +1 误抵消。
    table.insert({
        crow(1, 10, -1, "old-cancel"),
        crow(1, 11, 1, "new-state"),
    });
    // 同 (id,version) 出现三个 +1 与一个 -1：恰好抵消一对，保留两个 +1。
    table.insert({
        crow(2, 5, 1, "a"),
        crow(2, 5, 1, "b"),
        crow(2, 5, 1, "c"),
        crow(2, 5, -1, "d"),
    });

    SelectOptions final_read;
    final_read.final = true;
    const SelectResult result = table.select(final_read);
    check_eq(result.rows.size(), static_cast<size_t>(4),
             "cross-version rows and surplus plus rows are kept");

    int64_t id1_rows = 0;
    int64_t id2_plus = 0;
    for (const Row& row : result.rows) {
        if (row[0].as_int64() == 1) {
            ++id1_rows;
        }
        if (row[0].as_int64() == 2 && row[2].as_int64() == 1) {
            ++id2_plus;
        }
    }
    check_eq(id1_rows, 2, "different versions never cancel each other");
    check_eq(id2_plus, 2, "only one +1/-1 pair is consumed");
}

// Replacing 表：id, ver, is_deleted, val，排序键为 id。
Table make_replacing_table(size_t granularity = 4) {
    Schema schema(
        {
            {"id", ColumnType::Int64},
            {"ver", ColumnType::Int64},
            {"is_deleted", ColumnType::Int64},
            {"val", ColumnType::String},
        },
        {0});
    return Table(std::move(schema), EngineConfig::replacing(1, 2),
                 granularity);
}

Row rrow(int64_t id, int64_t ver, int64_t is_deleted,
         const std::string& val) {
    return Row(std::vector<Value>{id, ver, is_deleted, val});
}

void test_replacing_version_and_tombstone() {
    Table table = make_replacing_table();

    table.insert({rrow(1, 1, 0, "v1")});
    table.insert({rrow(1, 2, 0, "v2")});
    table.insert({rrow(2, 1, 0, "keep")});

    SelectOptions plain;
    check_eq(table.select(plain).rows.size(), static_cast<size_t>(3),
             "plain read returns every physical row");

    SelectOptions final_read;
    final_read.final = true;
    SelectResult result = table.select(final_read);
    check_eq(result.rows.size(), static_cast<size_t>(2),
             "FINAL keeps one row per sorting key");
    check_eq(result.rows[0][3].as_string(), std::string("v2"),
             "highest version wins");

    // 删除标记：最高 ver 为墓碑时整键清除。
    table.insert({rrow(1, 3, 1, "dead")});
    result = table.select(final_read);
    check_eq(result.rows.size(), static_cast<size_t>(1),
             "tombstone removes the key under FINAL");
    check_eq(result.rows[0][0].as_int64(), 2, "only id=2 remains");

    const PartPtr merged = table.merge_parts();
    check_eq(merged->row_count(), static_cast<size_t>(1),
             "bottom-level merge materializes tombstone removal");
    check_eq(merged->rows()[0][0].as_int64(), 2,
             "merged part no longer contains deleted key");
}

void test_replacing_same_version_later_writer_wins() {
    Table table = make_replacing_table();

    table.insert({rrow(7, 5, 0, "first")});
    table.insert({rrow(7, 5, 0, "second")});
    table.insert({rrow(7, 5, 0, "third")});

    SelectOptions final_read;
    final_read.final = true;
    const SelectResult result = table.select(final_read);
    check_eq(result.rows.size(), static_cast<size_t>(1),
             "same key/version collapses to one row");
    check_eq(result.rows[0][3].as_string(), std::string("third"),
             "later written part wins on equal version");

    const PartPtr merged = table.merge_parts();
    check_eq(merged->row_count(), static_cast<size_t>(1),
             "merge keeps single winner");
    check_eq(merged->rows()[0][3].as_string(), std::string("third"),
             "merged winner is the later write");
}

void test_mutation_delete_only_old_parts() {
    Table table = make_replacing_table();

    // block 1：历史部件。
    table.insert({rrow(1, 1, 0, "old-1")});
    table.insert({rrow(2, 1, 0, "old-2")});

    // mutation_version=3 的 DELETE WHERE id=1。
    const int64_t delete_version = table.enqueue_delete(
        [](const Row& row) { return row[0].as_int64() == 1; });
    check_eq(delete_version, 3, "delete gets global mutation version 3");

    // block 4：Mutation 入队后的新写入（即使 id=1 也绝不可被误删）。
    table.insert({rrow(1, 2, 0, "new-1")});
    table.insert({rrow(3, 1, 0, "new-3")});

    SelectOptions plain;
    SelectResult projected = table.select(plain);
    check_eq(projected.rows.size(), static_cast<size_t>(3),
             "virtual projection removes only the historical id=1 row");
    int64_t id1_count = 0;
    for (const Row& row : projected.rows) {
        if (row[0].as_int64() == 1) {
            ++id1_count;
            check_eq(row[3].as_string(), std::string("new-1"),
                     "newly written id=1 row is untouched");
        }
    }
    check_eq(id1_count, 1, "exactly the new id=1 row survives");

    // 部件目录尚未变化：四次写入产生的四个部件仍以原始命名存在。
    check_eq(table.part_count(), static_cast<size_t>(4),
            "parts are not rewritten before background merge");
    const Snapshot snapshot = table.take_snapshot();
    check_eq(snapshot.part_names().at(0), std::string("1_1_0"),
             "old part still named 1_1_0");

    // 后台合并物化 Mutation，新部件命名携带 _3。
    const PartPtr merged = table.merge_parts();
    check_eq(merged->mutation_version(), 3,
             "merged part records materialized mutation version");
    check_eq(merged->name(), std::string("1_5_1_3"),
             "merged name is min_max_level_mutVer");
    check_eq(merged->row_count(), static_cast<size_t>(3),
             "materialized rows match virtual projection");

    // 物化后查询结果与即时投影一致。
    const SelectResult materialized = table.select(plain);
    check_eq(materialized.rows.size(), static_cast<size_t>(3),
             "materialized read matches virtual read");
    check_eq(table.part_count(), static_cast<size_t>(1),
             "merge atomically replaces the part directory");
}

void test_mutation_update_ordering_and_materialization() {
    Table table = make_replacing_table();

    table.insert({
        rrow(1, 1, 0, "orig"),
        rrow(2, 1, 0, "keep"),
    });

    // 两条 UPDATE 必须按 mutation_version 升序依次作用。
    table.enqueue_update(
        {Assignment{3, [](const Row&) { return Value("first"); }}},
        [](const Row& row) { return row[0].as_int64() == 1; });
    table.enqueue_update(
        {Assignment{3, [](const Row&) { return Value("second"); }}},
        [](const Row& row) { return row[0].as_int64() == 1; });

    // 独立键的新写入部件，确认不被 Mutation 波及且不被合并折叠。
    table.insert({rrow(9, 1, 0, "fresh")});

    SelectOptions plain;
    const SelectResult result = table.select(plain);
    std::string id1_value;
    for (const Row& row : result.rows) {
        if (row[0].as_int64() == 1) {
            id1_value = row[3].as_string();
        }
    }
    check_eq(id1_value, std::string("second"),
             "updates apply in mutation_version order");

    const PartPtr merged = table.merge_parts();
    bool found_second = false;
    bool found_fresh = false;
    for (const Row& row : merged->rows()) {
        if (row[3].as_string() == "second") {
            found_second = true;
        }
        if (row[3].as_string() == "fresh") {
            found_fresh = true;
        }
    }
    check(found_second, "merge materializes final update result");
    check(found_fresh, "merge preserves row written after mutation");
    bool found_keep = false;
    for (const Row& row : merged->rows()) {
        if (row[0].as_int64() == 2 &&
            row[3].as_string() == "keep") {
            found_keep = true;
        }
    }
    check(found_keep, "unmatched historical row is left unchanged");
    check_eq(merged->mutation_version(), 3,
             "merged part carries latest mutation version 3");
    check_eq(merged->row_count(), static_cast<size_t>(3),
             "materialized part contains all three live rows");
}

void test_sparse_primary_index_pruning() {
    Table table = make_replacing_table(/*granularity=*/4);

    // 16 行、id 递增 => 4 个 Granule，标记采样键为 id=1,5,9,13。
    std::vector<Row> rows;
    for (int64_t id = 1; id <= 16; ++id) {
        rows.push_back(rrow(id, 1, 0, "v" + std::to_string(id)));
    }
    const PartPtr part = table.insert(std::move(rows));
    check_eq(part->granule_count(), static_cast<size_t>(4),
             "part has four granules");
    check_eq(part->index_samples().size(), static_cast<size_t>(4),
             "sparse index samples one key per granule");

    // 点查 id=10：仅落在第三个 Granule（标记 id=9）。
    SelectOptions point;
    point.range = KeyRange::point({Value(10)});
    SelectResult result = table.select(point);
    check_eq(result.rows.size(), static_cast<size_t>(1),
             "point query returns single row");
    check_eq(result.stats.granules_scanned, static_cast<size_t>(1),
             "point query prunes to one granule");
    check_eq(result.stats.rows_returned, static_cast<size_t>(1),
             "point query stats count returned rows");

    // 范围 [7, 12]：标记 5 与 9 的两个 Granule 被扫描。
    SelectOptions ranged;
    ranged.range.lower = KeyBound{{Value(7)}, true, false};
    ranged.range.upper = KeyBound{{Value(12)}, true, false};
    result = table.select(ranged);
    check_eq(result.rows.size(), static_cast<size_t>(6),
             "range query returns six ids");
    check_eq(result.stats.granules_scanned, static_cast<size_t>(2),
             "range query prunes to two granules");

    // 开区间 (8, 13)：同样只扫描两个 Granule，行级过滤排除边界。
    SelectOptions open;
    open.range.lower = KeyBound{{Value(8)}, false, false};
    open.range.upper = KeyBound{{Value(13)}, false, false};
    result = table.select(open);
    check_eq(result.rows.size(), static_cast<size_t>(4),
             "exclusive bounds filter boundary rows");

    // 无命中区间不扫描任何 Granule。
    SelectOptions missing;
    missing.range = KeyRange::point({Value(100)});
    result = table.select(missing);
    check_eq(result.rows.size(), static_cast<size_t>(0),
             "missing key returns no rows");
    check_eq(result.stats.granules_scanned, static_cast<size_t>(0),
             "missing key skips every granule");
}

void test_atomic_snapshot_visibility() {
    Table table = make_replacing_table();
    table.insert({rrow(1, 1, 0, "a")});
    table.insert({rrow(2, 1, 0, "b")});

    const Snapshot before = table.take_snapshot();
    check_eq(before.parts().size(), static_cast<size_t>(2),
             "snapshot captures two parts");

    table.merge_parts();

    // 已持有的快照仍引用旧部件目录，不受后台提交影响。
    check_eq(before.parts().size(), static_cast<size_t>(2),
             "old snapshot keeps pre-merge parts");
    check_eq(before.part_names().at(0), std::string("1_1_0"),
             "old snapshot part names remain stable");

    const Snapshot after = table.take_snapshot();
    check_eq(after.parts().size(), static_cast<size_t>(1),
             "new snapshot observes merged part directory");
    check_eq(after.part_names().at(0), std::string("1_2_1"),
             "new snapshot exposes merged part");
}

void test_concurrent_merge_and_snapshot_reads() {
    Table table = make_replacing_table();
    for (int64_t id = 1; id <= 20; ++id) {
        table.insert({rrow(id, 1, 0, "v")});
    }

    std::atomic<bool> stop{false};
    std::atomic<bool> reader_ready{false};
    std::atomic<int64_t> observed_two_part_snapshots{0};
    std::atomic<int64_t> observed_one_part_snapshots{0};
    std::atomic<int64_t> read_errors{0};

    // 读者不断抓取快照并完整扫描；快照内部件集合必须始终自洽，
    // 且行数在合并前后保持一致（Replacing 各键唯一）。
    std::thread reader([&]() {
        while (!stop.load()) {
            const Snapshot snapshot = table.take_snapshot();
            if (snapshot.parts().size() == 20) {
                observed_two_part_snapshots.fetch_add(1);
            } else if (snapshot.parts().size() == 1) {
                observed_one_part_snapshots.fetch_add(1);
            }
            SelectOptions options;
            const SelectResult result = table.select(snapshot, options);
            if (result.rows.size() != 20) {
                read_errors.fetch_add(1);
            }
            reader_ready.store(true);
        }
    });

    while (!reader_ready.load()) {
        std::this_thread::yield();
    }

    std::thread merger([&]() {
        const PartPtr merged = table.merge_parts();
        check_eq(merged->row_count(), static_cast<size_t>(20),
                 "concurrent merge keeps all rows");
    });

    merger.join();
    stop.store(true);
    reader.join();

    check(read_errors.load() == 0,
          "concurrent readers never observe a torn part directory");
    check(observed_two_part_snapshots.load() > 0,
          "readers observed pre-merge snapshots while merge ran");
    check(observed_one_part_snapshots.load() > 0,
          "readers observed post-merge snapshot after commit");
    check_eq(table.part_count(), static_cast<size_t>(1),
             "final directory contains only the merged part");
}

}  // namespace

int main() {
    test_collapsing_out_of_order();
    test_collapsing_cross_version_and_surplus();
    test_replacing_version_and_tombstone();
    test_replacing_same_version_later_writer_wins();
    test_mutation_delete_only_old_parts();
    test_mutation_update_ordering_and_materialization();
    test_sparse_primary_index_pruning();
    test_atomic_snapshot_visibility();
    test_concurrent_merge_and_snapshot_reads();
    if (g_failures == 0) {
        std::cout << "all " << g_checks << " checks passed\n";
        return EXIT_SUCCESS;
    }
    std::cerr << g_failures << " / " << g_checks << " checks failed\n";
    return EXIT_FAILURE;
}
