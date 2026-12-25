// VS.0: the terrain's vertex stages: rows, levels, projection.

layout(set = 0, binding = 0) uniform sampler2D levels;
// Two vec4 a row (ui::TerrainRow): slot a, slot b, mix, T; the row behind it: slot a, slot b, mix, 1 / dT.
// VS.10, after them all: two vec4 a row (ui::TerrainRowLook): column, rise, alpha, bar; its part's lines; then three a curve: slot, fill, half
// width, halo; colour; terrain_line.vert.
layout(set = 0, binding = 3, std430) readonly buffer Rows { vec4 rows[]; };

// VS.10. The picture's row of point i (fractions reach the edges); where it stands across: evenly, bent to the EQ's axis, or between.
float rowAt(float i) { return mix(u.pic0.z, u.pic0.w, i / float(N - 1)); }
float bent(float row) { return log(1.0 + u.pic1.z * exp2(u.pic1.w * row / u.pic0.x) / u.pic1.y); }
float acrossAt(float i) {
  float even = 2.0 * i / float(N - 1) - 1.0;
  if (u.pic1.x == 0.0) return even;
  float lo = bent(u.pic0.z), hi = bent(u.pic0.w);
  return mix(even, 2.0 * (bent(rowAt(i)) - lo) / (hi - lo) - 1.0, u.pic1.x);
}
// Where a row of the picture is between the middles of the rows: 0 the first one's. The points stand closer than the rows, so every middle has one
// next to it: that one is on it (VS.43). Between them a peak one row wide was cut off by as much as they happened to miss it, up to 38 %.
float betweenRows(float row) {
  float x = clamp(row - 0.5, 0.0, u.pic0.x - 1.0), n = floor(x + 0.5);
  return abs(x - n) < 0.501 * abs(u.pic0.w - u.pic0.z) / float(N - 1) ? n : x;
}
// VS.30: … and the row its colour is read at: that of its height, so a crest is as bright as it was printed. As the land leaves Flat (nothing is
// brightened yet) it is still the picture.
float shadeRow(float row) { return mix(row, betweenRows(row) + 0.5, min(1.0, 2.4 * u.level.x)); }
// VS.30 (ui::terrainSlope): a slot's height, and the colour of its slope times how high it is, that.
float levelIn(float v) { return v > 1.0 ? fract(v) : v; }
vec4 slopeIn(float v) {
  if (v < 2.0) return vec4(0.0);
  int c = int(v);
  return vec4(vec3(float(c & 15), float((c >> 4) & 15), float(c >> 8)) / 15.0, 1.0) * fract(v);
}
// How high row k of a slot is: its level, its second one, or on the way between them (what is live, and a curve, has one). And how high it counts
// as for how see-through it is (VS.51, ui::terrainThin; only the second ones are).
const int SLOTS = 320;  // ui::kTerrainSlots
vec2 heightIn(int k, int slot) {
  if (u.sheet5.z == 0.0 || slot >= SLOTS) return vec2(levelIn(texelFetch(levels, ivec2(k, slot), 0).r));
  float v = texelFetch(levels, ivec2(k, slot + int(u.above.w)), 0).r, whole = v < 2.0 ? 0.0 : floor(v), high = v - whole;
  if (u.sheet5.z != 1.0) high = mix(levelIn(texelFetch(levels, ivec2(k, slot), 0).r), high, u.sheet5.z);
  return vec2(high, whole == 0.0 ? high : (whole - 2.0) / 255.0);
}
// A slot's heights at a row of the picture, between the middles of its two nearest ones.
vec2 rowLevel(int slot, float row) {
  float x = betweenRows(row);
  int a = int(x), b = min(a + 1, int(u.pic0.x) - 1);
  return mix(heightIn(a, slot), heightIn(b, slot), x - float(a));
}
vec2 rowLevelAt(vec3 s, float row) {
  vec2 v = rowLevel(int(s.x + 0.5), row);
  if (s.z != 0.0) v = mix(v, rowLevel(int(s.y + 0.5), row), s.z);
  return clamp(v, 0.0, 1.0);
}
vec4 rowSlope(int slot, float row) {
  float x = betweenRows(row);  // (as rowLevel)
  int a = int(x), b = min(a + 1, int(u.pic0.x) - 1);
  return mix(slopeIn(texelFetch(levels, ivec2(a, slot), 0).r), slopeIn(texelFetch(levels, ivec2(b, slot), 0).r), x - float(a));
}
vec3 rowSlopeAt(vec3 s, float row) {
  vec4 c = rowSlope(int(s.x + 0.5), row);
  if (s.z != 0.0) c = mix(c, rowSlope(int(s.y + 0.5), row), s.z);
  return c.rgb / max(c.a, 1e-4);
}
// What is left of a slot after its rows, spread over all of them (ui::terrainMark; of a curve's slot: how strong it is there).
float restAt(vec3 s, float row) {
  int cells = N - int(u.pic0.x), base = int(u.pic0.x);
  float x = clamp(row / u.pic0.x * float(cells) - 0.5, 0.0, float(cells - 1));
  int a = int(x), b = min(a + 1, cells - 1), y = int(s.x + 0.5);
  return mix(texelFetch(levels, ivec2(base + a, y), 0).r, texelFetch(levels, ivec2(base + b, y), 0).r, x - float(a));
}
// The colour the cells after a slot's rows are (ui::terrainColour).
vec3 colourAt(vec3 s, float row) {
  int cells = N - int(u.pic0.x), base = int(u.pic0.x), y = int(s.x + 0.5);
  float x = clamp(row / u.pic0.x * float(cells) - 0.5, 0.0, float(cells - 1));
  int a = int(x);
  vec3 c = vec3(0.0);
  for (int k = 0; k < 2; ++k) {
    int v = int(texelFetch(levels, ivec2(base + min(a + k, cells - 1), y), 0).r);  // (whole, and above 2^23 a half more is one more)
    c += (k == 0 ? 1.0 - (x - float(a)) : x - float(a)) * vec3(float(v & 255), float((v >> 8) & 255), float((v >> 16) & 255)) / 255.0;
  }
  return c;
}
// Lit; the coat: its colour times its strength, its strength; the field, how much of what is there is broken.
void marksAt(vec3 s, float row, out float lit, out vec4 coat, out vec2 field) {
  int cells = N - int(u.pic0.x), base = int(u.pic0.x), y = int(s.x + 0.5);
  float x = clamp(row / u.pic0.x * float(cells) - 0.5, 0.0, float(cells - 1));
  int a = int(x);
  lit = 0.0;
  coat = vec4(0.0);
  field = vec2(0.0);
  for (int k = 0; k < 2; ++k) {
    int v = int(texelFetch(levels, ivec2(base + min(a + k, cells - 1), y), 0).r);  // (whole)
    float share = k == 0 ? 1.0 - (x - float(a)) : x - float(a), strong = float((v >> 1) & 255) / 255.0;
    lit += share * float(v & 1);
    coat += share * strong * vec4(u.tints[(v >> 9) & 15].rgb, 1.0);
    field += share * vec2(float((((v >> 13) & 1023) ^ 512) - 512) / 511.0, float(v >> 23));
  }
}
// VS.25: dB of the sheet at a row of the picture.
layout(set = 0, binding = 4) uniform sampler2D sheet;
float gainAt(vec3 s, float row) {
  float x = clamp(row - 0.5, 0.0, u.pic0.x - 1.0);
  int a = int(x), b = min(a + 1, int(u.pic0.x) - 1), y = int(s.x + 0.5), z = int(s.y + 0.5);
  float v = mix(texelFetch(sheet, ivec2(a, y), 0).r, texelFetch(sheet, ivec2(b, y), 0).r, x - float(a));
  if (s.z != 0.0) v = mix(v, mix(texelFetch(sheet, ivec2(a, z), 0).r, texelFetch(sheet, ivec2(b, z), 0).r, x - float(a)), s.z);
  return v;
}
vec4 lookOf(int row) { return rows[2 * int(u.pic2.w) + 2 * row]; }
vec2 partOf(int row) { return rows[2 * int(u.pic2.w) + 2 * row + 1].xy; }
// The rule nearest to a row of the picture: of a triangle, which spans about one row, the only one that can be seen on it.
float nearestRule(float row) {
  float best = -1e6;
  for (int k = 0; k < 16; ++k) {
    float r = u.rules[k / 4][k % 4];
    if (r >= 0.0 && abs(r - row) < abs(best - row)) best = r;
  }
  return best;
}

float levelAt(vec3 s, int i) {
  float db = texelFetch(levels, ivec2(i, int(s.x + 0.5)), 0).r;
  if (s.z != 0.0) db = mix(db, texelFetch(levels, ivec2(i, int(s.y + 0.5)), 0).r, s.z);  // (few rows are blends)
  float t = clamp((db - u.level.x) * u.level.y, 0.0, 1.0);
  return u.level.z == 1.0 ? t : pow(t, u.level.z);
}
float heightOf(float level) { return (2.0 * level - 1.0) * u.size.w; }
float ageOf(float T) { return 0.5 - 0.5 * T; }
float fadeOf(float age) { return clamp(1.0 - age * u.level.w, 0.0, 1.0); }

// The one projection. px: target px; z: clip z, linear in the view depth (0 near … w far), so it interpolates like the
// position does and anything else drawn with it (a plane of any size) meets the terrain where it should.
// VS.22, a picture's: each axis with its own length, and perspective by the floor's part of the depth alone, so what is upright stands
// upright on the screen (views' turn_pose.h, Lens). z still orders what lies on one line of sight.
void project(float F, float H, float T, out vec2 px, out float z, out float w) {
  vec3 at = pictured() ? vec3(F, H, T) * vec3(u.R0.w, u.R1.w, u.R2.w) : vec3(F, H, T);
  vec3 q = vec3(dot(u.R0.xyz, at), dot(u.R1.xyz, at), dot(u.R2.xyz, at));
  w = max(0.35, 1.0 - u.size.z * (pictured() ? u.R2.x * at.x + u.R2.z * at.z : q.z));
  px = u.xf.zw + vec2(q.x, -q.y) / w * u.xf.xy;
  z = 0.2 * (2.5 - q.z);
}
vec2 ndc(vec2 px) { return px / u.size.xy * 2.0 - 1.0; }
