// EV.1 (docs/plans/BR16.md; ticket 2026-12-16_16-25-09): the Envelope module's A · D · S · R knobs, by real window events
// (the test driver's pointer events through the tree to the project patch canvas): a new MIDI track's Basic Synth,
// opened as its capsule. Its Envelope shows Attack, Decay, Sustain and Release knobs under the Gate | Trigger chips,
// each bound to its engine param; a vertical drag on one changes that param (one undo step) — the param the shape's
// breakpoint moves — and a cable dragged from the Wavetable's output onto the Decay knob wires Decay (one undo step).
#include <doctest/doctest.h>

#include <cmath>
#include <optional>

#include "lanes_face_fixture.h"
#include "pq/document/modules_effects.h"

using namespace lanes_face_fixture;

namespace {

void settle(Ui& u) {
  u.d.step();
  u.view().sync();
  u.d.tree().layoutNow();
  u.d.step();
}

doc::DeviceId engineOf(const doc::Project& p, doc::DeviceId g) {
  const doc::DeviceLoc l = doc::findDevice(p, g);
  REQUIRE(l.track != nullptr);
  for (const doc::Device* d : doc::groupMembersDeep(l.track->devices, g))
    if (d->patch.rfind(doc::kMetaDevicePrefix, 0) == 0) return d->id;
  FAIL("no engine block");
  return {};
}

struct Synth {
  Ui u{doc::TrackKind::Midi};
  doc::DeviceId synth, wt, env, engine;

  Synth() {
    doc::forEachTrack(*u.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      for (const doc::DevicePtr& d : t.devices)
        if (d->name == doc::kDefaultInstrumentName) synth = d->id;
    });
    REQUIRE(synth.valid());
    wt = test_blocks::member(*u.ctx.doc(), synth, "Wavetable");
    env = test_blocks::member(*u.ctx.doc(), synth, "Envelope");
    REQUIRE(wt.valid());
    REQUIRE(env.valid());
    engine = engineOf(*u.ctx.doc(), env);
    if (!u.view().groupOpen(synth)) u.view().setGroupOpen(synth, true);  // (as the app shows a new track's instrument)
    settle(u);
  }
  void zoom(double z) {
    const Node& n = u.node(env);
    circuit::CircuitCanvas::View v;
    v.zoom = z;
    v.x = n.x + n.w * 0.5f - 700.0 / z;
    v.y = n.y + n.h * 0.5f - 350.0 / z;
    u.view().canvas().setView(v);
    settle(u);
  }
  double param(const char* name) const {
    const doc::DeviceValue* v = doc::findDevice(*u.ctx.doc(), engine).device->param(name);
    return v != nullptr ? v->value : -1.0;
  }
  // The centre on screen of the points where the canvas finds the Envelope's control `name` (none: nullopt), in the
  // node's part below `from` (a fraction of its height: the knob row, not the shape's breakpoint of the same param).
  std::optional<Vec2> centre(const char* name, float from = 0.0f) const {
    const Node& n = u.node(env);
    const Vec2 a = u.view().canvas().toDevice({n.x, n.y + n.h * from}), b = u.view().canvas().toDevice({n.x + n.w, n.y + n.h});
    double sx = 0.0, sy = 0.0;
    int count = 0;
    for (float y = a.y; y <= b.y; y += 1.0f)
      for (float x = a.x; x <= b.x; x += 1.0f)
        if (const doc::Binding c = u.view().controlAt({x, y}); c.device == engine && c.name == name) {
          sx += x;
          sy += y;
          ++count;
        }
    if (count == 0) return std::nullopt;
    return Vec2{static_cast<float>(sx / count), static_cast<float>(sy / count)};
  }
};

}  // namespace

TEST_CASE("envelope (EV.1, real dispatch): A · D · S · R knobs under the chips — drags turn their params, a cable onto "
          "one wires it; two zooms") {
  for (const double z : {1.0, 2.0}) {
    CAPTURE(z);
    Synth s;
    s.zoom(z);
    // The four knobs, left to right in one row under the shape's chips (the panel's lower 64 of 208 units).
    std::optional<Vec2> at[4];
    constexpr const char* kStages[4] = {"attack", "decay", "sustain", "release"};
    for (int i = 0; i < 4; ++i) {
      CAPTURE(kStages[i]);
      at[i] = s.centre(kStages[i], 140.0f / 208.0f);
      REQUIRE(at[i].has_value());
      if (i > 0) {
        CHECK(at[i]->x > at[i - 1]->x);
        CHECK(std::fabs(at[i]->y - at[0]->y) < 2.0f);
      }
    }
    if (const std::optional<Vec2> chips = s.centre("mode")) CHECK(at[0]->y > chips->y);
    // A drag up on Sustain raises it: one undo step.
    const double sus = s.param("sustain");
    size_t h0 = s.u.history();
    s.u.d.drag(*at[2], {at[2]->x, at[2]->y - 30.0f}, 8);
    settle(s.u);
    CHECK(s.u.history() == h0 + 1);
    CHECK(s.param("sustain") != sus);
    // A cable from the Wavetable's output dropped on the Decay knob wires Decay: one undo step.
    h0 = s.u.history();
    const uint32_t n = s.u.pp().nodeOf(s.wt);
    REQUIRE(n != kNone);
    const Vec2 out = s.u.view().canvas().toDevice(s.u.view().canvas().portWorld(n, 0, false));
    s.u.d.drag(out, *at[1], 12);
    settle(s.u);
    CHECK(s.u.history() == h0 + 1);
    bool wired = false;
    for (const doc::Wire& w : doc::wiresOf(*s.u.ctx.doc()))
      if (!w.toMixer() && w.to == s.engine && w.param == "decay") wired = true;
    CHECK(wired);
  }
}
