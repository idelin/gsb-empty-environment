import { describe, test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { reviewScript, review as reviewAlias, isScriptAllowed } from '../src/index.ts';
import type { ReviewResult } from '../src/index.ts';
import { SecurityReviewEngine, scanScript } from '../src/index.ts';

const here = dirname(fileURLToPath(import.meta.url));
const legalBusinessSource = readFileSync(
  join(here, 'fixtures', 'legal-business.txt'),
  'utf8',
);

function review(source: string): ReviewResult {
  return reviewScript(source);
}

function codes(result: ReviewResult): string[] {
  return result.diagnostics.map((diagnostic) => diagnostic.code);
}

function hasCode(result: ReviewResult, code: string): boolean {
  return codes(result).includes(code);
}

function pollutionFindings(result: ReviewResult) {
  return result.diagnostics.filter((d) => d.code === 'PROTOTYPE_POLLUTION');
}

describe('合法业务逻辑脚本放行', () => {
  test('富业务脚本（全语法面）零诊断放行', () => {
    const result = review(legalBusinessSource);
    assert.equal(
      result.ok,
      true,
      `合法脚本不应被拦截：\n${result.diagnostics
        .map((d) => `${d.line}:${d.column} ${d.code} ${d.message}`)
        .join('\n')}`,
    );
    assert.equal(result.diagnostics.length, 0);
    assert.equal(result.errorCount, 0);
    assert.equal(result.warningCount, 0);
    assert.equal(isScriptAllowed(legalBusinessSource), true);
  });

  test('普通算术/字符串/函数脚本放行', () => {
    const source = [
      'function discount(price, qty, rate) {',
      '  const total = price * qty;',
      "  const label = 'total-' + total;",
      '  return { total, label, rate };',
      '}',
      'const order = discount(10, 2, 0.9);',
      'console.log(order.label);',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, true, JSON.stringify(result.diagnostics, null, 2));
    assert.equal(result.diagnostics.length, 0);
  });

  test('常量别名计算键的安全写入放行', () => {
    const source = "const record = {}; const keyName = 'displayName'; record[keyName] = 'Alice';";
    const result = review(source);
    assert.equal(result.ok, true, JSON.stringify(result.diagnostics, null, 2));
  });

  test('常量 Object.assign 与对象展开放行', () => {
    const source = [
      "const defaults = { a: 1, b: 2 };",
      'const merged = { ...defaults, c: 3 };',
      "const assigned = Object.assign({}, { x: 'y' });",
      'console.log(merged, assigned);',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, true, JSON.stringify(result.diagnostics, null, 2));
  });

  test('try/catch 与模板字符串业务逻辑放行', () => {
    const source = [
      'async function load(id) {',
      '  try {',
      "    const data = JSON.parse('{\"id\":1}');",
      "    return `user-${data.id}`;",
      '  } catch (error) {',
      "    return 'fallback';",
      '  } finally {',
      "    console.log('done');",
      '  }',
      '}',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, true, JSON.stringify(result.diagnostics, null, 2));
  });
});

describe('原型链污染：危险键还原', () => {
  test('Unicode 转义还原 __proto__ 并拦截嵌套写入', () => {
    const source = [
      'function exploit(input) {',
      "  const key = '\\u005f\\u005fproto\\u005f\\u005f';",
      '  const target = {};',
      '  target[key].polluted = true;',
      '  return input;',
      '}',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'PROTOTYPE_POLLUTION'));
    const findings = pollutionFindings(result);
    assert.ok(findings.length >= 1);
    assert.ok(findings.some((d) => d.detail?.key === '__proto__'));
    for (const diagnostic of result.diagnostics) {
      assert.ok(diagnostic.line >= 1 && diagnostic.column >= 1);
      assert.ok(diagnostic.endLine >= diagnostic.line);
    }
  });

  test('字符串拼接还原 __proto__（含跨赋值别名）', () => {
    const source = [
      "const left = '__pro';",
      "const right = 'to__';",
      'let key = left + right;',
      "key = key + '';",
      'const target = {};',
      'target[key].x = 1;',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'PROTOTYPE_POLLUTION'));
    assert.ok(pollutionFindings(result).some((d) => d.detail?.key === '__proto__'));
  });

  test('模板字面量还原 __proto__', () => {
    const source = [
      'const target = {};',
      'const key = `__proto__`;',
      'target[key].z = 3;',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'PROTOTYPE_POLLUTION'));
    assert.ok(pollutionFindings(result).some((d) => d.detail?.key === '__proto__'));
  });

  test('数组 join + Unicode 转义还原 __proto__', () => {
    const source = [
      "const pieces = ['\\u005f\\u005f', 'proto', '\\u005f\\u005f'];",
      "const joined = pieces.join('');",
      'const bucket = {};',
      'bucket[joined].injected = true;',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'PROTOTYPE_POLLUTION'));
    assert.ok(pollutionFindings(result).some((d) => d.detail?.key === '__proto__'));
  });

  test('直接 Unicode 计算键写入被拦截并定位到正确行', () => {
    const source = [
      'const target = {};',
      "target['\\u005f\\u005fproto\\u005f\\u005f'] = { polluted: 1 };",
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    const finding = pollutionFindings(result).find((d) => d.detail?.key === '__proto__');
    assert.ok(finding);
    assert.equal(finding?.line, 2);
    assert.ok((finding?.column ?? 0) > 1);
  });

  test('还原 constructor/prototype 键的链式越权写入被拦截', () => {
    const source = "const chain = ['con', 'structor'].join(''); const o = {}; o[chain].prototype.pwned = 1;";
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'PROTOTYPE_POLLUTION'));
  });
});

describe('解构赋值污染', () => {
  test('计算危险键的解构模式被拦截', () => {
    const source = [
      'function handle(payload) {',
      "  const { ['__proto__']: proto } = payload;",
      '  return proto;',
      '}',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'PROTOTYPE_POLLUTION'));
    assert.ok(pollutionFindings(result).some((d) =>
      d.detail?.sink === 'destructuring-pattern' && d.detail?.key === '__proto__'));
  });

  test('简写 __proto__ 解构被拦截', () => {
    const source = 'const { __proto__ } = input;';
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'PROTOTYPE_POLLUTION'));
  });

  test('解构赋值目标为危险成员写入时被拦截', () => {
    const source = [
      'const bucket = {};',
      "({ config: bucket['__proto__'] } = payload);",
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'PROTOTYPE_POLLUTION'));
    assert.ok(pollutionFindings(result).some((d) => d.detail?.sink === 'computed-write'));
  });

  test('嵌套解构中的 constructor 键被拦截', () => {
    const source = "const { a: { ['constructor']: c } } = data;";
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(pollutionFindings(result).some((d) => d.detail?.key === 'constructor'));
  });
});

describe('constructor.constructor 间接逃逸', () => {
  test('经典 ({ }).constructor.constructor("return this")() 被拦截', () => {
    const source = "({}).constructor.constructor('return this')();";
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'CONSTRUCTOR_ESCAPE'));
    const finding = result.diagnostics.find((d) => d.code === 'CONSTRUCTOR_ESCAPE');
    assert.ok(finding && finding.line === 1);
  });

  test('别名持有构造器链并调用被拦截', () => {
    const source = [
      'function escape() {',
      '  const C = ({}).constructor.constructor;',
      "  const host = C('return this');",
      '  return host();',
      '}',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'CONSTRUCTOR_ESCAPE'));
    assert.ok(result.diagnostics.filter((d) => d.code === 'CONSTRUCTOR_ESCAPE').length >= 2);
  });

  test('catch 错误对象的 constructor 链逃逸被拦截', () => {
    const source = [
      'try { doRisky(); } catch (err) {',
      '  const F = err.constructor.constructor;',
      "  F('return process')();",
      '}',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'CONSTRUCTOR_ESCAPE'));
  });

  test('Symbol.unscopables gadget 被拦截', () => {
    const source = 'const u = Symbol.unscopables; with (u) { secret(); }';
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'ESCAPE_GADGET'));
    assert.ok(hasCode(result, 'WITH_STATEMENT'));
  });

  test('arguments.callee 栈链 gadget 被拦截', () => {
    const source = 'function walker() { return arguments.callee.caller; }';
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'ESCAPE_GADGET'));
  });
});

describe('沙箱逃逸原语阻断', () => {
  const cases: Array<{ name: string; source: string; codes: string[] }> = [
    { name: '直接 eval', source: "eval('1 + 1');", codes: ['EVAL_USAGE'] },
    { name: 'eval 别名间接调用', source: "const e = eval; e('1 + 1');", codes: ['EVAL_USAGE'] },
    { name: 'globalThis.eval 成员间接调用', source: "globalThis.eval('1');", codes: ['EVAL_USAGE', 'SENSITIVE_GLOBAL_ACCESS'] },
    { name: 'Function 构造器', source: "Function('return this')();", codes: ['FUNCTION_CONSTRUCTOR'] },
    { name: 'Function 别名', source: 'const F = Function; F("return this");', codes: ['FUNCTION_CONSTRUCTOR'] },
    { name: 'AsyncFunction 构造器', source: "AsyncFunction('return 1')();", codes: ['FUNCTION_CONSTRUCTOR'] },
    { name: 'GeneratorFunction 构造器', source: "GeneratorFunction('return 1')();", codes: ['FUNCTION_CONSTRUCTOR'] },
    { name: '动态 import()', source: "import('node:fs');", codes: ['DYNAMIC_IMPORT'] },
    { name: 'with 语句', source: 'with (config) { apply(); }', codes: ['WITH_STATEMENT'] },
    { name: 'new Proxy 劫持', source: 'new Proxy(target, handler);', codes: ['PROXY_USAGE'] },
    { name: 'Proxy 别名', source: 'const P = Proxy; new P({}, {});', codes: ['PROXY_USAGE'] },
    { name: 'Reflect 调用', source: "Reflect.get(target, 'key');", codes: ['REFLECT_USAGE'] },
    { name: 'globalThis 读取', source: 'const g = globalThis;', codes: ['SENSITIVE_GLOBAL_ACCESS'] },
    { name: 'window 读取', source: 'window.addEventListener("x", f);', codes: ['SENSITIVE_GLOBAL_ACCESS'] },
    { name: 'process 读取', source: 'process.exit(0);', codes: ['SENSITIVE_GLOBAL_ACCESS'] },
    { name: 'require 读取', source: "const fs = require('fs');", codes: ['SENSITIVE_GLOBAL_ACCESS'] },
  ];

  for (const item of cases) {
    test(item.name, () => {
      const result = review(item.source);
      assert.equal(result.ok, false, `片段应被拦截：${item.source}`);
      for (const code of item.codes) {
        assert.ok(hasCode(result, code), `期望包含 ${code}，实际 codes=${codes(result).join(',')}`);
      }
    });
  }

  test('逗号表达式间接 eval 形态被拦截', () => {
    const source: string = "(0, eval)('return 1');";
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'EVAL_USAGE'));
  });
});

describe('动态计算键深度合并越权', () => {
  const deepMergeSource = [
    'function deepMerge(target, source) {',
    '  for (const k in source) {',
    '    if (isPlainObject(source[k])) {',
    '      if (!target[k]) { target[k] = {}; }',
    '      deepMerge(target[k], source[k]);',
    '    } else {',
    '      target[k] = source[k];',
    '    }',
    '  }',
    '  return target;',
    '}',
    'deepMerge({}, userInput);',
  ].join('\n');

  test('for...in 深度合并循环的动态键写入被拦截', () => {
    const result = review(deepMergeSource);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'PROTOTYPE_POLLUTION'));
    const writes = pollutionFindings(result);
    assert.ok(writes.length >= 2, `应报告多处写入，实际 ${writes.length}`);
    assert.ok(writes.some((d) => d.confidence === 'medium'));
    for (const finding of writes) {
      assert.ok(finding.line >= 1 && finding.column >= 1);
    }
  });

  test('target[k1][k2] = v 双层不可信计算键被拦截', () => {
    const source = 'function inject(target, k1, k2, value) { target[k1][k2] = value; }';
    const result = review(source);
    assert.equal(result.ok, false);
    const writes = pollutionFindings(result);
    assert.ok(writes.length >= 2);
  });

  test('Object.assign 合并不可信源被拦截', () => {
    const source = [
      'function mergeAssign(target, src) {',
      '  Object.assign(target, src);',
      '}',
      'mergeAssign({}, user);',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(pollutionFindings(result).some((d) => d.detail?.sink === 'Object.assign'));
  });

  test('对象展开不可信源被拦截', () => {
    const source = 'function buildView(user) { return { ...user, safe: true }; }';
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(pollutionFindings(result).some((d) => d.detail?.sink === 'object-spread'));
  });

  test('常量危险键经 Object.assign 源对象被拦截', () => {
    const source = "Object.assign({}, { ['__proto__']: { polluted: true } });";
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'PROTOTYPE_POLLUTION'));
  });

  test('经方法调用转换的循环键仍按不可信动态键拦截', () => {
    const source = [
      'function merge(t, s) {',
      '  for (const k in s) {',
      '    const key = k.toLowerCase();',
      '    t[key] = s[k];',
      '  }',
      '}',
    ].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    assert.ok(hasCode(result, 'PROTOTYPE_POLLUTION'));
  });
});

describe('服务端接入 API', () => {
  test('SecurityReviewEngine 类与 scanScript 别名可用', () => {
    const engine = new SecurityReviewEngine();
    const safe = engine.review('const a = 1;');
    assert.equal(safe.ok, true);
    assert.equal(engine.isAllowed("eval('x')"), false);
    const scanned = scanScript("({}).constructor.constructor('return this')();");
    assert.equal(scanned.ok, false);
    assert.ok(scanned.diagnostics.some((d) => d.code === 'CONSTRUCTOR_ESCAPE'));
  });
});

describe('fail-closed 与源码定位', () => {
  test('未闭合字符串返回语法错误诊断', () => {
    const result = review("const s = 'abc;");
    assert.equal(result.ok, false);
    assert.ok(result.parseError);
    assert.equal(result.parseError?.code, 'SYNTAX_ERROR');
    assert.ok((result.parseError?.line ?? 0) >= 1);
  });

  test('畸形语法 fail-closed', () => {
    const result = review('function ( {');
    assert.equal(result.ok, false);
    assert.equal(result.parseError?.code, 'SYNTAX_ERROR');
  });

  test('非法字符词法畸形 fail-closed', () => {
    const result = review('const @ = 1;');
    assert.equal(result.ok, false);
    assert.ok(result.parseError);
  });

  test('超深嵌套拒绝（PARSE_DEPTH_EXCEEDED）', () => {
    const source = '('.repeat(300) + '1' + ')'.repeat(300);
    const result = review(source);
    assert.equal(result.ok, false);
    assert.equal(result.parseError?.code, 'PARSE_DEPTH_EXCEEDED');
  });

  test('多行源码诊断行列定位准确', () => {
    const source = ['const a = 1;', 'const b = 2;', 'const c = ;'].join('\n');
    const result = review(source);
    assert.equal(result.ok, false);
    assert.equal(result.parseError?.line, 3);
    assert.ok((result.parseError?.column ?? 0) > 0);
  });

  test('非字符串输入返回 INVALID_INPUT', () => {
    const result = reviewScript(123 as unknown as string);
    assert.equal(result.ok, false);
    assert.equal(result.diagnostics[0]?.code, 'INVALID_INPUT');
  });

  test('超长源码被拒绝', () => {
    const result = reviewScript('a'.repeat(1_000_001));
    assert.equal(result.ok, false);
    assert.equal(result.diagnostics[0]?.code, 'SOURCE_TOO_LARGE');
  });

  test('空源码安全', () => {
    const result = review('');
    assert.equal(result.ok, true);
    assert.equal(result.diagnostics.length, 0);
    assert.equal(isScriptAllowed(''), true);
  });

  test('结果结构包含 errors/warnings 分组且与 diagnostics 一致', () => {
    const result = review("eval('x'); const safe = 1;");
    assert.equal(result.errors.length, result.diagnostics.filter((d) => d.severity === 'error').length);
    assert.equal(result.warnings.length, result.diagnostics.filter((d) => d.severity === 'warning').length);
    assert.equal(result.errorCount, result.errors.length);
    assert.equal(result.engine.startsWith('gsb-js-security-reviewer@'), true);
    assert.equal(typeof reviewAlias, 'function');
  });
});
