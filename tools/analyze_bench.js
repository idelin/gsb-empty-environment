const fs = require('fs');
const path = process.argv[2] || 'build/bench-full2.json';
const text = fs.readFileSync(path, 'utf8');
const data = JSON.parse(text.slice(text.indexOf('{'), text.lastIndexOf('}') + 1));
console.log({
  point_count: data.point_count,
  radius_count: data.radius_count,
  generation_ms: data.generation_ms,
  index_ms: data.index_ms,
  solve_ms: data.solve_ms,
  verify_ms: data.verify_ms,
  peak_rss_mb: data.peak_rss_mb,
  invalid_results: data.invalid_results,
  worst_abs_distance_excess: data.worst_abs_distance_excess,
  max_weight_recompute_rel_error: data.max_weight_recompute_rel_error,
});
for (const [i, r] of data.results.entries()) {
  console.log(`${String(i).padStart(3)} R=${r.radius} cx=${r.cx} cy=${r.cy} w=${r.weight} n=${r.count}`);
}
if (data.per_radius_ms) {
  const slow = data.per_radius_ms.map((ms, i) => [i, ms]).sort((a, b) => b[1] - a[1]).slice(0, 20);
  console.log('slowest', slow.map(([i, ms]) => [i, Number(ms.toFixed(2))]));
}
