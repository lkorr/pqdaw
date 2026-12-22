// FD.3 (docs/plans/FD.md "FD.3"; pq/document/modules.h "Spread"): generates the SCATTER tables of the Spread module —
// per lane count N (1 … 16) the constants t_i in (0, 1) of value_i = min + (max − min) · t_i.
//
// The rule (what tests/document/test_spread.cpp checks of the tables, independently of this script):
//   - stratified: lane i's t lies in the middle 80 % of the i-th of N equal parts of [0, 1] (ascending, never closer
//     than 0.2 / N, strictly inside (0, 1): no lane sits on min or max);
//   - at every TYPICAL RATIO max / min in kRatios (and at min = 0), no two lanes' values are within kTolerance
//     (relative) of a ratio p / q of whole numbers 1 ≤ q < p ≤ kMaxInt: echoes of two lanes do not land together
//     for the first kMaxInt rounds.
// Greedy: lane 0 first; each lane takes the first candidate of its stratum, in the order (i + 0.1 + 0.8 · frac(0.5 +
// k / φ)) / N for k = 0, 1, …, that holds the rule against the lanes before it. Deterministic.
//
//   node tools/fixtures/spread_scatter.mjs        prints the C++ table (src/document/src/modules.cpp kScatter: the counts one after another)
const kRatios = [1.5, 2, 3, 4, 5, 6, 8, 10, 12, 16, 20, Infinity];
const kMaxInt = 8;
const kTolerance = 5e-4;
const kCandidates = 10000;

const fractions = [];
for (let q = 1; q <= kMaxInt; ++q)
  for (let p = q + 1; p <= kMaxInt; ++p) {
    let a = p, b = q;
    while (b) [a, b] = [b, a % b];
    if (a === 1) fractions.push(p / q);
  }

function clear(ta, tb) {
  for (const rho of kRatios) {
    const va = rho === Infinity ? ta : 1 + (rho - 1) * ta, vb = rho === Infinity ? tb : 1 + (rho - 1) * tb;
    const r = Math.max(va, vb) / Math.min(va, vb);
    for (const f of fractions)
      if (Math.abs(r - f) < kTolerance * f) return false;
  }
  return true;
}

const phi = (Math.sqrt(5) - 1) / 2;
function scatter(n) {
  const t = [];
  for (let i = 0; i < n; ++i) {
    let found = false;
    for (let k = 0; k < kCandidates && !found; ++k) {
      const c = (i + 0.1 + 0.8 * ((0.5 + k * phi) % 1)) / n;
      const cand = Math.fround(c);  // a float32: what the table holds
      if (t.every((x) => clear(x, cand))) {
        t.push(cand);
        found = true;
        if (process.argv.includes("-v")) console.error(`N ${n} lane ${i}: candidate ${k}`);
      }
    }
    if (!found) throw new Error(`no candidate for lane ${i} of ${n}`);
  }
  return t;
}

const all = [];
for (let n = 1; n <= 16; ++n) {
  const t = scatter(n);
  all.push(`    // ${n}\n    ${t.map((x) => x.toPrecision(9) + "f").join(", ")}`);
}
console.log(`constexpr float kScatter[] = {\n${all.join(",\n")}};`);
