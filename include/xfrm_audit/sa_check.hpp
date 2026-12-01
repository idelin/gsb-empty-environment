#pragma once

#include <string>
#include <vector>

#include "xfrm_audit/model.hpp"

namespace xfrm {

namespace detail {

inline bool tmpl_matches_sa(const SaTemplate& t, const SadEntry& sa) {
  if (t.reqid != sa.reqid || t.mode != sa.mode || t.proto != sa.proto) {
    return false;
  }
  if (t.spi != 0 && t.spi != sa.spi) {
    return false;
  }
  return true;
}

}  // namespace detail

// Cryptographic and anti-replay policy checks for a single SAD entry.
inline void check_sa_crypto(const SadEntry& sa, const AuditOptions& opts,
                            std::vector<Finding>& out) {
  auto emit = [&](Severity sev, Category cat, const std::string& msg) {
    Finding f;
    f.sev = sev;
    f.cat = cat;
    f.policy_id = sa.id;
    f.message = msg;
    out.push_back(std::move(f));
  };

  // Weak / forbidden algorithms.
  if (sa.proto == SecProto::ESP) {
    if (sa.enc == EncAlg::NONE) {
      emit(Severity::ERR, Category::WEAK_CRYPTO,
           "ESP SA uses NULL encryption: traffic is not confidential");
    }
    if (sa.enc == EncAlg::DES || sa.enc == EncAlg::DES3) {
      emit(Severity::ERR, Category::WEAK_CRYPTO,
           std::string("ESP SA uses weak cipher ") + to_string(sa.enc));
    }
    if (!is_aead(sa.enc) && sa.enc != EncAlg::NONE && sa.auth == AuthAlg::NONE) {
      emit(Severity::ERR, Category::WEAK_CRYPTO,
           std::string("non-AEAD cipher ") + to_string(sa.enc) +
               " configured without integrity algorithm");
    }
  }
  if (sa.auth == AuthAlg::MD5 || sa.auth == AuthAlg::SHA1_96) {
    emit(Severity::ERR, Category::WEAK_CRYPTO,
         std::string("SA uses weak authentication algorithm ") +
             to_string(sa.auth));
  }
  if (sa.proto == SecProto::AH && sa.auth == AuthAlg::NONE) {
    emit(Severity::ERR, Category::WEAK_CRYPTO,
         "AH SA without authentication algorithm");
  }

  // Anti-replay.
  if (sa.replay_window == 0) {
    emit(Severity::ERR, Category::REPLAY,
         "anti-replay disabled (replay_window = 0)");
  } else if (sa.replay_window < opts.min_replay_window) {
    emit(Severity::ERR, Category::REPLAY,
         "replay_window " + std::to_string(sa.replay_window) +
             " smaller than required minimum " +
             std::to_string(opts.min_replay_window));
  }
  if (!sa.esn && sa.replay_window > 0x7FFFFFFFu) {
    emit(Severity::ERR, Category::REPLAY,
         "replay_window exceeds 31-bit sequence space but ESN is disabled");
  }
  if (opts.require_esn && !sa.esn) {
    emit(Severity::ERR, Category::REPLAY,
         "ESN (64-bit extended sequence numbers) required but disabled");
  }

  // Lifetimes: soft < hard, and hard must be finite (force rekey).
  auto check_lifetime = [&](std::uint64_t soft, std::uint64_t hard,
                            const char* what) {
    if (hard == kInf) {
      emit(Severity::ERR, Category::LIFETIME,
           std::string("hard ") + what +
               " lifetime is infinite: key would never be rotated");
      return;
    }
    if (soft == kInf) {
      emit(Severity::ERR, Category::LIFETIME,
           std::string("soft ") + what + " lifetime is infinite");
      return;
    }
    if (soft >= hard) {
      emit(Severity::ERR, Category::LIFETIME,
           std::string("soft ") + what + " lifetime (" +
               std::to_string(soft) + ") must be smaller than hard (" +
               std::to_string(hard) + ")");
    }
  };
  check_lifetime(sa.soft_bytes, sa.hard_bytes, "byte");
  check_lifetime(sa.soft_secs, sa.hard_secs, "time");
}

// Consistency between PROTECT policy templates and the SAD.
inline void check_policy_sa_binding(const Policy& p, const std::vector<SadEntry>& sad,
                                    std::vector<Finding>& out) {
  if (p.action != Action::PROTECT) {
    return;
  }
  if (p.tmpl.empty()) {
    Finding f;
    f.sev = Severity::ERR;
    f.cat = Category::SA_MISSING;
    f.policy_id = p.id;
    f.message = "PROTECT policy has no SA template bound";
    out.push_back(std::move(f));
    return;
  }
  for (const SaTemplate& t : p.tmpl) {
    const SadEntry* match = nullptr;
    for (const SadEntry& sa : sad) {
      if (detail::tmpl_matches_sa(t, sa)) {
        match = &sa;
        break;
      }
    }
    if (match == nullptr) {
      Finding f;
      f.sev = Severity::ERR;
      f.cat = Category::SA_MISSING;
      f.policy_id = p.id;
      f.message = std::string("no SAD entry for template reqid=") +
                  std::to_string(t.reqid) + " spi=" + std::to_string(t.spi) +
                  " " + to_string(t.proto) + " " + to_string(t.mode);
      out.push_back(std::move(f));
      continue;
    }
    if (t.mode == Mode::TUNNEL) {
      if (!(t.tunnel_src == match->src) || !(t.tunnel_dst == match->dst)) {
        Finding f;
        f.sev = Severity::ERR;
        f.cat = Category::SA_MISMATCH;
        f.policy_id = p.id;
        f.related_id = match->id;
        f.message = std::string("tunnel endpoints of template (") +
                    to_string(t.tunnel_src) + " -> " + to_string(t.tunnel_dst) +
                    ") differ from SAD entry (" + to_string(match->src) + " -> " +
                    to_string(match->dst) + ")";
        out.push_back(std::move(f));
      }
    }
    if (p.if_id != 0 && match->if_id != 0 && p.if_id != match->if_id) {
      Finding f;
      f.sev = Severity::ERR;
      f.cat = Category::SA_MISMATCH;
      f.policy_id = p.id;
      f.related_id = match->id;
      f.message = "if_id mismatch between policy and SAD entry";
      out.push_back(std::move(f));
    }
  }
}

// ESN configuration must agree between the two directions of one reqid.
inline void check_esn_pairing(const std::vector<SadEntry>& sad,
                              std::vector<Finding>& out) {
  for (std::size_t i = 0; i < sad.size(); ++i) {
    for (std::size_t j = i + 1; j < sad.size(); ++j) {
      const SadEntry& a = sad[i];
      const SadEntry& b = sad[j];
      if (a.reqid != b.reqid || a.reqid == 0 || a.dir == b.dir) {
        continue;
      }
      if (a.esn != b.esn) {
        Finding f;
        f.sev = Severity::ERR;
        f.cat = Category::REPLAY;
        f.policy_id = a.id;
        f.related_id = b.id;
        f.message = "ESN flag inconsistent between directions of reqid=" +
                    std::to_string(a.reqid);
        out.push_back(std::move(f));
      }
    }
  }
}

}  // namespace xfrm
