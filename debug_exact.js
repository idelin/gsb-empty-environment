const fs = require('fs');

function decode(bits) {
  const sign = bits >> 63n;
  const exp = Number((bits >> 52n) & 0x7ffn);
  const frac = bits & ((1n << 52n) - 1n);
  let mant;
  let e;
  if (exp === 0) {
    mant = frac;
    e = -1074;
  } else {
    mant = (1n << 52n) | frac;
    e = exp - 1023 - 52;
  }
  return { m: sign ? -mant : mant, e };
}

const rows = fs.readFileSync('points_dump.txt', 'utf8').trim().split(/\n/);
const pts = rows.map((line) => line.trim().split(/\s+/).map((x) => decode(BigInt(x)));

function exactIncircle(i, j, k, l) {
  const coords = [pts[i][0], pts[i][1], pts[j][0], pts[j][1],
                  pts[k][0], pts[k][1], pts[l][0], pts[l][1]];
  let emin = Infinity;
  for (const c of coords) if (c.m !== 0n && c.e < emin) emin = c.e;
  if (!Number.isFinite(emin)) emin = -1074;
  const v = coords.map((c) => c.m << BigInt(c.e - emin));
  const [ax, ay, bx, by, cx, cy, dx, dy] = v;
  const adx = ax - dx, ady = ay - dy;
  const bdx = bx - dx, bdy = by - dy;
  const cdx = cx - dx, cdy = cy - dy;
  const det = (adx*adx + ady*ady) * (bdx*cdy - bdy*cdx)
            + (bdx*bdx + bdy*bdy) * (cdx*ady - cdy*adx)
            + (cdx*cdx + cdy*cdy) * (adx*bdy - ady*bdx);
  return det;
}

const det = exactIncircle(181, 183, 180, 64);
console.log('det sign', det > 0n ? 1 : det < 0n ? -1 : 0, 'digits', det.toString().length);
console.log(det.toString().slice(0, 80));
