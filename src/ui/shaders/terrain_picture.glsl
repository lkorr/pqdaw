// VS.10: the picture a terrain is coloured from (terrain.frag, terrain_front.frag).

layout(set = 0, binding = 1) uniform sampler2D palette;

// A colour of it on its ground, its dark parts brightened.
vec3 lifted(vec4 c) {
  float most = max(c.r, max(c.g, c.b));
  if (u.level.x > 0.0 && most > 0.0) c.rgb *= mix(1.0, min(3.0, pow(most, -0.42)), u.level.x);
  return c.rgb + u.ground.rgb * (1.0 - c.a);
}
// The picture on its ground. Where a pixel spans more than two of its columns, the mean of what it spans (one column
// picked out of several flickers when time moves), but none outside [part.x, part.y): at the end of a part the last one counts again.
vec3 pictureAt(vec2 p, float span, vec2 part) {
  if (part.y <= part.x) return u.ground.rgb;
  int n = int(clamp(ceil(0.5 * span), 1.0, 8.0));
  vec4 c = vec4(0.0);
  for (int k = 0; k < n; ++k) {
    float x = clamp(p.x + ((float(k) + 0.5) / float(n) - 0.5) * span * (n > 1 ? 1.0 : 0.0), part.x + 0.5, part.y - 0.5);
    c += textureLod(palette, vec2(p.y * u.pic3.y, (mod(x, u.pic0.y) + 1.0) * u.pic3.z), 0.0);
  }
  return lifted(c / float(n));
}
float lineAt(float d, float per) { return clamp(1.0 - abs(d) / max(per, 1e-6), 0.0, 1.0); }  // 1 px wide
// A coat: as bright as what is under it, and a little glow of its own. (coat: its colour times its strength, its strength)
vec3 coated(vec3 col, vec4 coat) {
  if (u.pic3.x <= 0.0 || coat.a <= 0.002) return col;
  vec3 c = coat.rgb / coat.a;
  float most = max(col.r, max(col.g, col.b));
  return mix(col, c * (0.10 + 0.95 * most), u.pic3.x * coat.a);
}
// What lies on the surface: a line (of a rule or a bar), the dark around the lit patch, its edge. (per: how much `lit` changes over a pixel)
vec3 onSurface(vec3 col, float line, float lit, float per) {
  col = mix(col, vec3(1.0), line);
  if (u.pic2.x <= 0.0) return col;
  col *= 1.0 - u.pic2.x * (1.0 - smoothstep(0.25, 0.75, lit));
  return per > 1e-5 ? mix(col, vec3(1.0), 0.75 * lineAt(lit - 0.5, 1.2 * per) * u.pic2.x) : col;
}
