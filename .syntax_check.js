const fs = require("fs");
const files = process.argv.slice(2);
let failed = false;
for (const file of files) {
  const text = fs.readFileSync(file, "utf8");
  let depth = 0;
  let i = 0;
  let mode = "code";
  let quote = "";
  let line = 1;
  while (i < text.length) {
    const c = text[i];
    const n = text[i + 1];
    if (c === "\n") line++;
    if (mode === "code") {
      if (c === "#") { mode = "comment"; i++; continue; }
      if (c === "'" || c === '"') {
        const triple = text.slice(i, i + 3);
        if (triple === c.repeat(3)) { mode = "triple"; quote = c; i += 3; continue; }
        mode = "string"; quote = c; i++; continue;
      }
      if ("([{".includes(c)) depth++;
      else if (")]}".includes(c)) {
        depth--;
        if (depth < 0) { console.error(file + ":" + line + " unmatched " + c); failed = true; }
      }
      i++; continue;
    }
    if (mode === "comment") {
      if (c === "\n") mode = "code";
      i++; continue;
    }
    if (mode === "triple") {
      if (text.slice(i, i + 3) === quote.repeat(3)) { mode = "code"; i += 3; continue; }
      i++; continue;
    }
    if (mode === "string") {
      if (c === "\\") { i += 2; continue; }
      if (c === quote) mode = "code";
      i++; continue;
    }
  }
  if (depth !== 0) { console.error(file + ": bracket depth " + depth); failed = true; }
}
if (failed) process.exit(1);
