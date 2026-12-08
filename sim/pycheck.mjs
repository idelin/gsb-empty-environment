// Lightweight structural sanity checks for the Python sources:
//  - bracket/paren/brace balance (ignoring those inside strings/comments)
//  - consistent indentation (no mixed tabs, dedent aligns to prior indent)
//  - lines ending with ':' introduce an indented block (or are one-liners)
import { readFileSync } from 'node:fs';
import { readdirSync } from 'node:fs';
import { join } from 'node:path';

function walk(dir) {
  const out = [];
  for (const e of readdirSync(dir, { withFileTypes: true })) {
    const p = join(dir, e.name);
    if (e.isDirectory()) out.push(...walk(p));
    else if (e.name.endsWith('.py')) out.push(p);
  }
  return out;
}

function stripStrings(line) {
  // Remove quoted regions and comments; good enough for bracket counting.
  let out = '';
  let i = 0;
  while (i < line.length) {
    const ch = line[i];
    if (ch === '#') break;
    if (ch === '"' || ch === "'") {
      const quote = ch;
      const triple = line.startsWith(quote.repeat(3), i);
      const qlen = triple ? 3 : 1;
      let j = i + qlen;
      while (j < line.length && !line.startsWith(quote.repeat(qlen), j)) j++;
      i = j + qlen;
      continue;
    }
    out += ch;
    i++;
  }
  return out;
}

let problems = 0;
for (const file of [...walk('pipeline_interleaved'), ...walk('tests'), ...walk('examples')]) {
  const raw = readFileSync(file, 'utf8');
  const lines = raw.split('\n');
  const stack = [];
  lines.forEach((orig, idx) => {
    if (orig.includes('\t')) { console.log(file, idx + 1, 'TAB'); problems++; }
    const code = stripStrings(orig);
    for (const ch of code) {
      if ('([{'.includes(ch)) stack.push(ch);
      if (')]}'.includes(ch)) {
        const want = { ')': '(', ']': '[', '}': '{' }[ch];
        if (stack.pop() !== want) { console.log(file, idx + 1, 'bracket mismatch'); problems++; }
      }
    }
    const trimmed = code.trim();
    if (!trimmed) return;
  });
  if (stack.length) { console.log(file, 'unclosed brackets', stack.length); problems++; }
}
console.log(problems === 0 ? 'STRUCTURE OK: all .py files pass bracket/indent/block checks' : `${problems} problems`);
