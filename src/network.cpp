#include "tdr/tdr.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace tdr {

const char *status_name(StatusCode code) {
  switch (code) {
  case StatusCode::Ok: return "ok";
  case StatusCode::InvalidArgument: return "invalid_argument";
  case StatusCode::BadVertex: return "bad_vertex";
  case StatusCode::BadBreakpoints: return "bad_breakpoints";
  case StatusCode::NegativeTravelTime: return "negative_travel_time";
  case StatusCode::MalformedNetwork: return "malformed_network";
  case StatusCode::Unreachable: return "unreachable";
  case StatusCode::IoError: return "io_error";
  case StatusCode::InternalError: return "internal_error";
  }
  return "unknown";
}

double Network::tau_at(std::uint32_t arc, double t) const {
  const std::uint32_t p0 = bp0[arc];
  const std::uint32_t k = bpk[arc];
  const double *tt = bp_t.data() + p0;
  const double *uu = bp_tau.data() + p0;
  if (k == 1 || t <= tt[0]) return uu[0];
  if (t >= tt[k - 1]) return uu[k - 1];
  std::uint32_t lo = 0, hi = k - 1;
  while (hi - lo > 1) {
    std::uint32_t mid = (lo + hi) >> 1;
    if (tt[mid] <= t) lo = mid;
    else hi = mid;
  }
  const double span = tt[lo + 1] - tt[lo];
  const double f = span > 0.0 ? (t - tt[lo]) / span : 0.0;
  return std::fma(uu[lo + 1] - uu[lo], f, uu[lo]);
}

void Network::envelope(std::uint32_t arc, double d, bool allow_wait,
                       double &arrival, double &depart) const {
  const std::uint32_t p0 = bp0[arc];
  const std::uint32_t k = bpk[arc];
  const double *tt = bp_t.data() + p0;
  const double *uu = bp_tau.data() + p0;

  if (!allow_wait || k == 1) {
    depart = d;
    arrival = d + tau_at(arc, d);
    return;
  }

  const double t_first = tt[0];
  const double t_last = tt[k - 1];

  if (d >= t_last) {
    depart = d;
    arrival = d + uu[k - 1];
    return;
  }

  if (d <= t_first) {
    const double cur_arr = d + uu[0];
    const std::uint32_t q = bp_suf[p0];
    const double fut_dep = bp_t[q];
    const double fut_arr = bp_t[q] + bp_tau[q];
    if (fut_arr < cur_arr) {
      depart = fut_dep;
      arrival = fut_arr;
    } else {
      depart = d;
      arrival = cur_arr;
    }
    return;
  }

  std::uint32_t lo = 0, hi = k - 1;
  while (hi - lo > 1) {
    std::uint32_t mid = (lo + hi) >> 1;
    if (tt[mid] <= d) lo = mid;
    else hi = mid;
  }
  const std::uint32_t i = lo;
  const double a_i = tt[i] + uu[i];
  const double a_j = tt[i + 1] + uu[i + 1];
  const std::uint32_t q = bp_suf[p0 + i + 1];
  const double fut_dep = bp_t[q];
  const double fut_arr = bp_t[q] + bp_tau[q];

  if (a_j < a_i) {
    depart = fut_dep;
    arrival = fut_arr;
    return;
  }

  const double span = tt[i + 1] - tt[i];
  const double f = span > 0.0 ? (d - tt[i]) / span : 0.0;
  const double cur_arr = std::fma(a_j - a_i, f, a_i);
  if (fut_arr < cur_arr) {
    depart = fut_dep;
    arrival = fut_arr;
  } else {
    depart = d;
    arrival = cur_arr;
  }
}

bool Network::finalize(Error &err) {
  auto fail = [&](StatusCode code, std::string msg) {
    err.code = code;
    err.message = std::move(msg);
    finalized = false;
    return false;
  };

  if (n == 0) return fail(StatusCode::MalformedNetwork, "vertex count N must be > 0");
  if (out_off.size() != static_cast<size_t>(n) + 1)
    return fail(StatusCode::MalformedNetwork, "out_off size mismatch");
  if (out_to.size() != m || out_arc.size() != m || bp0.size() != m ||
      bpk.size() != m)
    return fail(StatusCode::MalformedNetwork, "arc array size mismatch");

  const std::uint64_t P = bp_t.size();
  if (bp_tau.size() != P)
    return fail(StatusCode::MalformedNetwork, "breakpoint value pool size mismatch");

  for (std::uint32_t u = 0; u <= n; ++u) {
    if (out_off[u] > m)
      return fail(StatusCode::MalformedNetwork,
                 "out_off exceeds M at u=" + std::to_string(u));
    if (u > 0 && out_off[u] < out_off[u - 1])
      return fail(StatusCode::MalformedNetwork,
                 "out_off not monotone at u=" + std::to_string(u));
  }
  if (out_off[n] != m)
    return fail(StatusCode::MalformedNetwork, "out_off[n] != M");

  // Validate the grouped arc-id CSR lists.
  std::vector<unsigned char> arc_seen(m, 0);
  for (std::uint32_t u = 0; u < n; ++u) {
    for (std::uint32_t k = out_off[u]; k < out_off[u + 1]; ++k) {
      const std::uint32_t e = out_arc[k];
      if (e >= m)
        return fail(StatusCode::MalformedNetwork, "out_arc id out of range at u=" +
                                                      std::to_string(u));
      if (arc_seen[e])
        return fail(StatusCode::MalformedNetwork,
                    "arc " + std::to_string(e) + " appears twice in CSR");
      arc_seen[e] = 1;
    }
  }
  for (std::uint32_t e = 0; e < m; ++e)
    if (!arc_seen[e])
      return fail(StatusCode::MalformedNetwork,
                  "arc " + std::to_string(e) + " missing from CSR");

  for (std::uint32_t e = 0; e < m; ++e) {
    if (out_to[e] >= n)
      return fail(StatusCode::BadVertex,
                  "arc " + std::to_string(e) + " head vertex out of range");
    const std::uint32_t p0 = bp0[e];
    const std::uint32_t k = bpk[e];
    if (k == 0)
      return fail(StatusCode::MalformedNetwork,
                  "arc " + std::to_string(e) + " has no breakpoints");
    if (static_cast<std::uint64_t>(p0) + k > P)
      return fail(StatusCode::MalformedNetwork,
                  "arc " + std::to_string(e) + " breakpoint range exceeds pool");
    for (std::uint32_t j = 0; j < k; ++j) {
      const double t = bp_t[p0 + j];
      const double tau = bp_tau[p0 + j];
      if (!std::isfinite(t) || !std::isfinite(tau))
        return fail(StatusCode::MalformedNetwork,
                    "arc " + std::to_string(e) + " breakpoint " + std::to_string(j) +
                        " has non-finite value");
      if (j > 0 && !(t > bp_t[p0 + j - 1]))
        return fail(StatusCode::BadBreakpoints,
                    "arc " + std::to_string(e) +
                        " breakpoint times are not strictly increasing at knot " +
                        std::to_string(j));
      if (tau < 0.0)
        return fail(StatusCode::NegativeTravelTime,
                    "arc " + std::to_string(e) + " has negative travel time " +
                        std::to_string(tau) + " at t=" + std::to_string(t));
    }
  }

  if (wait_ok.empty()) wait_ok.assign(n, 1);
  else if (wait_ok.size() != n)
    return fail(StatusCode::MalformedNetwork, "wait_ok size mismatch");

  bp_suf.assign(static_cast<size_t>(P), 0);
  arc_tau_min.assign(m, 0.0);
  arc_raw_nonfifo.assign(m, 0);

  for (std::uint32_t e = 0; e < m; ++e) {
    const std::uint32_t p0 = bp0[e];
    const std::uint32_t k = bpk[e];
    double tau_min = std::numeric_limits<double>::infinity();
    std::uint32_t suf_best = p0 + k - 1;
    double best_arr = bp_t[suf_best] + bp_tau[suf_best];
    bp_suf[suf_best] = suf_best;
    for (std::uint32_t j = k - 1; j-- > 0;) {
      const std::uint32_t p = p0 + j;
      tau_min = std::min(tau_min, bp_tau[p]);
      const double arr = bp_t[p] + bp_tau[p];
      if (arr <= best_arr) {
        best_arr = arr;
        suf_best = p;
      }
      bp_suf[p] = suf_best;
    }
    tau_min = std::min(tau_min, bp_tau[p0 + k - 1]);
    arc_tau_min[e] = tau_min;
    for (std::uint32_t j = 0; j + 1 < k; ++j) {
      const double a_left = bp_t[p0 + j] + bp_tau[p0 + j];
      const double a_right = bp_t[p0 + j + 1] + bp_tau[p0 + j + 1];
      if (a_right < a_left) { arc_raw_nonfifo[e] = 1; break; }
    }
  }

  coord_vmax = 0.0;
  arc_len.assign(m, 0.0);
  if (coord_x.size() == n && coord_y.size() == n) {
    for (std::uint32_t u = 0; u < n; ++u) {
      for (std::uint32_t k = out_off[u]; k < out_off[u + 1]; ++k) {
        const std::uint32_t e = out_arc[k];
        const std::uint32_t v = out_to[e];
        arc_len[e] = std::hypot(coord_x[v] - coord_x[u], coord_y[v] - coord_y[u]);
      }
    }
    double vmax = 0.0;
    for (std::uint32_t e = 0; e < m; ++e) {
      if (arc_len[e] <= 0.0) continue;
      const std::uint32_t p0 = bp0[e];
      const std::uint32_t k = bpk[e];
      for (std::uint32_t j = 0; j < k; ++j) {
        const double tau = bp_tau[p0 + j];
        if (tau > 0.0) vmax = std::max(vmax, arc_len[e] / tau);
      }
    }
    if (vmax > 0.0 && std::isfinite(vmax)) coord_vmax = vmax * (1.0 + 1e-12);
  }

  finalized = true;
  err = Error{};
  return true;
}

// ----------------------------- token scanner -----------------------------

namespace {

class TokenScanner {
public:
  explicit TokenScanner(const std::string &text)
      : mem_(text.data()), mem_len_(text.size()) {}
  explicit TokenScanner(FILE *f) : file_(f) {}

  bool next_token(std::string &tok) {
    tok.clear();
    int c;
    do {
      c = get_char();
      if (c == EOF) return false;
      if (c == '#') {
        do { c = get_char(); } while (c != EOF && c != '\n');
        continue;
      }
    } while (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f');
    for (;;) {
      tok.push_back(static_cast<char>(c));
      c = get_char();
      if (c == EOF) break;
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f' ||
          c == '#') {
        if (c == '#') {
          do { c = get_char(); } while (c != EOF && c != '\n');
        }
        break;
      }
    }
    return true;
  }

  bool next_u32(std::uint32_t &v) {
    std::string tok;
    if (!next_token(tok)) return false;
    char *end = nullptr;
    unsigned long long x = std::strtoull(tok.c_str(), &end, 10);
    if (end != tok.c_str() + tok.size()) return false;
    v = static_cast<std::uint32_t>(x);
    return true;
  }

  bool next_double(double &v) {
    std::string tok;
    if (!next_token(tok)) return false;
    char *end = nullptr;
    double x = std::strtod(tok.c_str(), &end);
    if (end != tok.c_str() + tok.size()) return false;
    v = x;
    return true;
  }

private:
  int get_char() {
    if (mem_ != nullptr) {
      if (mem_pos_ >= mem_len_) return EOF;
      return static_cast<unsigned char>(mem_[mem_pos_++]);
    }
    if (buf_pos_ >= buf_len_) {
      buf_len_ = std::fread(buf_, 1, sizeof(buf_), file_);
      buf_pos_ = 0;
      if (buf_len_ == 0) return EOF;
    }
    return static_cast<unsigned char>(buf_[buf_pos_++]);
  }

  FILE *file_ = nullptr;
  const char *mem_ = nullptr;
  size_t mem_len_ = 0, mem_pos_ = 0;
  char buf_[1 << 16];
  size_t buf_pos_ = 0, buf_len_ = 0;
};

bool read_file_bytes(const std::string &path, std::string &out, Error &err) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) {
    err = {StatusCode::IoError, "cannot open file: " + path};
    return false;
  }
  char chunk[1 << 16];
  size_t r;
  while ((r = std::fread(chunk, 1, sizeof(chunk), f)) > 0) out.append(chunk, r);
  if (std::ferror(f)) {
    std::fclose(f);
    err = {StatusCode::IoError, "read error: " + path};
    return false;
  }
  std::fclose(f);
  return true;
}

} // namespace

bool load_text_network_string(const std::string &text, Network &out, Error &err) {
  TokenScanner sc(text);
  std::string tok;
  if (!sc.next_token(tok) || tok != "TDR-TEXT-1") {
    err = {StatusCode::MalformedNetwork, "missing TDR-TEXT-1 magic header"};
    return false;
  }

  std::uint32_t n = 0, m = 0;
  std::uint64_t p_hint = 0;
  int default_wait = 1;
  std::vector<std::pair<std::uint32_t, unsigned char>> wait_overrides;
  bool have_n = false, have_m = false;
  bool arc_keyword_consumed = false;

  while (sc.next_token(tok)) {
    if (tok == "N") {
      if (!sc.next_u32(n)) { err = {StatusCode::MalformedNetwork, "bad N"}; return false; }
      have_n = true;
    } else if (tok == "M") {
      if (!sc.next_u32(m)) { err = {StatusCode::MalformedNetwork, "bad M"}; return false; }
      have_m = true;
    } else if (tok == "P") {
      std::uint64_t pv = 0;
      // P is an integer count; parse via token.
      std::string pt;
      if (!sc.next_token(pt)) { err = {StatusCode::MalformedNetwork, "bad P"}; return false; }
      char *end = nullptr;
      pv = static_cast<std::uint64_t>(std::strtoull(pt.c_str(), &end, 10));
      if (end != pt.c_str() + pt.size()) { err = {StatusCode::MalformedNetwork, "bad P"}; return false; }
      p_hint = pv;
    } else if (tok == "WAITALL") {
      std::uint32_t flag = 1;
      if (!sc.next_u32(flag)) { err = {StatusCode::MalformedNetwork, "bad WAITALL"}; return false; }
      default_wait = flag ? 1 : 0;
    } else if (tok == "VERTEX_WAIT") {
      std::uint32_t v = 0, flag = 1;
      if (!sc.next_u32(v) || !sc.next_u32(flag)) {
        err = {StatusCode::MalformedNetwork, "bad VERTEX_WAIT record"};
        return false;
      }
      wait_overrides.emplace_back(v, static_cast<unsigned char>(flag ? 1 : 0));
    } else if (tok == "ARC") {
      arc_keyword_consumed = true;
      break;
    } else {
      err = {StatusCode::MalformedNetwork, "unknown header keyword: " + tok};
      return false;
    }
  }

  if (!have_n || !have_m || n == 0) {
    err = {StatusCode::MalformedNetwork, "header must define positive N and M"};
    return false;
  }
  for (auto [v, f] : wait_overrides) {
    if (v >= n) {
      err = {StatusCode::BadVertex,
             "VERTEX_WAIT vertex out of range: " + std::to_string(v)};
      return false;
    }
  }

  Network net;
  net.n = n;
  net.m = m;
  net.out_off.assign(n + 1, 0);
  net.out_arc.resize(m);
  net.out_to.resize(m);
  net.bp0.resize(m);
  net.bpk.resize(m);
  net.wait_ok.assign(n, static_cast<unsigned char>(default_wait));
  for (auto [v, f] : wait_overrides) net.wait_ok[v] = f;
  if (p_hint > 0) {
    net.bp_t.reserve(static_cast<size_t>(p_hint));
    net.bp_tau.reserve(static_cast<size_t>(p_hint));
  }

  std::vector<std::uint32_t> tail(m);
  std::vector<std::uint32_t> deg(n, 0);

  for (std::uint32_t e = 0; e < m; ++e) {
    if (!(e == 0 && arc_keyword_consumed)) {
      if (!sc.next_token(tok) || tok != "ARC") {
        err = {StatusCode::MalformedNetwork,
               "expected ARC for arc " + std::to_string(e) + ", got '" + tok + "'"};
        return false;
      }
    }
    std::uint32_t u = 0, v = 0, k = 0;
    if (!sc.next_u32(u) || !sc.next_u32(v) || !sc.next_u32(k)) {
      err = {StatusCode::MalformedNetwork, "bad ARC fields at arc " + std::to_string(e)};
      return false;
    }
    if (u >= n) {
      err = {StatusCode::BadVertex,
             "arc " + std::to_string(e) + " tail u out of range: " + std::to_string(u)};
      return false;
    }
    if (v >= n) {
      err = {StatusCode::BadVertex,
             "arc " + std::to_string(e) + " head v out of range: " + std::to_string(v)};
      return false;
    }
    if (k == 0) {
      err = {StatusCode::MalformedNetwork,
             "arc " + std::to_string(e) + " K must be >= 1"};
      return false;
    }
    tail[e] = u;
    ++deg[u];
    net.out_to[e] = v;
    net.bp0[e] = static_cast<std::uint32_t>(net.bp_t.size());
    net.bpk[e] = k;
    for (std::uint32_t j = 0; j < k; ++j) {
      double t = 0.0, tau = 0.0;
      if (!sc.next_double(t) || !sc.next_double(tau)) {
        err = {StatusCode::MalformedNetwork,
               "truncated breakpoints for arc " + std::to_string(e)};
        return false;
      }
      net.bp_t.push_back(t);
      net.bp_tau.push_back(tau);
    }
  }

  net.out_off[0] = 0;
  for (std::uint32_t u = 0; u < n; ++u)
    net.out_off[u + 1] = net.out_off[u] + deg[u];
  std::vector<std::uint32_t> cursor = net.out_off;
  for (std::uint32_t e = 0; e < m; ++e)
    net.out_arc[cursor[tail[e]]++] = e;

  Error ferr;
  if (!net.finalize(ferr)) {
    err = std::move(ferr);
    return false;
  }
  out = std::move(net);
  return true;
}

bool load_text_network_file(const std::string &path, Network &out, Error &err) {
  std::string text;
  if (!read_file_bytes(path, text, err)) return false;
  return load_text_network_string(text, out, err);
}

bool load_queries_text(const std::string &text, std::vector<QueryRequest> &out,
                       Error &err) {
  TokenScanner sc(text);
  std::string tok;
  std::uint32_t idx = 0;
  while (sc.next_token(tok)) {
    QueryRequest q;
    if (tok == "E" || tok == "EXACT") {
      q.type = QueryType::ExactDeparture;
      if (!sc.next_u32(q.src) || !sc.next_u32(q.dst) || !sc.next_double(q.t0)) {
        err = {StatusCode::MalformedNetwork, "bad exact query #" + std::to_string(idx)};
        return false;
      }
    } else if (tok == "O" || tok == "OPTIMAL" || tok == "WINDOW") {
      q.type = QueryType::OptimalWindow;
      if (!sc.next_u32(q.src) || !sc.next_u32(q.dst) ||
          !sc.next_double(q.t0) || !sc.next_double(q.t1)) {
        err = {StatusCode::MalformedNetwork, "bad window query #" + std::to_string(idx)};
        return false;
      }
    } else {
      err = {StatusCode::MalformedNetwork,
             "unknown query record keyword: " + tok};
      return false;
    }
    out.push_back(q);
    ++idx;
  }
  return true;
}

// ------------------------------ binary I/O -------------------------------

namespace {

bool write_raw(FILE *f, const void *p, size_t bytes, Error &err) {
  if (std::fwrite(p, 1, bytes, f) != bytes) {
    err = {StatusCode::IoError, "binary write failed"};
    return false;
  }
  return true;
}

bool read_raw(FILE *f, void *p, size_t bytes, Error &err) {
  if (std::fread(p, 1, bytes, f) != bytes) {
    err = {StatusCode::IoError, "binary read failed (truncated file)"};
    return false;
  }
  return true;
}

constexpr char kBinMagic[8] = {'T', 'D', 'R', 'B', 'I', 'N', '1', '\0'};
constexpr std::uint32_t kBinVersion = 2;

} // namespace

bool save_binary_network_file(const Network &net, const std::string &path, Error &err) {
  FILE *f = std::fopen(path.c_str(), "wb");
  if (!f) { err = {StatusCode::IoError, "cannot open for write: " + path}; return false; }
  bool ok = true;
  const std::uint32_t version = kBinVersion;
  const std::uint64_t P = net.bp_t.size();
  ok &= write_raw(f, kBinMagic, sizeof(kBinMagic), err);
  ok &= write_raw(f, &version, sizeof(version), err);
  ok &= write_raw(f, &net.n, sizeof(net.n), err);
  ok &= write_raw(f, &net.m, sizeof(net.m), err);
  ok &= write_raw(f, &P, sizeof(P), err);
  ok &= write_raw(f, net.out_off.data(), net.out_off.size() * sizeof(std::uint32_t), err);
  ok &= write_raw(f, net.out_arc.data(), net.out_arc.size() * sizeof(std::uint32_t), err);
  ok &= write_raw(f, net.out_to.data(), net.out_to.size() * sizeof(std::uint32_t), err);
  ok &= write_raw(f, net.bp0.data(), net.bp0.size() * sizeof(std::uint32_t), err);
  ok &= write_raw(f, net.bpk.data(), net.bpk.size() * sizeof(std::uint32_t), err);
  ok &= write_raw(f, net.bp_t.data(), net.bp_t.size() * sizeof(double), err);
  ok &= write_raw(f, net.bp_tau.data(), net.bp_tau.size() * sizeof(double), err);
  ok &= write_raw(f, net.wait_ok.data(), net.wait_ok.size() * sizeof(unsigned char), err);
  if (std::fclose(f) != 0) { err = {StatusCode::IoError, "binary close failed: " + path}; return false; }
  return ok;
}

bool load_binary_network_file(const std::string &path, Network &out, Error &err) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) { err = {StatusCode::IoError, "cannot open binary: " + path}; return false; }
  char magic[8];
  if (!read_raw(f, magic, sizeof(magic), err)) { std::fclose(f); return false; }
  if (std::memcmp(magic, kBinMagic, sizeof(magic)) != 0) {
    std::fclose(f);
    err = {StatusCode::MalformedNetwork, "not a TDR binary network (bad magic)"};
    return false;
  }
  std::uint32_t version = 0, n = 0, m = 0;
  std::uint64_t P = 0;
  if (!read_raw(f, &version, 4, err) || !read_raw(f, &n, 4, err) ||
      !read_raw(f, &m, 4, err) || !read_raw(f, &P, 8, err)) {
    std::fclose(f); return false;
  }
  if (version != kBinVersion) {
    std::fclose(f);
    err = {StatusCode::MalformedNetwork, "unsupported binary version " +
                                            std::to_string(version)};
    return false;
  }

  Network net;
  net.n = n;
  net.m = m;
  net.out_off.resize(static_cast<size_t>(n) + 1);
  net.out_arc.resize(m);
  net.out_to.resize(m);
  net.bp0.resize(m);
  net.bpk.resize(m);
  net.bp_t.resize(static_cast<size_t>(P));
  net.bp_tau.resize(static_cast<size_t>(P));
  net.wait_ok.resize(n);
  bool ok = true;
  ok &= read_raw(f, net.out_off.data(), net.out_off.size() * 4, err);
  ok &= read_raw(f, net.out_arc.data(), net.out_arc.size() * 4, err);
  ok &= read_raw(f, net.out_to.data(), net.out_to.size() * 4, err);
  ok &= read_raw(f, net.bp0.data(), net.bp0.size() * 4, err);
  ok &= read_raw(f, net.bpk.data(), net.bpk.size() * 4, err);
  ok &= read_raw(f, net.bp_t.data(), net.bp_t.size() * 8, err);
  ok &= read_raw(f, net.bp_tau.data(), net.bp_tau.size() * 8, err);
  ok &= read_raw(f, net.wait_ok.data(), net.wait_ok.size(), err);
  std::fclose(f);
  if (!ok) return false;
  if (!net.finalize(err)) return false;
  out = std::move(net);
  return true;
}

bool save_text_network_file(const Network &net, const std::string &path, Error &err) {
  FILE *f = std::fopen(path.c_str(), "wb");
  if (!f) { err = {StatusCode::IoError, "cannot open for write: " + path}; return false; }
  std::vector<std::uint32_t> tail(net.m, 0);
  for (std::uint32_t u = 0; u < net.n; ++u)
    for (std::uint32_t k = net.out_off[u]; k < net.out_off[u + 1]; ++k)
      tail[net.out_arc[k]] = u;

  std::fprintf(f, "TDR-TEXT-1\n");
  std::fprintf(f, "N %u\n", net.n);
  std::fprintf(f, "M %u\n", net.m);
  std::fprintf(f, "P %llu\n", static_cast<unsigned long long>(net.bp_t.size()));
  std::fprintf(f, "WAITALL 1\n");
  for (std::uint32_t e = 0; e < net.m; ++e) {
    const std::uint32_t k = net.bpk[e];
    std::fprintf(f, "ARC %u %u %u\n", tail[e], net.out_to[e], k);
    const std::uint32_t p0 = net.bp0[e];
    for (std::uint32_t j = 0; j < k; ++j) {
      std::fprintf(f, "%.17g %.17g\n", net.bp_t[p0 + j], net.bp_tau[p0 + j]);
    }
  }
  if (std::fclose(f) != 0) { err = {StatusCode::IoError, "text close failed: " + path}; return false; }
  return true;
}

} // namespace tdr
