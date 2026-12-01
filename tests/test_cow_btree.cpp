#include <cstdint>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <algorithm>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "cowbtree/btree.hpp"
#include "cowbtree/crc32c.hpp"
#include "cowbtree/page_format.hpp"

namespace {

int g_failures = 0;
int g_checks = 0;
std::string g_current_test;

void record_failure(const char* file, int line, const std::string& expression) {
    ++g_failures;
    std::cerr << "[FAIL] " << file << ':' << line << " in " << g_current_test
              << ": " << expression << '\n';
}

#define EXPECT_TRUE(condition)                                                                  \
    do {                                                                                        \
        ++g_checks;                                                                             \
        if (!(condition)) {                                                                     \
            record_failure(__FILE__, __LINE__, #condition);                                     \
        }                                                                                       \
    } while (0)

#define ASSERT_TRUE(condition)                                                                  \
    do {                                                                                        \
        ++g_checks;                                                                             \
        if (!(condition)) {                                                                     \
            record_failure(__FILE__, __LINE__, #condition);                                     \
            return;                                                                             \
        }                                                                                       \
    } while (0)

#define EXPECT_EQ(actual, expected)                                                             \
    do {                                                                                        \
        ++g_checks;                                                                             \
        const auto actual_value = (actual);                                                     \
        const auto expected_value = (expected);                                                 \
        if (!(actual_value == expected_value)) {                                                \
            std::cerr << "  expected " << #actual << " == " << #expected << '\n';                 \
            record_failure(__FILE__, __LINE__, "equality check failed");                         \
        }                                                                                       \
    } while (0)

void expect_conservation(cowbtree::BTree& tree, const char* label) {
    std::string error;
    const bool consistent = tree.check_conservation(&error);
    EXPECT_TRUE(consistent);
    if (!consistent) {
        std::cerr << "  conservation (" << label << "): " << error << '\n';
    }

    const cowbtree::ConservationReport report = tree.inspect_conservation();
    EXPECT_EQ(report.free_pages, tree.page_pool().free_page_count());

    const std::vector<uint64_t> words = tree.page_pool().free_bitmap_words();
    uint32_t bitmap_free = 0;
    for (uint64_t word : words) {
        bitmap_free = static_cast<uint32_t>(
            bitmap_free + static_cast<uint32_t>(__builtin_popcountll(word)));
    }
    EXPECT_EQ(bitmap_free, report.free_pages);
    EXPECT_EQ(report.free_pages,
              report.total_pages - report.reachable_union);
}

void verify_half_full_invariant(const cowbtree::BTree& tree) {
    const std::vector<uint32_t> pages = tree.reachable_pages(tree.root_id());
    for (uint32_t page_id : pages) {
        const cowbtree::Node node = tree.page_pool().read_node(page_id);
        if (page_id == tree.root_id()) {
            continue;
        }
        if (node.is_leaf()) {
            EXPECT_TRUE(node.keys.size() >= cowbtree::MIN_LEAF_KEYS);
            EXPECT_TRUE(node.keys.size() <= cowbtree::MAX_LEAF_KEYS);
        } else {
            EXPECT_TRUE(node.keys.size() >= cowbtree::MIN_INTERNAL_KEYS);
            EXPECT_TRUE(node.keys.size() <= cowbtree::MAX_INTERNAL_KEYS);
        }
    }

    const std::vector<cowbtree::Entry> entries = tree.entries();
    for (std::size_t index = 1; index < entries.size(); ++index) {
        EXPECT_TRUE(entries[index - 1].key < entries[index].key);
    }
}

std::vector<uint32_t> intersection(const std::vector<uint32_t>& left,
                                   const std::vector<uint32_t>& right) {
    std::vector<uint32_t> result;
    std::set_intersection(left.begin(), left.end(), right.begin(), right.end(),
                           std::back_inserter(result));
    return result;
}

std::vector<uint32_t> intersection3(const std::vector<uint32_t>& first,
                                     const std::vector<uint32_t>& second,
                                     const std::vector<uint32_t>& third) {
    const std::vector<uint32_t> first_two = intersection(first, second);
    return intersection(first_two, third);
}

void test_crc32c_and_page_header() {
    const uint8_t known_input[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    EXPECT_EQ(cowbtree::crc32c(known_input, sizeof(known_input)), 0xE3069283U);

    cowbtree::BTree tree(16);
    cowbtree::Transaction transaction = tree.begin_transaction();
    EXPECT_EQ(transaction.put(42, 7), cowbtree::WriteStatus::Inserted);
    EXPECT_EQ(transaction.commit(), cowbtree::CommitStatus::Committed);

    const uint32_t root = tree.root_id();
    const auto& page = tree.page_pool().raw_page(root);
    EXPECT_EQ(cowbtree::read_u32(page.data(), cowbtree::OFF_PAGE_MAGIC),
              cowbtree::PAGE_MAGIC);
    EXPECT_EQ(cowbtree::read_u32(page.data(), cowbtree::OFF_PAGE_ID), root);
    EXPECT_TRUE(cowbtree::read_u64(page.data(), cowbtree::OFF_TXN_GENERATION) > 0U);
    EXPECT_EQ(cowbtree::read_u32(page.data(), cowbtree::OFF_CRC32C),
              cowbtree::compute_page_crc32c(page.data()));
    EXPECT_EQ(tree.get(42).value_or(0), 7U);
}

void test_duplicate_keys_and_split_boundaries() {
    cowbtree::BTree tree(256);
    for (uint64_t key = 0; key <= 300; ++key) {
        EXPECT_EQ(tree.put(key, key * 10U + 1U), cowbtree::WriteStatus::Inserted);
    }
    expect_conservation(tree, "duplicate test after bulk insert");

    const std::vector<cowbtree::Entry> entries = tree.entries();
    EXPECT_EQ(entries.size(), 301U);
    for (uint64_t key = 0; key <= 300; ++key) {
        EXPECT_EQ(entries[static_cast<std::size_t>(key)].key, key);
        EXPECT_EQ(entries[static_cast<std::size_t>(key)].value, key * 10U + 1U);
    }

    const std::initializer_list<uint64_t> boundary_keys = {
        0ULL, 126ULL, 127ULL, 253ULL, 254ULL, 255ULL, 256ULL, 300ULL};
    for (uint64_t key : boundary_keys) {
        EXPECT_EQ(tree.put(key, 9000ULL + key), cowbtree::WriteStatus::Updated);
        const std::optional<uint64_t> value = tree.get(key);
        ASSERT_TRUE(value.has_value());
        EXPECT_EQ(*value, 9000ULL + key);
    }

    for (unsigned repeat = 0; repeat < 12U; ++repeat) {
        EXPECT_EQ(tree.put(254, 12345U), cowbtree::WriteStatus::Updated);
    }
    EXPECT_EQ(tree.get(254).value_or(0), 12345U);
    EXPECT_EQ(tree.entries().size(), 301U);

    const std::vector<cowbtree::Entry> range = tree.range(253, 256);
    EXPECT_EQ(range.size(), 4U);
    EXPECT_EQ(range[0].key, 253U);
    EXPECT_EQ(range[1].key, 254U);
    EXPECT_EQ(range[2].key, 255U);
    EXPECT_EQ(range[3].key, 256U);

    expect_conservation(tree, "duplicate test after updates");
    verify_half_full_invariant(tree);
}

void test_split_merge_half_full_and_delete_all() {
    cowbtree::BTree tree(256);
    {
        cowbtree::Transaction transaction = tree.begin_transaction();
        for (uint64_t key = 0; key < 600; ++key) {
            EXPECT_EQ(transaction.put(key, key + 1U),
                      cowbtree::WriteStatus::Inserted);
        }
        EXPECT_EQ(transaction.commit(), cowbtree::CommitStatus::Committed);
    }
    expect_conservation(tree, "600 key split");
    verify_half_full_invariant(tree);
    EXPECT_EQ(tree.entries().size(), 600U);

    {
        cowbtree::Transaction transaction = tree.begin_transaction();
        for (uint64_t key = 0; key < 250; ++key) {
            EXPECT_EQ(transaction.erase(key), cowbtree::EraseStatus::Removed);
        }
        EXPECT_EQ(transaction.commit(), cowbtree::CommitStatus::Committed);
    }
    expect_conservation(tree, "merge after deleting low range");
    verify_half_full_invariant(tree);
    EXPECT_EQ(tree.entries().size(), 350U);
    for (uint64_t key = 0; key < 250; ++key) {
        EXPECT_TRUE(!tree.get(key).has_value());
    }
    for (uint64_t key = 250; key < 600; ++key) {
        EXPECT_EQ(tree.get(key).value_or(0), key + 1U);
    }

    cowbtree::BTree empty_tree(128);
    {
        cowbtree::Transaction transaction = empty_tree.begin_transaction();
        for (uint64_t key = 0; key < 400; ++key) {
            EXPECT_EQ(transaction.put(key, key), cowbtree::WriteStatus::Inserted);
        }
        EXPECT_EQ(transaction.commit(), cowbtree::CommitStatus::Committed);
    }
    {
        cowbtree::Transaction transaction = empty_tree.begin_transaction();
        for (uint64_t key = 0; key < 400; ++key) {
            EXPECT_EQ(transaction.erase(key), cowbtree::EraseStatus::Removed);
        }
        EXPECT_EQ(transaction.commit(), cowbtree::CommitStatus::Committed);
    }
    EXPECT_TRUE(empty_tree.entries().empty());
    EXPECT_TRUE(!empty_tree.get(0).has_value());
    expect_conservation(empty_tree, "delete all collapse");
}

void test_multi_generation_snapshots_and_deferred_reclaim() {
    cowbtree::BTree tree(256);

    {
        cowbtree::Transaction transaction = tree.begin_transaction();
        for (uint64_t key = 0; key < 2000; ++key) {
            EXPECT_EQ(transaction.put(key, key * 2U),
                      cowbtree::WriteStatus::Inserted);
        }
        EXPECT_EQ(transaction.commit(), cowbtree::CommitStatus::Committed);
    }
    expect_conservation(tree, "generation 1");

    cowbtree::Snapshot snapshot1 = tree.create_snapshot();
    EXPECT_EQ(tree.page_pool().reference_count(snapshot1.root_id()), 2);
    const std::vector<uint32_t> roots1 = tree.reachable_pages(snapshot1.root_id());
    EXPECT_EQ(snapshot1.entries().size(), 2000U);

    {
        cowbtree::Transaction transaction = tree.begin_transaction();
        for (uint64_t key = 10000; key < 10100; ++key) {
            EXPECT_EQ(transaction.put(key, key + 1U),
                      cowbtree::WriteStatus::Inserted);
        }
        EXPECT_EQ(transaction.commit(), cowbtree::CommitStatus::Committed);
    }
    expect_conservation(tree, "generation 2");
    cowbtree::Snapshot snapshot2 = tree.create_snapshot();
    const std::vector<uint32_t> roots2 = tree.reachable_pages(snapshot2.root_id());
    EXPECT_EQ(snapshot2.entries().size(), 2100U);
    EXPECT_EQ(snapshot1.get(0).value_or(0xFFFFFFFFFFFFFFFFULL), 0U);
    EXPECT_EQ(snapshot1.get(1000).value_or(0), 2000U);
    EXPECT_TRUE(!snapshot1.get(10000).has_value());
    EXPECT_EQ(snapshot2.get(10000).value_or(0), 10001U);

    {
        cowbtree::Transaction transaction = tree.begin_transaction();
        for (uint64_t key = 0; key < 100; ++key) {
            EXPECT_EQ(transaction.erase(key), cowbtree::EraseStatus::Removed);
        }
        EXPECT_EQ(transaction.commit(), cowbtree::CommitStatus::Committed);
    }
    expect_conservation(tree, "generation 3");
    cowbtree::Snapshot snapshot3 = tree.create_snapshot();
    const std::vector<uint32_t> roots3 = tree.reachable_pages(snapshot3.root_id());
    EXPECT_EQ(snapshot3.entries().size(), 2000U);
    EXPECT_TRUE(!snapshot3.get(0).has_value());
    EXPECT_EQ(snapshot3.get(100).value_or(0), 200U);
    EXPECT_EQ(snapshot3.get(1000).value_or(0), 2000U);
    EXPECT_EQ(snapshot2.get(0).value_or(0), 0U);
    EXPECT_EQ(snapshot1.get(99).value_or(0), 198U);

    {
        cowbtree::Transaction transaction = tree.begin_transaction();
        for (uint64_t key = 20000; key < 20050; ++key) {
            EXPECT_EQ(transaction.put(key, key + 5U),
                      cowbtree::WriteStatus::Inserted);
        }
        EXPECT_EQ(transaction.put(1000, 77777U),
                  cowbtree::WriteStatus::Updated);
        EXPECT_EQ(transaction.commit(), cowbtree::CommitStatus::Committed);
    }
    expect_conservation(tree, "generation 4");
    cowbtree::Snapshot snapshot4 = tree.create_snapshot();
    EXPECT_EQ(snapshot4.entries().size(), 2050U);
    EXPECT_EQ(snapshot4.get(1000).value_or(0), 77777U);
    EXPECT_EQ(snapshot4.get(20025).value_or(0), 20030U);
    EXPECT_EQ(snapshot3.get(1000).value_or(0), 2000U);

    {
        cowbtree::Transaction transaction = tree.begin_transaction();
        EXPECT_EQ(transaction.put(30000, 777U),
                  cowbtree::WriteStatus::Inserted);
        EXPECT_EQ(transaction.commit(), cowbtree::CommitStatus::Committed);
    }
    expect_conservation(tree, "generation 5 current");

    const std::vector<uint32_t> shared_three = intersection3(roots1, roots2, roots3);
    EXPECT_TRUE(!shared_three.empty());
    const uint32_t shared_page = shared_three.empty() ? 0U : shared_three.front();
    if (!shared_three.empty()) {
        EXPECT_TRUE(tree.page_pool().is_allocated(shared_page));
    }

    const uint32_t snapshot1_root = snapshot1.root_id();

    EXPECT_TRUE(tree.release_snapshot(snapshot4.id()));
    EXPECT_TRUE(tree.page_pool().pending_reclaim_count() > 0U);
    tree.reclaim_pending();
    snapshot4.release();
    expect_conservation(tree, "after deferred snapshot 4 reclaim");
    EXPECT_TRUE(tree.page_pool().is_allocated(shared_page));

    snapshot3.release();
    expect_conservation(tree, "after snapshot 3 deletion");
    EXPECT_TRUE(tree.page_pool().is_allocated(shared_page));

    snapshot2.release();
    expect_conservation(tree, "after snapshot 2 deletion");
    EXPECT_TRUE(tree.page_pool().is_allocated(shared_page));

    snapshot1.release();
    expect_conservation(tree, "after oldest snapshot deletion");
    EXPECT_TRUE(tree.page_pool().is_free(snapshot1_root));

    const std::vector<uint32_t> current_pages = tree.reachable_pages();
    bool found_old_only_page = false;
    for (uint32_t page_id : roots1) {
        if (std::find(current_pages.begin(), current_pages.end(), page_id) ==
            current_pages.end()) {
            EXPECT_TRUE(tree.page_pool().is_free(page_id));
            found_old_only_page = true;
        }
    }
    EXPECT_TRUE(found_old_only_page);
    EXPECT_EQ(tree.snapshot_ids().size(), 0U);
    EXPECT_EQ(tree.entries().size(), 2051U);
    verify_half_full_invariant(tree);
}

void test_snapshot_creation_root_reference_constant() {
    cowbtree::BTree tree(32);
    EXPECT_EQ(tree.put(7, 9), cowbtree::WriteStatus::Inserted);

    const uint32_t root = tree.root_id();
    const int64_t initial_reference = tree.page_pool().reference_count(root);
    std::vector<cowbtree::Snapshot> snapshots;
    constexpr unsigned snapshot_count = 128U;

    for (unsigned index = 0; index < snapshot_count; ++index) {
        snapshots.push_back(tree.create_snapshot());
        EXPECT_EQ(tree.page_pool().reference_count(root),
                  initial_reference + static_cast<int64_t>(index + 1U));
    }

    EXPECT_EQ(tree.reachable_pages(root).size(), 1U);
    expect_conservation(tree, "many snapshots sharing one root");

    snapshots.clear();
    expect_conservation(tree, "after clearing shared-root snapshots");
    EXPECT_EQ(tree.page_pool().reference_count(root), initial_reference);
    EXPECT_EQ(tree.get(7).value_or(0), 9U);
}

void test_transaction_abort_zero_leak() {
    cowbtree::BTree tree(64);
    for (uint64_t key = 0; key < 100; ++key) {
        EXPECT_EQ(tree.put(key, key * 3U + 1U), cowbtree::WriteStatus::Inserted);
    }
    expect_conservation(tree, "abort baseline");

    const uint32_t free_before = tree.page_pool().free_page_count();
    const int64_t root_ref_before = tree.page_pool().reference_count(tree.root_id());
    const uint32_t root_before = tree.root_id();

    {
        cowbtree::Transaction transaction = tree.begin_transaction();
        for (uint64_t key = 1000; key < 1200; ++key) {
            EXPECT_EQ(transaction.put(key, key), cowbtree::WriteStatus::Inserted);
        }
        for (uint64_t key = 0; key < 50; ++key) {
            EXPECT_EQ(transaction.erase(key), cowbtree::EraseStatus::Removed);
        }
        EXPECT_EQ(transaction.put(50, 4242U), cowbtree::WriteStatus::Updated);
        EXPECT_TRUE(transaction.active());
        transaction.rollback();
        EXPECT_TRUE(!transaction.active());
    }

    EXPECT_EQ(tree.root_id(), root_before);
    EXPECT_EQ(tree.page_pool().free_page_count(), free_before);
    EXPECT_EQ(tree.page_pool().reference_count(root_before), root_ref_before);
    expect_conservation(tree, "after explicit rollback");

    for (uint64_t key = 0; key < 100; ++key) {
        EXPECT_EQ(tree.get(key).value_or(0), key * 3U + 1U);
    }
    EXPECT_TRUE(!tree.get(1000).has_value());
    EXPECT_EQ(tree.get(50).value_or(0), 151U);

    const uint32_t free_before_destructor = tree.page_pool().free_page_count();
    {
        cowbtree::Transaction transaction = tree.begin_transaction();
        EXPECT_EQ(transaction.put(5000, 1U), cowbtree::WriteStatus::Inserted);
        EXPECT_EQ(transaction.erase(10), cowbtree::EraseStatus::Removed);
    }
    EXPECT_EQ(tree.page_pool().free_page_count(), free_before_destructor);
    expect_conservation(tree, "after destructor rollback");
    EXPECT_TRUE(!tree.get(5000).has_value());
    EXPECT_EQ(tree.get(10).value_or(0), 31U);
}

void test_pool_exhaustion_rollback() {
    cowbtree::BTree tree(4);
    const uint32_t free_before = tree.page_pool().free_page_count();
    EXPECT_EQ(free_before, 3U);

    bool exhausted = false;
    {
        cowbtree::Transaction transaction = tree.begin_transaction();
        for (uint64_t key = 0; key < 1000; ++key) {
            const cowbtree::WriteStatus status = transaction.put(key, key);
            if (status == cowbtree::WriteStatus::PoolExhausted) {
                exhausted = true;
                break;
            }
            EXPECT_EQ(status, cowbtree::WriteStatus::Inserted);
        }
        EXPECT_TRUE(exhausted);
        EXPECT_TRUE(transaction.failed());
        transaction.rollback();
    }

    EXPECT_EQ(tree.page_pool().free_page_count(), free_before);
    expect_conservation(tree, "pool exhaustion rollback");
    EXPECT_TRUE(!tree.get(0).has_value());
    EXPECT_EQ(tree.page_pool().reference_count(tree.root_id()), 1);
}

void test_randomized_lifecycle_conservation() {
    cowbtree::BTree tree(128);
    std::vector<cowbtree::Snapshot> snapshots;
    uint64_t state = 0x123456789ABCDEF0ULL;
    auto next_random = [&state]() -> uint64_t {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    };

    for (unsigned step = 0; step < 300; ++step) {
        const uint64_t key = next_random() % 220U;
        const uint64_t operation = next_random() % 10U;
        if (operation < 6U) {
            const cowbtree::WriteStatus status = tree.put(key, next_random());
            EXPECT_TRUE(status == cowbtree::WriteStatus::Inserted ||
                        status == cowbtree::WriteStatus::Updated);
        } else if (operation < 8U) {
            (void)tree.put(key, next_random());
        } else {
            (void)tree.erase(key);
        }

        if (step == 40 || step == 90 || step == 150 || step == 220) {
            snapshots.push_back(tree.create_snapshot());
            expect_conservation(tree, "random lifecycle snapshot");
        }
        if (step == 120 && !snapshots.empty()) {
            snapshots.front().release();
            snapshots.erase(snapshots.begin());
            expect_conservation(tree, "random lifecycle snapshot drop");
        }
        if (step % 25 == 0) {
            expect_conservation(tree, "random lifecycle periodic");
        }
    }

    while (!snapshots.empty()) {
        snapshots.back().release();
        snapshots.pop_back();
        expect_conservation(tree, "random lifecycle final snapshot drop");
    }
    expect_conservation(tree, "random lifecycle final");
    verify_half_full_invariant(tree);
}

struct TestCase {
    const char* name;
    void (*function)();
};

}  // namespace

int main() {
    const std::vector<TestCase> tests = {
        {"crc32c_and_page_header", test_crc32c_and_page_header},
        {"duplicate_keys_and_split_boundaries",
         test_duplicate_keys_and_split_boundaries},
        {"split_merge_half_full_and_delete_all",
         test_split_merge_half_full_and_delete_all},
        {"multi_generation_snapshots_and_deferred_reclaim",
         test_multi_generation_snapshots_and_deferred_reclaim},
        {"snapshot_creation_root_reference_constant",
         test_snapshot_creation_root_reference_constant},
        {"transaction_abort_zero_leak", test_transaction_abort_zero_leak},
        {"pool_exhaustion_rollback", test_pool_exhaustion_rollback},
        {"randomized_lifecycle_conservation",
         test_randomized_lifecycle_conservation},
    };

    for (const TestCase& test : tests) {
        g_current_test = test.name;
        std::cout << "[ RUN  ] " << test.name << '\n';
        try {
            test.function();
        } catch (const std::exception& error) {
            ++g_failures;
            std::cerr << "[FAIL] " << test.name << " threw exception: "
                      << error.what() << '\n';
        }
        std::cout << "[ DONE ] " << test.name << " failures=" << g_failures << '\n';
    }

    std::cout << "checks=" << g_checks << " failures=" << g_failures << '\n';
    return g_failures == 0 ? 0 : 1;
}
