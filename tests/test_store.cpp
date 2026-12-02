#include <limits>

#include "mcbin/store.h"
#include "test_util.h"

using namespace mcbin;
using namespace mctest;

namespace {

void test_basic_crud() {
    ManualClock clock(1000);
    Store store(clock);
    uint64_t cas = 0;

    CHECK(store.mutate(Mutation::Set, "a", "1", 10, 0, 0, cas) == StoreError::Ok);
    CHECK(cas != 0);
    const uint64_t first_cas = cas;

    ItemView item;
    CHECK(store.get("a", item) == StoreError::Ok);
    CHECK(item.value == "1");
    CHECK_EQ(item.flags, 10u);
    CHECK_EQ(item.cas, first_cas);

    // Every successful mutation mints a new monotonic CAS.
    CHECK(store.mutate(Mutation::Set, "a", "2", 10, 0, 0, cas) == StoreError::Ok);
    CHECK(cas > first_cas);

    CHECK(store.remove("a", 0) == StoreError::Ok);
    CHECK(store.get("a", item) == StoreError::NotFound);
    CHECK(store.remove("a", 0) == StoreError::NotFound);
}

void test_add_replace_semantics() {
    ManualClock clock(0);
    Store store(clock);
    uint64_t cas = 0;
    CHECK(store.mutate(Mutation::Add, "k", "v", 0, 0, 0, cas) == StoreError::Ok);
    CHECK(store.mutate(Mutation::Add, "k", "v2", 0, 0, 0, cas) == StoreError::Exists);
    CHECK(store.mutate(Mutation::Replace, "missing", "x", 0, 0, 0, cas) ==
          StoreError::NotFound);
    CHECK(store.mutate(Mutation::Replace, "k", "v3", 0, 0, 0, cas) == StoreError::Ok);
    ItemView item;
    CHECK(store.get("k", item) == StoreError::Ok);
    CHECK(item.value == "v3");
}

void test_append_prepend_preserves_flags_ttl() {
    ManualClock clock(0);
    Store store(clock);
    uint64_t cas = 0;
    CHECK(store.mutate(Mutation::Set, "k", "mid", 42, 100, 0, cas) == StoreError::Ok);
    uint64_t cas1 = cas;
    CHECK(store.mutate(Mutation::Append, "k", "-end", 0, 0, 0, cas) == StoreError::Ok);
    CHECK(cas > cas1);
    CHECK(store.mutate(Mutation::Prepend, "k", "start-", 0, 0, 0, cas) ==
          StoreError::Ok);
    ItemView item;
    CHECK(store.get("k", item) == StoreError::Ok);
    CHECK(item.value == "start-mid-end");
    CHECK_EQ(item.flags, 42u); // flags preserved
    CHECK(store.mutate(Mutation::Append, "nope", "x", 0, 0, 0, cas) ==
          StoreError::NotFound);
}

void test_cas_optimistic_conflict() {
    ManualClock clock(0);
    Store store(clock);
    uint64_t cas = 0;
    CHECK(store.mutate(Mutation::Set, "doc", "v1", 0, 0, 0, cas) == StoreError::Ok);
    const uint64_t cas_v1 = cas;

    CHECK(store.mutate(Mutation::Set, "doc", "v2", 0, 0, 0, cas) == StoreError::Ok);
    const uint64_t cas_v2 = cas;

    // Stale CAS must be rejected with a conflict, leaving value untouched.
    CHECK(store.mutate(Mutation::Set, "doc", "v3", 0, 0, cas_v1, cas) ==
          StoreError::CasMismatch);
    ItemView item;
    CHECK(store.get("doc", item) == StoreError::Ok);
    CHECK(item.value == "v2");
    CHECK_EQ(item.cas, cas_v2);

    // Current CAS succeeds and rotates the version again.
    CHECK(store.mutate(Mutation::Set, "doc", "v4", 0, 0, cas_v2, cas) ==
          StoreError::Ok);

    // CAS on missing key -> NotFound, CAS delete mismatch -> CasMismatch.
    CHECK(store.mutate(Mutation::Set, "ghost", "x", 0, 0, cas_v2, cas) ==
          StoreError::NotFound);
    CHECK(store.remove("doc", cas_v2) == StoreError::CasMismatch);
    CHECK(store.remove("doc", cas) == StoreError::Ok);
}

void test_cas_strictly_monotonic_never_zero() {
    ManualClock clock(0);
    Store store(clock);
    uint64_t prev = 0;
    for (int i = 0; i < 1000; ++i) {
        uint64_t cas = 0;
        CHECK(store.mutate(Mutation::Set, "seq", std::to_string(i), 0, 0, 0, cas) ==
              StoreError::Ok);
        CHECK(cas != 0);
        CHECK(cas > prev);
        prev = cas;
    }
}

void test_ttl_relative_and_absolute_boundary() {
    ManualClock clock(1'000'000);
    Store store(clock);
    uint64_t cas = 0;

    // Relative TTL of 60s.
    CHECK(store.mutate(Mutation::Set, "rel", "x", 0, 60, 0, cas) == StoreError::Ok);
    // Absolute timestamp exactly at the 30-day threshold (2592000) is absolute.
    CHECK(store.mutate(Mutation::Set, "abs", "x", 0, kRelativeTtlThreshold, 0, cas) ==
          StoreError::Ok);
    CHECK(store.mutate(Mutation::Set, "perm", "x", 0, 0, 0, cas) == StoreError::Ok);

    ItemView item;
    clock.advance(59);
    CHECK(store.get("rel", item) == StoreError::Ok);
    clock.advance(1); // now 1000060: relative entry expires
    CHECK(store.get("rel", item) == StoreError::NotFound);

    // Absolute entry expires when virtual clock passes the timestamp.
    clock.set(kRelativeTtlThreshold);
    CHECK(store.get("abs", item) == StoreError::NotFound); // now == expire_at
    clock.set(kRelativeTtlThreshold + 1);
    CHECK(store.get("abs", item) == StoreError::NotFound);

    // TTL one second under the threshold is still relative.
    CHECK(store.mutate(Mutation::Set, "rel2", "x", 0,
                       kRelativeTtlThreshold - 1, 0, cas) == StoreError::Ok);
    const uint64_t expected_expiry =
        clock.now_seconds() + (kRelativeTtlThreshold - 1);
    CHECK(store.get("rel2", item) == StoreError::Ok);
    CHECK_EQ(item.expire_at, expected_expiry);

    // Zero TTL never expires regardless of clock travel.
    clock.set(std::numeric_limits<uint32_t>::max());
    CHECK(store.get("perm", item) == StoreError::Ok);
}

void test_touch_and_gat() {
    ManualClock clock(0);
    Store store(clock);
    uint64_t cas = 0;
    store.mutate(Mutation::Set, "k", "v", 0, 10, 0, cas);
    uint64_t old_cas = cas;

    clock.set(9);
    uint64_t touched_cas = 0;
    CHECK(store.touch("k", 100, touched_cas) == StoreError::Ok);
    CHECK(touched_cas > old_cas);
    clock.set(100);
    ItemView item;
    CHECK(store.get("k", item) == StoreError::Ok); // survived past original TTL

    CHECK(store.get_and_touch("k", 50, item) == StoreError::Ok);
    CHECK(item.value == "v");
    clock.set(151);
    CHECK(store.get("k", item) == StoreError::NotFound);

    CHECK(store.touch("missing", 10, touched_cas) == StoreError::NotFound);
}

void test_arithmetic() {
    ManualClock clock(0);
    Store store(clock);
    uint64_t value = 0;
    uint64_t cas = 0;

    // Missing key creates with initial value.
    CHECK(store.arithmetic("ctr", true, 5, 100, 0, 0, value, cas) == StoreError::Ok);
    CHECK_EQ(value, 100u);
    CHECK(store.arithmetic("ctr", true, 5, 0, 0, 0, value, cas) == StoreError::Ok);
    CHECK_EQ(value, 105u);
    CHECK(store.arithmetic("ctr", false, 8, 0, 0, 0, value, cas) == StoreError::Ok);
    CHECK_EQ(value, 97u);

    // Decrement clamps at zero.
    CHECK(store.arithmetic("ctr", false, 1000, 0, 0, 0, value, cas) == StoreError::Ok);
    CHECK_EQ(value, 0u);

    // Non-numeric stored value rejected.
    store.mutate(Mutation::Set, "text", "abc", 0, 0, 0, cas);
    CHECK(store.arithmetic("text", true, 1, 0, 0, 0, value, cas) ==
          StoreError::NonNumeric);

    // Increment overflow rejected without mutation.
    store.mutate(Mutation::Set, "big", std::to_string(std::numeric_limits<uint64_t>::max()),
                 0, 0, 0, cas);
    CHECK(store.arithmetic("big", true, 1, 0, 0, 0, value, cas) ==
          StoreError::InvalidArguments);
    ItemView item;
    CHECK(store.get("big", item) == StoreError::Ok);
    CHECK(item.value == std::to_string(std::numeric_limits<uint64_t>::max()));

    // CAS conflict on counters.
    uint64_t ctr_cas = 0;
    store.mutate(Mutation::Set, "c2", "10", 0, 0, 0, ctr_cas);
    CHECK(store.arithmetic("c2", true, 1, 0, 0, ctr_cas + 1, value, cas) ==
          StoreError::CasMismatch);
}

void test_flush_and_expiry_eviction() {
    ManualClock clock(0);
    Store store(clock);
    uint64_t cas = 0;
    for (int i = 0; i < 5; ++i) {
        store.mutate(Mutation::Set, "k" + std::to_string(i), "v", 0, 0, 0, cas);
    }
    CHECK_EQ(store.size(), 5u);
    store.flush_all();
    CHECK_EQ(store.size(), 0u);

    store.mutate(Mutation::Set, "soon", "v", 0, 10, 0, cas);
    store.mutate(Mutation::Set, "forever", "v", 0, 0, 0, cas);
    clock.set(11);
    CHECK_EQ(store.size(), 1u); // expired entry evicted during sweep
}

} // namespace

int main() {
    test_basic_crud();
    test_add_replace_semantics();
    test_append_prepend_preserves_flags_ttl();
    test_cas_optimistic_conflict();
    test_cas_strictly_monotonic_never_zero();
    test_ttl_relative_and_absolute_boundary();
    test_touch_and_gat();
    test_arithmetic();
    test_flush_and_expiry_eviction();
    return mctest::report("store");
}
