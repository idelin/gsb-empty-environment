// Lightweight delimiter-balance / string-scan sanity check for the Python
// sources (used because the agent sandbox has no runnable Python). It is not a
// substitute for `pytest` in a real PyTorch environment.
import fs from 'node:fs';
import path from 'node:path';

const root = path.resolve(new URL('..', import.meta.url).pathname);
const files = [];
const walk = (dir) => {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    if (entry.name === '.git' || entry.name === 'node_modules') continue;
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) walk(full);
    else if (entry.name.endsWith('.py')) files.push(full);
  }
};
walk(root);

let bad = 0;
for (const file of files) {
  const src = fs.readFileSync(file, 'utf8');
  const stack = [];
  const pairs = { ')': '(', ']': '[', '}': '{' };
  let i = 0, line = 1, state = 'code'; // code | linecomment | str | tstr
  let quote = '', triple = false;
  while (i < src.length) {
    const c = src[i], n = src[i + 1];
    if (c === '\n') { line++; if (state === 'linecomment') state = 'code'; i++; continue; }
    if (state === 'linecomment') { i++; continue; }
    if (state === 'str' || state === 'tstr') {
      if (state === 'tstr') {
        if (c === quote && n === quote && src[i + 2] === quote) { state = 'code'; i += 3; continue; }
      } else if (c === '\\') { i += 2; continue; }
      else if (c === quote) { state = 'code'; i++; continue; }
      i++; continue;
    }
    if (c === '#') { state = 'linecomment'; i++; continue; }
    if ((c === '"' || c === "'")) {
      if (n === c && src[i + 2] === c) { state = 'tstr'; quote = c; i += 3; continue; }
      state = 'str'; quote = c; i++; continue;
    }
    if (c === '(' || c === '[' || c === '{') stack.push({ c, line });
    else if (c === ')' || c === ']' || c === '}') {
      const top = stack.pop();
      if (!top || top.c !== pairs[c]) {
        console.log(`UNBALANCED ${path.relative(root, file)}:${line} unexpected ${c}`);
        bad++;
        break;
      }
    }
    i++;
  }
  if (state !== 'code') { console.log(`UNCLOSED STRING/COMMENT ${path.relative(root, file)} state=${state}`); bad++; }
  if (stack.length) {
    console.log(`UNCLOSED ${path.relative(root, file)}: ${stack.map(s => `${s.c}@${s.line}`).join(', ')}`);
    bad++;
  }
}
console.log(bad === 0 ? `BALANCE OK (${files.length} python files)` : `${bad} problem(s)`);
process.exit(bad === 0 ? 0 : 1);
