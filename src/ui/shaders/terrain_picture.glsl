// VS.10: the picture a terrain is coloured from (terrain.frag, terrain_front.frag).

layout(set = 0, binding = 1) uniform sampler2D palette;

// A colour of it on its ground, its dark parts brightened.
vec3 lifted(vec4 c) {
  float most = max(c.r, max(c.g, c.b));
  if (u.level.x > 0.0 && most > 0.0) c.rgb *= mix(1.0, min(3.0, pow(most, -0.42)), u.level.x);
  return c.rgb + u.ground.rgb * (1.0 - c.a);
}
// What was, behind the front wall: nearer the ground and greyer, so that it does not outshine what is (TerrainPicture::back).
vec3 steppedBack(vec3 col) {
  float k = u.sheet5.w;
  return k > 0.0 ? mix(mix(col, vec3(dot(col, vec3(0.2126, 0.7152, 0.0722))), 0.78 * k), u.ground.rgb, k) : col;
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
// VS.30: `base` as bright as it is high, in `colour`, that of the cell its height comes from. What was printed is that bright (print_compose.cpp,
// whose way from the level to the brightness this is; a little below it) and stays as it is; the darker it is the less it has to say: a mark's
// veil over an empty cell would turn a slope. (No channel gets above 1: cut off there one by one, a loud slope would turn too.) made: how much is new.
vec3 sloped(vec3 base, vec3 colour, float level, out float made) {
  made = 0.0;
  float b = 1.3 * level, most = b * (0.38 + 0.62 * b) * max(colour.r, max(colour.g, colour.b));
  if (most <= 1e-4) return base;
  vec3 c = colour * (b * (0.38 + 0.62 * b)) * mix(1.0, min(3.0, pow(most, -0.42)), u.level.x);
  float top = max(c.r, max(c.g, c.b)), full = min(top, 1.0), k = max(base.r, max(base.g, base.b)) / full;
  if (k >= 1.0) return base;
  made = 1.0 - k;
  float own = 1.0 - k * k * k * k;
  return own * full / top * c + k * k * k * base;  // (1 - own of `base`, made as bright as it is high)
}
float lineAt(float d, float per) { return clamp(1.0 - abs(d) / max(per, 1e-6), 0.0, 1.0); }  // 1 px wide
// A coat: as bright as what is under it (`under`: before that stepped back, which a coat does not), and a little glow of its own. (coat: its
// colour times its strength, its strength)
vec3 coated(vec3 col, vec4 coat, vec3 under) {
  if (u.pic3.x <= 0.0 || coat.a <= 0.002) return col;
  vec3 c = coat.rgb / coat.a;
  float most = max(under.r, max(under.g, under.b));
  return mix(col, c * (0.10 + 0.95 * most), u.pic3.x * coat.a);
}
// What lies on the surface: a line (of a rule or a bar), the dark around the lit patch, its edge. (per: how much `lit` changes over a pixel)
vec3 onSurface(vec3 col, float line, float lit, float per) {
  col = mix(col, vec3(1.0), line);
  if (u.pic2.x <= 0.0) return col;
  col *= 1.0 - u.pic2.x * (1.0 - smoothstep(0.25, 0.75, lit));
  return per > 1e-5 ? mix(col, vec3(1.0), 0.75 * lineAt(lit - 0.5, 1.2 * per) * u.pic2.x) : col;
}
