import assert from "node:assert/strict";
import test from "node:test";
import {
  analyzeProduct,
  analyzeReDoS,
  backtrack,
  REDOS_CORPUS,
  compileRegex,
  contains,
  epsilonClosure,
  parseRegex,
  type RegexNode,
} from "../src/index.ts";

test("parser builds the documented subset", () => {
  const ast = parseRegex("^(ab|c[0-9])+$");
  assert.equal(ast.type, "regex");
  const body = ast.body as RegexNode & { type: "concat" };
  assert.equal(body.type, "concat");
  assert.equal(body.items[0].type, "anchor");
  assert.equal(body.items[1].type, "repeat");
  assert.equal(body.items[2].type, "anchor");

  const repeat = body.items[1] as RegexNode & { type: "repeat"; body: RegexNode };
  assert.equal(repeat.min, 1);
  assert.equal(repeat.max, null);
  assert.equal(repeat.body.type, "group");

  const classNode = parseRegex("[a-z]").body;
  assert.equal(classNode.type, "class");
  if (classNode.type === "class") {
    assert.equal(contains(classNode.charset, "m".codePointAt(0)!), true);
    assert.equal(contains(classNode.charset, "M".codePointAt(0)!), false);
  }

  const negated = parseRegex("[^a-c]").body;
  assert.equal(negated.type, "class");
  if (negated.type === "class") {
    assert.equal(contains(negated.charset, "d".codePointAt(0)!), true);
    assert.equal(contains(negated.charset, "b".codePointAt(0)!), false);
  }
});

test("parser supports escapes, bounded repeats, and empty classes", () => {
  assert.equal(backtrack("^\\d{2,4}$", "123").matched, true);
  assert.equal(backtrack("^\\d{2,4}$", "1").matched, false);
  assert.equal(backtrack("^\\w+\\s\\S$", "abc !").matched, true);
  assert.equal(backtrack("[]", "x").matched, false);
  assert.equal(backtrack("[^]", "x").matched, true);
  assert.equal(backtrack("^a\\.b$", "a.b").matched, true);
  assert.equal(backtrack("^a\\.b$", "axb").matched, false);
});

test("parser rejects unsupported or malformed constructs", () => {
  assert.throws(() => parseRegex("(a"), /Unterminated group/);
  assert.throws(() => parseRegex("[a-"), /Unterminated character class/);
  assert.throws(() => parseRegex("a{4,2}"), /smaller than lower bound/);
  assert.throws(() => parseRegex("(a)\\1"), /Backreferences are not supported/);
  assert.throws(() => parseRegex("(?=a)"), /Only non-capturing groups/);
});

test("Thompson NFA contains epsilon edges and reachable character transitions", () => {
  const nfa = compileRegex("^(a|b)+$");
  const closure = epsilonClosure(nfa, [nfa.start]);
  assert.ok(closure.size > 1);
  assert.ok(nfa.states.some((state) => state.epsilon.length > 0));
  assert.ok(nfa.states.some((state) => state.transitions.length > 0));
  assert.ok(nfa.states[nfa.start].anchor === "start" || [...closure].some((id) => nfa.states[id].anchor === "start"));
});

test("product automaton detects nested quantifier ambiguity", () => {
  const nested = analyzeProduct(compileRegex("^(a+)+$"));
  assert.ok(nested.eda.length > 0);
  assert.equal(nested.eda[0].pump.length > 0, true);

  const overlap = analyzeProduct(compileRegex("^(a|aa)+$"));
  assert.ok(overlap.eda.length > 0);

  const adjacent = analyzeProduct(compileRegex("^a+a+$"));
  assert.equal(adjacent.eda.length, 0);
  assert.ok(adjacent.ida.length > 0);
});

test("safe linear regexes produce zero false positives", () => {
  const safePatterns = [
    "^[a-z]+@[a-z]+\\.[a-z]+$",
    "^\\d{4}-\\d{2}-\\d{2}$",
    "^a+b+$",
    "^(a|b)+$",
    "^(?:ab)+$",
    "^a{1,5}$",
    "^(cat|dog)+$",
    "^[^@]+@[^@]+$",
    "^(?:[^@]+@)+[^@]+$",
    "^[0-9a-f]{8}-[0-9a-f]{4}-[1-5][0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$",
    "^(?:a|b)*$",
    "^(ab?)+$",
  ];
  for (const pattern of safePatterns) {
    const result = analyzeReDoS(pattern);
    assert.equal(result.complexity, "SAFE", pattern);
    assert.equal(result.attack, undefined, pattern);
  }
});

test("classic vulnerable regex library is classified and attacked", () => {
  const exponential = [
    "^(a+)+$",
    "^(a|aa)+$",
    "^(a*)*$",
    "^([a-z]+)*$",
    "^(a|a?)+$",
    "^([a-z]{2,4})+$",
  ];
  for (const pattern of exponential) {
    const result = analyzeReDoS(pattern);
    assert.equal(result.complexity, "EXPONENTIAL", pattern);
    assert.ok(result.attack, pattern);
    assert.equal(result.attack!.superlinear, true, pattern);
    assert.ok(result.attack!.pump.length > 0, pattern);
    assert.ok(result.attack!.samples.length >= 2, pattern);
    for (const sample of result.attack!.samples) {
      assert.equal(backtrack(result.ast, `${result.attack!.prefix}${result.attack!.pump.repeat(sample.pumpRepeats)}${result.attack!.suffix}`).matched, false);
    }
  }

  const polynomial = ["^a+a+$", "^\\d+\\d+$", "^[a-z]*[a-z]*$", "^.*.*$"];
  for (const pattern of polynomial) {
    const result = analyzeReDoS(pattern);
    assert.equal(result.complexity, "POLYNOMIAL", pattern);
    assert.ok(result.attack, pattern);
    assert.equal(result.attack!.superlinear, true, pattern);
    assert.ok(result.attack!.exponent > 1.2, pattern);
  }
});

test("attack step counts grow superlinearly while a linear control stays flat", () => {
  const vulnerable = analyzeReDoS("^(a+)+$");
  assert.ok(vulnerable.attack);
  const vulnerableSteps = vulnerable.attack!.samples.map((sample) => sample.steps);
  for (let index = 1; index < vulnerableSteps.length; index += 1) {
    assert.ok(vulnerableSteps[index] > vulnerableSteps[index - 1]);
  }

  const linearSteps = [4, 8, 12, 16].map(
    (length) => backtrack("^[a-z]+$", "a".repeat(length)).steps,
  );
  const linearExponent = Math.log(linearSteps[3] / linearSteps[1]) / Math.log(16 / 8);
  const attackExponent = vulnerable.attack!.exponent;
  assert.ok(attackExponent > linearExponent * 1.5);
});

test("RegExp instances and classification aliases are accepted", () => {
  assert.equal(analyzeReDoS(/^(a+)+$/).complexity, "EXPONENTIAL");
  assert.equal(analyzeReDoS("^a+b+$").safe, true);
  assert.throws(() => analyzeReDoS(/^(a+)+$/i), /flags are not supported/);
});

test("bundled corpus matches its expected classifications", () => {
  for (const entry of REDOS_CORPUS) {
    const result = analyzeReDoS(entry.pattern);
    assert.equal(result.complexity, entry.expected, `${entry.name}: ${entry.pattern}`);
    if (entry.expected !== "SAFE") {
      assert.ok(result.attack, entry.name);
      assert.equal(result.attack!.superlinear, true, entry.name);
    }
  }
});
