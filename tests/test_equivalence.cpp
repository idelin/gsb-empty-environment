#include "ptan/Analysis.h"

#include "naive_solver.hpp"
#include "test_framework.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace {

// Runs the naive oracle first (it materializes every reachable GEP
// slot in the shared model), then the optimized Andersen analysis, and
// demands exact 1:1 points-to set equality for every node plus a closed
// constraint verification.
void checkEquivalent(ptan::Program &program, const char *label) {
  ptan_test::NaiveSolver naive(program);
  naive.run();

  ptan::Analysis analysis(program);
  analysis.run();

  const ptan::ClosureReport report = analysis.verifyClosure();
  if (!report.ok) {
    for (const std::string &violation : report.violations) {
      std::printf("    [%s] closure: %s\n", label, violation.c_str());
    }
  }
  PTAN_CHECK(report.ok);
  PTAN_CHECK(analysis.nodeCount() == program.nodeCount());

  const uint32_t count = program.nodeCount();
  for (uint32_t node = 0; node < count; ++node) {
    const std::vector<ptan::NodeId> optimized = analysis.pointsToList(node);
    const std::vector<ptan::NodeId> oracle = naive.list(node);
    if (optimized != oracle) {
      std::printf("    [%s] points-to mismatch at node %u (%s)\n", label,
                  node, program.node(node).name.c_str());
      std::printf("      optimized:");
      for (ptan::NodeId id : optimized) {
        std::printf(" %u", id);
      }
      std::printf("\n      naive    :");
      for (ptan::NodeId id : oracle) {
        std::printf(" %u", id);
      }
      std::printf("\n");
      PTAN_CHECK(false);
    }
  }
}

template <typename T>
const T &pick(const std::vector<T> &values, std::mt19937 &rng) {
  const uint32_t bound = static_cast<uint32_t>(values.size());
  const uint32_t index =
      static_cast<uint32_t>(rng() % static_cast<std::uint_fast32_t>(bound));
  return values[static_cast<std::size_t>(index)];
}

uint32_t randomBelow(std::mt19937 &rng, uint32_t bound) {
  return static_cast<uint32_t>(
      rng() % static_cast<std::uint_fast32_t>(bound));
}

ptan::Program buildChainScenario() {
  ptan::Program p;
  auto o0 = p.declareObject("O0");
  auto o1 = p.declareObject("O1");
  auto o2 = p.declareObject("O2");
  auto o3 = p.declareObject("O3");
  auto v0 = p.declareVar("v0");
  auto h0 = p.declareVar("h0");
  auto w1 = p.declareVar("w1");
  auto h1 = p.declareVar("h1");
  auto w2 = p.declareVar("w2");
  auto h2 = p.declareVar("h2");
  p.addressOf(v0, o0);
  p.addressOf(h0, o1);
  p.addressOf(w1, o1);
  p.addressOf(h1, o2);
  p.addressOf(w2, o2);
  p.addressOf(h2, o3);
  p.store(v0, h0);
  p.store(w1, h1);
  p.store(w2, h2);
  auto r1 = p.declareVar("r1");
  auto r2 = p.declareVar("r2");
  auto r3 = p.declareVar("r3");
  p.load(r1, v0);
  p.load(r2, r1);
  p.load(r3, r2);
  return p;
}

ptan::Program buildCopyRingScenario() {
  ptan::Program p;
  auto o = p.declareObject("o");
  auto a = p.declareVar("a");
  auto b = p.declareVar("b");
  auto c = p.declareVar("c");
  p.addressOf(a, o);
  p.copy(b, a);
  p.copy(c, b);
  p.copy(a, c);
  return p;
}

ptan::Program buildFieldScenario() {
  ptan::Program p;
  auto s = p.declareStruct("S");
  auto x = p.declareObject("X");
  auto y = p.declareObject("Y");
  auto f0 = p.field(s, 0U);
  auto f1 = p.field(s, 1U);
  p.addressOf(f0, x);
  p.addressOf(f1, y);
  auto q = p.declareVar("q");
  p.addressOf(q, s);
  auto p0 = p.declareVar("p0");
  auto p1 = p.declareVar("p1");
  p.gepField(p0, q, 0U);
  p.gepField(p1, q, 1U);
  auto t0 = p.declareVar("t0");
  auto t1 = p.declareVar("t1");
  p.load(t0, p0);
  p.load(t1, p1);
  auto arr = p.declareArray("A");
  auto e = p.arrayElement(arr);
  auto z = p.declareObject("Z");
  p.addressOf(e, z);
  auto aq = p.declareVar("aq");
  p.addressOf(aq, arr);
  auto ap = p.declareVar("ap");
  p.gepArray(ap, aq);
  auto ar = p.declareVar("ar");
  p.load(ar, ap);
  return p;
}

ptan::Program buildCallbackScenario() {
  ptan::Program p;
  auto obj = p.declareObject("obj");
  auto val = p.declareObject("val");
  auto arg = p.declareVar("arg");
  auto src = p.declareVar("src");
  p.addressOf(arg, obj);
  p.addressOf(src, val);
  auto set_fn = p.declareFunctionVars("set", 1U);
  p.store(set_fn.params[0], src);
  auto get_fn = p.declareFunctionVars("get", 1U);
  p.load(get_fn.ret, get_fn.params[0]);
  auto cb = p.declareVar("cb");
  p.addressOf(cb, set_fn.object);
  p.addressOf(cb, get_fn.object);
  auto result = p.declareVar("result");
  p.call(result, cb, {arg});
  auto observed = p.declareVar("observed");
  p.load(observed, arg);
  return p;
}

ptan::Program buildDynamicCycleScenario() {
  ptan::Program p;
  auto target = p.declareObject("t");
  auto object = p.declareObject("o");
  auto q = p.declareVar("q");
  auto ptr = p.declareVar("p");
  auto r = p.declareVar("r");
  p.addressOf(q, target);
  p.addressOf(ptr, object);
  p.copy(q, r);
  p.store(ptr, q);
  p.load(r, ptr);
  return p;
}

// No pre-registered field slots: forces lazy GEP interning and a
// field-of-field nested resolution in both solvers.
ptan::Program buildLazyNestedFieldScenario() {
  ptan::Program p;
  auto outer = p.declareStruct("Outer");
  auto value_a = p.declareObject("ValueA");
  auto value_b = p.declareObject("ValueB");
  auto q = p.declareVar("q");
  p.addressOf(q, outer);
  auto p0 = p.declareVar("p0");
  p.gepField(p0, q, 0U);
  auto src_a = p.declareVar("src_a");
  p.addressOf(src_a, value_a);
  p.store(p0, src_a);
  auto r_a = p.declareVar("r_a");
  p.load(r_a, p0);
  auto p1 = p.declareVar("p1");
  p.gepField(p1, p0, 0U);
  auto src_b = p.declareVar("src_b");
  p.addressOf(src_b, value_b);
  p.store(p1, src_b);
  auto r_b = p.declareVar("r_b");
  p.load(r_b, p1);
  return p;
}

} // namespace

PTAN_TEST(differential_headline_scenarios_exact_sets) {
  ptan::Program chain = buildChainScenario();
  checkEquivalent(chain, "multi-level-chain");

  ptan::Program ring = buildCopyRingScenario();
  checkEquivalent(ring, "copy-scc-ring");

  ptan::Program fields = buildFieldScenario();
  checkEquivalent(fields, "struct-fields-and-array");

  ptan::Program callbacks = buildCallbackScenario();
  checkEquivalent(callbacks, "function-callbacks");

  ptan::Program dynamic_cycle = buildDynamicCycleScenario();
  checkEquivalent(dynamic_cycle, "online-dynamic-cycle");

  ptan::Program lazy_nested = buildLazyNestedFieldScenario();
  checkEquivalent(lazy_nested, "lazy-nested-gep");
}

PTAN_TEST(randomized_differential_fuzz_against_naive) {
  constexpr uint32_t kSeed = 20261205U;
  constexpr uint32_t kIterations = 500U;
  std::mt19937 rng(kSeed);

  for (uint32_t iteration = 0; iteration < kIterations; ++iteration) {
    ptan::Program program;
    // Role-separated pools keep the field-sensitive domain finite:
    // root pointers only ever point at base objects and are the sole
    // GEP base pointers; field pointers receive GEP slots and join the
    // generic constraint pool. This mirrors a well-typed IR whose
    // struct/array layout is finite.
    std::vector<ptan::NodeId> generic_vars;
    std::vector<ptan::NodeId> root_ptrs;
    std::vector<ptan::NodeId> field_ptrs;
    std::vector<ptan::NodeId> targets;
    std::vector<ptan::NodeId> base_objects;

    const uint32_t var_count = 4U + randomBelow(rng, 10U);
    for (uint32_t i = 0; i < var_count; ++i) {
      ptan::NodeId id = program.declareVar("v" + std::to_string(i));
      generic_vars.push_back(id);
      targets.push_back(id);
    }

    const uint32_t root_count = 3U + randomBelow(rng, 4U);
    for (uint32_t i = 0; i < root_count; ++i) {
      root_ptrs.push_back(program.declareVar("root" + std::to_string(i)));
    }
    const uint32_t field_ptr_count = 4U + randomBelow(rng, 5U);
    for (uint32_t i = 0; i < field_ptr_count; ++i) {
      ptan::NodeId id = program.declareVar("fp" + std::to_string(i));
      field_ptrs.push_back(id);
      generic_vars.push_back(id);
      targets.push_back(id);
    }

    const uint32_t object_count = 3U + randomBelow(rng, 8U);
    for (uint32_t i = 0; i < object_count; ++i) {
      const ptan::ObjectKind kind =
          static_cast<ptan::ObjectKind>(randomBelow(rng, 3U));
      ptan::NodeId object =
          program.declareObject("o" + std::to_string(i), kind);
      targets.push_back(object);
      base_objects.push_back(object);
      if (kind == ptan::ObjectKind::Struct) {
        targets.push_back(program.field(object, 0U));
        targets.push_back(program.field(object, 1U));
      } else if (kind == ptan::ObjectKind::Array) {
        targets.push_back(program.arrayElement(object));
      }
    }

    // Root pointers are seeded only with base objects.
    for (ptan::NodeId root : root_ptrs) {
      program.addressOf(root, pick(base_objects, rng));
      if (randomBelow(rng, 2U) != 0U) {
        program.addressOf(root, pick(base_objects, rng));
      }
    }

    const uint32_t function_count = randomBelow(rng, 4U);
    std::vector<ptan::FunctionHandle> functions;
    for (uint32_t i = 0; i < function_count; ++i) {
      ptan::FunctionHandle fn =
          program.declareFunctionVars("fn" + std::to_string(i), 1U);
      generic_vars.push_back(fn.params[0]);
      generic_vars.push_back(fn.ret);
      targets.push_back(fn.object);
      functions.push_back(fn);
    }

    const uint32_t seed_count = 2U + randomBelow(rng, 6U);
    for (uint32_t i = 0; i < seed_count; ++i) {
      program.addressOf(pick(generic_vars, rng), pick(targets, rng));
    }

    for (const ptan::FunctionHandle &fn : functions) {
      if (randomBelow(rng, 2U) != 0U) {
        program.store(fn.params[0], pick(generic_vars, rng));
      }
      if (randomBelow(rng, 2U) != 0U) {
        program.copy(fn.ret, pick(generic_vars, rng));
      }
      if (randomBelow(rng, 3U) == 0U) {
        program.load(fn.ret, fn.params[0]);
      }
    }

    const uint32_t constraint_count = 15U + randomBelow(rng, 45U);
    for (uint32_t i = 0; i < constraint_count; ++i) {
      const uint32_t kind = randomBelow(rng, 6U);
      switch (kind) {
      case 0U:
        program.addressOf(pick(generic_vars, rng), pick(targets, rng));
        break;
      case 1U:
        program.copy(pick(generic_vars, rng), pick(generic_vars, rng));
        break;
      case 2U:
        program.load(pick(generic_vars, rng), pick(generic_vars, rng));
        break;
      case 3U:
        program.store(pick(generic_vars, rng), pick(generic_vars, rng));
        break;
      case 4U:
        if (randomBelow(rng, 3U) == 0U) {
          program.gepArray(pick(field_ptrs, rng), pick(root_ptrs, rng));
        } else {
          program.gepField(pick(field_ptrs, rng), pick(root_ptrs, rng),
                           randomBelow(rng, 2U));
        }
        break;
      default:
        program.call(pick(generic_vars, rng), pick(generic_vars, rng),
                     {pick(generic_vars, rng)});
        break;
      }
    }

    const std::string label = "fuzz#" + std::to_string(iteration);
    checkEquivalent(program, label.c_str());
  }
}
