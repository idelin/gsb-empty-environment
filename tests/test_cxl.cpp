// SPDX-License-Identifier: MIT
//
// Unit tests for the CXL 3.0 HDM decoder library.
//
// Coverage:
//   * fold/unfold algebra for all 8 interleave ways x all 7 granularities
//   * independent div/mod reference cross-check (no bit tricks)
//   * HPA -> DPA -> HPA identity for massive random address sets
//   * decoder register rules: alignment, IG/IW, commit ordering, lock, overlap
//   * transactional commit rollback and injected hardware failures
//   * multi-level topology routing (CFMWS -> HB -> Switch -> Endpoint)
//   * cascaded switches and route-by-route comparison with the reference
//   * DPA_SKIP chaining across decoders on one device
//   * endpoint hot removal
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "cxl/cxl.hpp"

namespace {

using cxl::u32;
using cxl::u64;

int g_failures = 0;
long long g_checks = 0;

void check_impl(bool ok, const char* expr, const char* file, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::cout << "FAIL " << file << ":" << line << "  " << expr << "\n";
    if (g_failures > 100) {
      std::cout << "too many failures, aborting\n";
      std::exit(1);
    }
  }
}

void check_status_impl(const cxl::Status& st, const char* expr, const char* file, int line) {
  ++g_checks;
  if (!st.ok()) {
    ++g_failures;
    std::cout << "FAIL " << file << ":" << line << "  " << expr << " -> " << cxl::to_string(st.code)
              << " (" << st.detail << ")\n";
  }
}

void check_errc_impl(cxl::Errc got, cxl::Errc want, const char* expr, const char* file, int line) {
  ++g_checks;
  if (got != want) {
    ++g_failures;
    std::cout << "FAIL " << file << ":" << line << "  " << expr << " -> got " << cxl::to_string(got)
              << " want " << cxl::to_string(want) << "\n";
  }
}

#define CHECK(x) check_impl((x), #x, __FILE__, __LINE__)
#define CHECK_OK(x) check_status_impl((x), #x, __FILE__, __LINE__)
#define CHECK_ERR(x, want) check_errc_impl((x).code, (want), #x, __FILE__, __LINE__)

constexpr u64 kMiB = 1024ull * 1024ull;
constexpr u64 kGiB = 1024ull * kMiB;
constexpr u64 kAlign = cxl::kDecoderAlign;

const u32 kGrans[7] = {256, 512, 1024, 2048, 4096, 8192, 16384};
const u32 kWays[8] = {1, 2, 3, 4, 6, 8, 12, 16};

// Independent reference folding: pure integer division and modulo only.
struct RefSplit {
  u32 slot;
  u64 offset;
};

RefSplit ref_split(u64 off, u32 ig, u32 iw) {
  const u64 granule = off / static_cast<u64>(ig);
  const u64 within = off % static_cast<u64>(ig);
  RefSplit r;
  r.slot = static_cast<u32>(granule % static_cast<u64>(iw));
  r.offset = (granule / static_cast<u64>(iw)) * static_cast<u64>(ig) + within;
  return r;
}

u64 ref_join(u64 slice_off, u32 slot, u32 ig, u32 iw) {
  const u64 packed = slice_off / static_cast<u64>(ig);
  const u64 within = slice_off % static_cast<u64>(ig);
  const u64 granule = packed * static_cast<u64>(iw) + static_cast<u64>(slot);
  return granule * static_cast<u64>(ig) + within;
}

// ---------------------------------------------------------------------------
// 1. Fold / unfold algebra and independent cross-check
// ---------------------------------------------------------------------------
void test_interleave_algebra() {
  std::mt19937_64 rng(0xC01D3C0FFEEull);
  for (u32 iw : kWays) {
    for (u32 ig : kGrans) {
      // Dense small range: every granule index.
      for (u64 x = 0; x < 4096; ++x) {
        const cxl::Fold f = cxl::fold_granule(x, iw);
        CHECK(f.slot == x % static_cast<u64>(iw));
        CHECK(f.packed == x / static_cast<u64>(iw));
        CHECK(cxl::unfold_granule(f.packed, f.slot, iw) == x);

        const u64 off = x * static_cast<u64>(ig) + (x % 7ull);
        const cxl::Split s = cxl::split_offset(off, ig, iw);
        const RefSplit r = ref_split(off, ig, iw);
        CHECK(s.slot == r.slot);
        CHECK(s.offset == r.offset);
        CHECK(cxl::join_offset(s.offset, s.slot, ig, iw) == off);
        CHECK(ref_join(s.offset, s.slot, ig, iw) == off);
      }
      // Sparse wide range: 64-bit addressing.
      for (int i = 0; i < 2000; ++i) {
        const u64 x = rng() & ((1ull << 50) - 1ull);
        const cxl::Fold f = cxl::fold_granule(x, iw);
        CHECK(f.slot == x % static_cast<u64>(iw));
        CHECK(cxl::unfold_granule(f.packed, f.slot, iw) == x);
        const u64 off = x * static_cast<u64>(ig) + (rng() % static_cast<u64>(ig));
        const cxl::Split s = cxl::split_offset(off, ig, iw);
        const RefSplit r = ref_split(off, ig, iw);
        CHECK(s.slot == r.slot);
        CHECK(s.offset == r.offset);
        CHECK(cxl::join_offset(s.offset, s.slot, ig, iw) == off);
      }
    }
  }
}

// 2. Bijection / coverage: every (slot, packed) pair appears exactly once and
//    packed values fill [0, n/iw).
void test_coverage() {
  for (u32 iw : kWays) {
    const u64 n = 4096;
    std::set<std::pair<u32, u64>> seen;
    for (u64 x = 0; x < n; ++x) {
      const cxl::Fold f = cxl::fold_granule(x, iw);
      seen.insert({f.slot, f.packed});
      CHECK(f.slot < iw);
      CHECK(f.packed == x / static_cast<u64>(iw));
    }
    CHECK(seen.size() == static_cast<std::size_t>(n));
    u64 total = 0;
    for (u32 slot = 0; slot < iw; ++slot) {
      const u64 c = cxl::granule_count_for_slot(n, slot, iw);
      const u64 base = n / static_cast<u64>(iw);
      CHECK(c == base || c == base + 1ull);
      total += c;
    }
    CHECK(total == n);
    // Modulo-3 families must cycle the low-order ways in natural order.
    if (iw == 3u || iw == 6u || iw == 12u) {
      for (u64 x = 0; x < iw; ++x) {
        CHECK(cxl::fold_granule(x, iw).slot == static_cast<u32>(x));
      }
    }
  }
}

// 3. Decoder-window translation with DPA_SKIP, all IW x IG, massive random.
void test_window_translation() {
  std::mt19937_64 rng(0x5EED1234ull);
  constexpr u64 kLoopsPerConfig = 4000;
  for (u32 iw : kWays) {
    for (u32 ig : kGrans) {
      const u64 size = static_cast<u64>(iw) * kAlign;
      const u64 base = 0x2000ull * kAlign;
      const u64 skip = kAlign;
      for (u64 i = 0; i < kLoopsPerConfig; ++i) {
        const u64 off = rng() % size;
        const u64 hpa = base + off;
        cxl::WindowForward fwd;
        CHECK(cxl::forward_window(base, size, ig, iw, skip, hpa, fwd));

        // Independent reference.
        const RefSplit r = ref_split(off, ig, iw);
        CHECK(fwd.slot == r.slot);
        CHECK(fwd.dpa == skip + r.offset);

        // Reverse: DPA -> window offset -> HPA.
        u64 back = 0;
        CHECK(cxl::reverse_window(base, size, ig, iw, skip, fwd.dpa, fwd.slot, back));
        CHECK(back == hpa);
        CHECK(ref_join(fwd.dpa - skip, fwd.slot, ig, iw) == off);
      }
      // Out-of-window/half-open boundary checks.
      cxl::WindowForward tmp;
      CHECK(!cxl::forward_window(base, size, ig, iw, skip, base - 1, tmp));
      CHECK(!cxl::forward_window(base, size, ig, iw, skip, base + size, tmp));
      u64 h = 0;
      CHECK(!cxl::reverse_window(base, size, ig, iw, skip, skip - 1, 0, h));
    }
  }
}

// 3b. Partial last interleave round: a window whose granule count is not a
// multiple of IW must still round-trip every valid granule and reject DPAs
// that do not exist on their target.
void test_partial_round() {
  const u32 ig = 16384;
  const u64 size = 256ull * kMiB;  // 16384 granules, not divisible by 3/6/12
  const u64 granules = size / static_cast<u64>(ig);
  for (u32 iw : {3u, 6u, 12u}) {
    u64 counted = 0;
    for (u32 slot = 0; slot < iw; ++slot) {
      counted += cxl::granule_count_for_slot(granules, slot, iw);
    }
    CHECK(counted == granules);
    for (u64 x = 0; x < granules; ++x) {
      const u64 hpa = x * static_cast<u64>(ig) + (x % static_cast<u64>(ig));
      cxl::WindowForward fwd;
      CHECK(cxl::forward_window(0, size, ig, iw, 0, hpa, fwd));
      CHECK(fwd.slot == static_cast<u32>(x % static_cast<u64>(iw)));
      u64 back = 0;
      CHECK(cxl::reverse_window(0, size, ig, iw, 0, fwd.dpa, fwd.slot, back));
      CHECK(back == hpa);
    }
    // One granule past the end must be rejected.
    cxl::WindowForward fwd;
    CHECK(!cxl::forward_window(0, size, ig, iw, 0, size, fwd));
    u64 back = 0;
    CHECK(!cxl::reverse_window(0, size, ig, iw, 0, (granules / iw + 1ull) * ig, 0, back));
  }
}

// 3c. Explicit modulo-3 cycle table.
void test_mod3_cycle_table() {
  const u32 ig = 256;
  for (u32 iw : {3u, 6u, 12u}) {
    const u64 size = static_cast<u64>(iw) * 4ull * kAlign;
    for (u32 k = 0; k < 3u * iw; ++k) {
      const u64 hpa = static_cast<u64>(k) * ig;
      cxl::WindowForward fwd;
      CHECK(cxl::forward_window(0, size, ig, iw, 0, hpa, fwd));
      CHECK(fwd.slot == k % iw);
      CHECK(fwd.dpa == (static_cast<u64>(k) / static_cast<u64>(iw)) * ig);
    }
  }
}

// 3d. No two HPAs inside one window may collide on (target, DPA).
void test_injectivity() {
  std::mt19937_64 rng(0x13572468ull);
  for (u32 iw : kWays) {
    for (u32 ig : kGrans) {
      const u64 size = static_cast<u64>(iw) * kAlign;
      std::set<std::pair<u32, u64>> seen;
      const u64 max_x = size / static_cast<u64>(ig);
      for (u64 x = 0; x < max_x && x < 6000; ++x) {
        const u64 off = x * static_cast<u64>(ig) + (rng() % static_cast<u64>(ig));
        cxl::WindowForward fwd;
        CHECK(cxl::forward_window(0, size, ig, iw, 0, off, fwd));
        const auto key = std::make_pair(fwd.slot, fwd.dpa);
        CHECK(seen.insert(key).second);
      }
    }
  }
}

// ---------------------------------------------------------------------------
// 4. Single HDM decoder register rules
// ---------------------------------------------------------------------------
cxl::DecoderConfig make_cfg(u64 base, u64 size, u32 ig, u32 iw, u64 skip,
                            std::vector<u32> targets) {
  cxl::DecoderConfig c;
  c.base = base;
  c.size = size;
  c.ig = ig;
  c.iw = iw;
  c.dpa_skip = skip;
  c.targets = std::move(targets);
  return c;
}

void test_decoder_registers() {
  cxl::HdmDecoder d;
  CHECK_ERR(d.commit(), cxl::Errc::NotProgrammed);

  CHECK_ERR(d.program(make_cfg(kAlign + 1, kAlign, 256, 1, 0, {0})), cxl::Errc::UnalignedBase);
  CHECK_ERR(d.program(make_cfg(kAlign, kAlign + 1, 256, 1, 0, {0})), cxl::Errc::UnalignedSize);
  CHECK_ERR(d.program(make_cfg(kAlign, 0, 256, 1, 0, {0})), cxl::Errc::ZeroSize);
  CHECK_ERR(d.program(make_cfg(kAlign, kAlign, 128, 1, 0, {0})), cxl::Errc::InvalidGranularity);
  CHECK_ERR(d.program(make_cfg(kAlign, kAlign, 4096, 5, 0, {0, 1, 2, 3, 4})),
            cxl::Errc::InvalidInterleaveWays);
  CHECK_ERR(d.program(make_cfg(kAlign, kAlign, 256, 4, 0, {0, 1, 2})),
            cxl::Errc::TargetCountMismatch);
  CHECK_ERR(d.program(make_cfg(kAlign, kAlign, 256, 2, 0, {0, 0})), cxl::Errc::DuplicateTarget);

  // Valid program + commit.
  CHECK_OK(d.program(make_cfg(kAlign, kAlign, 256, 1, 0, {7})));
  CHECK(d.state() == cxl::HdmDecoder::State::Programmed);
  CHECK_OK(d.commit());
  CHECK(d.committed());
  CHECK(d.locked());
  CHECK_ERR(d.commit(), cxl::Errc::AlreadyCommitted);
  CHECK_ERR(d.program(make_cfg(kAlign, kAlign, 256, 1, 0, {7})), cxl::Errc::Locked);
  CHECK_OK(d.uncommit());
  CHECK(!d.locked());
  CHECK(d.state() == cxl::HdmDecoder::State::Programmed);
  CHECK_OK(d.program(make_cfg(2ull * kAlign, kAlign, 256, 1, 0, {8})));
  CHECK(d.config().base == 2ull * kAlign);

  // Injected hardware failure leaves the decoder untouched.
  d.inject_commit_failure();
  CHECK_ERR(d.commit(), cxl::Errc::CommitInjectedFailure);
  CHECK(d.state() == cxl::HdmDecoder::State::Programmed);
  CHECK_OK(d.commit());
}

// ---------------------------------------------------------------------------
// 5. DecoderSet ordering, overlap, lock, transactional rollback
// ---------------------------------------------------------------------------
void test_decoder_set_rules() {
  cxl::DecoderSet set(3);
  CHECK_OK(set.program(0, make_cfg(0, kAlign, 256, 1, 0, {1})));
  CHECK_OK(set.program(1, make_cfg(kAlign, kAlign, 256, 1, 0, {2})));
  CHECK_OK(set.program(2, make_cfg(2ull * kAlign, kAlign, 256, 1, 0, {3})));

  // Out-of-order commit is rejected.
  CHECK_ERR(set.commit(1), cxl::Errc::CommitOrderViolation);
  CHECK_ERR(set.commit(2), cxl::Errc::CommitOrderViolation);
  CHECK_OK(set.commit(0));
  CHECK_ERR(set.commit(2), cxl::Errc::CommitOrderViolation);
  CHECK_OK(set.commit(1));
  CHECK_OK(set.commit(2));

  // Reverse-order uncommit is enforced.
  CHECK_ERR(set.uncommit(0), cxl::Errc::UncommitOrderViolation);
  CHECK_ERR(set.uncommit(1), cxl::Errc::UncommitOrderViolation);
  CHECK_OK(set.uncommit(2));
  CHECK_OK(set.uncommit(1));
  CHECK_OK(set.uncommit(0));
  CHECK(set.highest_committed() == -1);

  // Overlapping committed windows are rejected.
  cxl::DecoderSet ov(2);
  CHECK_OK(ov.program(0, make_cfg(0, 4ull * kAlign, 256, 1, 0, {1})));
  CHECK_OK(ov.program(1, make_cfg(2ull * kAlign, 4ull * kAlign, 256, 1, 0, {2})));
  CHECK_OK(ov.commit(0));
  CHECK_ERR(ov.commit(1), cxl::Errc::Overlap);
  // Adjacent windows do not overlap.
  CHECK_OK(ov.program(1, make_cfg(4ull * kAlign, kAlign, 256, 1, 0, {2})));
  CHECK_OK(ov.commit(1));

  // Transactional commit rolls back earlier commits on failure.
  cxl::DecoderSet rb(3);
  CHECK_OK(rb.program(0, make_cfg(0, kAlign, 256, 1, 0, {1})));
  CHECK_OK(rb.program(1, make_cfg(kAlign, kAlign, 256, 1, 0, {2})));
  CHECK_OK(rb.program(2, make_cfg(2ull * kAlign, kAlign, 256, 1, 0, {3})));
  rb.at(2).inject_commit_failure();
  CHECK_ERR(rb.commit_all(), cxl::Errc::RolledBack);
  CHECK(rb.committed_count() == 0);
  CHECK(rb.at(0).state() == cxl::HdmDecoder::State::Programmed);
  CHECK(rb.at(1).state() == cxl::HdmDecoder::State::Programmed);
  // Retrying succeeds once the injected failure is consumed.
  CHECK_OK(rb.commit_all());
  CHECK(rb.committed_count() == 3);
}

// ---------------------------------------------------------------------------
// Topology A: CFMWS(8-way) -> 8 host bridges -> 8 switches (all IW) -> endpoints
// ---------------------------------------------------------------------------
struct TopoA {
  cxl::Engine engine;
  u32 cfwm = 0;
  std::vector<u32> endpoints;
};

constexpr u64 kRootBaseA = 0x1000ull * 0x1000000000ull;  // 16 TiB, 256 MiB aligned
constexpr u64 kHbSpanA = 12ull * kGiB;                   // 12 GiB per host bridge

TopoA build_topo_a() {
  TopoA t;
  std::vector<u32> hbs;
  hbs.reserve(8);
  for (u32 iw : kWays) {
    (void)iw;
    hbs.push_back(t.engine.add_node(cxl::NodeKind::HostBridge, "hb", 1));
  }

  u32 way_index = 0;
  for (u32 iw : kWays) {
    const u32 hb = hbs[way_index];
    const u32 sw = t.engine.add_node(cxl::NodeKind::Switch, "sw", 1);

    const u64 ep_size = kHbSpanA / static_cast<u64>(iw);
    std::vector<u32> eps;
    std::vector<u32> targets;
    for (u32 k = 0; k < iw; ++k) {
      const u32 ep = t.engine.add_node(cxl::NodeKind::Endpoint, "ep", 1, ep_size);
      const u32 ig = kGrans[(way_index + k) % 7u];
      CHECK_OK(t.engine.program(ep, 0, make_cfg(0, ep_size, ig, 1, 0, {ep})));
      eps.push_back(ep);
      targets.push_back(ep);
    }

    CHECK_OK(t.engine.program(sw, 0, make_cfg(0, kHbSpanA, kGrans[way_index % 7u], iw, 0, targets)));
    CHECK_OK(t.engine.program(hb, 0, make_cfg(0, kHbSpanA, 2048, 1, 0, {sw})));

    CHECK_OK(t.engine.commit_all(hb));
    CHECK_OK(t.engine.commit_all(sw));
    for (u32 ep : eps) {
      CHECK_OK(t.engine.commit_all(ep));
      t.endpoints.push_back(ep);
    }
    ++way_index;
  }

  t.cfwm = t.engine.add_cfwm("root", kRootBaseA, kHbSpanA * 8ull, 4096, 8, hbs);
  CHECK_OK(t.engine.validate());
  return t;
}

void test_topology_a_roundtrip() {
  TopoA t = build_topo_a();
  CHECK(t.endpoints.size() == 52u);
  CHECK_OK(t.engine.validate_dpa_chains());

  const u64 root_size = kHbSpanA * 8ull;
  std::mt19937_64 rng(0xABCDEF0123456789ull);
  constexpr u64 kIters = 120000;
  u64 ok_count = 0;
  for (u64 i = 0; i < kIters; ++i) {
    const u64 hpa = kRootBaseA + (rng() % root_size);
    cxl::Result<cxl::Translation> tr = t.engine.translate(hpa);
    CHECK(tr.ok());
    if (!tr.ok()) {
      continue;
    }
    ++ok_count;
    CHECK(tr.value.dpa < kHbSpanA);
    cxl::Result<cxl::ReverseTranslation> rv = t.engine.reverse(tr.value.device, tr.value.dpa);
    CHECK(rv.ok());
    if (rv.ok()) {
      CHECK(rv.value.hpa == hpa);
      // The reverse path must mirror the forward route exactly.
      CHECK(rv.value.path.size() == tr.value.path.size());
      if (rv.value.path.size() == tr.value.path.size()) {
        for (std::size_t h = 0; h < tr.value.path.size(); ++h) {
          CHECK(rv.value.path[h].via_cfwm == tr.value.path[h].via_cfwm);
          CHECK(rv.value.path[h].owner == tr.value.path[h].owner);
          CHECK(rv.value.path[h].slot == tr.value.path[h].slot);
        }
      }
    }
    // Path must start at the CFMWS and end at an endpoint decoder.
    CHECK(!tr.value.path.empty());
    CHECK(tr.value.path.front().via_cfwm);
    CHECK(tr.value.path.back().owner == tr.value.device);
    // Each hop's slot must equal (offset / IG) % IW for that decoder.
    u64 local = hpa;
    for (std::size_t h = 0; h < tr.value.path.size(); ++h) {
      const cxl::Hop& hop = tr.value.path[h];
      if (hop.via_cfwm) {
        const cxl::Cfwm& w = t.engine.cfwms()[static_cast<std::size_t>(hop.owner)];
        const u64 off = local - w.base;
        CHECK(hop.slot == static_cast<u32>((off / static_cast<u64>(w.ig)) % static_cast<u64>(w.iw)));
        const RefSplit r = ref_split(off, w.ig, w.iw);
        local = r.offset;
      } else {
        const cxl::Node& n = *t.engine.find_node(hop.owner);
        const cxl::DecoderConfig& c = n.decoders.at(hop.decoder).config();
        const u64 off = local - c.base;
        CHECK(hop.slot == static_cast<u32>((off / static_cast<u64>(c.ig)) % static_cast<u64>(c.iw)));
        const RefSplit r = ref_split(off, c.ig, c.iw);
        if (n.kind == cxl::NodeKind::Endpoint) {
          CHECK(c.dpa_skip + r.offset == tr.value.dpa);
        }
        local = r.offset;
      }
    }
  }
  CHECK(ok_count == kIters);
}

// ---------------------------------------------------------------------------
// Topology B: cascaded switches, full route comparison
// ---------------------------------------------------------------------------
struct TopoB {
  cxl::Engine engine;
  std::vector<u32> endpoints;
};

constexpr u64 kRootBaseB = 0x4000ull * 0x1000000000ull;

TopoB build_topo_b() {
  TopoB t;
  const u64 hb_span = 24ull * kGiB;
  const u64 sw_span = 12ull * kGiB;
  const u64 leaf_span = 6ull * kGiB;

  const u32 hb0 = t.engine.add_node(cxl::NodeKind::HostBridge, "hb0", 1);
  const u32 hb1 = t.engine.add_node(cxl::NodeKind::HostBridge, "hb1", 1);
  t.engine.add_cfwm("root", kRootBaseB, hb_span * 2ull, 2048, 2, {hb0, hb1});

  auto add_switch_branch = [&](u64 span, u32 iw, const char* name) {
    const u32 sw = t.engine.add_node(cxl::NodeKind::Switch, name, 1);
    const u64 ep_size = span / static_cast<u64>(iw);
    std::vector<u32> targets;
    for (u32 k = 0; k < iw; ++k) {
      const u32 ep = t.engine.add_node(cxl::NodeKind::Endpoint, "ep", 1, ep_size);
      CHECK_OK(t.engine.program(ep, 0, make_cfg(0, ep_size, kGrans[k % 7u], 1, 0, {ep})));
      CHECK_OK(t.engine.commit_all(ep));
      targets.push_back(ep);
      t.endpoints.push_back(ep);
    }
    CHECK_OK(t.engine.program(sw, 0, make_cfg(0, span, kGrans[iw % 7u], iw, 0, targets)));
    CHECK_OK(t.engine.commit_all(sw));
    return sw;
  };

  // hb0 -> swA(2) -> { swA0(3), swA1(6) }
  const u32 swA = t.engine.add_node(cxl::NodeKind::Switch, "swA", 1);
  const u32 swA0 = t.engine.add_node(cxl::NodeKind::Switch, "swA0", 1);
  const u32 swA1 = t.engine.add_node(cxl::NodeKind::Switch, "swA1", 1);
  {
    std::vector<u32> sub;
    sub.push_back(swA0);
    sub.push_back(swA1);
    CHECK_OK(t.engine.program(swA, 0, make_cfg(0, sw_span, 512, 2, 0, sub)));
    CHECK_OK(t.engine.commit_all(swA));
  }
  {
    const u32 n = 3;
    std::vector<u32> targets;
    for (u32 k = 0; k < n; ++k) {
      const u32 ep = t.engine.add_node(cxl::NodeKind::Endpoint, "epA0", 1, leaf_span / 3ull);
      CHECK_OK(t.engine.program(ep, 0, make_cfg(0, leaf_span / 3ull, kGrans[k], 1, 0, {ep})));
      CHECK_OK(t.engine.commit_all(ep));
      targets.push_back(ep);
      t.endpoints.push_back(ep);
    }
    CHECK_OK(t.engine.program(swA0, 0, make_cfg(0, leaf_span, 1024, 3, 0, targets)));
    CHECK_OK(t.engine.commit_all(swA0));
  }
  {
    const u32 n = 6;
    std::vector<u32> targets;
    for (u32 k = 0; k < n; ++k) {
      const u32 ep = t.engine.add_node(cxl::NodeKind::Endpoint, "epA1", 1, leaf_span / 6ull);
      CHECK_OK(t.engine.program(ep, 0, make_cfg(0, leaf_span / 6ull, kGrans[k % 7u], 1, 0, {ep})));
      CHECK_OK(t.engine.commit_all(ep));
      targets.push_back(ep);
      t.endpoints.push_back(ep);
    }
    CHECK_OK(t.engine.program(swA1, 0, make_cfg(0, leaf_span, 2048, 6, 0, targets)));
    CHECK_OK(t.engine.commit_all(swA1));
  }
  const u32 swB = add_switch_branch(sw_span, 8, "swB");
  CHECK_OK(t.engine.program(hb0, 0, make_cfg(0, hb_span, 4096, 2, 0, {swA, swB})));
  CHECK_OK(t.engine.commit_all(hb0));

  // hb1 -> swC(16), swD(12) via a 2-way host bridge decoder.
  {
    const u32 swC = add_switch_branch(sw_span, 16, "swC");
    const u32 swD = add_switch_branch(sw_span, 12, "swD");
    CHECK_OK(t.engine.program(hb1, 0, make_cfg(0, hb_span, 8192, 2, 0, {swC, swD})));
    CHECK_OK(t.engine.commit_all(hb1));
  }

  CHECK_OK(t.engine.validate());
  return t;
}

void test_topology_b_cascade() {
  TopoB t = build_topo_b();
  const u64 root_size = 48ull * kGiB;
  std::mt19937_64 rng(0x0BADCAFEull);
  constexpr u64 kIters = 60000;
  std::size_t max_depth = 0;
  for (u64 i = 0; i < kIters; ++i) {
    const u64 hpa = kRootBaseB + (rng() % root_size);
    cxl::Result<cxl::Translation> tr = t.engine.translate(hpa);
    CHECK(tr.ok());
    if (!tr.ok()) {
      continue;
    }
    if (tr.value.path.size() > max_depth) {
      max_depth = tr.value.path.size();
    }
    // Independent reconstruction of the whole route from the public topology.
    u64 local = hpa;
    bool matched = true;
    for (const cxl::Hop& hop : tr.value.path) {
      if (hop.via_cfwm) {
        const cxl::Cfwm& w = t.engine.cfwms()[static_cast<std::size_t>(hop.owner)];
        const RefSplit r = ref_split(local - w.base, w.ig, w.iw);
        if (r.slot != hop.slot) {
          matched = false;
        }
        local = r.offset;
      } else {
        const cxl::Node& n = *t.engine.find_node(hop.owner);
        const cxl::DecoderConfig& c = n.decoders.at(hop.decoder).config();
        const RefSplit r = ref_split(local - c.base, c.ig, c.iw);
        if (r.slot != hop.slot) {
          matched = false;
        }
        local = r.offset;
      }
    }
    CHECK(matched);
    cxl::Result<cxl::ReverseTranslation> rv = t.engine.reverse(tr.value.device, tr.value.dpa);
    CHECK(rv.ok());
    if (rv.ok()) {
      CHECK(rv.value.hpa == hpa);
    }
  }
  CHECK(max_depth >= 5u);  // CFMWS -> HB -> switch -> switch -> endpoint
}

// ---------------------------------------------------------------------------
// DPA_SKIP chaining on a single endpoint device
// ---------------------------------------------------------------------------
void test_dpa_skip_chain() {
  cxl::Engine e;
  const u32 hb = e.add_node(cxl::NodeKind::HostBridge, "hb", 1);
  const u32 ep = e.add_node(cxl::NodeKind::Endpoint, "ep", 2, 1024ull * kMiB);
  e.add_cfwm("root", 0x8000ull * kAlign, 1024ull * kMiB, 256, 1, {hb});

  CHECK_OK(e.program(hb, 0, make_cfg(0, 1024ull * kMiB, 4096, 1, 0, {ep})));
  CHECK_OK(e.commit_all(hb));
  CHECK_OK(e.program(ep, 0, make_cfg(0, 512ull * kMiB, 256, 1, 0, {ep})));
  CHECK_OK(e.commit_all(ep));
  CHECK_ERR(e.commit(ep, 1), cxl::Errc::NotProgrammed);
  CHECK_OK(e.program(ep, 1, make_cfg(512ull * kMiB, 512ull * kMiB, 512, 1, 512ull * kMiB, {ep})));
  CHECK_OK(e.commit_all(ep));
  CHECK_OK(e.validate_dpa_chains());

  // Round-trip across the two DPA windows.
  for (u64 dpa = 0; dpa < 1024ull * kMiB; dpa += 7ull * kMiB + 1ull) {
    cxl::Result<cxl::ReverseTranslation> rv = e.reverse(ep, dpa);
    CHECK(rv.ok());
    if (rv.ok()) {
      cxl::Result<cxl::Translation> tr = e.translate(rv.value.hpa);
      CHECK(tr.ok());
      if (tr.ok()) {
        CHECK(tr.value.device == ep);
        CHECK(tr.value.dpa == dpa);
      }
    }
  }

  // A gap in the DPA map must be rejected.
  CHECK_OK(e.uncommit_all(ep));
  CHECK_OK(e.program(ep, 1, make_cfg(512ull * kMiB, 512ull * kMiB, 512, 1, 768ull * kMiB, {ep})));
  CHECK_OK(e.commit_all(ep));
  CHECK_ERR(e.validate_dpa_chains(), cxl::Errc::DpaSkipViolation);

  // Overlapping DPA ranges must be rejected as well.
  CHECK_OK(e.uncommit_all(ep));
  CHECK_OK(e.program(ep, 1, make_cfg(512ull * kMiB, 512ull * kMiB, 512, 1, 256ull * kMiB, {ep})));
  CHECK_OK(e.commit_all(ep));
  CHECK_ERR(e.validate_dpa_chains(), cxl::Errc::DpaSkipViolation);
}

// ---------------------------------------------------------------------------
// Hot removal
// ---------------------------------------------------------------------------
void test_hot_remove() {
  TopoA t = build_topo_a();
  const u64 root_size = kHbSpanA * 8ull;
  std::mt19937_64 rng(0xFEEDFACEull);

  // Find an HPA that lands on a chosen endpoint.
  const u32 victim = t.endpoints[7];
  u64 hpa = 0;
  bool found = false;
  for (u64 i = 0; i < 200000 && !found; ++i) {
    const u64 cand = kRootBaseA + (rng() % root_size);
    cxl::Result<cxl::Translation> tr = t.engine.translate(cand);
    if (tr.ok() && tr.value.device == victim) {
      hpa = cand;
      found = true;
    }
  }
  CHECK(found);
  CHECK_OK(t.engine.hot_remove(victim));
  CHECK(!t.engine.find_node(victim)->present);
  CHECK_ERR(t.engine.translate(hpa), cxl::Errc::NoDecoder);
  CHECK_ERR(t.engine.hot_remove(victim), cxl::Errc::DeviceAbsent);

  // Restore and re-commit every node; the HPA works again.
  CHECK_OK(t.engine.restore(victim));
  CHECK_OK(t.engine.commit_all(victim));
  for (std::size_t i = 0; i < t.engine.nodes().size(); ++i) {
    const u32 id = static_cast<u32>(i);
    if (t.engine.find_node(id)->kind != cxl::NodeKind::Endpoint) {
      CHECK_OK(t.engine.commit_all(id));
    }
  }
  cxl::Result<cxl::Translation> tr = t.engine.translate(hpa);
  CHECK(tr.ok());
  if (tr.ok()) {
    CHECK(tr.value.device == victim);
  }
  CHECK_OK(t.engine.validate());
}

// ---------------------------------------------------------------------------
// Negative topology checks
// ---------------------------------------------------------------------------
void test_topology_validation() {
  {
    cxl::Engine e;
    const u32 hb = e.add_node(cxl::NodeKind::HostBridge, "hb", 1);
    const u32 ep = e.add_node(cxl::NodeKind::Endpoint, "ep", 1, kAlign);
    e.add_cfwm("root", 0, 2ull * kAlign, 4096, 1, {hb});
    CHECK_OK(e.program(hb, 0, make_cfg(0, 2ull * kAlign, 1024, 1, 0, {ep})));
    CHECK_OK(e.commit_all(hb));
    // Endpoint window larger than the parent slice.
    CHECK_OK(e.program(ep, 0, make_cfg(0, 4ull * kAlign, 256, 1, 0, {ep})));
    CHECK_OK(e.commit_all(ep));
    CHECK_ERR(e.validate(), cxl::Errc::InvalidTopology);
  }
  {
    cxl::Engine e;
    const u32 hb = e.add_node(cxl::NodeKind::HostBridge, "hb", 1);
    const u32 ep = e.add_node(cxl::NodeKind::Endpoint, "ep", 1, kAlign);
    e.add_cfwm("root", 0, 8ull * kAlign, 4096, 1, {hb});
    // Intermediate DPA_SKIP must be zero.
    CHECK_ERR(e.program(hb, 0, make_cfg(0, 8ull * kAlign, 1024, 1, kAlign, {ep})),
              cxl::Errc::InvalidTopology);
    // A decoder cannot target itself.
    CHECK_ERR(e.program(hb, 0, make_cfg(0, 8ull * kAlign, 1024, 1, 0, {hb})),
              cxl::Errc::InvalidTarget);
  }
  {
    cxl::Engine e;
    const u32 hb = e.add_node(cxl::NodeKind::HostBridge, "hb", 1);
    const u32 ep = e.add_node(cxl::NodeKind::Endpoint, "ep", 1, kAlign);
    e.add_cfwm("root", 0, 8ull * kAlign, 4096, 1, {hb});
    CHECK_ERR(e.program(hb, 0, make_cfg(0, 8ull * kAlign, 1024, 1, kAlign, {ep})),
              cxl::Errc::InvalidTopology);
    // Endpoint with a multi-way decoder is rejected.
    CHECK_ERR(e.program(ep, 0, make_cfg(0, kAlign, 256, 2, 0, {})), cxl::Errc::InvalidTopology);
  }
  {
    // Overlapping CFMWS root windows are rejected.
    cxl::Engine e;
    const u32 hb = e.add_node(cxl::NodeKind::HostBridge, "hb", 1);
    e.add_cfwm("a", 0, 8ull * kAlign, 4096, 1, {hb});
    e.add_cfwm("b", 4ull * kAlign, 8ull * kAlign, 4096, 1, {hb});
    CHECK_ERR(e.validate(), cxl::Errc::Overlap);
  }
}

// Engine-level transactional commit: decoder 1 fails after decoder 0 has been
// committed, so the whole node must roll back to "nothing committed".
void test_engine_commit_rollback() {
  cxl::Engine e;
  const u32 hb = e.add_node(cxl::NodeKind::HostBridge, "hb", 2);
  const u32 ep0 = e.add_node(cxl::NodeKind::Endpoint, "ep0", 1, kAlign);
  const u32 ep1 = e.add_node(cxl::NodeKind::Endpoint, "ep1", 1, kAlign);
  e.add_cfwm("root", 0, 2ull * kAlign, 256, 1, {hb});
  CHECK_OK(e.program(ep0, 0, make_cfg(0, kAlign, 256, 1, 0, {ep0})));
  CHECK_OK(e.program(ep1, 0, make_cfg(0, kAlign, 256, 1, 0, {ep1})));
  CHECK_OK(e.commit_all(ep0));
  CHECK_OK(e.commit_all(ep1));
  CHECK_OK(e.program(hb, 0, make_cfg(0, kAlign, 256, 1, 0, {ep0})));
  CHECK_OK(e.program(hb, 1, make_cfg(kAlign, kAlign, 256, 1, 0, {ep1})));

  e.inject_commit_failure(hb, 1);
  CHECK_ERR(e.commit_all(hb), cxl::Errc::RolledBack);
  CHECK(e.find_node(hb)->decoders.committed_count() == 0);
  CHECK(e.find_node(hb)->decoders.at(0).state() == cxl::HdmDecoder::State::Programmed);

  // Retry succeeds and the HPA routes again.
  CHECK_OK(e.commit_all(hb));
  CHECK(e.find_node(hb)->decoders.committed_count() == 2);
  CHECK_OK(e.validate());
  cxl::Result<cxl::Translation> tr = e.translate(kAlign);
  CHECK(tr.ok());
  if (tr.ok()) {
    CHECK(tr.value.device == ep1);
  }
}

}  // namespace

int main() {
  test_interleave_algebra();
  test_coverage();
  test_window_translation();
  test_partial_round();
  test_mod3_cycle_table();
  test_injectivity();
  test_decoder_registers();
  test_decoder_set_rules();
  test_topology_a_roundtrip();
  test_topology_b_cascade();
  test_dpa_skip_chain();
  test_hot_remove();
  test_topology_validation();
  test_engine_commit_rollback();

  std::cout << "checks: " << g_checks << ", failures: " << g_failures << "\n";
  if (g_failures == 0) {
    std::cout << "ALL TESTS PASSED\n";
    return 0;
  }
  std::cout << "TESTS FAILED\n";
  return 1;
}
