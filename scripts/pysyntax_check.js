// Lightweight Python structural checker (bracket balance + indentation).
// Used only because this sandbox ships no runnable Python interpreter.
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

function check(file) {
  const src = fs.readFileSync(file, 'utf8');
  let paren = 0, bracket = 0, brace = 0;
  const indents = [0];
  const lines = src.split('\n');
  for (let i = 0; i < lines.length; i++) {
    const raw = lines[i];
    if (raw.trim() === '' || raw.trimStart().startsWith('#')) continue;
    const indent = raw.match(/^\s*/)[0].replace(/\t/g, '    ').length;
    if (paren === 0 && bracket === 0 && brace === 0) {
      const top = indents[indents.length - 1];
      if (indent > top) indents.push(indent);
      while (indent < indents[indents.length - 1]) indents.pop();
      if (indent !== indents[indents.length - 1]) {
        throw new Error(`${file}:${i + 1} inconsistent indentation (${indent})`);
      }
    }
    let inString = null;
    for (let c = 0; c < raw.length; c++) {
      const three = raw.slice(c, c + 3);
      if (!inString && (three === '"""' || three === "'''")) {
        inString = three; c += 2; continue;
      }
      if (inString && three === inString) { inString = null; c += 2; continue; }
      if (inString) continue;
      if (raw[c] === '#') break;
      const ch = raw[c];
      if (ch === '(') paren++;
      else if (ch === ')') paren--;
      else if (ch === '[') bracket++;
      else if (ch === ']') bracket--;
      else if (ch === '{') brace++;
      else if (ch === '}') brace--;
      if (paren < 0 || bracket < 0 || brace < 0) {
        throw new Error(`${file}:${i + 1} unmatched closing bracket`);
      }
    }
  }
  if (paren || bracket || brace) {
    throw new Error(`${file}: unclosed brackets (${paren},${bracket},${brace})`);
  }
  return true;
}

let ok = true;
for (const root of process.argv.slice(2)) {
  for (const file of walk(root)) {
    try { check(file); console.log('OK   ', file); }
    catch (error) { ok = false; console.error('FAIL ', error.message); }
  }
}
process.exit(ok ? 0 : 1);
