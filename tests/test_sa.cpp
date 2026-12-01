#include "test_framework.hpp"
#include "xfrm_audit/audit.hpp"

using namespace xfrm;

namespace {

SadEntry good_sa() {
  SadEntry sa;
  sa.id = 100;
  sa.reqid = 1;
  sa.spi = 0x100;
  sa.mode = Mode::TRANSPORT;
  sa.proto = SecProto::ESP;
  sa.dir = Dir::OUT;
  sa.src = Prefix::from_v4(0x0A000001u, 32);
  sa.dst = Prefix::from_v4(0x0A000002u, 32);
  sa.enc = EncAlg::AES_GCM;
  sa.auth = AuthAlg::NONE;
  sa.replay_window = 64;
  sa.esn = false;
  sa.soft_bytes = 1u << 20;
  sa.hard_bytes = 1u << 21;
  sa.soft_secs = 3600;
  sa.hard_secs = 7200;
  return sa;
}

Policy protect_with_tmpl(const SaTemplate& t) {
  Policy p;
  p.id = 1;
  p.dir = Dir::OUT;
  p.action = Action::PROTECT;
  p.priority = 100;
  p.src = Prefix::from_v4(0x0A000000u, 24);
  p.dst = Prefix::from_v4(0x0A010000u, 24);
  p.tmpl.push_back(t);
  return p;
}

SaTemplate good_tmpl() {
  SaTemplate t;
  t.reqid = 1;
  t.spi = 0x100;
  t.mode = Mode::TRANSPORT;
  t.proto = SecProto::ESP;
  return t;
}

bool has_cat(const std::vector<Finding>& fs, Category c) {
  for (const Finding& f : fs) {
    if (f.cat == c) {
      return true;
    }
  }
  return false;
}

std::size_t count_cat(const std::vector<Finding>& fs, Category c) {
  std::size_t n = 0;
  for (const Finding& f : fs) {
    if (f.cat == c) {
      ++n;
    }
  }
  return n;
}

}  // namespace

TEST(valid_config_has_no_findings) {
  AuditInput in;
  in.policies.push_back(protect_with_tmpl(good_tmpl()));
  // Mirrored IN policy so the direction-symmetry check is satisfied.
  Policy in_pol = protect_with_tmpl(good_tmpl());
  in_pol.id = 2;
  in_pol.dir = Dir::IN;
  std::swap(in_pol.src, in_pol.dst);
  in.policies.push_back(in_pol);
  in.sad.push_back(good_sa());
  const std::vector<Finding> fs = audit(in);
  CHECK(fs.empty());
}

TEST(missing_sad_entry_flagged) {
  AuditInput in;
  in.policies.push_back(protect_with_tmpl(good_tmpl()));
  const std::vector<Finding> fs = audit(in);
  CHECK(has_cat(fs, Category::SA_MISSING));
}

TEST(protect_without_template_flagged) {
  AuditInput in;
  Policy p;
  p.id = 7;
  p.action = Action::PROTECT;
  p.dir = Dir::OUT;
  in.policies.push_back(p);
  const std::vector<Finding> fs = audit(in);
  CHECK(has_cat(fs, Category::SA_MISSING));
}

TEST(weak_crypto_detected) {
  auto weak_count = [](EncAlg e, AuthAlg a) {
    AuditInput in;
    SadEntry sa = good_sa();
    sa.enc = e;
    sa.auth = a;
    in.sad.push_back(sa);
    return count_cat(audit(in), Category::WEAK_CRYPTO);
  };
  CHECK(weak_count(EncAlg::NONE, AuthAlg::SHA256) >= 1);   // NULL encryption
  CHECK(weak_count(EncAlg::DES, AuthAlg::SHA256) >= 1);    // DES
  CHECK(weak_count(EncAlg::DES3, AuthAlg::SHA256) >= 1);   // 3DES
  CHECK(weak_count(EncAlg::AES_GCM, AuthAlg::MD5) >= 1);   // MD5
  CHECK(weak_count(EncAlg::AES_GCM, AuthAlg::SHA1_96) >= 1);  // SHA1-96
  CHECK(weak_count(EncAlg::AES_CBC, AuthAlg::NONE) >= 1);  // non-AEAD, no auth
  CHECK(weak_count(EncAlg::AES_CBC, AuthAlg::SHA256) == 0);
  CHECK(weak_count(EncAlg::AES_GCM, AuthAlg::NONE) == 0);
}

TEST(replay_window_enforced) {
  auto replay_findings = [](std::uint32_t w, bool esn) {
    AuditInput in;
    SadEntry sa = good_sa();
    sa.replay_window = w;
    sa.esn = esn;
    in.sad.push_back(sa);
    return count_cat(audit(in), Category::REPLAY);
  };
  CHECK(replay_findings(0, false) >= 1);    // anti-replay off
  CHECK(replay_findings(32, false) >= 1);   // below minimum 64
  CHECK(replay_findings(64, false) == 0);
  CHECK(replay_findings(0x80000000u, false) >= 1);  // > 31-bit space without ESN
  CHECK(replay_findings(0x80000000u, true) == 0);   // ok with ESN
}

TEST(lifetime_rules) {
  auto lifetime_findings = [](std::uint64_t sb, std::uint64_t hb,
                              std::uint64_t ss, std::uint64_t hs) {
    AuditInput in;
    SadEntry sa = good_sa();
    sa.soft_bytes = sb;
    sa.hard_bytes = hb;
    sa.soft_secs = ss;
    sa.hard_secs = hs;
    in.sad.push_back(sa);
    return count_cat(audit(in), Category::LIFETIME);
  };
  CHECK(lifetime_findings(100, 200, 100, 200) == 0);
  CHECK(lifetime_findings(200, 200, 100, 200) >= 1);   // soft == hard
  CHECK(lifetime_findings(300, 200, 100, 200) >= 1);   // soft > hard
  CHECK(lifetime_findings(100, kInf, 100, 200) >= 1);  // infinite hard bytes
  CHECK(lifetime_findings(100, 200, 100, kInf) >= 1);  // infinite hard time
}

TEST(esn_pairing_inconsistency) {
  AuditInput in;
  SadEntry out_sa = good_sa();
  out_sa.id = 1;
  out_sa.dir = Dir::OUT;
  out_sa.esn = true;
  SadEntry in_sa = good_sa();
  in_sa.id = 2;
  in_sa.dir = Dir::IN;
  in_sa.esn = false;
  in.sad.push_back(out_sa);
  in.sad.push_back(in_sa);
  CHECK(has_cat(audit(in), Category::REPLAY));

  in.sad[1].esn = true;
  CHECK(!has_cat(audit(in), Category::REPLAY));
}

TEST(tunnel_endpoint_mismatch_flagged) {
  AuditInput in;
  SaTemplate t = good_tmpl();
  t.mode = Mode::TUNNEL;
  t.tunnel_src = Prefix::from_v4(0x0A000001u, 32);
  t.tunnel_dst = Prefix::from_v4(0x0A000009u, 32);  // differs from SAD dst
  in.policies.push_back(protect_with_tmpl(t));
  SadEntry sa = good_sa();
  sa.mode = Mode::TUNNEL;
  in.sad.push_back(sa);
  const std::vector<Finding> fs = audit(in);
  CHECK(has_cat(fs, Category::SA_MISMATCH));
}
