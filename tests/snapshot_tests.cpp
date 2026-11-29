#include <map>
#include <vector>

#include "cca_verify/snapshot_verifier.h"
#include "test_framework.h"
#include "test_support.h"

namespace cca_test {

using cca_verify::Hipas;
using cca_verify::Pas;
using cca_verify::RealmDescriptor;
using cca_verify::RecDescriptor;
using cca_verify::Ripas;
using cca_verify::Snapshot;
using cca_verify::SnapshotVerifier;
using cca_verify::VerificationError;

namespace {

constexpr uint32_t kIpaBits = 40;
constexpr int kLevels = 4;

// Physical memory partition for the two realms.
constexpr uint64_t kRealm0Base = 0x10000000ULL;
constexpr uint64_t kRealm1Base = 0x20000000ULL;
constexpr uint64_t kNsBase = 0x80000000ULL;

struct Fixture {
  FakePhysMemory mem;
  cca_verify::Gpt gpt;
  Snapshot snapshot;
  std::vector<RealmDescriptor> realms;
  std::vector<RecDescriptor> recs[2];
  std::vector<std::vector<uint64_t>> aux[2];
  RttBuilder* rtt[2] = {nullptr, nullptr};
};

void BuildTwoRealmFixture(Fixture& f) {
  f.snapshot.gpt = &f.gpt;
  f.realms.resize(2);
  for (int r = 0; r < 2; ++r) {
    const uint64_t base = r == 0 ? kRealm0Base : kRealm1Base;
    const uint64_t rd_pa = base;
    const uint64_t rtt_pa = base + 0x1000ULL;
    f.gpt.Set(rd_pa, Pas::kRealm);
    f.gpt.Set(rtt_pa, Pas::kRealm);

    f.aux[r].resize(2);
    f.aux[r][0] = {base + 0x3000ULL};
    f.aux[r][1] = {base + 0x4000ULL, base + 0x5000ULL};
    f.recs[r].resize(2);
    for (uint32_t i = 0; i < 2; ++i) {
      const uint64_t rec_pa = base + 0x6000ULL +
                              static_cast<uint64_t>(i) * 0x1000ULL;
      f.gpt.Set(rec_pa, Pas::kRealm);
      for (uint64_t aux : f.aux[r][i]) {
        f.gpt.Set(aux, Pas::kRealm);
      }
      f.recs[r][i].rec_pa = rec_pa;
      f.recs[r][i].mpidr = static_cast<uint64_t>(i);
      f.recs[r][i].aux_pas = f.aux[r][i].data();
      f.recs[r][i].aux_count =
          static_cast<uint32_t>(f.aux[r][i].size());
    }

    auto* builder = new RttBuilder(&f.mem, &f.gpt, rtt_pa, kIpaBits,
                                   kLevels, base + 0x100000ULL);
    f.rtt[r] = builder;

    RealmDescriptor& rd = f.realms[static_cast<size_t>(r)];
    rd.rd_pa = rd_pa;
    rd.state = cca_verify::RealmState::kActive;
    rd.vmid = static_cast<uint32_t>(r + 1);
    rd.ipa_bits = kIpaBits;
    rd.rtt_base = rtt_pa;
    rd.rtt_num_start = kLevels;
    rd.hash_algo = 1;
    rd.flags = 0;
    rd.rec_count = 2;
    rd.recs = f.recs[r].data();
  }
  f.snapshot.realms = f.realms;

  // Realm 0: protected page mappings (PAS_REALM data granules).
  f.gpt.Set(kRealm0Base + 0x10000ULL, Pas::kRealm);
  f.gpt.Set(kRealm0Base + 0x11000ULL, Pas::kRealm);
  f.rtt[0]->MapLeaf(0x00000000ULL, kRealm0Base + 0x10000ULL,
                    Hipas::kAssigned, Ripas::kRam);
  f.rtt[0]->MapLeaf(0x00001000ULL, kRealm0Base + 0x11000ULL,
                    Hipas::kAssigned, Ripas::kRam);
  // A 2 MiB protected block mapping at L2.
  f.gpt.Set(kRealm0Base + 0x200000ULL, Pas::kRealm);
  f.rtt[0]->MapBlock(0x00200000ULL, 2, kRealm0Base + 0x200000ULL,
                     Hipas::kAssigned, Ripas::kRam);
  // Unprotected half maps NS granules only.
  const uint64_t unprotected_base = 1ULL << (kIpaBits - 1);
  f.gpt.Set(kNsBase, Pas::kNs);
  f.gpt.Set(kNsBase + 0x1000ULL, Pas::kNs);
  f.rtt[0]->MapLeaf(unprotected_base, kNsBase, Hipas::kAssigned,
                    Ripas::kEmpty);
  f.rtt[0]->MapLeaf(unprotected_base + 0x1000ULL, kNsBase + 0x1000ULL,
                    Hipas::kAssigned, Ripas::kEmpty);

  // Realm 1: a single protected mapping with its own granule.
  f.gpt.Set(kRealm1Base + 0x10000ULL, Pas::kRealm);
  f.rtt[1]->MapLeaf(0x00000000ULL, kRealm1Base + 0x10000ULL,
                    Hipas::kAssigned, Ripas::kRam);
}

VerificationError VerifyFixture(Fixture& f) {
  SnapshotVerifier verifier(f.snapshot, f.mem.reader());
  return verifier.Verify();
}

}  // namespace

TEST_FN(HappyPathTwoRealms) {
  Fixture f;
  BuildTwoRealmFixture(f);
  VerificationError err = VerifyFixture(f);
  CHECK(err.ok());
  if (!err.ok()) {
    std::cerr << err.message << "\n";
  }
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(DuplicateVmidRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  f.realms[1].vmid = f.realms[0].vmid;
  f.snapshot.realms = f.realms;
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(VerificationError::Code::kVmidDuplicate));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(CrossRealmGranuleReuseRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  // Realm 1's protected data points at a granule already used by realm 0.
  const uint64_t stolen_pa = kRealm0Base + 0x10000ULL;
  f.rtt[1]->MapLeaf(0x00002000ULL, stolen_pa, Hipas::kAssigned,
                    Ripas::kRam);
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(VerificationError::Code::kGranuleReuse));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(MetadataNotRealmPasRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  // Demote realm 0's RD granule to PAS_NS.
  f.gpt.Set(kRealm0Base, Pas::kNs);
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(VerificationError::Code::kPasNotRealm));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(ProtectedIpaMappingNsPageRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  // Replace realm 0 first data mapping with an NS granule.
  f.gpt.Set(kNsBase + 0x2000ULL, Pas::kNs);
  f.rtt[0]->MapLeaf(0x00000000ULL, kNsBase + 0x2000ULL,
                    Hipas::kAssigned, Ripas::kRam);
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(
               err.code),
           static_cast<int>(
               VerificationError::Code::kProtectedTargetsNonRealm));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(UnprotectedIpaMappingRealmPageRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  const uint64_t unprotected_base = 1ULL << (kIpaBits - 1);
  f.rtt[0]->MapLeaf(unprotected_base, kRealm0Base + 0x11000ULL,
                    Hipas::kAssigned, Ripas::kEmpty);
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(
               err.code),
           static_cast<int>(
               VerificationError::Code::kUnprotectedTargetsNonNs));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(UnprotectedRipasRamRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  const uint64_t unprotected_base = 1ULL << (kIpaBits - 1);
  f.rtt[0]->MapLeaf(unprotected_base + 0x2000ULL, kNsBase + 0x3000ULL,
                    Hipas::kAssigned, Ripas::kRam);
  f.gpt.Set(kNsBase + 0x3000ULL, Pas::kNs);
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(
               VerificationError::Code::kUnprotectedRipasRam));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(ProtectedAliasSamePaRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  // Second IPA in realm 0 aliases the first mapping's PA.
  f.rtt[0]->MapLeaf(0x00003000ULL, kRealm0Base + 0x10000ULL,
                    Hipas::kAssigned, Ripas::kRam);
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(VerificationError::Code::kProtectedAlias));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(MetadataMappedAsGuestDataRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  // Map a REC granule as protected guest data in the same realm.
  const uint64_t rec_pa = f.recs[0][0].rec_pa;
  f.rtt[0]->MapLeaf(0x00004000ULL, rec_pa, Hipas::kAssigned,
                    Ripas::kRam);
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(
               VerificationError::Code::kMetadataMappedAsData));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(RttChildNotRealmRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  // A table descriptor pointing at a brand-new granule that was never
  // delegated to PAS_REALM must be rejected during the walk.
  const uint64_t rogue_rtt = 0x60000000ULL;
  f.mem.AllocPage(rogue_rtt);
  f.gpt.Set(rogue_rtt, Pas::kNs);
  // Reach the L1 table that owns IPA range [0, 512 MiB) (root slot 0),
  // then plant a rogue table descriptor in an unused L1 slot.
  const uint64_t root_pa = f.realms[0].rtt_base;
  uint64_t l1_raw = f.mem.ReadEntry(root_pa, 0);
  cca_verify::RttEntry l1_entry;
  CHECK(cca_verify::RttDecode(l1_raw, &l1_entry));
  f.mem.WriteEntry(l1_entry.out_pa, 10,
                   cca_verify::RttMakeTable(rogue_rtt));
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(
               VerificationError::Code::kRttChildNotRealm));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(ReservedBitEntryRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  const uint64_t bad_raw =
      cca_verify::RttMakeLeaf(kRealm0Base + 0x12000ULL,
                              Hipas::kAssigned, Ripas::kRam) |
      (1ULL << 55);
  f.gpt.Set(kRealm0Base + 0x12000ULL, Pas::kRealm);
  f.rtt[0]->MapRaw(0x00005000ULL, bad_raw);
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(VerificationError::Code::kRttBadEntry));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(IpaOutOfRangeRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  // Install a valid leaf in the last root-table slot, whose IPA base
  // (511 * 512 GiB) lies beyond the 40-bit (1 TiB) IPA space.
  const uint64_t root_pa = f.realms[0].rtt_base;
  f.gpt.Set(kNsBase + 0x4000ULL, Pas::kNs);
  f.mem.WriteEntry(root_pa, 511,
                   cca_verify::RttMakeLeaf(kNsBase + 0x4000ULL,
                                           Hipas::kAssigned,
                                           Ripas::kEmpty));
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(VerificationError::Code::kIpaOutOfRange));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(BadIpaBitsRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  f.realms[0].ipa_bits = 24;
  f.snapshot.realms = f.realms;
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(err.code),
           static_cast<int>(VerificationError::Code::kBadIpaBits));
  delete f.rtt[0];
  delete f.rtt[1];
}

TEST_FN(ThreeLevelRtt32BitIpaAccepted) {
  FakePhysMemory mem;
  cca_verify::Gpt gpt;
  const uint64_t rd_pa = 0x30000000ULL;
  const uint64_t rtt_pa = 0x30001000ULL;
  const uint64_t data_pa = 0x30010000ULL;
  gpt.Set(rd_pa, Pas::kRealm);
  gpt.Set(rtt_pa, Pas::kRealm);
  gpt.Set(data_pa, Pas::kRealm);

  RttBuilder builder(&mem, &gpt, rtt_pa, 32, 3, 0x300100000ULL);
  builder.MapLeaf(0x00000000ULL, data_pa, Hipas::kAssigned, Ripas::kRam);

  RealmDescriptor rd;
  rd.rd_pa = rd_pa;
  rd.state = cca_verify::RealmState::kActive;
  rd.vmid = 7;
  rd.ipa_bits = 32;
  rd.rtt_base = rtt_pa;
  rd.rtt_num_start = 3;
  Snapshot snap{&gpt, {rd}};
  SnapshotVerifier verifier(snap, mem.reader());
  VerificationError err = verifier.Verify();
  CHECK(err.ok());
  if (!err.ok()) {
    std::cerr << err.message << "\n";
  }
}

TEST_FN(MisalignedBlockTargetRejected) {
  Fixture f;
  BuildTwoRealmFixture(f);
  // 2 MiB block whose target PA is only 4 KiB aligned.
  f.gpt.Set(kRealm0Base + 0x401000ULL, Pas::kRealm);
  f.rtt[0]->MapBlock(0x00400000ULL, 2, kRealm0Base + 0x401000ULL,
                     Hipas::kAssigned, Ripas::kRam);
  VerificationError err = VerifyFixture(f);
  CHECK(!err.ok());
  CHECK_EQ(static_cast<int>(
               err.code),
           static_cast<int>(
               VerificationError::Code::kRttBadBlockAlignment));
  delete f.rtt[0];
  delete f.rtt[1];
}

}  // namespace cca_test
