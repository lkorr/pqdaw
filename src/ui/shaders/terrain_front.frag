#version 450
#extension GL_GOOGLE_include_directive : require
// VS.10: a strip seen straight from the front (terrain_front.vert): the picture's colour, no light, no bars. Premultiplied alpha.
#include "terrain_common.glsl"
#include "terrain_picture.glsl"

layout(location = 0) in vec3 vAt;
layout(location = 1) in vec2 vHeight;
layout(location = 2) in vec2 vAlpha;
layout(location = 3) in vec2 vLit;
layout(location = 4) in vec4 vCoat0;
layout(location = 5) in vec4 vCoat1;
layout(location = 6) flat in vec4 vColumn;
layout(location = 7) flat in vec3 vEdge;
layout(location = 0) out vec4 outColor;

// (Dozens of these lie over each other on every pixel: what can be known before is worked out in the vertex stage.)
void main() {
  // How much of the pixel lies above either row; between them, where.
  vec2 d = vAt.x - vHeight, above = clamp(d * vEdge.xy + 0.5, 0.0, 1.0);
  float rise = vHeight.y - vHeight.x, by = 1.0 / max(abs(rise), vColumn.z), t = clamp((rise < 0.0 ? -d.x : d.x) * by, 0.0, 1.0);
  float x = vColumn.x + vColumn.y * t, span = abs(vColumn.y) * vColumn.z * by;
  vec3 was;
  if (span > 2.0) {
    was = pictureAt(vec2(x, vAt.z), span, vColumn.xx + vec2(min(vColumn.y, 0.0) - 0.5, max(vColumn.y, 0.0) + 0.5));  // (between the two rows)
  } else {
    x -= x < u.pic0.y ? 0.0 : u.pic0.y;
    was = lifted(textureLod(palette, vec2(vAt.z * u.pic3.y, (x + 1.0) * u.pic3.z), 0.0));
  }
  vec3 col = steppedBack(was);
  float line = clamp(1.0 - abs(vAt.y - vEdge.z) * vColumn.w, 0.0, 1.0) * u.pic2.y;
  if (u.pic3.x > 0.0) col = coated(col, mix(vCoat0, vCoat1, t), was);
  float lit = 1.0, per = 0.0;
  if (u.pic2.x > 0.0) lit = mix(vLit.x, vLit.y, t), per = fwidth(lit);
  col = onSurface(col, line, lit, per);
  float a = max(0.0, mix(vAlpha.x, vAlpha.y, t)) * abs(above.x - above.y);
  outColor = vec4(col * a, a);
}
