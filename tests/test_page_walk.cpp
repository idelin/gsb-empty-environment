#include "mpk_audit/mpk_audit.hpp"
#include "test_framework.hpp"

using namespace mpk_audit;

namespace {

constexpr u64 kUserVa = 0x00000000401000ULL;
constexpr u64 kKeyVa = 0x00000000502000ULL;
constexpr u64 kKernelVa = 0xFFFF800010000000ULL;

WalkConfig configFor(const PageTableBuilder& builder) {
  return WalkConfig{builder.fiveLevel(), builder.cr3()};
}

} // namespace

TEST_CASE(four_level_4k_translation) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 flags = makePteFlags(true, true, true, false, 4, false);
  builder.map4k(kUserVa, flags);

  const Translation t = translate(memory, configFor(builder), kUserVa);
  CHECK_EQ(t.status, TranslateStatus::kOk);
  CHECK_EQ(t.page_size, 4096ULL);
  CHECK_EQ(t.levels_walked, 4U);
  CHECK(t.user);
  CHECK(t.writable);
  CHECK(t.executable);
  CHECK_EQ(t.pkey, 4U);
  CHECK(memory.pageExists(t.physical_address));
}

TEST_CASE(not_present_returns_fault) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const Translation t = translate(memory, configFor(builder), 0xDEAD000ULL);
  CHECK_EQ(t.status, TranslateStatus::kNotPresent);

  const EffectivePermissions p =
      effectivePermissions(t, Pkru::allowAll(), PrivilegeMode::kUser);
  CHECK(!p.readable && !p.writable && !p.executable);
}

TEST_CASE(non_canonical_reported) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const Translation t =
      translate(memory, configFor(builder), 0x0000800000000000ULL);
  CHECK_EQ(t.status, TranslateStatus::kNonCanonical);
}

TEST_CASE(full_path_permissions_accumulate) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  // Intermediate entries are read-only; leaf cannot restore write access.
  const u64 parent = makePteFlags(true, false, true, false, 0, false);
  const u64 leaf = makePteFlags(true, true, true, false, 2, false);
  builder.map4k(kUserVa, leaf, parent);

  const Translation t = translate(memory, configFor(builder), kUserVa);
  CHECK(t.user);
  CHECK(!t.writable);
  CHECK(t.executable);
}

TEST_CASE(nx_propagates_down_the_path) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 parent = makePteFlags(true, true, true, false, 0, true);
  const u64 leaf = makePteFlags(true, true, true, false, 2, false);
  builder.map4k(kUserVa, leaf, parent);

  const Translation t = translate(memory, configFor(builder), kUserVa);
  CHECK(!t.executable);
}

TEST_CASE(pkru_data_access_but_not_fetch) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  builder.map4k(kUserVa,
                makePteFlags(true, true, true, false, 5, false));
  const Translation t = translate(memory, configFor(builder), kUserVa);

  // AD_5 set: user data read/write blocked, but instruction fetch still ok.
  Pkru locked;
  locked.setAccessDisabled(5, true);
  EffectivePermissions user =
      effectivePermissions(t, locked, PrivilegeMode::kUser);
  CHECK(!user.readable);
  CHECK(!user.writable);
  CHECK(user.executable); // Fetch governed by U/S and NX, not PKRU.
  CHECK(user.pkru_applied);

  // WD_5 only: read allowed, write blocked.
  Pkru write_locked;
  write_locked.setWriteDisabled(5, true);
  user = effectivePermissions(t, write_locked, PrivilegeMode::kUser);
  CHECK(user.readable);
  CHECK(!user.writable);

  // Open PKRU: full access.
  user = effectivePermissions(t, Pkru::allowAll(), PrivilegeMode::kUser);
  CHECK(user.readable && user.writable && user.executable);
}

TEST_CASE(supervisor_page_ignores_pkru_and_blocks_user) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  builder.map4k(kKernelVa,
                makePteFlags(true, true, false, false, 0, false));
  const Translation t = translate(memory, configFor(builder), kKernelVa);
  CHECK(!t.user);

  const Pkru denied = Pkru::denyAll();
  const EffectivePermissions user =
      effectivePermissions(t, denied, PrivilegeMode::kUser);
  CHECK(!user.readable && !user.writable);

  const EffectivePermissions kernel =
      effectivePermissions(t, denied, PrivilegeMode::kKernel);
  CHECK(kernel.readable && kernel.writable);
  CHECK(!kernel.pkru_applied);
  CHECK(kernel.executable); // NX=0, kernel fetch ignores U/S and PKRU.

  // NX blocks fetch for both privilege modes regardless of PKRU.
  SparsePhysicalMemory nx_memory;
  PageTableBuilder nx_builder(nx_memory, false);
  nx_builder.map4k(kKernelVa,
                   makePteFlags(true, true, false, false, 0, true));
  const Translation nx_t =
      translate(nx_memory, configFor(nx_builder), kKernelVa);
  const EffectivePermissions nx_kernel =
      effectivePermissions(nx_t, Pkru::allowAll(), PrivilegeMode::kKernel);
  CHECK(!nx_kernel.executable);
}

TEST_CASE(key_domain_pkru_combinations) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  builder.map4k(kKeyVa,
                makePteFlags(true, false, true, false, 7, true));
  const Translation t = translate(memory, configFor(builder), kKeyVa);
  CHECK(!t.executable); // NX data-only key page.

  Pkru vault_open;
  EffectivePermissions open =
      effectivePermissions(t, vault_open, PrivilegeMode::kUser);
  CHECK(open.readable);
  CHECK(!open.writable); // Leaf is read-only.

  Pkru vault_locked;
  vault_locked.setAccessDisabled(7, true);
  EffectivePermissions locked =
      effectivePermissions(t, vault_locked, PrivilegeMode::kUser);
  CHECK(!locked.readable && !locked.writable);
}

TEST_CASE(two_mib_large_page) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 large_va = 0x00000080000000ULL; // 2 MiB aligned.
  builder.mapLarge(large_va,
                   makePteFlags(true, true, true, true, 6, false), 3U);

  const Translation t = translate(memory, configFor(builder),
                                  large_va + 0x1234ULL);
  CHECK_EQ(t.status, TranslateStatus::kOk);
  CHECK_EQ(t.page_size, 2ULL * 1024ULL * 1024ULL);
  CHECK_EQ(t.levels_walked, 3U);
  CHECK_EQ(t.pkey, 6U);
  // The offset inside the 2 MiB frame (including the low 12 bits) survives.
  CHECK_EQ(t.physical_address & ((2ULL * 1024ULL * 1024ULL) - 1ULL),
           0x1234ULL);
}

TEST_CASE(five_level_walk) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, true);
  const u64 va = 0x00001000000000ULL;
  builder.map4k(va, makePteFlags(true, true, true, false, 3, false));

  const Translation t = translate(memory, configFor(builder), va);
  CHECK_EQ(t.status, TranslateStatus::kOk);
  CHECK_EQ(t.levels_walked, 5U);
  CHECK_EQ(t.pkey, 3U);
}
