#version 450
#extension GL_GOOGLE_include_directive : require
// VS.0: the terrain's colour and light, per pixel. Premultiplied alpha.
#include "terrain_common.glsl"
#include "terrain_picture.glsl"

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec4 vShade;
layout(location = 2) flat in int vTop;
layout(location = 3) in vec4 vPicture;  // VS.10: the picture's column and row, the bar, lit
layout(location = 4) in vec4 vCoat;     // its colour times its strength, its strength
layout(location = 6) in vec2 vField;    // VS.17
layout(location = 7) in float vOver;    // VS.25
layout(location = 5) flat in vec3 vNear;  // the only rule that can be near; the picture's lines that are its part's
layout(location = 8) in vec3 vSlope;    // VS.30
layout(location = 0) out vec4 outColor;

// A fixed key light, up-left-front in view space; n: the normal there, facing the viewer. A face turned away from the viewer is lit
// from behind and dimmed, so the underside never mirrors the top. Which side is seen is the triangle's to say: along a crest the
// interpolated normal tips over a pixel before the surface does, and judged by it every crest had a dark, ragged line. Loud areas
// blend toward full-bright emissive.
float litBy(vec3 n, bool behind, float level) {
  float lit = (0.35 + 0.75 * max(0.0, dot(n, vec3(-0.38, 0.62, 0.69)))) * (behind ? 1.0 - 0.45 * u.look.x : 1.0);
  if (pictured()) {  // (VS.30; brighter than its own colour only as it is high: the empty ground stays as dark as it is, a slope's foot gets no paler)
    float up = 0.30 + 0.82 * max(0.0, dot(n, vec3(-0.50, 0.66, 0.56)) + 0.2);
    lit = mix(lit, (min(up, 1.0) + max(up - 1.0, 0.0) * min(1.0, 1.25 * level)) * (behind ? 0.7 : 1.0), u.pic3.w);
  }
  lit = 1.0 + (lit - 1.0) * u.look.x;
  return lit + (u.look.y - lit) * level * level;
}
vec3 inLight(vec3 base, float lit) { return lit >= 1.0 ? mix(base, vec3(1.0), min(1.0, lit - 1.0)) : base * lit; }

// VS.17: the line where the field passes a half, and the dark along it, over `col`.
vec3 withLine(vec3 col, float bar) {
  float per = fwidth(vField.x);
  if (per <= 1e-6 || (vField.y > 0.5 && fract(bar / u.field.w) > 0.6)) return col;
  float d = abs(abs(vField.x) - 0.5) / per, line = clamp(0.5 * u.field.z + 0.5 - d, 0.0, 1.0), dark = clamp(0.5 * u.field.z + 1.8 - d, 0.0, 1.0);
  col *= 1.0 - 0.35 * dark * u.field.x;
  return mix(col, vField.x < 0.0 ? u.below.rgb : u.above.rgb, line * u.field.x);
}
// … or its veil: the ground darker below 0 and brighter above it, with a hint of the colour: whose it is is seen as before. The more the more
// it faces the viewer.
vec3 veiled(vec3 col, vec3 n) {
  float a = abs(vField.x) * u.field.x * mix(0.45, 1.0, smoothstep(0.15, 0.85, abs(n.z) / max(length(n), 1e-6))), most = max(col.r, max(col.g, col.b));
  if (vField.x < 0.0) {
    col *= 1.0 - 0.25 * a;
    return mix(col, u.below.rgb * (most * (1.0 - 0.25 * a)), 0.05 * a);
  }
  float up = min(1.0 + 0.3 * a, 1.0 / max(most, 1e-3));
  return mix(col * up, u.above.rgb * (most * up), 0.05 * a);
}

// VS.10: a terrain coloured from a picture. Its strips are see-through and lie over each other, near the front by the dozen: what a
// pixel costs here it costs dozens of times, so nothing is worked out that is not asked for. (vNormal is in view space already.)
vec4 ofPicture() {
  // (The front wall is a cut through the ground: what sounds there now has curves of its own, and may not be in the picture yet.)
  bool cut = pc.mode == 1 && pc.row == int(u.line2.w);
  float a = max(0.0, vShade.w * (pc.mode == 1 ? u.look.z : 1.0) - taken());
  vec3 base = cut ? u.ground.rgb : pictureAt(vec2(vPicture.x, vShade.x), fwidth(vPicture.x), vNear.yz);
  vec4 coat = vCoat;
  if (u.pic3.w > 0.0 && !cut) {  // (VS.30; what was not printed is hardly marked: a coat over so little light would turn it, and it is its track's)
    float made;
    base = mix(base, sloped(base, vSlope, vShade.y, made), u.pic3.w);
    coat *= 1.0 - 0.6 * made * u.pic3.w;
  }
  vec3 col = base;
  if (u.look.x > 0.0 || u.look.y != 1.0) {  // (from the front there is no light on it)
    bool behind = vTop == 0 ? vNormal.z < 0.0 : gl_FrontFacing != (vTop > 0);
    vec3 n = behind ? -vNormal : vNormal;
    col = inLight(col, litBy(normalize(vec3(n.xy, max(n.z, 1e-3 * length(n)))), behind, vShade.y));
  }
  if (vTop == 0) col = mix(col, base * 0.10, vShade.z);
  col = coated(vTop == 0 ? col : steppedBack(col), coat, col);
  if (u.field.x > 0.0 && vTop != 0) col = u.field.y > 0.0 ? veiled(col, vNormal) : withLine(col, vPicture.z);
  if (u.sheet3.z * u.sheet0.w > 0.0 && vTop != 0) {  // VS.25: the shade of what stands over it, with a hint of its colour
    float s = hazeOf(vOver) * u.sheet3.z * u.sheet0.w, most = max(col.r, max(col.g, col.b));
    col = mix(col * (1.0 - 0.62 * s), (vOver < 0.0 ? u.sheetBelow.rgb : u.sheetAbove.rgb) * max(most, 0.22), 0.16 * s);
  }
  if (vTop != 0) {
    float line = lineAt(vPicture.y - vNear.x, fwidth(vPicture.y)) * u.pic2.y;
    if (u.pic2.z > 0.0) {
      float per = fwidth(vPicture.z);
      line = max(line, lineAt(fract(vPicture.z + 0.5) - 0.5, per) * clamp(1.5 - 6.0 * per, 0.0, 1.0) * u.pic2.z);
    }
    col = onSurface(col, line, vPicture.w, u.pic2.x > 0.0 ? fwidth(vPicture.w) : 0.0);
  }
  return vec4(col * a, a);
}

void main() {
  if (pictured()) {
    outColor = ofPicture();
    return;
  }
  float level = vShade.y;
  vec3 base = texture(palette, (vec2(level, vShade.x) * 63.0 + 0.5) / 64.0).rgb;
  vec3 n = normalize(vec3(dot(u.R0.xyz, vNormal), dot(u.R1.xyz, vNormal), dot(u.R2.xyz, vNormal)));
  bool behind = vTop == 0 ? n.z < 0.0 : gl_FrontFacing != (vTop > 0);
  if (behind) n = -n;
  n = normalize(vec3(n.xy, max(n.z, 1e-3)));
  vec3 col = inLight(base, litBy(n, behind, level));
  col = mix(col, base * 0.10, vShade.z);
  float a = vShade.w * (pc.mode == 1 ? u.look.z : 1.0);
  outColor = vec4(col * a, a);
}
