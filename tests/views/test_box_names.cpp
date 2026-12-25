// IS.8b: a plain box (gain, tanh, frac …) has nothing but its name to say what it is: it keeps it at every zoom, as large as
// the box is, in both circuits. What is on the screen is read.

#include "islands_ui.h"

using namespace islands_ui;

namespace {

// The light pixels in the middle of `id`'s box, and the part of the box they span.
struct Ink {
  uint32_t pixels = 0;
  float width = 0.0f, height = 0.0f;
};
Ink ink(Ui& u, doc::DeviceId id) {
  const auto image = u.d.render();
  REQUIRE(image.ok());
  const Vec2 p = u.at(id, 0.0f, 0.0f), q = u.at(id, 1.0f, 1.0f);
  const auto light = [&](int32_t x, int32_t y) {
    const uint8_t* c = image->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
    return static_cast<int32_t>(c[0]) + c[1] + c[2];
  };
  // (Inside the frame, clear of the pins at its sides.)
  const auto x0 = static_cast<int32_t>(p.x + 0.1f * (q.x - p.x)) + 2, x1 = static_cast<int32_t>(q.x - 0.1f * (q.x - p.x)) - 2;
  const auto y0 = static_cast<int32_t>(p.y + 0.15f * (q.y - p.y)) + 2, y1 = static_cast<int32_t>(q.y - 0.15f * (q.y - p.y)) - 2;
  REQUIRE(x1 > x0);
  REQUIRE(y1 > y0);
  int32_t plate = 1000;
  for (int32_t y = y0; y <= y1; ++y)
    for (int32_t x = x0; x <= x1; ++x) plate = std::min(plate, light(x, y));
  Ink k;
  int32_t left = x1, right = x0, top = y1, bottom = y0;
  for (int32_t y = y0; y <= y1; ++y)
    for (int32_t x = x0; x <= x1; ++x)
      if (light(x, y) > plate + 50) ++k.pixels, left = std::min(left, x), right = std::max(right, x), top = std::min(top, y), bottom = std::max(bottom, y);
  if (k.pixels > 0) k.width = static_cast<float>(right - left + 1) / (q.x - p.x), k.height = static_cast<float>(bottom - top + 1) / (q.y - p.y);
  return k;
}
void look(Ui& u, doc::DeviceId id, double zoom) {
  const Node& n = u.node(id);
  const IRect cv = u.canvas().rect();
  const double k = 1.0 / (zoom * u.canvas().deviceScale() / u.canvas().view().zoom);  // world per device px then
  u.canvas().setView({n.x + 0.5 * n.w - 0.5 * cv.w * k, n.y + 0.5 * n.h - 0.5 * cv.h * k, zoom});
  u.d.move({static_cast<float>(cv.x) + 3.0f, static_cast<float>(cv.bottom()) - 3.0f});
  u.d.advance(0.5);
}

}  // namespace

TEST_CASE("box names (IS.8b): a gain has its name at every zoom, in the islands and in Classic") {
  for (const bool islands : {true, false}) {
    CAPTURE(islands);
    Ui u(islands);
    u.header(u.keys);
    u.open();
    float width = 0.0f;
    for (const double zoom : {1.5, 1.0, 0.76, 0.74, 0.5, 0.31, 0.2}) {
      CAPTURE(zoom);
      look(u, u.a, zoom);
      CHECK(u.canvas().stats().boxNamesPainted > 0);
      const Ink k = ink(u, u.a);
      CHECK(k.pixels > 0);
      if (width == 0.0f) width = k.width;
      CHECK(k.width == doctest::Approx(width).epsilon(0.3));  // (as large as the box is; glyphs are whole pixels)
    }
  }
}

TEST_CASE("box names (IS.8b): where one would be smaller than a pixel there is none, and a block with a symbol has none") {
  Ui u;
  u.header(u.keys);
  u.open();
  look(u, u.a, 0.05);
  CHECK(u.canvas().stats().boxNamesPainted == 0);
  look(u, u.a, 0.5);
  const uint32_t before = u.canvas().stats().boxNamesPainted;
  CHECK(before > 0);
  (void)u.add("atom:add");  // (drawn as a +)
  u.rest();
  look(u, u.a, 0.5);
  CHECK(u.canvas().stats().boxNamesPainted == before);
}
