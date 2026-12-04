#include "ptan/Analysis.h"

#include "test_framework.hpp"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace {

void expectPointsTo(const ptan::Analysis &analysis, ptan::NodeId node,
                    std::vector<ptan::NodeId> expected) {
  std::sort(expected.begin(), expected.end());
  const std::vector<ptan::NodeId> actual = analysis.pointsToList(node);
  if (actual != expected) {
    std::printf("    points-to mismatch for node %u: expected", node);
    for (ptan::NodeId id : expected) {
      std::printf(" %u", id);
    }
    std::printf(" got");
    for (ptan::NodeId id : actual) {
      std::printf(" %u", id);
    }
    std::printf("\n");
  }
  PTAN_CHECK(actual == expected);
}

void expectClosureClosed(const ptan::Analysis &analysis) {
  const ptan::ClosureReport report = analysis.verifyClosure();
  if (!report.ok) {
    for (const std::string &violation : report.violations) {
      std::printf("    closure violation: %s\n", violation.c_str());
    }
  }
  PTAN_CHECK(report.ok);
}

} // namespace

PTAN_TEST(addressof_and_copy_basic) {
  ptan::Program program;
  const ptan::NodeId object = program.declareObject("obj");
  const ptan::NodeId p = program.declareVar("p");
  const ptan::NodeId q = program.declareVar("q");
  program.addressOf(p, object);
  program.copy(q, p); // q = p

  ptan::Analysis analysis(program);
  analysis.run();

  expectPointsTo(analysis, p, {object});
  expectPointsTo(analysis, q, {object});
  PTAN_CHECK(analysis.alias(p, q) == ptan::AliasResult::MustAlias);
  PTAN_CHECK(analysis.mustAlias(p, q));
  PTAN_CHECK(analysis.stats().seedBits == 1U);
  expectClosureClosed(analysis);
}

PTAN_TEST(multi_level_indirect_deref_chain) {
  ptan::Program program;
  const ptan::NodeId o0 = program.declareObject("O0");
  const ptan::NodeId o1 = program.declareObject("O1");
  const ptan::NodeId o2 = program.declareObject("O2");
  const ptan::NodeId o3 = program.declareObject("O3");

  const ptan::NodeId v0 = program.declareVar("v0"); // v0 = &O0
  const ptan::NodeId h0 = program.declareVar("h0"); // h0 = &O1
  const ptan::NodeId w1 = program.declareVar("w1"); // w1 = &O1
  const ptan::NodeId h1 = program.declareVar("h1"); // h1 = &O2
  const ptan::NodeId w2 = program.declareVar("w2"); // w2 = &O2
  const ptan::NodeId h2 = program.declareVar("h2"); // h2 = &O3
  const ptan::NodeId o3ptr = program.declareVar("o3ptr");

  program.addressOf(v0, o0);
  program.addressOf(h0, o1);
  program.addressOf(w1, o1);
  program.addressOf(h1, o2);
  program.addressOf(w2, o2);
  program.addressOf(h2, o3);
  program.addressOf(o3ptr, o3);

  // Pointer-holding memory objects form a three-level store chain.
  program.store(v0, h0); // *v0 = h0  => O0 holds O1
  program.store(w1, h1); // *w1 = h1  => O1 holds O2
  program.store(w2, h2); // *w2 = h2  => O2 holds O3

  const ptan::NodeId r1 = program.declareVar("r1");
  const ptan::NodeId r2 = program.declareVar("r2");
  const ptan::NodeId r3 = program.declareVar("r3");
  program.load(r1, v0); // r1 = *v0 => O1
  program.load(r2, r1); // r2 = *r1 => O2
  program.load(r3, r2); // r3 = *r2 => O3

  ptan::Analysis analysis(program);
  analysis.run();

  expectPointsTo(analysis, o0, {o1});
  expectPointsTo(analysis, o1, {o2});
  expectPointsTo(analysis, o2, {o3});
  expectPointsTo(analysis, r1, {o1});
  expectPointsTo(analysis, r2, {o2});
  expectPointsTo(analysis, r3, {o3});

  PTAN_CHECK(analysis.mustAlias(r3, h2));
  PTAN_CHECK(analysis.mustAlias(r3, o3ptr));
  PTAN_CHECK(analysis.mustAlias(r1, w1));
  PTAN_CHECK(analysis.mustAlias(r2, w2));
  PTAN_CHECK(analysis.noAlias(r1, h2));
  PTAN_CHECK(analysis.noAlias(r3, w2));
  expectClosureClosed(analysis);
}

PTAN_TEST(offline_copy_scc_three_node_ring) {
  ptan::Program program;
  const ptan::NodeId object = program.declareObject("ring_obj");
  const ptan::NodeId a = program.declareVar("a");
  const ptan::NodeId b = program.declareVar("b");
  const ptan::NodeId c = program.declareVar("c");

  program.addressOf(a, object);
  program.copy(b, a); // b = a  edge a -> b
  program.copy(c, b); // c = b  edge b -> c
  program.copy(a, c); // a = c  edge c -> a

  ptan::Analysis analysis(program);
  analysis.run();

  expectPointsTo(analysis, a, {object});
  expectPointsTo(analysis, b, {object});
  expectPointsTo(analysis, c, {object});
  PTAN_CHECK(analysis.stats().offlineSccGroups >= 1U);
  PTAN_CHECK(analysis.stats().offlineNodesCollapsed >= 3U);
  PTAN_CHECK(analysis.pointsToEquivalent(a, b));
  PTAN_CHECK(analysis.pointsToEquivalent(b, c));
  PTAN_CHECK(analysis.mustAlias(a, b));
  PTAN_CHECK(analysis.mustAlias(b, c));
  expectClosureClosed(analysis);
}

PTAN_TEST(offline_two_node_copy_cycle) {
  ptan::Program program;
  const ptan::NodeId object = program.declareObject("pair_obj");
  const ptan::NodeId p = program.declareVar("p");
  const ptan::NodeId q = program.declareVar("q");
  program.addressOf(p, object);
  program.copy(q, p); // q = p
  program.copy(p, q); // p = q

  ptan::Analysis analysis(program);
  analysis.run();

  expectPointsTo(analysis, p, {object});
  expectPointsTo(analysis, q, {object});
  PTAN_CHECK(analysis.stats().offlineSccGroups >= 1U);
  PTAN_CHECK(analysis.stats().offlineNodesCollapsed >= 2U);
  PTAN_CHECK(analysis.pointsToEquivalent(p, q));
  expectClosureClosed(analysis);
}

PTAN_TEST(struct_field_sensitive_distinction) {
  ptan::Program program;
  const ptan::NodeId s = program.declareStruct("S");
  const ptan::NodeId x = program.declareObject("X");
  const ptan::NodeId y = program.declareObject("Y");
  const ptan::NodeId f0 = program.field(s, 0U, "S.f0");
  const ptan::NodeId f1 = program.field(s, 1U, "S.f1");

  // s.f0 = &X; s.f1 = &Y
  program.addressOf(f0, x);
  program.addressOf(f1, y);

  const ptan::NodeId xptr = program.declareVar("xptr");
  const ptan::NodeId yptr = program.declareVar("yptr");
  program.addressOf(xptr, x);
  program.addressOf(yptr, y);

  const ptan::NodeId q = program.declareVar("q"); // q = &s
  program.addressOf(q, s);

  const ptan::NodeId p0 = program.declareVar("p0");
  const ptan::NodeId p1 = program.declareVar("p1");
  const ptan::NodeId p0b = program.declareVar("p0b");
  program.gepField(p0, q, 0U);  // p0  = &q->f0
  program.gepField(p1, q, 1U);  // p1  = &q->f1
  program.gepField(p0b, q, 0U); // p0b = &q->f0

  const ptan::NodeId t0 = program.declareVar("t0");
  const ptan::NodeId t1 = program.declareVar("t1");
  const ptan::NodeId t0b = program.declareVar("t0b");
  program.load(t0, p0);   // t0  = *p0  => X
  program.load(t1, p1);   // t1  = *p1  => Y
  program.load(t0b, p0b); // t0b = *p0b => X

  ptan::Analysis analysis(program);
  analysis.run();

  expectPointsTo(analysis, p0, {f0});
  expectPointsTo(analysis, p1, {f1});
  expectPointsTo(analysis, p0b, {f0});
  expectPointsTo(analysis, t0, {x});
  expectPointsTo(analysis, t1, {y});
  expectPointsTo(analysis, t0b, {x});

  PTAN_CHECK(analysis.noAlias(p0, p1));
  PTAN_CHECK(analysis.mustAlias(p0, p0b));
  PTAN_CHECK(analysis.mustAlias(t0, xptr));
  PTAN_CHECK(analysis.mustAlias(t0b, xptr));
  PTAN_CHECK(analysis.mustAlias(t1, yptr));
  PTAN_CHECK(analysis.noAlias(t0, t1));
  PTAN_CHECK(analysis.noAlias(t0, yptr));
  PTAN_CHECK(analysis.noAlias(t1, xptr));
  expectClosureClosed(analysis);
}

PTAN_TEST(array_elements_are_folded) {
  ptan::Program program;
  const ptan::NodeId array = program.declareArray("Arr");
  const ptan::NodeId element = program.arrayElement(array, "Arr[]");
  const ptan::NodeId z = program.declareObject("Z");
  const ptan::NodeId zptr = program.declareVar("zptr");
  program.addressOf(element, z); // Arr[i] = &Z (all indices folded)
  program.addressOf(zptr, z);

  const ptan::NodeId q = program.declareVar("q");
  program.addressOf(q, array);

  const ptan::NodeId ap1 = program.declareVar("ap1");
  const ptan::NodeId ap2 = program.declareVar("ap2");
  program.gepArray(ap1, q); // &Arr[0]
  program.gepArray(ap2, q); // &Arr[i] (any index)

  const ptan::NodeId result = program.declareVar("result");
  program.load(result, ap1);

  ptan::Analysis analysis(program);
  analysis.run();

  expectPointsTo(analysis, ap1, {element});
  expectPointsTo(analysis, ap2, {element});
  expectPointsTo(analysis, result, {z});
  PTAN_CHECK(analysis.mustAlias(ap1, ap2));
  PTAN_CHECK(analysis.mustAlias(result, zptr));
  expectClosureClosed(analysis);
}

PTAN_TEST(lazy_gep_interning_and_nested_field_chain) {
  // No field slots are pre-registered: the Analysis must intern them
  // while solving and grow its parallel state arrays safely. The second
  // GEP descends through a lazily created field slot (field-of-field).
  ptan::Program program;
  const ptan::NodeId outer = program.declareStruct("Outer");
  const ptan::NodeId value_a = program.declareObject("ValueA");
  const ptan::NodeId value_b = program.declareObject("ValueB");

  const ptan::NodeId q = program.declareVar("q");
  program.addressOf(q, outer);

  const ptan::NodeId p0 = program.declareVar("p0");
  program.gepField(p0, q, 0U); // p0 = &q->f0 (slot created lazily)

  const ptan::NodeId src_a = program.declareVar("src_a");
  program.addressOf(src_a, value_a);
  program.store(p0, src_a); // *p0 = src_a  (writes the lazy slot)
  const ptan::NodeId r_a = program.declareVar("r_a");
  program.load(r_a, p0); // r_a = *p0 => ValueA

  const ptan::NodeId p1 = program.declareVar("p1");
  program.gepField(p1, p0, 0U); // p1 = &p0->f0 (nested lazy slot)

  const ptan::NodeId src_b = program.declareVar("src_b");
  program.addressOf(src_b, value_b);
  program.store(p1, src_b); // *p1 = src_b
  const ptan::NodeId r_b = program.declareVar("r_b");
  program.load(r_b, p1); // r_b = *p1 => ValueB

  ptan::Analysis analysis(program);
  analysis.run();

  expectPointsTo(analysis, r_a, {value_a});
  expectPointsTo(analysis, r_b, {value_b});
  PTAN_CHECK(analysis.stats().gepResolutions >= 2U);
  expectClosureClosed(analysis);
}

PTAN_TEST(function_pointer_callbacks) {
  ptan::Program program;
  const ptan::NodeId object = program.declareObject("callback_obj");
  const ptan::NodeId value = program.declareObject("callback_value");

  const ptan::NodeId arg = program.declareVar("arg");
  const ptan::NodeId arg_ptr = program.declareVar("arg_ptr");
  const ptan::NodeId source = program.declareVar("source");
  program.addressOf(arg, object);
  program.addressOf(arg_ptr, object);
  program.addressOf(source, value);

  // set_fn(int* x) { *x = source; }
  ptan::FunctionHandle set_fn = program.declareFunctionVars("set_fn", 1U);
  program.store(set_fn.params[0], source);

  // get_fn(int* y) { return *y; }
  ptan::FunctionHandle get_fn = program.declareFunctionVars("get_fn", 1U);
  program.load(get_fn.ret, get_fn.params[0]);

  const ptan::NodeId callback = program.declareVar("callback");
  program.addressOf(callback, set_fn.object);
  program.addressOf(callback, get_fn.object);

  const ptan::NodeId result = program.declareVar("call_result");
  program.call(result, callback, {arg});

  const ptan::NodeId observed = program.declareVar("observed");
  program.load(observed, arg); // after callback store, *arg == value

  const ptan::NodeId value_ptr = program.declareVar("value_ptr");
  program.addressOf(value_ptr, value);

  ptan::Analysis analysis(program);
  analysis.run();

  expectPointsTo(analysis, object, {value});
  expectPointsTo(analysis, set_fn.params[0], {object});
  expectPointsTo(analysis, get_fn.params[0], {object});
  expectPointsTo(analysis, get_fn.ret, {value});
  expectPointsTo(analysis, result, {value});
  expectPointsTo(analysis, observed, {value});

  PTAN_CHECK(analysis.stats().callResolutions == 2U);
  PTAN_CHECK(analysis.stats().callWiringEdges == 4U);
  PTAN_CHECK(analysis.mustAlias(result, value_ptr));
  PTAN_CHECK(analysis.mustAlias(observed, value_ptr));
  PTAN_CHECK(analysis.mustAlias(arg, arg_ptr));
  expectClosureClosed(analysis);
}

PTAN_TEST(indirect_call_discovered_through_load_chain) {
  ptan::Program program;
  const ptan::NodeId target = program.declareObject("fn_target");
  const ptan::NodeId source = program.declareVar("source");
  program.addressOf(source, target);

  // fn(int* p) { return source; }
  ptan::FunctionHandle fn = program.declareFunctionVars("chain_fn", 1U);
  program.copy(fn.ret, source);

  const ptan::NodeId slot = program.declareVar("fn_slot");
  program.addressOf(slot, fn.object); // slot holds &fn

  const ptan::NodeId q = program.declareVar("q");
  program.addressOf(q, slot); // q = &slot

  const ptan::NodeId callback = program.declareVar("callback");
  program.load(callback, q); // callback = *q = &fn (dynamic discovery path)

  const ptan::NodeId argument = program.declareVar("argument");
  const ptan::NodeId argument_object = program.declareObject("arg_obj");
  program.addressOf(argument, argument_object);

  const ptan::NodeId result = program.declareVar("result");
  program.call(result, callback, {argument});

  ptan::Analysis analysis(program);
  analysis.run();

  expectPointsTo(analysis, callback, {fn.object});
  expectPointsTo(analysis, fn.params[0], {argument_object});
  expectPointsTo(analysis, result, {target});
  PTAN_CHECK(analysis.stats().callResolutions == 1U);
  expectClosureClosed(analysis);
}

PTAN_TEST(online_dynamic_cycle_collapses_store_load_copy_ring) {
  ptan::Program program;
  const ptan::NodeId target = program.declareObject("dynamic_target");
  const ptan::NodeId object = program.declareObject("dynamic_object");

  const ptan::NodeId q = program.declareVar("q");
  const ptan::NodeId p = program.declareVar("p");
  const ptan::NodeId r = program.declareVar("r");

  program.addressOf(q, target);
  program.addressOf(p, object);

  // Static edge r -> q (q = r).
  program.copy(q, r);
  // Dynamic edges: *p = q introduces q -> object;
  //             r = *p introduces object -> r.
  // Together with r -> q they close an SCC only after iteration starts.
  program.store(p, q);
  program.load(r, p);

  ptan::Analysis analysis(program);
  analysis.run();

  expectPointsTo(analysis, q, {target});
  expectPointsTo(analysis, r, {target});
  expectPointsTo(analysis, object, {target});
  PTAN_CHECK(analysis.stats().onlineCyclesFound >= 1U);
  PTAN_CHECK(analysis.stats().onlineSccGroups >= 1U);
  PTAN_CHECK(analysis.stats().onlineNodesCollapsed >= 3U);
  PTAN_CHECK(analysis.pointsToEquivalent(q, object));
  PTAN_CHECK(analysis.pointsToEquivalent(object, r));
  expectClosureClosed(analysis);
}

PTAN_TEST(alias_classification_no_may_must) {
  ptan::Program program;
  const ptan::NodeId a = program.declareObject("A");
  const ptan::NodeId b = program.declareObject("B");
  const ptan::NodeId c = program.declareObject("C");

  const ptan::NodeId p = program.declareVar("p");
  const ptan::NodeId q = program.declareVar("q");
  const ptan::NodeId r = program.declareVar("r");
  const ptan::NodeId s = program.declareVar("s");

  program.addressOf(p, a);
  program.addressOf(p, b); // p may be A or B
  program.addressOf(q, b);
  program.addressOf(q, c); // q may be B or C
  program.addressOf(r, a);  // r always A
  program.addressOf(s, a);  // s always A

  ptan::Analysis analysis(program);
  analysis.run();

  PTAN_CHECK(analysis.alias(r, s) == ptan::AliasResult::MustAlias);
  PTAN_CHECK(analysis.alias(p, r) == ptan::AliasResult::MayAlias);
  PTAN_CHECK(analysis.alias(p, q) == ptan::AliasResult::MayAlias);
  PTAN_CHECK(analysis.alias(q, r) == ptan::AliasResult::NoAlias);
  PTAN_CHECK(analysis.noAlias(q, r));
  PTAN_CHECK(analysis.mayAlias(p, q));
  PTAN_CHECK(analysis.mustAlias(r, s));
  PTAN_CHECK(std::string(ptan::toString(ptan::AliasResult::NoAlias)) ==
             "NoAlias");
  expectClosureClosed(analysis);
}
