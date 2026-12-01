#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "xfrm_audit/prefix.hpp"

namespace xfrm {

enum class Dir { IN, OUT, FWD };

enum class Action {
  PROTECT,  // IPsec protect (xfrm POLICY action allow + tmpl); "PROTECT(IPSEC)"
  BYPASS,   // xfrm POLICY bypass: plaintext, no IPsec
  ALLOW,    // plain allow (no IPsec)
  BLOCK,    // drop
};

enum class Mode { TUNNEL, TRANSPORT };

enum class SecProto { ESP, AH };

enum class EncAlg {
  NONE,                // NULL encryption (forbidden)
  DES,                 // forbidden
  DES3,                // forbidden
  AES_CBC,             // non-AEAD: requires strong auth
  AES_GCM,             // AEAD
  AES_CCM,             // AEAD
  CHACHA20_POLY1305,   // AEAD
};

enum class AuthAlg {
  NONE,
  MD5,       // forbidden
  SHA1_96,   // forbidden
  SHA256,
  SHA384,
  SHA512,
};

inline const char* to_string(Dir d) {
  switch (d) {
    case Dir::IN: return "IN";
    case Dir::OUT: return "OUT";
    case Dir::FWD: return "FWD";
  }
  return "?";
}

inline const char* to_string(Action a) {
  switch (a) {
    case Action::PROTECT: return "PROTECT";
    case Action::BYPASS: return "BYPASS";
    case Action::ALLOW: return "ALLOW";
    case Action::BLOCK: return "BLOCK";
  }
  return "?";
}

inline const char* to_string(Mode m) {
  return m == Mode::TUNNEL ? "TUNNEL" : "TRANSPORT";
}

inline const char* to_string(SecProto p) { return p == SecProto::ESP ? "ESP" : "AH"; }

inline const char* to_string(EncAlg e) {
  switch (e) {
    case EncAlg::NONE: return "NULL";
    case EncAlg::DES: return "DES";
    case EncAlg::DES3: return "3DES";
    case EncAlg::AES_CBC: return "AES-CBC";
    case EncAlg::AES_GCM: return "AES-GCM";
    case EncAlg::AES_CCM: return "AES-CCM";
    case EncAlg::CHACHA20_POLY1305: return "CHACHA20-POLY1305";
  }
  return "?";
}

inline const char* to_string(AuthAlg a) {
  switch (a) {
    case AuthAlg::NONE: return "NONE";
    case AuthAlg::MD5: return "MD5";
    case AuthAlg::SHA1_96: return "SHA1-96";
    case AuthAlg::SHA256: return "SHA256";
    case AuthAlg::SHA384: return "SHA384";
    case AuthAlg::SHA512: return "SHA512";
  }
  return "?";
}

inline bool is_aead(EncAlg e) {
  return e == EncAlg::AES_GCM || e == EncAlg::AES_CCM ||
         e == EncAlg::CHACHA20_POLY1305;
}

// SA template bound to a PROTECT policy (xfrm_user_tmpl).
struct SaTemplate {
  std::uint32_t reqid = 0;
  std::uint32_t spi = 0;  // 0 = unspecified (match by reqid/proto/mode)
  Mode mode = Mode::TUNNEL;
  SecProto proto = SecProto::ESP;
  Prefix tunnel_src;  // outer endpoint (tunnel mode)
  Prefix tunnel_dst;  // outer endpoint (tunnel mode)
};

// One SPD entry.
struct Policy {
  std::uint32_t id = 0;       // caller-supplied identifier for reporting
  Dir dir = Dir::OUT;
  Action action = Action::PROTECT;
  std::uint32_t priority = 0;  // smaller value = higher priority (XFRM)
  Prefix src = Prefix::from_v4(0, 0);
  Prefix dst = Prefix::from_v4(0, 0);
  std::uint8_t proto = 0;      // 0 = any
  std::uint16_t sport_lo = 0;
  std::uint16_t sport_hi = 0xFFFFu;
  std::uint16_t dport_lo = 0;
  std::uint16_t dport_hi = 0xFFFFu;
  std::uint32_t mark_v = 0;
  std::uint32_t mark_m = 0;    // 0 = wildcard
  std::uint32_t if_id = 0;     // 0 = wildcard
  std::vector<SaTemplate> tmpl;
};

// One SAD entry (xfrm_usersa_info).
struct SadEntry {
  std::uint32_t id = 0;  // caller-supplied identifier for reporting
  std::uint32_t reqid = 0;
  std::uint32_t spi = 0;
  Mode mode = Mode::TUNNEL;
  SecProto proto = SecProto::ESP;
  Dir dir = Dir::OUT;
  Prefix src;  // SA endpoint (outer src)
  Prefix dst;  // SA endpoint (outer dst)
  EncAlg enc = EncAlg::AES_GCM;
  AuthAlg auth = AuthAlg::NONE;
  std::uint32_t replay_window = 64;
  bool esn = false;
  std::uint64_t soft_bytes = 0;  // kInf = unlimited
  std::uint64_t hard_bytes = 0;
  std::uint64_t soft_secs = 0;
  std::uint64_t hard_secs = 0;
  std::uint32_t if_id = 0;
};

inline constexpr std::uint64_t kInf = ~std::uint64_t{0};  // XFRM_INF

// A network assigned to a tenant.
struct TenantNet {
  std::uint32_t tenant = 0;
  Prefix pfx;
};

struct AuditOptions {
  std::uint32_t min_replay_window = 64;
  bool require_esn = false;  // when true, non-ESN SAs are flagged
};

enum class Severity { INFO, WARN, ERR };

enum class Category {
  SHADOW_LEAK,       // high-priority BYPASS/ALLOW shadows PROTECT: plaintext leak
  DEAD_POLICY,       // policy fully shadowed by higher-priority entries
  SA_MISSING,        // PROTECT template has no matching SAD entry
  SA_MISMATCH,       // template and SAD entry disagree (endpoints/if_id)
  WEAK_CRYPTO,       // NULL/DES/3DES/MD5/SHA1-96, non-AEAD without auth
  REPLAY,            // anti-replay disabled/too small, ESN inconsistency
  LIFETIME,          // soft/hard lifetime invalid or infinite
  TENANT_VIOLATION,  // tunnel inner selector crosses tenant boundary
  ASYMMETRY,         // OUT protected but matching IN decrypt policy missing
};

struct Finding {
  Severity sev = Severity::ERR;
  Category cat = Category::SHADOW_LEAK;
  std::uint32_t policy_id = 0;   // primary subject (policy or SAD entry id)
  std::uint32_t related_id = 0;  // e.g. shadowing policy id / SAD entry id
  std::string message;
  std::vector<Prefix> src_cidrs;  // evidence: affected source subnets
  std::vector<Prefix> dst_cidrs;  // evidence: affected destination subnets
};

struct AuditInput {
  std::vector<Policy> policies;
  std::vector<SadEntry> sad;
  std::vector<TenantNet> tenants;
  AuditOptions opts;
};

}  // namespace xfrm
