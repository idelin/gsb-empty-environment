#include "tdr/tdr.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

void usage(const char *prog) {
  std::printf(
      "tdr — time-dependent road-network routing module\n"
      "\n"
      "Usage:\n"
      "  %s bench [--full|--quick] [--n N] [--m M] [--q Q] [--landmarks K]\n"
      "           [--no-naive] [--no-check] [--json report.json]\n"
      "  %s gen --n N --m M --q Q --net net.tdr [--binary] [--queries q.txt]\n"
      "           [--seed S]\n"
      "  %s solve <network> <queries|-> [--out result.json] [--landmarks K]\n"
      "           [--no-astar] [--verify]\n"
      "  %s check <network> <queries> [--landmarks K]\n"
      "  %s selftest\n"
      "  %s help\n"
      "\n"
      "Network format is auto-detected: TDRBIN1 binary or TDR-TEXT-1 text.\n"
      "Query lines: 'E src dst departure' or 'O src dst lo hi'.\n",
      prog, prog, prog, prog, prog, prog);
}

std::string read_stdin() {
  std::ostringstream ss;
  ss << std::cin.rdbuf();
  return ss.str();
}

bool load_network_auto(const std::string &path, tdr::Network &net, tdr::Error &err) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) { err = {tdr::StatusCode::IoError, "cannot open network: " + path}; return false; }
  char magic[8] = {};
  std::size_t rd = std::fread(magic, 1, 8, f);
  std::fclose(f);
  if (rd >= 8 && std::memcmp(magic, "TDRBIN1\0", 8) == 0)
    return tdr::load_binary_network_file(path, net, err);
  return tdr::load_text_network_file(path, net, err);
}

int cmd_bench(int argc, char **argv) {
  tdr::GenConfig cfg;
  bool run_naive = true, cross = true;
  std::string json_out;
  for (int i = 2; i < argc; ++i) {
    std::string a = argv[i];
    auto need = [&](const char *name) -> std::string {
      if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", name); std::exit(2); }
      return argv[++i];
    };
    if (a == "--full") { cfg.n = 250000; cfg.m = 700000; cfg.queries = 4000; }
    else if (a == "--quick") { cfg.n = 25000; cfg.m = 60000; cfg.queries = 300; }
    else if (a == "--n") cfg.n = static_cast<std::uint32_t>(std::stoul(need("--n")));
    else if (a == "--m") cfg.m = static_cast<std::uint32_t>(std::stoul(need("--m")));
    else if (a == "--q") cfg.queries = static_cast<std::uint32_t>(std::stoul(need("--q")));
    else if (a == "--landmarks") cfg.landmarks = static_cast<std::uint32_t>(std::stoul(need("--landmarks")));
    else if (a == "--seed") cfg.seed = std::stoull(need("--seed"));
    else if (a == "--local-frac") cfg.local_fraction = std::stod(need("--local-frac"));
    else if (a == "--radius") cfg.local_radius = static_cast<std::uint32_t>(std::stoul(need("--radius")));
    else if (a == "--no-naive") run_naive = false;
    else if (a == "--no-check") cross = false;
    else if (a == "--json") json_out = need("--json");
    else { std::fprintf(stderr, "unknown bench option: %s\n", a.c_str()); return 2; }
  }

  std::printf("tdr bench: n=%u m=%u q=%u landmarks=%u naive=%d check=%d\n",
              cfg.n, cfg.m, cfg.queries, cfg.landmarks, run_naive ? 1 : 0,
              cross ? 1 : 0);
  tdr::BenchReport rep = tdr::run_benchmark(cfg, run_naive, cross);
  std::printf("TDR_BENCH n=%u m=%u points=%llu queries=%u exact=%u window=%u\n",
              rep.n, rep.m, static_cast<unsigned long long>(rep.breakpoints),
              rep.queries, rep.exact_queries, rep.window_queries);
  std::printf("TDR_TIMING generate_ms=%.3f finalize_ms=%.3f landmark_ms=%.3f "
              "batch_ms=%.3f per_query_us=%.2f dijkstra_batch_ms=%.3f naive_batch_ms=%.3f\n",
              rep.generate_ms, rep.finalize_ms, rep.landmark_ms, rep.batch_ms,
              rep.per_query_us, rep.pure_dijkstra_batch_ms, rep.naive_batch_ms);
  std::printf("TDR_PERF speedup_vs_naive=%.2fx peak_rss_mib=%.1f "
              "max_astar_dijkstra_err=%.3e max_naive_router_err=%.3e "
              "total_settled=%llu total_relax=%llu correctness=%s\n",
              rep.speedup_vs_naive, rep.peak_rss_mb, rep.max_astar_vs_dijkstra_err,
              rep.max_naive_vs_router_err,
              static_cast<unsigned long long>(rep.total_settled),
              static_cast<unsigned long long>(rep.total_relax),
              rep.correctness_ok ? "ok" : "FAIL");
  if (!rep.notes.empty()) std::printf("TDR_NOTE %s\n", rep.notes.c_str());

  if (!json_out.empty()) {
    std::ofstream of(json_out, std::ios::trunc);
    of << "{\n"
       << "  \"n\": " << rep.n << ", \"m\": " << rep.m
       << ", \"breakpoints\": " << rep.breakpoints << ",\n"
       << "  \"queries\": " << rep.queries << ", \"exact\": " << rep.exact_queries
       << ", \"window\": " << rep.window_queries << ",\n"
       << "  \"generate_ms\": " << rep.generate_ms << ",\n"
       << "  \"finalize_ms\": " << rep.finalize_ms << ",\n"
       << "  \"landmark_ms\": " << rep.landmark_ms << ",\n"
       << "  \"batch_ms\": " << rep.batch_ms << ",\n"
       << "  \"per_query_us\": " << rep.per_query_us << ",\n"
       << "  \"dijkstra_batch_ms\": " << rep.pure_dijkstra_batch_ms << ",\n"
       << "  \"naive_batch_ms\": " << rep.naive_batch_ms << ",\n"
       << "  \"speedup_vs_naive\": " << rep.speedup_vs_naive << ",\n"
       << "  \"peak_rss_mib\": " << rep.peak_rss_mb << ",\n"
       << "  \"max_astar_dijkstra_err\": " << rep.max_astar_vs_dijkstra_err << ",\n"
       << "  \"max_naive_router_err\": " << rep.max_naive_vs_router_err << ",\n"
       << "  \"correctness_ok\": " << (rep.correctness_ok ? "true" : "false") << "\n"
       << "}\n";
  }
  return rep.correctness_ok ? 0 : 1;
}

int cmd_gen(int argc, char **argv) {
  tdr::GenConfig cfg;
  std::string net_path, q_path;
  bool binary = false;
  for (int i = 2; i < argc; ++i) {
    std::string a = argv[i];
    auto need = [&](const char *name) -> std::string {
      if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", name); std::exit(2); }
      return argv[++i];
    };
    if (a == "--n") cfg.n = static_cast<std::uint32_t>(std::stoul(need("--n")));
    else if (a == "--m") cfg.m = static_cast<std::uint32_t>(std::stoul(need("--m")));
    else if (a == "--q") cfg.queries = static_cast<std::uint32_t>(std::stoul(need("--q")));
    else if (a == "--seed") cfg.seed = std::stoull(need("--seed"));
    else if (a == "--landmarks") cfg.landmarks = static_cast<std::uint32_t>(std::stoul(need("--landmarks")));
    else if (a == "--net") net_path = need("--net");
    else if (a == "--queries") q_path = need("--queries");
    else if (a == "--binary") binary = true;
    else { std::fprintf(stderr, "unknown gen option: %s\n", a.c_str()); return 2; }
  }
  if (net_path.empty()) { std::fprintf(stderr, "gen requires --net PATH\n"); return 2; }

  tdr::BenchWorkload wl = tdr::generate_city_workload(cfg);
  tdr::Error err;
  bool ok = binary ? tdr::save_binary_network_file(wl.net, net_path, err)
                   : tdr::save_text_network_file(wl.net, net_path, err);
  if (!ok) { std::fprintf(stderr, "save network failed: %s\n", err.message.c_str()); return 1; }
  if (!q_path.empty()) {
    std::ofstream qf(q_path, std::ios::trunc);
    if (!qf) { std::fprintf(stderr, "cannot write queries: %s\n", q_path.c_str()); return 1; }
    for (const auto &q : wl.queries) {
      if (q.type == tdr::QueryType::ExactDeparture)
        qf << "E " << q.src << ' ' << q.dst << ' ' << q.t0 << '\n';
      else
        qf << "O " << q.src << ' ' << q.dst << ' ' << q.t0 << ' ' << q.t1 << '\n';
    }
  }
  std::string qnote = q_path.empty() ? std::string() : (" queries=" + q_path);
  std::printf("generated n=%u m=%u points=%llu queries=%zu -> %s%s\n", wl.net.n, wl.net.m,
              static_cast<unsigned long long>(wl.total_breakpoints), wl.queries.size(),
              net_path.c_str(), qnote.c_str());
  return 0;
}

int run_solve_like(int argc, char **argv, bool check_mode) {
  if (argc < 4) { usage(argv[0]); return 2; }
  std::string net_path = argv[2];
  std::string q_path = argv[3];
  std::string out_path;
  int landmarks = 8;
  bool use_astar = true;
  bool do_verify = check_mode;
  for (int i = 4; i < argc; ++i) {
    std::string a = argv[i];
    auto need = [&](const char *name) -> std::string {
      if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", name); std::exit(2); }
      return argv[++i];
    };
    if (a == "--out") out_path = need("--out");
    else if (a == "--landmarks") landmarks = std::stoi(need("--landmarks"));
    else if (a == "--no-astar") use_astar = false;
    else if (a == "--verify") do_verify = true;
    else { std::fprintf(stderr, "unknown option: %s\n", a.c_str()); return 2; }
  }

  tdr::Network net;
  tdr::Error err;
  if (!load_network_auto(net_path, net, err)) {
    std::fprintf(stderr, "load network failed [%s]: %s\n", tdr::status_name(err.code),
                 err.message.c_str());
    return 1;
  }

  std::string qtext;
  if (q_path == "-") qtext = read_stdin();
  else {
    std::ifstream qf(q_path);
    if (!qf) { std::fprintf(stderr, "cannot open queries: %s\n", q_path.c_str()); return 1; }
    std::ostringstream ss; ss << qf.rdbuf(); qtext = ss.str();
  }
  std::vector<tdr::QueryRequest> qs;
  if (!tdr::load_queries_text(qtext, qs, err)) {
    std::fprintf(stderr, "parse queries failed [%s]: %s\n", tdr::status_name(err.code),
                 err.message.c_str());
    return 1;
  }
  for (auto &q : qs) { q.use_astar = use_astar; q.landmark_count = landmarks; }

  tdr::Router router(net);
  const double tl0 = tdr::now_ms();
  if (use_astar && landmarks > 0) router.build_landmarks(landmarks);
  const double index_ms = tdr::now_ms() - tl0;

  const double tb0 = tdr::now_ms();
  std::vector<tdr::RouteResult> rs = router.answer_batch(qs);
  const double batch_ms = tdr::now_ms() - tb0;
  std::fprintf(stderr, "TDR_SOLVE queries=%zu index_ms=%.3f batch_ms=%.3f rss_mib=%.1f\n",
               qs.size(), index_ms, batch_ms, tdr::peak_rss_mb());

  int bad = 0;
  if (do_verify) {
    double worst = 0.0;
    for (std::size_t i = 0; i < rs.size(); ++i) {
      tdr::VerifyReport vr = tdr::verify_route(net, qs[i], rs[i], 1e-9);
      worst = std::max(worst, vr.max_link_error);
      if (!vr.feasible) {
        ++bad;
        std::fprintf(stderr, "verify query %zu failed: %s\n", i, vr.detail.c_str());
      }
    }
    std::fprintf(stderr, "TDR_VERIFY checked=%zu failures=%d worst_link_error=%.3e\n",
                 rs.size(), bad, worst);
  }

  std::string out = "[";
  for (std::size_t i = 0; i < rs.size(); ++i) {
    if (i) out.push_back(',');
    out += rs[i].to_json();
  }
  out.push_back(']');
  if (!out_path.empty()) {
    std::ofstream of(out_path, std::ios::trunc);
    if (!of) { std::fprintf(stderr, "cannot write %s\n", out_path.c_str()); return 1; }
    of << out << '\n';
  } else {
    std::printf("%s\n", out.c_str());
  }
  return bad ? 1 : 0;
}

int cmd_selftest() {
  using namespace tdr;
  Network net;
  net.n = 3; net.m = 3;
  // Tails: arc0 0->1 (non-FIFO), arc1 1->2 (constant 50), arc2 0->2 (constant 7).
  net.out_off = {0, 2, 3, 3};
  net.out_arc = {0, 2, 1}; // node0: arcs {0,2}; node1: arc {1}
  net.out_to = {1, 2, 2};
  net.bp0 = {0, 3, 6};
  net.bpk = {3, 3, 1};
  // Arc 0 knots: (0,100),(10,100),(20,1) -> steep recovery, A(20)=21.
  // Arc 1 knots: (20,50),(30,50),(40,50) -> constant travel 50.
  // Arc 2 knot: (0,7) -> constant travel 7 (direct best).
  net.bp_t = {0.0, 10.0, 20.0, 20.0, 30.0, 40.0, 0.0};
  net.bp_tau = {100.0, 100.0, 1.0, 50.0, 50.0, 50.0, 7.0};
  net.wait_ok = {1, 1, 1};
  Error err;
  if (!net.finalize(err)) { std::fprintf(stderr, "selftest finalize: %s\n", err.message.c_str()); return 1; }

  Router r(net);
  RouteResult ex = r.earliest_exact(0, 2, 0.0, true, true, false, 0);
  if (!ex.ok()) { std::fprintf(stderr, "selftest exact failed: %s\n", ex.error.c_str()); return 1; }
  // The direct arc2 (0->2, tau=7) gives arrival 7; the non-FIFO path via
  // arc0+arc1 arrives at 21+50=71 after waiting to t=20. Best is 7.
  if (std::fabs(ex.arrival - 7.0) > 1e-9) {
    std::fprintf(stderr, "selftest arrival mismatch: got %.17g expected 7\n", ex.arrival);
    return 1;
  }
  VerifyReport vr = verify_route(net, QueryRequest{0, 2, QueryType::ExactDeparture, 0, 0}, ex, 1e-9);
  if (!vr.feasible) { std::fprintf(stderr, "selftest verify: %s\n", vr.detail.c_str()); return 1; }

  // Window query on a graph where waiting to the non-FIFO window matters.
  Network net2;
  net2.n = 2; net2.m = 1;
  net2.out_off = {0, 1, 1};
  net2.out_arc = {0};
  net2.out_to = {1};
  net2.bp0 = {0}; net2.bpk = {3};
  net2.bp_t = {0.0, 100.0, 200.0};
  net2.bp_tau = {1000.0, 1000.0, 1.0}; // steep drop: A(200)=201 vs A(0)=1000
  net2.wait_ok = {1, 1};
  if (!net2.finalize(err)) { std::fprintf(stderr, "selftest finalize2: %s\n", err.message.c_str()); return 1; }
  Router r2(net2);
  RouteResult ow = r2.optimal_window(0, 1, 0.0, 200.0, true, true, false, 0);
  if (!ow.ok()) { std::fprintf(stderr, "selftest window failed: %s\n", ow.error.c_str()); return 1; }
  // Optimal duration: choose x=200 -> duration tau(200)=1 (arrival 201).
  if (std::fabs(ow.duration - 1.0) > 1e-8 || std::fabs(ow.departure - 200.0) > 1e-8) {
    std::fprintf(stderr, "selftest window mismatch: x=%.17g dur=%.17g\n", ow.departure, ow.duration);
    return 1;
  }
  std::printf("selftest ok (exact arrival=%.6g, window x=%.6g dur=%.6g)\n",
              ex.arrival, ow.departure, ow.duration);
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2 || std::strcmp(argv[1], "help") == 0 || std::strcmp(argv[1], "-h") == 0 ||
      std::strcmp(argv[1], "--help") == 0) {
    usage(argv[0]);
    return argc < 2 ? 0 : 0;
  }
  std::string cmd = argv[1];
  if (cmd == "bench") return cmd_bench(argc, argv);
  if (cmd == "gen") return cmd_gen(argc, argv);
  if (cmd == "solve") return run_solve_like(argc, argv, false);
  if (cmd == "check") return run_solve_like(argc, argv, true);
  if (cmd == "selftest") return cmd_selftest();
  std::fprintf(stderr, "unknown command: %s\n", cmd.c_str());
  usage(argv[0]);
  return 2;
}
