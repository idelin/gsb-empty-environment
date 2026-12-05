function decodeLine(line) {
  const out = [];
  const len = (line.charCodeAt(0) - 32) & 63;
  for (let i = 1; i < line.length && out.length < len; i += 4) {
    const c = [0, 1, 2, 3].map((j) => ((line.charCodeAt(i + j) || 32) - 32) & 63);
    out.push((c[0] << 2) | (c[1] >> 4));
    if (out.length < len) out.push(((c[1] & 15) << 4) | (c[2] >> 2));
    if (out.length < len) out.push(((c[2] & 3) << 6) | c[3]);
  }
  return Buffer.from(out);
}

const lines = process.argv.slice(2);
for (const line of lines) {
  const b = decodeLine(line);
  console.log(b.toString('hex'), b.length, JSON.stringify(b.toString('latin1')));
}
