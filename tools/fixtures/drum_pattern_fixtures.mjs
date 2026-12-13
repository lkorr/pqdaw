// Generates tests/engine/fixtures/drum_pattern_map.json and drum_pattern_song.json by running lattice's ORIGINAL
// GrooveMapper engine (TypeScript, packages/groove-mapper/src/engine) under Node (DR.2, docs/plans/DR.md). Nothing is
// re-implemented here: the script imports grid.ts / mapping.ts / song.ts from the lattice checkout and writes down
// what they return. tests/engine/test_drum_pattern.cpp compares pq/engine/drum_pattern.h against it.
//
//   node tools/fixtures/drum_pattern_fixtures.mjs <path to the lattice checkout>
//
// Needs a Node that runs TypeScript by stripping types (22.18+ / 24 / 26); lattice's sources import each other
// without file extensions and through the workspace name `@lattice/time`, which the resolve hook below maps to files.
//
// drum_pattern_map.json   `gridAt` features and `mapBase`'s nine role arrays for
//                         figures {16 straight, 8 straight, 12 (triplet 8ths), 3L5s / 5L3s / 2L5s / 3L4s at L:s 2:1 and
//                         3:2, swung 8ths 2:1, 7 in 7/8 as 3+2+2, 8 straight with its own step levels} × 7 modes × density {0.6, 1, 1.4} × ghost {0, 1} ×
//                         2 seeds (open = 1).
// drum_pattern_song.json  `realise` (the phrase layer) with lattice's dice forced so that it is deterministic:
//                         vary 0, overBar 0, fillFreq 3 (every phrase boundary of level 0 … 2 fills), subAmt 0 or 2
//                         (never / always), no foley. pqdaw's knobs map to lattice's params as `latticeParams` below.
//                         DR.6: slow keeper notes only with Subdivide (slowOn = subdivide > 0; the "slow" config has
//                         Subdivide 1), and pqdaw's inner fills are 1.2 × (Fill − 1) beats long — lattice's 0.6 ×
//                         Fill only at Fill 2 — so phrases with inner boundaries are run at Fill 2 ("inner fills",
//                         "ride, bells, inner fills") and the other configs have phrases of 2 bars (no inner
//                         boundary). pqdaw splits a long step with Subdivide × (0.5 + 0.5 vf) from a per-step seed,
//                         lattice's "always" (subAmt 2) is that only where vf = 1 (the last bar of a phrase part):
//                         the test compares the other subdivided bars by rule.

import fs from 'node:fs';
import path from 'node:path';
import { registerHooks } from 'node:module';
import { fileURLToPath, pathToFileURL } from 'node:url';

const lattice = process.argv[2];
if (!lattice) {
  console.error('usage: node drum_pattern_fixtures.mjs <lattice checkout>');
  process.exit(2);
}
const latticeRoot = path.resolve(lattice);
const engineDir = path.join(latticeRoot, 'packages/groove-mapper/src/engine');
const timeSrc = path.join(latticeRoot, 'packages/time/src');

registerHooks({
  resolve(specifier, context, nextResolve) {
    if (specifier.startsWith('@lattice/time/'))
      return { url: pathToFileURL(path.join(timeSrc, specifier.slice('@lattice/time/'.length) + '.ts')).href, shortCircuit: true };
    if (specifier.startsWith('.') && !path.extname(specifier) && context.parentURL?.startsWith('file:')) {
      const file = path.resolve(path.dirname(fileURLToPath(context.parentURL)), specifier + '.ts');
      if (fs.existsSync(file)) return { url: pathToFileURL(file).href, shortCircuit: true };
    }
    return nextResolve(specifier, context);
  },
});
const load = (file) => import(pathToFileURL(file).href);
const { gridAt, targetOf } = await load(path.join(engineDir, 'grid.ts'));
const { MODES, BASE_KEYS, mapBase } = await load(path.join(engineDir, 'mapping.ts'));
const { realise } = await load(path.join(engineDir, 'song.ts'));
const { defaults } = await load(path.join(engineDir, 'params.ts'));
const { classesOf, gapsOf } = await load(path.join(timeSrc, 'build/rhythm.ts'));

const here = path.dirname(fileURLToPath(import.meta.url));
const outDir = path.resolve(here, '../../tests/engine/fixtures');
fs.mkdirSync(outDir, { recursive: true });

const num = (x) => Number(Number(x).toPrecision(7));
const nums = (a) => Array.from(a, num);

// ---- figures (as lattice's own tests build them: gaps → onsets, classes from the gaps) -----------------------------
function figure(name, gaps, seconds, beats, groups = 'auto', vel = null) {
  const S = gaps.reduce((a, b) => a + b, 0);
  const on = [];
  let a = 0;
  for (const g of gaps) {
    on.push(a / S);
    a += g;
  }
  return { name, groups, fig: { on, vel: vel ?? on.map(() => 0.85), cls: classesOf(gapsOf(on)), seconds, beats } };
}
// The maximally even word of nL long and nS short steps (true = long).
function mosWord(nL, nS) {
  const n = nL + nS;
  return Array.from({ length: n }, (_, i) => Math.floor(((i + 1) * nL) / n) - Math.floor((i * nL) / n) === 1);
}
const mos = (nL, nS, L, s) => mosWord(nL, nS).map((long) => (long ? L : s));
const ones = (n) => Array(n).fill(1);

const FIGURES = [
  figure('16 straight', ones(16), 2, 4),
  figure('8 straight', ones(8), 2, 4),
  figure('12 triplet 8ths', ones(12), 2, 4),
  figure('3L5s 2:1', mos(3, 5, 2, 1), 2, 4),
  figure('3L5s 3:2', mos(3, 5, 3, 2), 2, 4),
  figure('5L3s 2:1', mos(5, 3, 2, 1), 2, 4),
  figure('5L3s 3:2', mos(5, 3, 3, 2), 2, 4),
  figure('2L5s 2:1', mos(2, 5, 2, 1), 2, 4),
  figure('2L5s 3:2', mos(2, 5, 3, 2), 2, 4),
  figure('3L4s 2:1', mos(3, 4, 2, 1), 2, 4),
  figure('3L4s 3:2', mos(3, 4, 3, 2), 2, 4),
  figure('swung 8ths 2:1', [2, 1, 2, 1, 2, 1, 2, 1], 2, 4),
  figure('7 in 7/8', ones(7), 1.75, 7, '3+2+2'),
  figure('8 straight, accented', ones(8), 2, 4, 'auto', [1, 0.5, 0.7, 0.5, 0.9, 0.4, 0.7, 0.6]), // the figure's own levels
];

// What pqdaw's kernel is given for a figure: the played phases (lattice's grid at morph 1), the length class as its
// depth (0 = the long / only class, 1 = the short one), each step's level (1 = the loudest), the beats, the parsed
// beat groups and the bar length.
function figureJson(f) {
  const T = targetOf(f.fig);
  const G = gridAt(T, 1, f.fig.beats, f.groups, true);
  return {
    name: f.name,
    beats: G.P,
    groups: G.groups,
    groupsText: f.groups,
    barMs: f.fig.seconds * 1000,
    phase: G.t, // full precision: the port reads the same doubles
    cls: T.depth,
    amp: nums(T.amp),
    G,
    T,
  };
}

const FEATURES = ['post', 'pre', 'postN', 'shortN', 'isS', 'isL', 'arrival', 'depth', 'dN', 'dev', 'W', 'A', 'C', 'Lf', 'cons', 'amb'];

// ---- drum_pattern_map.json -------------------------------------------------------------------------------------------
{
  const figures = [];
  for (const f of FIGURES) {
    const j = figureJson(f);
    const features = {};
    for (const k of FEATURES) features[k] = nums(j.G.F.map((x) => x[k]));
    const cases = [];
    for (let m = 0; m < MODES.length; m++)
      for (const density of [0.6, 1, 1.4])
        for (const ghost of [0, 1])
          for (const seed of [1, 20261212]) {
            const R = mapBase(j.G, MODES[m], { density, ghost, open: 1 }, seed);
            // one row per role array, in BASE_KEYS order
            cases.push({ mode: m, density, ghost, open: 1, seed, roles: BASE_KEYS.map((k) => nums(R[k])) });
          }
    figures.push({
      name: j.name, beats: j.beats, groups: j.groups, groupsText: j.groupsText, barMs: j.barMs, phase: j.phase, cls: j.cls, amp: j.amp,
      ratio: num(j.G.r), regime: nums(['even', 'lilt', 'temp', 'shuf', 'dot'].map((k) => j.G.rw[k])), bElem: num(j.G.bElem),
      lam: num(j.T.lam), features, cases,
    });
  }
  const out = { source: 'lattice packages/groove-mapper/src/engine (gridAt, mapBase)', modes: MODES.map((m) => m.id), roleKeys: BASE_KEYS, figures };
  const file = path.join(outDir, 'drum_pattern_map.json');
  fs.writeFileSync(file, JSON.stringify(out) + '\n');
  console.log(file, fs.statSync(file).size, 'bytes,', figures.reduce((s, f) => s + f.cases.length, 0), 'cases');
}

// ---- drum_pattern_song.json ------------------------------------------------------------------------------------------
// pqdaw's knobs → lattice's params (docs/plans/DR.md "Params"); everything not named keeps lattice's default.
function latticeParams(k) {
  return {
    ...defaults(),
    mode: MODES[k.feel].id,
    phrase: k.phrase,
    groups: k.groupsText,
    energy: k.density, // Density is lattice's energy (density stays 1): it scales kicks / snares / ghosts / fills
    density: 1,
    ghost: k.ghosts,
    open: k.open,
    bell: 0.35 * k.open, // with a Ride keeper Open sets the bell accents (lattice's default 0.35 at Open 1)
    subOn: k.subdivide > 0,
    slowOn: k.subdivide > 0, // DR.6: slow keeper notes are subdivisions too: none at Subdivide 0
    subAmt: k.subdivide >= 1 ? 2 : 0, // 2: lattice's dice always say "split"
    fillOn: k.fill > 0,
    fillFreq: 3, // every boundary of level 0 … 2 fills (3 × LVLW[2] > 1)
    fillLen: k.fill,
    overBar: 0,
    vary: 0,
    flamOn: k.flam > 0,
    flamAmt: k.flam,
    human: 10 * k.humanise,
    velHum: (0.08 / 0.3) * k.humanise,
    linear: k.linear,
    foleyOn: false,
    lengths: k.lengths,
  };
}
const ROW_INDEX = { kick: 0, snare: 1, hat: 2, openhat: 3, ride: 4, bell: 5, tom: 6, perc: 7, perc2: 8, shaker: 9, crash: 10 };
const KIND_INDEX = { g: 0, f: 1, o: 2 };
const FULL = { ride: true, hat: true, click: false, crash: true, toms: 3 };
const BARE = { ride: false, hat: true, click: false, crash: false, toms: 0 };

// The knob sets; `laneL` / `laneS` are pqdaw's lane choices (0 Auto, 1 Off, 2 + role).
const CONFIGS = [
  { id: 'default', density: 1, ghosts: 1, open: 1, subdivide: 0, fill: 1, flam: 1, humanise: 0.3, phrase: 2, linear: false, kit: FULL },
  { id: 'inner fills', density: 1, ghosts: 1, open: 1, subdivide: 0, fill: 2, flam: 1, humanise: 0.3, phrase: 4, linear: false, kit: FULL },
  { id: 'ride, bells, inner fills', density: 1.4, ghosts: 1.5, open: 2, subdivide: 0, fill: 2, flam: 1.5, humanise: 0.3, phrase: 8, linear: false, kit: FULL, only: '16 straight' },
  { id: 'linear, bare kit', density: 1, ghosts: 1, open: 1, subdivide: 0, fill: 1.5, flam: 1, humanise: 0, phrase: 2, linear: true, kit: BARE },
  { id: 'subdivide', density: 1, ghosts: 1, open: 1, subdivide: 1, fill: 0, flam: 1, humanise: 0.3, phrase: 2, linear: false, kit: FULL },
  { id: 'slow', density: 1, ghosts: 1, open: 1, subdivide: 1, fill: 0, flam: 1, humanise: 0.3, phrase: 2, linear: false, kit: FULL, seconds: 6 },
  { id: 'lanes', density: 1, ghosts: 1, open: 1, subdivide: 0, fill: 1, flam: 0, humanise: 0.3, phrase: 2, linear: false, kit: FULL, laneL: 'perc', laneS: 'off' },
];
const SONG_FIGURES = ['16 straight', '3L5s 2:1', 'swung 8ths 2:1', '7 in 7/8', '8 straight, accented'];
{
  const runs = [];
  for (const f of FIGURES.filter((x) => SONG_FIGURES.includes(x.name)))
    for (const c of CONFIGS) {
      if (c.only && c.only !== f.name) continue;
      for (let feel = 0; feel < MODES.length; feel++) {
        const fig = { ...f.fig, seconds: c.seconds ?? f.fig.seconds };
        const j = figureJson({ ...f, fig });
        // lattice names classes by size ('S' the shortest); a one-class figure is all 'S' = pqdaw's class 0
        const twoClasses = new Set(fig.cls).size > 1;
        const lengths = {};
        if (c.laneL) lengths[twoClasses ? 'L' : 'S'] = c.laneL;
        if (c.laneS && twoClasses) lengths.S = c.laneS;
        const seed = 7 + feel;
        const knobs = {
          feel, density: c.density, ghosts: c.ghosts, open: c.open, subdivide: c.subdivide, fill: c.fill, flam: c.flam,
          humanise: c.humanise, phrase: c.phrase, linear: c.linear, seed, laneL: c.laneL ?? 'auto', laneS: c.laneS ?? 'auto',
        };
        const { bars } = realise(fig, latticeParams({ ...knobs, groupsText: f.groups, lengths }), seed, c.kit);
        runs.push({
          figure: j.name, config: c.id, beats: j.beats, groups: j.groups, barMs: j.barMs, phase: j.phase, cls: j.cls, amp: j.amp,
          kit: { ride: c.kit.ride, hat: c.kit.hat, crash: c.kit.crash, toms: c.kit.toms }, knobs,
          bars: bars.map((b) => ({
            fill: b.fill, style: b.fillStyle ?? '', anticipated: b.anticipated, tied: b.tied, crashAt: b.crashAt ?? -1,
            // [t, row, vel, step, kind, flags (1 ghost, 2 foot, 4 keeper ghost), tomIdx, jit ms, flam ms]
            events: b.events.map((e) => [
              num(e.t), ROW_INDEX[e.row], num(e.vel), e.i, KIND_INDEX[e.kind], (e.ghost ? 1 : 0) | (e.foot ? 2 : 0) | (e.kg ? 4 : 0),
              e.tomIdx ?? 0, num(e.jit), num(e.flamMs),
            ]),
          })),
        });
      }
    }
  const out = { source: 'lattice packages/groove-mapper/src/engine (realise)', rows: Object.keys(ROW_INDEX), runs };
  const file = path.join(outDir, 'drum_pattern_song.json');
  fs.writeFileSync(file, JSON.stringify(out) + '\n');
  console.log(file, fs.statSync(file).size, 'bytes,', runs.length, 'runs');
}
