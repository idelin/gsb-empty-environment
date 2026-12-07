// SPDX-License-Identifier: MIT
//
// Unit tests for avb_audit. Covers the required scenarios:
//   * legal multi-level chain verification
//   * LOCKED-state VERIFICATION_DISABLED / HASHTREE_DISABLED interception
//   * rollback slot conflicts and duplicate/invalid locations
//   * cyclic chain blocking and nesting depth limits
// plus header/descriptor bounds, padding, key pinning and callback tests.

#include "avb_audit/avb_audit.h"
#include "sha256.h"
#include "vbmeta_fixture.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

using namespace avb_audit;
using namespace avb_audit_test;

namespace {

int g_checks = 0;
int g_failures = 0;
int g_total_failures = 0;

#define CHECK(condition)                                                    \
  do {                                                                     \
    ++g_checks;                                                            \
    if (!(condition)) {                                                    \
      ++g_failures;                                                        \
      std::printf("  CHECK failed: %s (%s:%d)\n", #condition, __FILE__,   \
                  __LINE__);                                               \
    }                                                                      \
  } while (0)

#define CHECK_EQ(actual, expected)                                         \
  do {                                                                     \
    auto check_actual_ = (actual);                                         \
    auto check_expected_ = (expected);                                    \
    ++g_checks;                                                            \
    if (!(check_actual_ == check_expected_)) {                             \
      ++g_failures;                                                        \
      std::printf("  CHECK_EQ failed: %s != %s at %s:%d\n", #actual,       \
                  #expected, __FILE__, __LINE__);                          \
    }                                                                      \
  } while (0)

void ExpectOk(const AuditReport& report) {
  ++g_checks;
  if (!report.ok) {
    ++g_failures;
    std::printf("  expected audit OK, got %s: %s\n",
                ErrorCodeName(report.error), report.error_message.c_str());
  }
}

void ExpectError(const AuditReport& report, AuditError expected) {
  ++g_checks;
  if (report.error != expected) {
    ++g_failures;
    std::printf("  expected error %s, got %s: %s\n",
                ErrorCodeName(expected), ErrorCodeName(report.error),
                report.error_message.c_str());
  }
}

const LevelReport* FindLevel(const AuditReport& report,
                             const std::string& partition_name) {
  for (const LevelReport& level : report.levels) {
    if (level.partition_name == partition_name) {
      return &level;
    }
  }
  return nullptr;
}

const DescriptorInfo* FindDescriptor(const LevelReport& level,
                                     DescriptorTag tag,
                                     const std::string& name) {
  for (const DescriptorInfo& descriptor : level.descriptors) {
    if (descriptor.tag != tag) {
      continue;
    }
    const std::string& descriptor_name =
        tag == DescriptorTag::ChainPartition
            ? descriptor.chain.partition_name
        : tag == DescriptorTag::Hash ? descriptor.hash.partition_name
        : tag == DescriptorTag::Hashtree
              ? descriptor.hashtree.partition_name
              : tag == DescriptorTag::Property ? descriptor.property.key
                                               : descriptor.cmdline.cmdline;
    if (descriptor_name == name) {
      return &descriptor;
    }
  }
  return nullptr;
}

AuditOptions BaseOptions() {
  AuditOptions options;
  options.boot_state = BootState::Locked;
  options.verify_signature = MockSignatureVerifier;
  options.read_rollback_index =
      [](uint32_t, uint64_t* index) {
        if (index != nullptr) {
          *index = 0;
        }
        return true;
      };
  return options;
}

std::vector<uint8_t> BytesFromText(const char* text) {
  return std::vector<uint8_t>(text, text + std::strlen(text));
}

// ---------------------------------------------------------------------------
// SHA-256 self-check (validates the mock crypto harness)
// ---------------------------------------------------------------------------

void TestSha256KnownVectors() {
  CHECK_EQ(ToHex(Sha256::Hash(std::vector<uint8_t>{})),
           std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  const std::string abc = "abc";
  CHECK_EQ(ToHex(Sha256::Hash(reinterpret_cast<const uint8_t*>(abc.data()),
                              abc.size())),
           std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  const std::string long_message =
      "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  CHECK_EQ(ToHex(Sha256::Hash(
               reinterpret_cast<const uint8_t*>(long_message.data()),
               long_message.size())),
           std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
}

// ---------------------------------------------------------------------------
// Legal multi-level chain:
//   vbmeta(loc1, idx10, K0) -> vendor(loc2, idx20, K1)
//     -> system_ext(loc3, idx30, K2) -> product(loc4, idx40, K3)
// ---------------------------------------------------------------------------

struct LegalChain {
  std::vector<uint8_t> root;
  std::vector<uint8_t> k0 = MakeMockKey(0x1001);
  std::vector<uint8_t> k1 = MakeMockKey(0x1002);
  std::vector<uint8_t> k2 = MakeMockKey(0x1003);
  std::vector<uint8_t> k3 = MakeMockKey(0x1004);
  ChainImageRegistry registry;
  RollbackStore store;
};

LegalChain BuildLegalChain() {
  LegalChain chain;

  VbMetaBuilder product;
  product.RollbackLocation(4)
      .RollbackIndex(40)
      .SignWith(chain.k3)
      .AddHash("product", "sha256", 8192, FixtureBytes(0x31, 16),
               FixtureBytes(0x41, 32));
  chain.registry.Add("product", product.Build());

  VbMetaBuilder system_ext;
  system_ext.RollbackLocation(3)
      .RollbackIndex(30)
      .SignWith(chain.k2)
      .AddHashtree("system", "sha256", 1, 4096, 8192, 2048,
                   FixtureBytes(0x21, 32), FixtureBytes(0x22, 32))
      .AddChain("product", 4, chain.k3);
  chain.registry.Add("system_ext", system_ext.Build());

  VbMetaBuilder vendor;
  vendor.RollbackLocation(2)
      .RollbackIndex(20)
      .SignWith(chain.k1)
      .AddHash("boot", "sha256", 2048, std::vector<uint8_t>{},
               FixtureBytes(0x11, 32))
      .AddChain("system_ext", 3, chain.k2);
  chain.registry.Add("vendor", vendor.Build());

  VbMetaBuilder root;
  root.RollbackLocation(1)
      .RollbackIndex(10)
      .SignWith(chain.k0)
      .AddHash("init_boot", "sha256", 1024, FixtureBytes(0x01, 8),
               FixtureBytes(0x02, 32))
      .AddHashtree("system", "sha256", 1, 4096, 4096, 4096,
                   FixtureBytes(0x03, 32), FixtureBytes(0x04, 32))
      .AddChain("vendor", 2, chain.k1);
  chain.root = root.Build();

  chain.store.Set(1, 9);   // root index 10 >= 9
  chain.store.Set(2, 20);  // vendor index 20 == stored (monotonic equality)
  chain.store.Set(3, 25);  // system_ext index 30 >= 25
  chain.store.Set(4, 40);  // product index 40 == stored
  return chain;
}

AuditOptions ChainOptions(LegalChain& chain,
                          BootState boot_state = BootState::Locked,
                          uint32_t max_depth = 8) {
  AuditOptions options = BaseOptions();
  options.boot_state = boot_state;
  options.max_chain_depth = max_depth;
  options.load_chain_image = chain.registry.Loader();
  options.read_rollback_index = chain.store.Reader();
  options.expected_root_key = chain.k0.data();
  options.expected_root_key_size = chain.k0.size();
  return options;
}

void TestLegalMultiLevelChain() {
  LegalChain chain = BuildLegalChain();
  AuditOptions options = ChainOptions(chain);

  AuditReport report = AuditVbMeta(chain.root, options);
  ExpectOk(report);
  if (!report.ok) {
    return;
  }

  CHECK_EQ(report.levels.size(), static_cast<size_t>(4));
  const std::vector<uint32_t> expected_locations{1, 2, 3, 4};
  CHECK_EQ(report.used_rollback_locations, expected_locations);
  const std::vector<std::string> expected_path{
      "vbmeta", "vendor", "system_ext", "product"};
  CHECK_EQ(report.chain_path, expected_path);

  const LevelReport* root_level = FindLevel(report, "vbmeta");
  const LevelReport* vendor_level = FindLevel(report, "vendor");
  const LevelReport* system_level = FindLevel(report, "system_ext");
  const LevelReport* product_level = FindLevel(report, "product");
  CHECK(root_level != nullptr);
  CHECK(vendor_level != nullptr);
  CHECK(system_level != nullptr);
  CHECK(product_level != nullptr);

  CHECK_EQ(root_level->depth, 0u);
  CHECK_EQ(vendor_level->depth, 1u);
  CHECK_EQ(system_level->depth, 2u);
  CHECK_EQ(product_level->depth, 3u);

  CHECK_EQ(root_level->header.rollback_index, 10ULL);
  CHECK_EQ(vendor_level->header.rollback_index, 20ULL);
  CHECK_EQ(system_level->stored_rollback_index, 25ULL);
  CHECK_EQ(product_level->stored_rollback_index, 40ULL);
  CHECK(root_level->rollback_slot_present);

  const DescriptorInfo* vendor_chain =
      FindDescriptor(*root_level, DescriptorTag::ChainPartition, "vendor");
  CHECK(vendor_chain != nullptr);
  CHECK_EQ(vendor_chain->chain.rollback_location, 2u);
  CHECK_EQ(vendor_chain->chain.public_key, chain.k1);

  const DescriptorInfo* system_chain =
      FindDescriptor(*vendor_level, DescriptorTag::ChainPartition,
                     "system_ext");
  CHECK(system_chain != nullptr);
  CHECK_EQ(system_chain->chain.public_key, chain.k2);

  const DescriptorInfo* product_chain =
      FindDescriptor(*system_level, DescriptorTag::ChainPartition, "product");
  CHECK(product_chain != nullptr);
  CHECK_EQ(product_chain->chain.public_key, chain.k3);

  const DescriptorInfo* root_hashtree =
      FindDescriptor(*root_level, DescriptorTag::Hashtree, "system");
  CHECK(root_hashtree != nullptr);
  CHECK_EQ(root_hashtree->hashtree.root_digest.size(), 32u);
  CHECK_EQ(root_hashtree->hashtree.salt.size(), 32u);

  const DescriptorInfo* product_hash =
      FindDescriptor(*product_level, DescriptorTag::Hash, "product");
  CHECK(product_hash != nullptr);
  CHECK_EQ(product_hash->hash.digest, FixtureBytes(0x41, 32));
}

// ---------------------------------------------------------------------------
// LOCKED boot state rejects disable flags
// ---------------------------------------------------------------------------

std::vector<uint8_t> BuildFlaggedRoot(uint32_t flags,
                                       const std::vector<uint8_t>& key) {
  VbMetaBuilder builder;
  builder.RollbackLocation(1)
      .RollbackIndex(0)
      .Flags(flags)
      .SignWith(key)
      .AddHash("boot", "sha256", 1024, {}, FixtureBytes(0x09, 32));
  return builder.Build();
}

void TestLockedDisableFlagsBlocked() {
  const std::vector<uint8_t> key = MakeMockKey(0x2001);
  AuditOptions locked = BaseOptions();
  locked.expected_root_key = key.data();
  locked.expected_root_key_size = key.size();

  AuditReport disabled =
      AuditVbMeta(BuildFlaggedRoot(static_cast<uint32_t>(
                                      VbMetaFlag::VerificationDisabled),
                                  key),
                  locked);
  ExpectError(disabled, AuditError::LockedVerificationDisabled);

  AuditReport hashtree_disabled =
      AuditVbMeta(BuildFlaggedRoot(static_cast<uint32_t>(
                                      VbMetaFlag::HashtreeDisabled),
                                  key),
                  locked);
  ExpectError(hashtree_disabled, AuditError::LockedHashtreeDisabled);

  AuditReport both = AuditVbMeta(
      BuildFlaggedRoot(
          static_cast<uint32_t>(VbMetaFlag::VerificationDisabled) |
              static_cast<uint32_t>(VbMetaFlag::HashtreeDisabled),
          key),
      locked);
  ExpectError(both, AuditError::LockedVerificationDisabled);

  // UNLOCKED state allows the same metadata (policy is boot-state driven).
  AuditOptions unlocked = BaseOptions();
  unlocked.boot_state = BootState::Unlocked;
  unlocked.expected_root_key = key.data();
  unlocked.expected_root_key_size = key.size();
  AuditReport unlocked_report =
      AuditVbMeta(BuildFlaggedRoot(static_cast<uint32_t>(
                                      VbMetaFlag::VerificationDisabled),
                                  key),
                  unlocked);
  ExpectOk(unlocked_report);
  if (unlocked_report.ok) {
    CHECK_EQ(unlocked_report.levels.size(), static_cast<size_t>(1));
    CHECK_EQ(unlocked_report.levels[0].header.flags,
             static_cast<uint32_t>(VbMetaFlag::VerificationDisabled));
  }

  // A disable flag inside a chained child is also intercepted under LOCKED.
  LegalChain chain = BuildLegalChain();
  VbMetaBuilder flagged_vendor;
  flagged_vendor.RollbackLocation(2)
      .RollbackIndex(20)
      .Flags(static_cast<uint32_t>(VbMetaFlag::HashtreeDisabled))
      .SignWith(chain.k1)
      .AddHash("boot", "sha256", 2048, {}, FixtureBytes(0x11, 32))
      .AddChain("system_ext", 3, chain.k2);
  chain.registry.Add("vendor", flagged_vendor.Build());
  AuditReport child_flag = AuditVbMeta(chain.root, ChainOptions(chain));
  ExpectError(child_flag, AuditError::LockedHashtreeDisabled);
  const std::vector<std::string> flagged_path{"vbmeta", "vendor"};
  CHECK_EQ(child_flag.chain_path, flagged_path);
}

// ---------------------------------------------------------------------------
// Rollback slot conflicts, duplicate and invalid locations
// ---------------------------------------------------------------------------

void TestRollbackSlotConflicts() {
  const std::vector<uint8_t> key = MakeMockKey(0x3001);

  // Root rollback index below the monotonic stored value.
  RollbackStore store;
  store.Set(1, 10);
  AuditOptions options = BaseOptions();
  options.read_rollback_index = store.Reader();
  options.expected_root_key = key.data();
  options.expected_root_key_size = key.size();
  VbMetaBuilder low_root;
  low_root.RollbackLocation(1).RollbackIndex(5).SignWith(key)
      .AddHash("boot", "sha256", 512, {}, FixtureBytes(0x0a, 32));
  AuditReport root_low = AuditVbMeta(low_root.Build(), options);
  ExpectError(root_low, AuditError::RollbackIndexTooLow);

  // Chain level rollback index below its slot value.
  LegalChain chain = BuildLegalChain();
  chain.store.Set(2, 99);  // vendor carries index 20 in slot 2
  AuditReport chain_low = AuditVbMeta(chain.root, ChainOptions(chain));
  ExpectError(chain_low, AuditError::RollbackIndexTooLow);
  const std::vector<std::string> low_path{"vbmeta", "vendor"};
  CHECK_EQ(chain_low.chain_path, low_path);

  // Duplicate location: root slot 1 reused by a chain descriptor.
  const std::vector<uint8_t> dup_key = MakeMockKey(0x3002);
  ChainImageRegistry dup_registry;
  VbMetaBuilder dup_vendor;
  dup_vendor.RollbackLocation(1).RollbackIndex(7).SignWith(dup_key)
      .AddHash("boot", "sha256", 512, {}, FixtureBytes(0x0b, 32));
  dup_registry.Add("vendor", dup_vendor.Build());
  RollbackStore dup_store;
  dup_store.Set(1, 0);
  AuditOptions dup_options = BaseOptions();
  dup_options.load_chain_image = dup_registry.Loader();
  dup_options.read_rollback_index = dup_store.Reader();
  const std::vector<uint8_t> root_key = MakeMockKey(0x3003);
  dup_options.expected_root_key = root_key.data();
  dup_options.expected_root_key_size = root_key.size();
  VbMetaBuilder dup_root;
  dup_root.RollbackLocation(1).RollbackIndex(1).SignWith(root_key)
      .AddChain("vendor", 1, dup_key);
  AuditReport dup_report = AuditVbMeta(dup_root.Build(), dup_options);
  ExpectError(dup_report, AuditError::DuplicateRollbackLocation);

  // Invalid root locations: 0 and 32/33 are outside [1, 31].
  for (uint32_t bad_location : {0u, 32u, 33u}) {
    VbMetaBuilder bad;
    bad.RollbackLocation(bad_location).RollbackIndex(1).SignWith(key)
        .AddHash("boot", "sha256", 512, {}, FixtureBytes(0x0c, 32));
    AuditReport bad_report = AuditVbMeta(bad.Build(), options);
    ExpectError(bad_report, AuditError::RollbackLocationInvalid);
  }

  // Invalid chain descriptor location 32 is rejected before loading.
  VbMetaBuilder bad_chain_root;
  bad_chain_root.RollbackLocation(1).RollbackIndex(1).SignWith(root_key)
      .AddChain("vendor", 32, dup_key);
  AuditReport bad_chain = AuditVbMeta(bad_chain_root.Build(), dup_options);
  ExpectError(bad_chain, AuditError::RollbackLocationInvalid);
}

// ---------------------------------------------------------------------------
// Cyclic chain references
// ---------------------------------------------------------------------------

void TestChainCycleBlocking() {
  const std::vector<uint8_t> k_root = MakeMockKey(0x4000);
  const std::vector<uint8_t> k_a = MakeMockKey(0x4001);
  const std::vector<uint8_t> k_b = MakeMockKey(0x4002);

  ChainImageRegistry registry;
  RollbackStore store;
  for (uint32_t location = 1; location <= 6; ++location) {
    store.Set(location, 0);
  }

  VbMetaBuilder image_a;
  image_a.RollbackLocation(2).RollbackIndex(10).SignWith(k_a)
      .AddChain("b", 3, k_b);
  registry.Add("a", image_a.Build());

  VbMetaBuilder image_b;
  image_b.RollbackLocation(3).RollbackIndex(11).SignWith(k_b)
      .AddChain("a", 4, k_a);
  registry.Add("b", image_b.Build());

  VbMetaBuilder root;
  root.RollbackLocation(1).RollbackIndex(1).SignWith(k_root)
      .AddChain("a", 2, k_a);

  AuditOptions options = BaseOptions();
  options.load_chain_image = registry.Loader();
  options.read_rollback_index = store.Reader();
  options.expected_root_key = k_root.data();
  options.expected_root_key_size = k_root.size();

  AuditReport cycle = AuditVbMeta(root.Build(), options);
  ExpectError(cycle, AuditError::ChainCycleDetected);
  const std::vector<std::string> cycle_path{"vbmeta", "a", "b"};
  CHECK_EQ(cycle.chain_path, cycle_path);

  // Direct self-reference.
  const std::vector<uint8_t> k_self = MakeMockKey(0x4003);
  ChainImageRegistry self_registry;
  VbMetaBuilder self_image;
  self_image.RollbackLocation(2).RollbackIndex(1).SignWith(k_self)
      .AddChain("self", 3, k_self);
  self_registry.Add("self", self_image.Build());

  VbMetaBuilder self_root;
  self_root.RollbackLocation(1).RollbackIndex(1).SignWith(k_root)
      .AddChain("self", 2, k_self);
  AuditOptions self_options = BaseOptions();
  self_options.load_chain_image = self_registry.Loader();
  self_options.read_rollback_index = store.Reader();
  self_options.expected_root_key = k_root.data();
  self_options.expected_root_key_size = k_root.size();
  AuditReport self_cycle = AuditVbMeta(self_root.Build(), self_options);
  ExpectError(self_cycle, AuditError::ChainCycleDetected);
  const std::vector<std::string> self_path{"vbmeta", "self"};
  CHECK_EQ(self_cycle.chain_path, self_path);
}

// ---------------------------------------------------------------------------
// Nesting depth limit
// ---------------------------------------------------------------------------

void TestChainDepthLimit() {
  const std::vector<uint8_t> k0 = MakeMockKey(0x5000);
  const std::vector<uint8_t> k1 = MakeMockKey(0x5001);
  const std::vector<uint8_t> k2 = MakeMockKey(0x5002);
  const std::vector<uint8_t> k3 = MakeMockKey(0x5003);
  const std::vector<uint8_t> k4 = MakeMockKey(0x5004);

  ChainImageRegistry registry;
  RollbackStore store;
  for (uint32_t location = 1; location <= 5; ++location) {
    store.Set(location, 0);
  }

  VbMetaBuilder c4;
  c4.RollbackLocation(5).RollbackIndex(50).SignWith(k4)
      .AddHash("leaf", "sha256", 128, {}, FixtureBytes(0x54, 32));
  registry.Add("c4", c4.Build());

  VbMetaBuilder c3;
  c3.RollbackLocation(4).RollbackIndex(40).SignWith(k3)
      .AddChain("c4", 5, k4);
  registry.Add("c3", c3.Build());

  VbMetaBuilder c2;
  c2.RollbackLocation(3).RollbackIndex(30).SignWith(k2)
      .AddChain("c3", 4, k3);
  registry.Add("c2", c2.Build());

  VbMetaBuilder c1;
  c1.RollbackLocation(2).RollbackIndex(20).SignWith(k1)
      .AddChain("c2", 3, k2);
  registry.Add("c1", c1.Build());

  VbMetaBuilder root;
  root.RollbackLocation(1).RollbackIndex(10).SignWith(k0)
      .AddChain("c1", 2, k1);
  const std::vector<uint8_t> root_image = root.Build();

  AuditOptions limited = BaseOptions();
  limited.max_chain_depth = 2;
  limited.load_chain_image = registry.Loader();
  limited.read_rollback_index = store.Reader();
  limited.expected_root_key = k0.data();
  limited.expected_root_key_size = k0.size();
  AuditReport too_deep = AuditVbMeta(root_image, limited);
  ExpectError(too_deep, AuditError::ChainDepthExceeded);
  const std::vector<std::string> depth_path{"vbmeta", "c1", "c2"};
  CHECK_EQ(too_deep.chain_path, depth_path);

  AuditOptions allowed = limited;
  allowed.max_chain_depth = 4;
  AuditReport full = AuditVbMeta(root_image, allowed);
  ExpectOk(full);
  CHECK_EQ(full.levels.size(), static_cast<size_t>(5));
}

// ---------------------------------------------------------------------------
// Chain public key exact pinning
// ---------------------------------------------------------------------------

void TestChainKeyMismatch() {
  const std::vector<uint8_t> k_root = MakeMockKey(0x6000);
  const std::vector<uint8_t> k_vendor = MakeMockKey(0x6001);
  const std::vector<uint8_t> k_expected = MakeMockKey(0x6002);

  ChainImageRegistry registry;
  RollbackStore store;
  store.Set(1, 0);
  store.Set(2, 0);

  VbMetaBuilder vendor;
  vendor.RollbackLocation(2).RollbackIndex(3).SignWith(k_vendor)
      .AddHash("boot", "sha256", 512, {}, FixtureBytes(0x61, 32));
  registry.Add("vendor", vendor.Build());

  VbMetaBuilder root;
  root.RollbackLocation(1).RollbackIndex(1).SignWith(k_root)
      .AddChain("vendor", 2, k_expected);  // wrong expected key

  AuditOptions options = BaseOptions();
  options.load_chain_image = registry.Loader();
  options.read_rollback_index = store.Reader();
  options.expected_root_key = k_root.data();
  options.expected_root_key_size = k_root.size();

  AuditReport report = AuditVbMeta(root.Build(), options);
  ExpectError(report, AuditError::ChainKeyMismatch);
  const std::vector<std::string> mismatch_path{"vbmeta", "vendor"};
  CHECK_EQ(report.chain_path, mismatch_path);
}

// ---------------------------------------------------------------------------
// Signature callback contract and tamper detection
// ---------------------------------------------------------------------------

void TestSignatureCallback() {
  const std::vector<uint8_t> key = MakeMockKey(0x7001);
  VbMetaBuilder builder;
  builder.RollbackLocation(1).RollbackIndex(1).SignWith(key)
      .AddHash("boot", "sha256", 512, FixtureBytes(0x70, 4),
               FixtureBytes(0x71, 32));
  const std::vector<uint8_t> image = builder.Build();
  const VbMetaBuilder::Layout& layout = builder.layout();

  bool callback_called = false;
  size_t captured_signed_size = 0;
  SignatureVerifyCallback capturing =
      [&](const SignatureRequest& request) {
        callback_called = true;
        captured_signed_size = request.signed_data.size;
        CHECK(request.public_key.size == key.size());
        CHECK(request.hash.size == 32u);
        CHECK(request.signature.size == 32u);
        CHECK(request.algorithm == AlgorithmType::Sha256Rsa2048);
        return MockSignatureVerifier(request);
      };

  AuditOptions options = BaseOptions();
  options.verify_signature = capturing;
  options.expected_root_key = key.data();
  options.expected_root_key_size = key.size();
  AuditReport report = AuditVbMeta(image, options);
  ExpectOk(report);
  CHECK(callback_called);
  CHECK_EQ(captured_signed_size,
           static_cast<size_t>(256) + layout.aux_size);

  // Callback rejection propagates.
  AuditOptions rejecting = BaseOptions();
  rejecting.verify_signature = [](const SignatureRequest&) { return false; };
  AuditReport rejected = AuditVbMeta(image, rejecting);
  ExpectError(rejected, AuditError::SignatureVerificationFailed);

  // Missing callback for a signed image.
  AuditOptions missing = BaseOptions();
  missing.verify_signature = nullptr;
  AuditReport no_callback = AuditVbMeta(image, missing);
  ExpectError(no_callback, AuditError::SignatureVerifierMissing);

  // Callback exceptions are contained.
  AuditOptions throwing = BaseOptions();
  throwing.verify_signature = [](const SignatureRequest&) -> bool {
    throw std::runtime_error("crypto backend unavailable");
  };
  AuditReport threw = AuditVbMeta(image, throwing);
  ExpectError(threw, AuditError::CallbackError);

  // Tampering with descriptor bytes invalidates the signed data.
  std::vector<uint8_t> tampered = image;
  tampered[layout.aux_offset] ^= 0x01;
  AuditReport tampered_report = AuditVbMeta(tampered, BaseOptions());
  ExpectError(tampered_report, AuditError::SignatureVerificationFailed);

  // Tampering with an authentication-region byte (public key) breaks the
  // mock signature binding as well.
  std::vector<uint8_t> key_tampered = image;
  key_tampered[256 + 64] ^= 0x80;  // public key region starts at auth+64
  AuditReport key_tamper_report = AuditVbMeta(key_tampered, BaseOptions());
  ExpectError(key_tamper_report, AuditError::SignatureVerificationFailed);

  // Null/empty input.
  AuditReport null_report = AuditVbMeta(nullptr, 0, BaseOptions());
  ExpectError(null_report, AuditError::NullData);
  AuditReport empty_report = AuditVbMeta(std::vector<uint8_t>{}, BaseOptions());
  ExpectError(empty_report, AuditError::NullData);
}

// ---------------------------------------------------------------------------
// Header strict validation
// ---------------------------------------------------------------------------

std::vector<uint8_t> ValidHeaderImage() {
  const std::vector<uint8_t> key = MakeMockKey(0x8001);
  VbMetaBuilder builder;
  builder.RollbackLocation(1).RollbackIndex(1).SignWith(key)
      .AddHash("boot", "sha256", 512, {}, FixtureBytes(0x81, 32));
  return builder.Build();
}

void TestHeaderValidation() {
  const std::vector<uint8_t> base = ValidHeaderImage();
  AuditOptions options = BaseOptions();

  {
    std::vector<uint8_t> truncated(base.begin(), base.begin() + 200);
    ExpectError(AuditVbMeta(truncated, options), AuditError::ImageTooShort);
  }
  {
    std::vector<uint8_t> bad_magic = base;
    bad_magic[0] = 'X';
    ExpectError(AuditVbMeta(bad_magic, options), AuditError::BadMagic);
  }
  {
    std::vector<uint8_t> bad_major = base;
    PutBe32(&bad_major, 4, 2);
    ExpectError(AuditVbMeta(bad_major, options),
                AuditError::UnsupportedVersion);
  }
  {
    std::vector<uint8_t> bad_minor = base;
    PutBe32(&bad_minor, 8, 1);
    ExpectError(AuditVbMeta(bad_minor, options),
                AuditError::UnsupportedVersion);
  }
  {
    std::vector<uint8_t> misaligned_auth = base;
    PutBe64(&misaligned_auth, 12, 100);
    ExpectError(AuditVbMeta(misaligned_auth, options),
                AuditError::BlockSizeNotAligned);
  }
  {
    std::vector<uint8_t> misaligned_aux = base;
    PutBe64(&misaligned_aux, 20, 100);
    ExpectError(AuditVbMeta(misaligned_aux, options),
                AuditError::BlockSizeNotAligned);
  }
  {
    std::vector<uint8_t> overflow = base;
    PutBe64(&overflow, 12, 0xFFFFFFFFFFFFFFC0ULL);  // 64-aligned
    PutBe64(&overflow, 20, 64);
    ExpectError(AuditVbMeta(overflow, options),
                AuditError::BlockSizeOverflow);
  }
  {
    std::vector<uint8_t> too_large = base;
    PutBe64(&too_large, 20, 0x1000);  // declared aux bigger than stream
    ExpectError(AuditVbMeta(too_large, options), AuditError::ImageTooShort);
  }
  {
    std::vector<uint8_t> bad_alg = base;
    PutBe32(&bad_alg, 28, 99);
    ExpectError(AuditVbMeta(bad_alg, options), AuditError::BadAlgorithmType);
  }
  {
    std::vector<uint8_t> bad_flags = base;
    PutBe32(&bad_flags, 120, 0x4);
    ExpectError(AuditVbMeta(bad_flags, options), AuditError::BadFlags);
  }
  {
    std::vector<uint8_t> bad_hash_offset = base;
    PutBe64(&bad_hash_offset, 32, 999999);
    ExpectError(AuditVbMeta(bad_hash_offset, options),
                AuditError::HeaderFieldOutOfBounds);
  }
  {
    std::vector<uint8_t> dirty_reserved = base;
    dirty_reserved[176] = 0x01;
    ExpectError(AuditVbMeta(dirty_reserved, options),
                AuditError::HeaderFieldOutOfBounds);
  }
  {
    std::vector<uint8_t> bad_release = base;
    std::fill(bad_release.begin() + 128, bad_release.begin() + 176,
              static_cast<uint8_t>('A'));
    ExpectError(AuditVbMeta(bad_release, options),
                AuditError::HeaderFieldOutOfBounds);
  }
}

// ---------------------------------------------------------------------------
// Hashtree salt/root-digest bounds
// ---------------------------------------------------------------------------

void TestHashtreeBounds() {
  const std::vector<uint8_t> key = MakeMockKey(0x9001);
  AuditOptions options = BaseOptions();
  options.expected_root_key = key.data();
  options.expected_root_key_size = key.size();

  // Declared salt length escapes the descriptor.
  {
    std::vector<uint8_t> body;
    AppendBe64(&body, static_cast<uint64_t>(DescriptorTag::Hashtree));
    AppendBe32(&body, 1);
    AppendBe64(&body, 4096);
    AppendBe64(&body, 4096);
    AppendBe64(&body, 2048);
    AppendFixedString(&body, "sha256", 64);
    AppendFixedString(&body, "system", 32);
    AppendBe64(&body, 0x10000);  // salt_len=65536 with no salt bytes
    std::vector<uint8_t> descriptor;
    AppendBe64(&descriptor, body.size());
    descriptor.insert(descriptor.end(), body.begin(), body.end());
    VbMetaBuilder builder;
    builder.RollbackLocation(1).RollbackIndex(1).SignWith(key)
        .SetRawDescriptorBlob(descriptor);
    ExpectError(AuditVbMeta(builder.Build(), options),
                AuditError::HashtreeBounds);
  }

  // Root digest length inconsistent with sha256 (20 bytes instead of 32).
  {
    VbMetaBuilder builder;
    builder.RollbackLocation(1).RollbackIndex(1).SignWith(key)
        .AddHashtree("system", "sha256", 1, 4096, 4096, 4096,
                     FixtureBytes(0x91, 32), FixtureBytes(0x92, 20));
    ExpectError(AuditVbMeta(builder.Build(), options),
                AuditError::HashtreeBounds);
  }

  // Declared root digest length escapes the descriptor.
  {
    std::vector<uint8_t> body;
    AppendBe64(&body, static_cast<uint64_t>(DescriptorTag::Hashtree));
    AppendBe32(&body, 1);
    AppendBe64(&body, 4096);
    AppendBe64(&body, 4096);
    AppendBe64(&body, 4096);
    AppendFixedString(&body, "sha256", 64);
    AppendFixedString(&body, "system", 32);
    AppendBe64(&body, 32);
    const std::vector<uint8_t> root_digest_fixture = FixtureBytes(0x93, 32);
    body.insert(body.end(), root_digest_fixture.begin(),
                root_digest_fixture.end());
    AppendBe64(&body, 0x10000);  // root_digest_len huge, no digest bytes
    std::vector<uint8_t> descriptor;
    AppendBe64(&descriptor, body.size());
    descriptor.insert(descriptor.end(), body.begin(), body.end());
    VbMetaBuilder builder;
    builder.RollbackLocation(1).RollbackIndex(1).SignWith(key)
        .SetRawDescriptorBlob(descriptor);
    ExpectError(AuditVbMeta(builder.Build(), options),
                AuditError::HashtreeBounds);
  }

  // Valid sha512-sized root digest with sha512 algorithm name parses.
  {
    VbMetaBuilder builder;
    builder.RollbackLocation(1).RollbackIndex(1).SignWith(key)
        .AddHashtree("system", "sha512", 1, 8192, 8192, 8192,
                     FixtureBytes(0x94, 64), FixtureBytes(0x95, 64));
    // Mock signature scheme only covers sha256 header algorithms; use an
    // accepting callback to isolate descriptor parsing.
    AuditOptions structural = options;
    structural.verify_signature = AcceptAllVerifier;
    ExpectOk(AuditVbMeta(builder.Build(), structural));
  }
}

// ---------------------------------------------------------------------------
// Malformed descriptor framing and trailing padding
// ---------------------------------------------------------------------------

void TestDescriptorPaddingAndFraming() {
  const std::vector<uint8_t> key = MakeMockKey(0xa001);
  AuditOptions structural = BaseOptions();
  structural.verify_signature = AcceptAllVerifier;
  structural.expected_root_key = key.data();
  structural.expected_root_key_size = key.size();

  // Descriptor declares extra trailing bytes inside its own length.
  {
    std::vector<uint8_t> chain =
        SerializeChainDescriptor("vendor", 2, key);
    const uint64_t old_following =
        (static_cast<uint64_t>(chain[0]) << 56) |
        (static_cast<uint64_t>(chain[1]) << 48) |
        (static_cast<uint64_t>(chain[2]) << 40) |
        (static_cast<uint64_t>(chain[3]) << 32) |
        (static_cast<uint64_t>(chain[4]) << 24) |
        (static_cast<uint64_t>(chain[5]) << 16) |
        (static_cast<uint64_t>(chain[6]) << 8) |
        static_cast<uint64_t>(chain[7]);
    chain.insert(chain.end(), 4, 0);
    PutBe64(&chain, 0, old_following + 4);
    VbMetaBuilder builder;
    builder.RollbackLocation(1).RollbackIndex(1).SignWith(key)
        .SetRawDescriptorBlob(chain);
    ExpectError(AuditVbMeta(builder.Build(), structural),
                AuditError::MalformedDescriptor);
  }

  // Non-zero garbage in auxiliary block tail padding.
  {
    VbMetaBuilder builder;
    builder.RollbackLocation(1).RollbackIndex(1).SignWith(key)
        .AddHash("boot", "sha256", 512, {}, FixtureBytes(0xa1, 32));
    std::vector<uint8_t> image = builder.Build();
    const VbMetaBuilder::Layout& layout = builder.layout();
    CHECK(layout.aux_size > layout.descriptors_size);
    image[layout.aux_offset + layout.descriptors_size] = 0x7f;
    ExpectError(AuditVbMeta(image, structural),
                AuditError::DescriptorPaddingInvalid);
  }

  // Descriptor length overruns the descriptor region.
  {
    std::vector<uint8_t> truncated;
    AppendBe64(&truncated, 100000);  // num_bytes_following
    AppendBe64(&truncated, static_cast<uint64_t>(DescriptorTag::ChainPartition));
    VbMetaBuilder builder;
    builder.RollbackLocation(1).RollbackIndex(1).SignWith(key)
        .SetRawDescriptorBlob(truncated);
    ExpectError(AuditVbMeta(builder.Build(), structural),
                AuditError::DescriptorTruncated);
  }

  // Unknown descriptor tag.
  {
    std::vector<uint8_t> unknown;
    AppendBe64(&unknown, 8);  // following = tag only
    AppendBe64(&unknown, 9);    // unsupported tag
    VbMetaBuilder builder;
    builder.RollbackLocation(1).RollbackIndex(1).SignWith(key)
        .SetRawDescriptorBlob(unknown);
    ExpectError(AuditVbMeta(builder.Build(), structural),
                AuditError::UnknownDescriptorTag);
  }

  // Descriptor region itself escapes the auxiliary block.
  {
    VbMetaBuilder builder;
    builder.RollbackLocation(1).RollbackIndex(1).SignWith(key)
        .AddHash("boot", "sha256", 512, {}, FixtureBytes(0xa2, 32));
    std::vector<uint8_t> image = builder.Build();
    PutBe64(&image, 96, 0);   // descriptors_offset
    PutBe64(&image, 104, 0xFFFF);  // descriptors_size far beyond aux
    ExpectError(AuditVbMeta(image, structural),
                AuditError::DescriptorRegionOutOfBounds);
  }
}

// ---------------------------------------------------------------------------
// Algorithm NONE and property/cmdline descriptors
// ---------------------------------------------------------------------------

void TestNoneAlgorithmAndOtherDescriptors() {
  AuditOptions options = BaseOptions();

  VbMetaBuilder unsigned_builder;
  unsigned_builder.Algorithm(AlgorithmType::None)
      .RollbackLocation(1)
      .RollbackIndex(0)
      .AddHash("boot", "sha256", 512, {}, FixtureBytes(0xb0, 32));
  AuditReport unsigned_report =
      AuditVbMeta(unsigned_builder.Build(), options);
  ExpectOk(unsigned_report);
  CHECK_EQ(unsigned_report.levels.size(), static_cast<size_t>(1));
  CHECK_EQ(unsigned_report.levels[0].header.algorithm,
           AlgorithmType::None);

  const std::vector<uint8_t> key = MakeMockKey(0xb001);
  VbMetaBuilder rich;
  rich.RollbackLocation(1)
      .RollbackIndex(2)
      .SignWith(key)
      .AddProperty("ro.boot.verifiedbootstate",
                   BytesFromText("green"))
      .AddCmdline(0, "console=ttyS0 androidboot.verifiedbootstate=green")
      .AddHash("boot", "sha256", 512, {}, FixtureBytes(0xb1, 32));
  AuditOptions rich_options = options;
  rich_options.expected_root_key = key.data();
  rich_options.expected_root_key_size = key.size();
  AuditReport rich_report = AuditVbMeta(rich.Build(), rich_options);
  ExpectOk(rich_report);
  const LevelReport& level = rich_report.levels[0];
  const DescriptorInfo* property =
      FindDescriptor(level, DescriptorTag::Property,
                     "ro.boot.verifiedbootstate");
  CHECK(property != nullptr);
  if (property != nullptr) {
    CHECK_EQ(property->property.value, BytesFromText("green"));
  }
  const DescriptorInfo* cmdline =
      FindDescriptor(level, DescriptorTag::KernelCmdline,
                     "console=ttyS0 androidboot.verifiedbootstate=green");
  CHECK(cmdline != nullptr);
}

void TestMissingRollbackReaderDefaultsToZero() {
  const std::vector<uint8_t> key = MakeMockKey(0xc001);
  VbMetaBuilder builder;
  builder.RollbackLocation(7).RollbackIndex(123).SignWith(key)
      .AddHash("boot", "sha256", 512, {}, FixtureBytes(0xc1, 32));

  AuditOptions options = BaseOptions();
  options.read_rollback_index = nullptr;  // no tamper-resistant store wired
  options.expected_root_key = key.data();
  options.expected_root_key_size = key.size();
  AuditReport report = AuditVbMeta(builder.Build(), options);
  ExpectOk(report);
  CHECK(!report.levels[0].rollback_slot_present);
  CHECK_EQ(report.levels[0].stored_rollback_index, 0ULL);
  CHECK_EQ(report.used_rollback_locations, std::vector<uint32_t>{7});
}

#define RUN_CASE(name)                                       \
  do {                                                       \
    std::printf("[ RUN  ] %s\n", #name);                    \
    g_checks = 0;                                            \
    g_failures = 0;                                          \
    name();                                                  \
    if (g_failures != 0) {                                   \
      std::printf("[ FAIL ] %s (%d failed checks)\n", #name, g_failures); \
      g_total_failures += g_failures;                        \
    } else {                                                 \
      std::printf("[ PASS ] %s (%d checks)\n", #name, g_checks); \
    }                                                        \
  } while (0)

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  RUN_CASE(TestSha256KnownVectors);
  RUN_CASE(TestLegalMultiLevelChain);
  RUN_CASE(TestLockedDisableFlagsBlocked);
  RUN_CASE(TestRollbackSlotConflicts);
  RUN_CASE(TestChainCycleBlocking);
  RUN_CASE(TestChainDepthLimit);
  RUN_CASE(TestChainKeyMismatch);
  RUN_CASE(TestSignatureCallback);
  RUN_CASE(TestHeaderValidation);
  RUN_CASE(TestHashtreeBounds);
  RUN_CASE(TestDescriptorPaddingAndFraming);
  RUN_CASE(TestNoneAlgorithmAndOtherDescriptors);
  RUN_CASE(TestMissingRollbackReaderDefaultsToZero);

  if (g_total_failures != 0) {
    std::printf("\nAVB audit tests FAILED: %d check(s) failed\n",
                g_total_failures);
    return 1;
  }
  std::printf("\nAll AVB audit unit tests passed.\n");
  return 0;
}
