// Heuristic undefined-name scan: collect top-level/imported names and flag
// obvious bare identifiers that are never defined. This is a sanity net for
// environments without a real Python interpreter, not a full type checker.
const fs = require('fs');
const path = require('path');

function walk(dir) {
  const out = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const p = path.join(dir, entry.name);
    if (entry.isDirectory()) out.push(...walk(p));
    else if (entry.name.endsWith('.py')) out.push(p);
  }
  return out;
}

const BUILTINS = new Set([
  'abs', 'all', 'any', 'bool', 'dict', 'enumerate', 'float', 'int', 'isinstance',
  'len', 'list', 'max', 'min', 'range', 'set', 'str', 'sum', 'tuple', 'zip',
  'map', 'filter', 'sorted', 'object', 'super', 'print', 'ValueError', 'RuntimeError',
  'TypeError', 'NotImplementedError', 'property', 'staticmethod', 'classmethod',
  'hasattr', 'getattr', 'setattr', 'repr', 'issubclass', 'divmod', 'round',
  'frozenset', 'bytes', 'bytearray', 'unicode', 'long',
  'import', 'from', 'return', 'if', 'while', 'for', 'with', 'lambda', 'in',
  'not', 'and', 'or', 'else', 'elif', 'except', 'raise', 'assert', 'yield',
]);

function stripStringsAndComments(src) {
  let out = '';
  let i = 0;
  while (i < src.length) {
    const three = src.slice(i, i + 3);
    if (three === '"""' || three === "'''") {
      const end = src.indexOf(three, i + 3);
      i = end < 0 ? src.length : end + 3;
      out += ' ';
      continue;
    }
    const ch = src[i];
    if (ch === '"' || ch === "'") {
      let j = i + 1;
      while (j < src.length && src[j] !== ch) {
        if (src[j] === '\\') j++;
        j++;
      }
      i = j + 1;
      out += ' ';
      continue;
    }
    if (ch === '#') {
      while (i < src.length && src[i] !== '\n') i++;
      continue;
    }
    out += ch;
    i++;
  }
  return out;
}

function definedNames(src) {
  src = stripStringsAndComments(src);
  const names = new Set(BUILTINS);
  const collapsed = src.replace(
    /from\s+[.\w]+\s+import\s*\(([^)]*)\)/g,
    (_, inner) => 'from __pkg__ import ' + inner.replace(/\s+/g, ' ').trim()
  );
  const importRe = /(?:^|\n)\s*(?:from\s+[.\w]+\s+import\s+([\w*, ]+)|import\s+([\w.]+))/g;
  let m;
  while ((m = importRe.exec(collapsed))) {
    if (m[1]) m[1].replace(/[()]/g, '').split(',').forEach((n) => names.add(n.trim().split(/\s+as\s+/).pop()));
    if (m[2]) names.add(m[2].split('.')[0]);
  }
  const defRe = /(?:^|\n)\s*(?:async\s+)?(?:def|class)\s+([A-Za-z_]\w*)/g;
  while ((m = defRe.exec(collapsed))) names.add(m[1]);
  const assignRe = /(?:^|[^\w.])([A-Za-z_]\w*)\s*(?::[^=]+)?=(?!=)/g;
  while ((m = assignRe.exec(collapsed))) names.add(m[1]);
  const forRe = /for\s+([A-Za-z_]\w*)\s+in/g;
  while ((m = forRe.exec(collapsed))) names.add(m[1]);
  const withAsRe = /as\s+([A-Za-z_]\w*)/g;
  while ((m = withAsRe.exec(collapsed))) names.add(m[1]);
  const argRe = /def\s+\w+\(([^)]*)\)/g;
  while ((m = argRe.exec(collapsed))) {
    m[1].split(',').forEach((part) => {
      const name = part.trim().split(/[:=*]/)[0].trim();
      if (name) names.add(name);
    });
  }
  const decoRe = /@([A-Za-z_]\w*)/g;
  while ((m = decoRe.exec(collapsed))) names.add(m[1]);
  return names;
}

let failures = 0;
for (const file of walk(process.argv[2])) {
  const raw = fs.readFileSync(file, 'utf8');
  const src = stripStringsAndComments(raw);
  const defined = definedNames(src);
  const used = new Set();
  const callRe = /(?:^|[^\w.])([A-Za-z_]\w*)\s*\(/g;
  let m;
  while ((m = callRe.exec(src))) used.add(m[1]);
  for (const name of used) {
    if (!defined.has(name) && !name.startsWith('test_')) {
      console.error(`WARN ${file}: possibly undefined callable '${name}'`);
      failures++;
    }
  }
}
if (!failures) console.log('name_check: no obvious undefined callables');
process.exit(failures ? 1 : 0);
