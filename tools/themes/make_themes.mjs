// TH.1: derives the theme presets (assets/themes/*.json) from the default theme (ableton-dark.json, "Slate").
//
//   node tools/themes/make_themes.mjs
//
// Each preset is a recipe applied to every colour token of the default file, in OKLCH:
//   - chrome neutrals (surfaces, lanes, rulers, menus, fields: low chroma) take the preset's hue and chroma and a
//     lightness map (darker for the dark presets; inverted into cream for Cream Board, whose text turns dark);
//   - named accents are replaced (the cable colours, the ruler numbers, selection), the rest of the data colours
//     (clip palette, syntax, MOS data, automation red, solo / arm) stay as they are;
//   - devices keep their normal form (the mocks' F row: "devices in their normal form, theme around them") unless the
//     recipe says `devices: true` (Night Etch, Cream Board: dark chips in the preset's hue, gold values recoloured).
// The mocks are tests/views/fixtures/themes/ref/*.png. Edit a recipe here and rerun; the files are generated.

import fs from 'node:fs';
import path from 'node:path';
import url from 'node:url';

const root = path.resolve(path.dirname(url.fileURLToPath(import.meta.url)), '../..');
const dir = path.join(root, 'assets/themes');
const base = JSON.parse(fs.readFileSync(path.join(dir, 'ableton-dark.json'), 'utf8'));

// --- colour maths (sRGB <-> OKLab / OKLCH) ---------------------------------------------------------------------
const lin = (v) => (v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4);
const gam = (v) => (v <= 0.0031308 ? 12.92 * v : 1.055 * v ** (1 / 2.4) - 0.055);
function parse(hex) {
  const n = (i) => parseInt(hex.slice(i, i + 2), 16);
  return {r: n(1), g: n(3), b: n(5), a: hex.length === 9 ? n(7) : 255};
}
function fmt({r, g, b, a}) {
  const h = (v) => Math.max(0, Math.min(255, Math.round(v))).toString(16).padStart(2, '0').toUpperCase();
  return '#' + h(r) + h(g) + h(b) + (a === 255 ? '' : h(a));
}
function toLch({r, g, b}) {
  const R = lin(r / 255), G = lin(g / 255), B = lin(b / 255);
  const l = Math.cbrt(0.4122214708 * R + 0.5363325363 * G + 0.0514459929 * B);
  const m = Math.cbrt(0.2119034982 * R + 0.6806995451 * G + 0.1073969566 * B);
  const s = Math.cbrt(0.0883024619 * R + 0.2817188376 * G + 0.6299787005 * B);
  const L = 0.2104542553 * l + 0.793617785 * m - 0.0040720468 * s;
  const A = 1.9779984951 * l - 2.428592205 * m + 0.4505937099 * s;
  const Bb = 0.0259040371 * l + 0.7827717662 * m - 0.808675766 * s;
  return {L, C: Math.hypot(A, Bb), h: (Math.atan2(Bb, A) * 180) / Math.PI};
}
function fromLch({L, C, h}, a = 255) {
  // Lower the chroma until the colour fits in sRGB.
  for (let c = C; ; c *= 0.92) {
    const A = c * Math.cos((h * Math.PI) / 180), Bb = c * Math.sin((h * Math.PI) / 180);
    const l = (L + 0.3963377774 * A + 0.2158037573 * Bb) ** 3;
    const m = (L - 0.1055613458 * A - 0.0638541728 * Bb) ** 3;
    const s = (L - 0.0894841775 * A - 1.291485548 * Bb) ** 3;
    const rgb = [
      4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
      -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
      -0.0041960863 * l - 0.7034186147 * m + 1.707614701 * s,
    ];
    if (rgb.every((v) => v >= -1e-4 && v <= 1 + 1e-4) || c < 1e-4)
      return {r: gam(Math.max(0, Math.min(1, rgb[0]))) * 255, g: gam(Math.max(0, Math.min(1, rgb[1]))) * 255,
              b: gam(Math.max(0, Math.min(1, rgb[2]))) * 255, a};
  }
}
const clamp01 = (v) => Math.max(0, Math.min(1, v));
// WCAG 2.x contrast (as pq::ui::contrastRatio).
const relLum = ({r, g, b}) => 0.2126 * lin(r / 255) + 0.7152 * lin(g / 255) + 0.0722 * lin(b / 255);
const contrast = (x, y) => {
  const a = relLum(x), b = relLum(y);
  return (Math.max(a, b) + 0.05) / (Math.min(a, b) + 0.05);
};
// SW.U2: `hex` darkened in OKLCH (hue kept) until it reads at `min`:1 on `bgHex` (a data colour drawn as text on a
// light ground: the MOS views' interval and mode labels on Cream Board).
function darkenTo(hex, bgHex, min) {
  const c = parse(hex), bg = parse(bgHex);
  const lch = toLch(c);
  for (let L = lch.L; L > 0.05; L -= 0.01) {
    const d = fromLch({L, C: lch.C, h: lch.h}, c.a);
    if (contrast(d, bg) >= min) return fmt(d);
  }
  return fmt({r: 0, g: 0, b: 0, a: c.a});
}

// --- token classes --------------------------------------------------------------------------------------------------
// Device panels and faces: their normal form unless a recipe restyles devices.
const isDevice = (k) =>
  k.startsWith('device.') || k.startsWith('face.') ||
  /^circuit\.(symbol|pinText|terminalFill|paramFill|ioFill|subcircuit|probe|cost)/.test(k);
// Lines drawn between chrome surfaces: on a light theme they stay darker than the surfaces they separate.
const isLine = (k) =>
  /(border|Border|separator|divider|gridLine|boxBorder|Edge)$/.test(k) && !k.startsWith('device.') && !k.startsWith('face.');
// The default theme's gold (values, activators, focus, the selected outline): recoloured when a recipe sets `gold`.
const GOLD = new Set(['#FFC658', '#F0B85A', '#FFC65833', '#FFC6581F', '#FFC65866', '#D6CDA8']);
const goldTokens = new Set([
  'field.borderFocus', 'accent.primary', 'accent.activator', 'accent.focus', 'mixer.activatorOn', 'mixer.postOn',
  'circuit.selected', 'circuit.rubberBand', 'circuit.rubberBandEdge', 'device.jackRingHover', 'device.activatorOn',
  'device.knob', 'device.curve', 'device.curveFill', 'device.band', 'face.value', 'face.valueDriven', 'face.on', 'code.warning',
]);

// Ink on data colours (clip names on the clip palette, key labels on the keys): never retinted.
const KEEP = new Set(['clip.text', 'clip.textLight', 'roll.keyWhite', 'roll.keyBlack', 'roll.keyText', 'roll.keyLarge',
  'roll.keySmall', 'roll.keyTonic', 'roll.keyExtra', 'mosChart.markerText']);

function isNeutral(c) {
  const {L, C} = toLch(c);
  return C < 0.055 && L > 0.02 && L < 0.985;  // pure black / white (often translucent) stay as they are
}

// --- recipes --------------------------------------------------------------------------------------------------------
// hue / chroma: the neutrals' new tint; dark: lightness scale of the dark neutrals (light ones, the text, stay);
// cables: audio + modulation wire colours; accent: ruler numbers, start marker, selection; gold: the gold family's
// replacement (devices: true only); light: Cream Board's inversion.
const recipes = [
  {id: 'oxblood', name: 'Oxblood', hue: 18, chroma: 0.032, dark: 0.74, wireAudio: '#E0363E', wireMod: '#EDE2CE',
   accent: '#E8545A'},
  {id: 'amber-scope', name: 'Amber Scope', hue: 70, chroma: 0.03, dark: 0.74, wireAudio: '#F2A62A', wireMod: '#F1E6C8',
   accent: '#F5AE3A'},
  {id: 'verdigris', name: 'Verdigris', hue: 172, chroma: 0.03, dark: 0.76, wireAudio: '#52D6A8', wireMod: '#F08A3C',
   accent: '#5ADBB0'},
  {id: 'plum-orb', name: 'Plum Orb', hue: 335, chroma: 0.034, dark: 0.74, wireAudio: '#EE4F8A', wireMod: '#F25A6E',
   accent: '#F06A9A'},
  {id: 'night-etch', name: 'Night Etch', hue: 18, chroma: 0.026, dark: 0.6, wireAudio: '#E3343C', wireMod: '#F2E8DA',
   accent: '#E8454B', devices: true, gold: '#E8454B',
   style: {cable: 'glow', frame: 'rounded', knob: 'orb', background: 'etched'}},
  {id: 'cream-board', name: 'Cream Board', hue: 80, chroma: 0.022, light: true, wireAudio: '#D3262E', wireMod: '#1C1414',
   accent: '#C8232B', devices: true, gold: '#D3262E', deviceHue: 30,
   style: {cable: 'bundle', frame: 'toothed', knob: 'arc', background: 'none'}},
  // TH.2: the mocks C and D.
  {id: 'ribbon-silicon', name: 'Ribbon & Silicon', hue: 30, chroma: 0.006, dark: 0.72, wireAudio: '#D8323A',
   wireMod: '#EDE2CE', accent: '#E0353D', devices: true, gold: '#E8454B', on: '#FFF1CC',
   style: {cable: 'ribbon', frame: 'rounded', knob: 'led', background: 'none', device: 'chip', readout: 'led',
           trim: 'hazard'}},
  {id: 'mandala-tiles', name: 'Mandala Tiles', hue: 25, chroma: 0.11, dark: 0.92, wireAudio: '#F0E6D2',
   wireMod: '#1C1414', accent: '#F2D9A8', devices: true, gold: '#E8454B', creamGroups: '#F0E6D2',
   style: {cable: 'bundle', frame: 'ornate', knob: 'rosette', background: 'lines', collapsed: 'medallion'}},
];
const kDefaultStyle = {cable: 'plain', frame: 'rounded', knob: 'arc', background: 'none', device: 'plate', readout: 'plain',
  collapsed: 'miniature', trim: 'none'};

function retintDark(c, r, scale) {
  const {L, C} = toLch(c);
  if (L > 0.6) return c;  // text, light marks
  // Darker around the default's window background (L 0.27), the steps between surfaces spread so they keep their
  // contrast (M10: panel steps >= 1.15:1 even in the darkest preset).
  const L2 = Math.max(0.03, 0.27 * scale + (L - 0.27) * (1 + (1 - scale) * 1.5));
  return fromLch({L: L2, C: r.chroma * clamp01(L2 / 0.25), h: r.hue}, c.a);
}

function lightInvert(c, r, key) {
  const {L} = toLch(c);
  let L2 = L < 0.5 ? 1.17 - 0.9 * L : 1.06 - L;
  if (L < 0.5 && isLine(key)) L2 = Math.min(L2, 0.78);
  return fromLch({L: clamp01(L2), C: L2 > 0.5 ? r.chroma : 0.012, h: r.hue}, c.a);
}

function make(r) {
  const out = structuredClone(base);
  out.name = r.name;
  out.style = {...kDefaultStyle, ...(r.style ?? {})};
  const colors = out.colors;
  for (const key of Object.keys(colors)) {
    const hex = colors[key];
    const c = parse(hex);
    if (KEEP.has(key)) continue;
    // Cream Board: the group capsules (subcircuit fill) are cream boards that hold the black chips.
    const device = isDevice(key) && !(r.light && key.startsWith('circuit.subcircuit'));
    if (device && !r.devices) continue;
    if (r.gold && goldTokens.has(key) && GOLD.has(hex.toUpperCase())) {
      const g = parse(r.gold);
      colors[key] = fmt({...g, a: c.a});
      continue;
    }
    if (!isNeutral(c)) {
      // Translucent white washes on a light ground: the same wash in black.
      if (r.light && !device && c.r > 240 && c.g > 240 && c.b > 240 && c.a < 255) colors[key] = fmt({r: 0, g: 0, b: 0, a: c.a});
      continue;
    }
    if (device) {  // dark chips in the preset's hue (Cream Board: black chips on the cream board)
      const dr = {...r, hue: r.deviceHue ?? r.hue, chroma: r.light ? 0.012 : r.chroma};
      colors[key] = fmt(retintDark(c, dr, r.light ? 0.55 : r.dark));
      continue;
    }
    colors[key] = fmt(r.light ? lightInvert(c, r, key) : retintDark(c, r, r.dark));
  }
  // Named accents.
  colors['circuit.wireAudio'] = r.wireAudio;
  colors['circuit.wireMod'] = r.wireMod;
  colors['arrangement.startMarker'] = r.accent;
  const acc = toLch(parse(r.accent));
  colors['arrangement.rulerText'] = fmt(fromLch({L: r.light ? 0.42 : 0.78, C: acc.C * 0.55, h: acc.h}));
  colors['selection.fill'] = fmt(fromLch({L: r.light ? 0.55 : 0.45, C: acc.C * 0.6, h: acc.h}));
  colors['text.selection'] = fmt(fromLch({L: r.light ? 0.82 : 0.38, C: acc.C * 0.45, h: acc.h}));
  colors['code.selection'] = colors['text.selection'];
  if (r.on)  // BR22: lit switches in their own colour (red is record / arm, knobs, cables)
    for (const k of ['accent.activator', 'accent.automationMode', 'mixer.activatorOn', 'mixer.postOn', 'device.activatorOn', 'face.on'])
      colors[k] = r.on;
  if (r.creamGroups) {  // Mandala Tiles: the group capsules are cream tiles on the red field
    colors['circuit.subcircuitFill'] = r.creamGroups;
    colors['circuit.subcircuitTitle'] = '#D8CBB2';
  }
  if (r.light) {
    // Text on the cream ground: dark ink; light marks that sit on dark wells keep their light colour.
    colors['text.onAccent'] = '#FFF8EC';
    // Solo / arm deep enough for the light text on them.
    colors['accent.solo'] = colors['mixer.soloOn'] = '#2C6BB0';
    colors['accent.arm'] = colors['accent.automationMode'] = colors['mixer.armOn'] = '#C42A2F';
    colors['selection.text'] = '#FFFFFF';
    colors['clip.selectedBorder'] = '#1C1414';
    colors['arrangement.playhead'] = '#1C1414';
    colors['arrangement.loopEdge'] = '#3A2E2A';
    // SW.U2: the MOS views' data colours are also their label text: darkened until they read on the cream chart.
    for (const k of ['altUp', 'altDown', 'ji', 'modmos', 'info', 'modeName', 'parent', 'child', 'tonic'])
      colors['mosCircle.' + k] = darkenTo(colors['mosCircle.' + k], colors['mosCircle.background'], 4.5);
    for (const k of ['edoText', 'edoHardness'])
      colors['mosChart.' + k] = darkenTo(colors['mosChart.' + k], colors['mosChart.background'], 4.5);
  }
  return out;
}

// The same canonical text as pq::ui::serializeTheme (so a rewrite by the app's tooling is a no-op).
function serialize(t) {
  let o = '{\n  "name": ' + JSON.stringify(t.name) + ',\n  "colors": {\n';
  const ck = Object.keys(t.colors);
  ck.forEach((k, i) => (o += `    "${k}": "${t.colors[k]}"` + (i + 1 < ck.length ? ',\n' : '\n')));
  o += '  },\n  "fonts": {\n';
  const fk = Object.keys(t.fonts);
  fk.forEach((k, i) => {
    const f = t.fonts[k];
    o += `    "${k}": {"face": "${f.face}", "px": ${f.px}, "tabular": ${f.tabular}}` + (i + 1 < fk.length ? ',\n' : '\n');
  });
  o += '  },\n  "metrics": {\n';
  const mk = Object.keys(t.metrics);
  mk.forEach((k, i) => (o += `    "${k}": ${t.metrics[k]}` + (i + 1 < mk.length ? ',\n' : '\n')));
  o += '  },\n  "style": {\n';
  const sk = Object.keys(t.style);
  sk.forEach((k, i) => (o += `    "${k}": "${t.style[k]}"` + (i + 1 < sk.length ? ',\n' : '\n')));
  o += '  },\n  "clipPalette": [\n';
  t.clipPalette.forEach((c, i) => {
    if (i % 14 === 0) o += '    ';
    o += `"${c}"`;
    if (i + 1 < t.clipPalette.length) o += i % 14 === 13 ? ',\n' : ', ';
  });
  return o + '\n  ]\n}\n';
}

for (const r of recipes) {
  const file = path.join(dir, r.id + '.json');
  fs.writeFileSync(file, serialize(make(r)));
  console.log('wrote', path.relative(root, file));
}
// The writer must match the app's canonical format: the default file round-trips.
if (serialize(base) !== fs.readFileSync(path.join(dir, 'ableton-dark.json'), 'utf8').replace(/\r\n/g, '\n'))
  console.error('warning: serialize(ableton-dark.json) differs from the file: update serialize()');
