#include "mali_mmu/isolation.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

using mali_mmu::AddressSpaceIndex;
using mali_mmu::AccessType;
using mali_mmu::DescriptorKind;
using mali_mmu::ErrorCode;
using mali_mmu::MmuEngine;
using mali_mmu::Permissions;
using mali_mmu::Status;

int checks = 0;
int failures = 0;

bool expect(bool condition, const char* expression, const char* test,
            int line) {
  ++checks;
  if (!condition) {
    ++failures;
    std::cerr << "FAIL " << test << ':' << line << ": " << expression
              << '\n';
  }
  return condition;
}

#define EXPECT(expr) expect((expr), #expr, __func__, __LINE__)
#define REQUIRE(expr)                    \
  do {                                   \
    if (!EXPECT(expr)) {                 \
      return false;                      \
    }                                    \
  } while (false)

bool expect_code(const Status& status, ErrorCode code, const char* expression,
                 const char* test, int line) {
  const bool ok = status.ok() == (code == ErrorCode::None) &&
                  (code == ErrorCode::None || status.code == code);
  if (!ok) {
    std::cerr << "FAIL " << test << ':' << line << ": " << expression
              << " got " << mali_mmu::error_code_name(status.code)
              << ", expected " << mali_mmu::error_code_name(code) << '\n';
  }
  return expect(ok, expression, test, line);
}

#define EXPECT_CODE(status, code) \
  expect_code((status), (code), #status " code", __func__, __LINE__)

std::uint64_t make_va(std::array<std::uint16_t, 4> indices,
                      std::uint64_t offset = 0) {
  constexpr std::array<std::uint64_t, 4> shifts{39, 30, 21, 12};
  std::uint64_t address = 0;
  for (std::size_t level = 0; level < 4; ++level) {
    address |= static_cast<std::uint64_t>(indices[level] & 0x1FF) <<
               shifts[level];
  }
  address |= offset;
  return address;
}

bool write_descriptor(MmuEngine& engine, std::uint64_t table,
                      std::uint16_t index, std::uint64_t descriptor) {
  const std::uint64_t address =
      table + static_cast<std::uint64_t>(index) * sizeof(std::uint64_t);
  return engine.write_physical(address, &descriptor, sizeof(descriptor));
}

bool install_table_chain(MmuEngine& engine, std::uint64_t root,
                         std::uint64_t l1, std::uint64_t l2,
                         std::uint64_t l3,
                         std::array<std::uint16_t, 4> indices,
                         Permissions table_permissions = Permissions::full()) {
  REQUIRE(write_descriptor(engine, root, indices[0],
                           mali_mmu::pte::make_table(l1,
                                                    table_permissions)));
  REQUIRE(write_descriptor(engine, l1, indices[1],
                           mali_mmu::pte::make_table(l2,
                                                    table_permissions)));
  REQUIRE(write_descriptor(engine, l2, indices[2],
                           mali_mmu::pte::make_table(l3,
                                                    table_permissions)));
  return true;
}

bool install_page(MmuEngine& engine, std::uint64_t root, std::uint64_t l1,
                  std::uint64_t l2, std::uint64_t l3,
                  std::array<std::uint16_t, 4> indices,
                  std::uint64_t physical_address, Permissions permissions) {
  REQUIRE(install_table_chain(engine, root, l1, l2, l3, indices));
  REQUIRE(write_descriptor(
      engine, l3, indices[3],
      mali_mmu::pte::make_page(physical_address, permissions)));
  return true;
}

bool configure(MmuEngine& engine, AddressSpaceIndex as,
               std::uint64_t root) {
  Status status = engine.configure_address_space(as, root, 0x102, 0x77);
  REQUIRE(status.ok());
  return true;
}

bool test_four_level_walk_and_blocks() {
  MmuEngine engine;
  constexpr std::uint64_t root = 0x1000;
  constexpr std::uint64_t l1_page = 0x2000;
  constexpr std::uint64_t l2_page = 0x3000;
  constexpr std::uint64_t l3_page = 0x4000;
  constexpr std::uint64_t l1_block = 0x5000;
  constexpr std::uint64_t l2_block = 0x6000;
  constexpr std::uint64_t l1_1g = 0x7000;

  REQUIRE(configure(engine, 0, root));

  REQUIRE(install_page(engine, root, l1_page, l2_page, l3_page,
                       {0, 0, 0, 0}, 0x8000, Permissions::read_write()));

  REQUIRE(write_descriptor(engine, root, 1,
                           mali_mmu::pte::make_table(l1_block)));
  REQUIRE(write_descriptor(engine, l1_block, 0,
                           mali_mmu::pte::make_table(l2_block)));
  REQUIRE(write_descriptor(
      engine, l2_block, 0,
      mali_mmu::pte::make_block(0x600000, Permissions::read_write())));

  REQUIRE(write_descriptor(engine, root, 2,
                           mali_mmu::pte::make_table(l1_1g)));
  REQUIRE(write_descriptor(
      engine, l1_1g, 0,
      mali_mmu::pte::make_block(0x40000000, Permissions::read_only())));

  const auto page_va = make_va({0, 0, 0, 0}, 0x123);
  auto page = engine.walk(0, page_va);
  REQUIRE(page.ok());
  EXPECT(page.leaf_kind == DescriptorKind::Page);
  EXPECT(page.block_size == mali_mmu::kPageSize);
  EXPECT(page.physical_address == 0x8123);
  EXPECT(page.level == 3);

  const auto l2_va = make_va({1, 0, 0, 0}, 0x1234);
  auto l2 = engine.walk(0, l2_va);
  REQUIRE(l2.ok());
  EXPECT(l2.leaf_kind == DescriptorKind::Block);
  EXPECT(l2.block_size == mali_mmu::kL2BlockSize);
  EXPECT(l2.physical_address == 0x601234);
  EXPECT(l2.level == 2);

  const auto l1_va = make_va({2, 0, 0, 0}, 0x123456);
  auto l1 = engine.walk(0, l1_va);
  REQUIRE(l1.ok());
  EXPECT(l1.leaf_kind == DescriptorKind::Block);
  EXPECT(l1.block_size == mali_mmu::kL1BlockSize);
  EXPECT(l1.physical_address == 0x40123456);
  EXPECT(l1.level == 1);
  EXPECT(l1.permissions.write_enable == false);

  EXPECT(engine.check_access(0, page_va, 4,
                             AccessType::Write).ok());

  auto state = engine.address_space_state(0);
  EXPECT(state.transtab == root);
  EXPECT(state.transcfg == 0x102);
  EXPECT(state.memattr == 0x77);
  EXPECT(engine.configure_address_space(7, 0x9000).ok());
  EXPECT(!engine.configure_address_space(8, 0x9000).ok());

  auto direct_block =
      mali_mmu::decode_descriptor(
          mali_mmu::pte::make_block(0x200000, Permissions::read_only()),
          2);
  EXPECT(direct_block.ok());
  EXPECT(direct_block.kind == DescriptorKind::Block);
  auto direct_page =
      mali_mmu::decode_descriptor(
          mali_mmu::pte::make_page(0x3000, Permissions::read_only()),
          3);
  EXPECT(direct_page.ok());
  EXPECT(direct_page.kind == DescriptorKind::Page);

  return true;
}

bool test_monotonic_permissions_and_bad_descriptors() {
  MmuEngine engine;
  constexpr std::uint64_t root = 0x1000;
  constexpr std::uint64_t l1_table = 0x2000;
  constexpr std::uint64_t l2_table = 0x3000;
  constexpr std::uint64_t l3_table = 0x4000;

  REQUIRE(configure(engine, 0, root));
  REQUIRE(write_descriptor(
      engine, root, 0,
      mali_mmu::pte::make_table(l1_table, Permissions::read_only())));
  REQUIRE(write_descriptor(engine, l1_table, 0,
                           mali_mmu::pte::make_table(l2_table)));
  REQUIRE(write_descriptor(engine, l2_table, 0,
                           mali_mmu::pte::make_table(l3_table)));
  REQUIRE(write_descriptor(
      engine, l3_table, 0,
      mali_mmu::pte::make_page(0x8000,
                               Permissions::read_write())));
  auto va = make_va({0, 0, 0, 0}, 0x10);
  auto denied = engine.walk(0, va);
  EXPECT(!denied.ok());
  EXPECT_CODE(denied.status, ErrorCode::PermissionMonotonicityViolation);
  EXPECT(denied.status.detail == 1);

  REQUIRE(write_descriptor(engine, root, 1,
                           mali_mmu::pte::make_table(0x5000)));
  REQUIRE(write_descriptor(engine, 0x5000, 0,
                           mali_mmu::pte::make_table(0x6000)));
  REQUIRE(write_descriptor(engine, 0x6000, 0,
                           mali_mmu::pte::make_table(0x7000)));
  REQUIRE(write_descriptor(
      engine, 0x7000, 0,
      mali_mmu::pte::make_page(0x8000, Permissions::read_only()) |
          0x800ULL));
  auto reserved = engine.walk(0, make_va({1, 0, 0, 0}));
  EXPECT_CODE(reserved.status, ErrorCode::DescriptorReservedBits);
  EXPECT(reserved.status.detail == 0x800);

  REQUIRE(write_descriptor(
      engine, 0x7000, 0,
      mali_mmu::pte::make_page(0x8000, Permissions::read_only()) |
          (std::uint64_t{1} << 48)));
  auto wide = engine.walk(0, make_va({1, 0, 0, 0}));
  EXPECT_CODE(wide.status, ErrorCode::DescriptorReservedBits);
  EXPECT(wide.status.detail == (std::uint64_t{1} << 48));

  REQUIRE(write_descriptor(engine, root, 2,
                           mali_mmu::pte::make_table(0x9000)));
  REQUIRE(write_descriptor(engine, 0x9000, 0,
                           mali_mmu::pte::make_table(0xA000)));
  REQUIRE(write_descriptor(
      engine, 0xA000, 0,
      mali_mmu::pte::make_block(0x600000 + 0x1000,
                                Permissions::read_only())));
  auto misaligned = engine.walk(0, make_va({2, 0, 0, 0}));
  EXPECT_CODE(misaligned.status, ErrorCode::BlockBaseMisaligned);

  auto invalid =
      mali_mmu::decode_descriptor(0, 3);
  EXPECT_CODE(invalid.status, ErrorCode::DescriptorInvalid);
  auto wrong_level =
      mali_mmu::decode_descriptor(
          mali_mmu::pte::make_block(0x200000, Permissions::read_only()), 3);
  EXPECT_CODE(wrong_level.status, ErrorCode::DescriptorTypeInvalid);

  auto noncanonical = engine.walk(0, std::uint64_t{1} << 48);
  EXPECT_CODE(noncanonical.status, ErrorCode::VirtualAddressNonCanonical);

  auto overflow =
      engine.check_access(0, 0xFFFFFFFFFFFFF000ULL, 0x2000,
                          AccessType::Read);
  EXPECT_CODE(overflow.status, ErrorCode::VirtualRangeOverflow);

  return true;
}

bool test_unaligned_cross_boundary_access() {
  MmuEngine engine;
  constexpr std::uint64_t root = 0x1000;
  constexpr std::uint64_t l1_table = 0x2000;
  constexpr std::uint64_t l2_table = 0x3000;
  constexpr std::uint64_t l3_table = 0x4000;
  const auto va_a = make_va({0, 0, 0, 0});
  const auto va_b = make_va({0, 0, 0, 1});

  REQUIRE(configure(engine, 0, root));
  REQUIRE(install_page(engine, root, l1_table, l2_table, l3_table,
                       {0, 0, 0, 0}, 0x8000, Permissions::read_write()));
  REQUIRE(write_descriptor(
      engine, l3_table, 1,
      mali_mmu::pte::make_page(0x9000, Permissions::read_only())));

  auto crossing_write =
      engine.check_access(0, va_a + 0xFFC, 8, AccessType::Write);
  EXPECT_CODE(crossing_write.status, ErrorCode::AccessPermissionDenied);
  EXPECT(crossing_write.fault_address == va_b);

  MmuEngine block_engine;
  constexpr std::uint64_t block_root = 0x1000;
  constexpr std::uint64_t block_l1 = 0x2000;
  REQUIRE(configure(block_engine, 0, block_root));
  REQUIRE(write_descriptor(block_engine, block_root, 0,
                           mali_mmu::pte::make_table(block_l1)));
  REQUIRE(write_descriptor(
      block_engine, block_l1, 0,
      mali_mmu::pte::make_block(0, Permissions::read_write())));
  REQUIRE(write_descriptor(
      block_engine, block_l1, 1,
      mali_mmu::pte::make_block(mali_mmu::kL1BlockSize,
                                Permissions::read_only())));
  auto block_crossing = block_engine.check_access(
      0, mali_mmu::kL1BlockSize - 4, 8, AccessType::Write);
  EXPECT_CODE(block_crossing.status, ErrorCode::AccessPermissionDenied);
  EXPECT(block_crossing.fault_address == mali_mmu::kL1BlockSize);

  MmuEngine unmapped_engine;
  constexpr std::uint64_t unmapped_root = 0x1000;
  REQUIRE(configure(unmapped_engine, 0, unmapped_root));
  REQUIRE(install_page(unmapped_engine, unmapped_root, 0x2000, 0x3000, 0x4000,
                       {0, 0, 0, 0}, 0x8000, Permissions::read_only()));
  auto crossing_unmapped =
      unmapped_engine.check_access(0, va_a + 0xFFC, 8, AccessType::Read);
  EXPECT(!crossing_unmapped.ok());
  EXPECT(crossing_unmapped.fault_address == va_b);
  return true;
}

struct TwoSpaces {
  std::uint64_t root0 = 0x10000;
  std::uint64_t table0 = 0x11000;
  std::uint64_t table1 = 0x12000;
  std::uint64_t table2 = 0x13000;
  std::uint64_t root1 = 0x14000;
  std::uint64_t table3 = 0x15000;
  std::uint64_t table4 = 0x16000;
  std::uint64_t table5 = 0x17000;
  std::uint64_t physical_page = 0x20000;
  std::array<std::uint16_t, 4> indices{0, 0, 0, 0};
};

bool map_both(MmuEngine& engine, const TwoSpaces& spaces,
              Permissions permissions0, Permissions permissions1) {
  REQUIRE(configure(engine, 0, spaces.root0));
  REQUIRE(configure(engine, 1, spaces.root1));
  REQUIRE(install_page(engine, spaces.root0, spaces.table0, spaces.table1,
                       spaces.table2, spaces.indices, spaces.physical_page,
                       permissions0));
  REQUIRE(install_page(engine, spaces.root1, spaces.table3, spaces.table4,
                       spaces.table5, spaces.indices, spaces.physical_page,
                       permissions1));
  return true;
}

bool test_cross_tenant_aliases() {
  const TwoSpaces spaces;
  const auto va = make_va(spaces.indices, 0x20);

  {
    MmuEngine engine;
    REQUIRE(map_both(engine, spaces, Permissions::read_write(),
                     Permissions::execute_only()));
    auto writer = engine.translate(0, va, AccessType::Write);
    REQUIRE(writer.ok());
    auto executor = engine.translate(1, va, AccessType::Execute);
    EXPECT_CODE(executor.status, ErrorCode::CrossTenantWriteExecute);
  }

  {
    MmuEngine engine;
    REQUIRE(map_both(engine, spaces, Permissions::read_write(),
                     Permissions::read_only()));
    auto writer = engine.translate(0, va, AccessType::Write);
    REQUIRE(writer.ok());
    auto reader = engine.translate(1, va, AccessType::Read);
    EXPECT_CODE(reader.status, ErrorCode::CrossTenantPhysicalAlias);
  }

  {
    MmuEngine engine;
    REQUIRE(map_both(engine, spaces, Permissions::read_only(),
                     Permissions::read_only()));
    auto first = engine.translate(0, va, AccessType::Read);
    REQUIRE(first.ok());
    auto second = engine.translate(1, va, AccessType::Read);
    EXPECT(second.ok());
  }

  {
    MmuEngine engine;
    Status protect =
        engine.protect_physical_range(spaces.physical_page,
                                      mali_mmu::kPageSize);
    REQUIRE(protect.ok());
    REQUIRE(map_both(engine, spaces, Permissions::read_only(),
                     Permissions::read_only()));
    auto first = engine.translate(0, va, AccessType::Read);
    REQUIRE(first.ok());
    auto second = engine.translate(1, va, AccessType::Read);
    EXPECT_CODE(second.status, ErrorCode::ProtectedPhysicalAlias);
  }

  {
    MmuEngine engine;
    Status allow =
        engine.allow_physical_sharing(spaces.physical_page,
                                      mali_mmu::kPageSize);
    REQUIRE(allow.ok());
    REQUIRE(map_both(engine, spaces, Permissions::read_write(),
                     Permissions::read_only()));
    auto writer = engine.translate(0, va, AccessType::Write);
    REQUIRE(writer.ok());
    auto reader = engine.translate(1, va, AccessType::Read);
    EXPECT(reader.ok());
  }
  return true;
}

bool test_lockaddr_and_invalidation_barrier() {
  MmuEngine engine;
  constexpr std::uint64_t root = 0x1000;
  const auto va = make_va({0, 0, 0, 0});
  REQUIRE(configure(engine, 0, root));
  REQUIRE(install_page(engine, root, 0x2000, 0x3000, 0x4000,
                       {0, 0, 0, 0}, 0x8000, Permissions::read_write()));

  REQUIRE(engine.set_lockaddr(0, va + 0x100, 8).ok());
  auto outside = engine.check_access(0, va, 4, AccessType::Read);
  REQUIRE(outside.ok());
  auto inside =
      engine.check_access(0, va + 0x100, 4, AccessType::Read);
  EXPECT_CODE(inside.status, ErrorCode::AddressSpaceLocked);
  EXPECT(engine.is_range_locked(0, va + 0x104, 1));

  REQUIRE(engine.clear_lockaddr(0).ok());
  auto now_allowed =
      engine.check_access(0, va + 0x100, 4, AccessType::Read);
  REQUIRE(now_allowed.ok());

  REQUIRE(engine.begin_invalidation(0, va, mali_mmu::kPageSize).ok());
  auto blocked =
      engine.check_access(0, va, 4, AccessType::Read);
  EXPECT_CODE(blocked.status, ErrorCode::InvalidationBarrierPending);
  auto clear_pending = engine.clear_lockaddr(0);
  EXPECT_CODE(clear_pending, ErrorCode::InvalidationBarrierPending);
  REQUIRE(engine.complete_invalidation(0, va, mali_mmu::kPageSize).ok());
  auto unblocked =
      engine.check_access(0, va, 4, AccessType::Read);
  REQUIRE(unblocked.ok());

  REQUIRE(engine.set_lockaddr(0, va, mali_mmu::kPageSize).ok());
  std::atomic<int> unexpected{0};
  std::vector<std::thread> threads;
  for (int worker = 0; worker < 4; ++worker) {
    threads.emplace_back([&engine, va, &unexpected]() {
      for (int iteration = 0; iteration < 250; ++iteration) {
        auto result =
            engine.check_access(0, va + 0x40, 4, AccessType::Read);
        if (result.ok()) {
          unexpected.fetch_add(1);
        } else if (result.status.code != ErrorCode::AddressSpaceLocked) {
          unexpected.fetch_add(1);
        }
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  EXPECT(unexpected.load() == 0);
  REQUIRE(engine.clear_lockaddr(0).ok());
  return true;
}

bool test_observe_range_audits_large_block_alias() {
  MmuEngine engine;
  constexpr std::uint64_t root0 = 0x1000;
  constexpr std::uint64_t root1 = 0x2000;
  constexpr std::uint64_t l1_table0 = 0x3000;
  constexpr std::uint64_t l1_table1 = 0x4000;
  REQUIRE(configure(engine, 0, root0));
  REQUIRE(configure(engine, 1, root1));
  REQUIRE(write_descriptor(engine, root0, 0,
                           mali_mmu::pte::make_table(l1_table0)));
  REQUIRE(write_descriptor(engine, root1, 0,
                           mali_mmu::pte::make_table(l1_table1)));
  REQUIRE(write_descriptor(
      engine, l1_table0, 0,
      mali_mmu::pte::make_block(0, Permissions::read_write())));
  REQUIRE(write_descriptor(
      engine, l1_table1, 0,
      mali_mmu::pte::make_block(0, Permissions::read_only())));
  REQUIRE(engine.observe_range(0, 0, mali_mmu::kL1BlockSize).ok());
  auto conflict =
      engine.observe_range(1, 0, mali_mmu::kL1BlockSize);
  EXPECT_CODE(conflict, ErrorCode::CrossTenantPhysicalAlias);
  return true;
}

}  // namespace

int main() {
  struct Test {
    const char* name;
    bool (*function)();
  };
  const std::array<Test, 6> tests{{
      {"four_level_walk_and_blocks", test_four_level_walk_and_blocks},
      {"monotonic_permissions_and_bad_descriptors",
       test_monotonic_permissions_and_bad_descriptors},
      {"unaligned_cross_boundary_access",
       test_unaligned_cross_boundary_access},
      {"cross_tenant_aliases", test_cross_tenant_aliases},
      {"lockaddr_and_invalidation_barrier",
       test_lockaddr_and_invalidation_barrier},
      {"observe_range_audits_large_block_alias",
       test_observe_range_audits_large_block_alias},
  }};

  for (const Test& test : tests) {
    const auto started = std::chrono::steady_clock::now();
    const int before = failures;
    const bool passed = test.function();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    if (!passed) {
      ++failures;
    }
    std::cout << (passed && failures == before ? "[PASS] " : "[FAIL] ")
              << test.name << " (" << elapsed.count() << " ms)\n";
  }

  std::cout << checks << " checks, " << failures << " failures\n";
  return failures == 0 ? 0 : 1;
}
