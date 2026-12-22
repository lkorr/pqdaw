// VS.0: the terrain's vertex stages: rows, levels, projection.

layout(set = 0, binding = 0) uniform sampler2D levels;
// Two vec4 a row (ui::TerrainRow): slot a, slot b, mix, T; the row behind it: slot a, slot b, mix, 1 / dT.
layout(set = 0, binding = 3, std430) readonly buffer Rows { vec4 rows[]; };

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
void project(float F, float H, float T, out vec2 px, out float z, out float w) {
  vec3 q = vec3(dot(u.R0.xyz, vec3(F, H, T)), dot(u.R1.xyz, vec3(F, H, T)), dot(u.R2.xyz, vec3(F, H, T)));
  w = max(0.35, 1.0 - u.size.z * q.z);
  px = u.xf.zw + vec2(q.x, -q.y) / w * u.xf.xy;
  z = 0.2 * (2.5 - q.z);
}
vec2 ndc(vec2 px) { return px / u.size.xy * 2.0 - 1.0; }
