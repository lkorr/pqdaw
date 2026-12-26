// MD.4 (docs/plans/MD.md "MD.4"; pq/views/depth_arcs.h "MD.4"): RANGE RINGS ON EVERY AUTOMATABLE CONTROL OF EVERY
// BUILT-IN MODULE, by real window events only (the test driver's pointer events through the tree to the project patch
// canvas, the group panels and the native faces inside them). For every module of the device library
// (doc::moduleInfos), placed with Tab + its name as the user does, with an LFO beside it:
//   - every control its face shows that drives an automatable param (the canvas's face param under a point:
//     ProjectPatchView::controlAt; automatable: doc::knobTarget of a cable into it) is found by scanning the face;
//   - a cable dragged from the LFO's output onto the control makes a Depth cable at depth 0.5 (the control is a drop
//     target);
//   - at zoom 1 and 2 the control shows the cable's range ring / band (a point near the control where the canvas finds
//     a modulation range: CircuitCanvas::faceDepthAt), and a drag on it changes the cable's depth (one undo step);
//     Alt+click on it flips the polarity (one step).
// Every control that fails is listed with what failed (none may). Goldens: depth-ring-delay-time (the Delay's tempo
// slider), depth-ring-discrete (a stepped control: the LFO's Shape menu), depth-ring-eq-node (an EQ band's node).
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <functional>
#include <map>
#include <sstream>

#include "../support/item_strip.h"
#include "lanes_face_fixture.h"
#include "pq/document/commands.h"
#include "pq/document/wire_depth.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"

using namespace lanes_face_fixture;

namespace {

void settle(Ui& u) {
  u.d.step();
  u.view().sync();
  u.d.tree().layoutNow();
  u.d.step();
}

// Tab at world point `w`, `name` typed, the entry with key `key` highlighted (Down until it is), Enter.
doc::DeviceId placeEntry(Ui& u, graph::Point2 w, std::string_view name, std::string_view key) {
  const size_t h0 = u.history();
  u.d.move(u.view().canvas().toDevice(w));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  REQUIRE(u.menu() != nullptr);
  u.d.type(name);
  for (int k = 0; k < 12 && (u.menu()->highlightedEntry() == nullptr || u.menu()->highlightedEntry()->key != key); ++k) {
    (void)u.d.press("Down");
    u.d.step();
  }
  REQUIRE(u.menu()->highlightedEntry() != nullptr);
  REQUIRE_MESSAGE(u.menu()->highlightedEntry()->key == key, "no entry " << key);
  u.d.press("Return");
  settle(u);
  if (u.menu() != nullptr) {
    (void)u.d.press("Escape");
    settle(u);
  }
  if (key == "module:math") {  // MX.24: a new Math module's box takes the keys (`A` selected): Esc keeps `A`
    (void)u.d.press("Escape");
    settle(u);
  }
  REQUIRE_MESSAGE(u.history() == h0 + 1, "placing " << key << " made no edit");
  return u.newest();
}

struct Control {
  doc::Binding b;
  double sx = 0.0, sy = 0.0;  // world points where the canvas finds it (sum)
  int count = 0;
  float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;  // their world bounds
  graph::Point2 centre() const { return {static_cast<float>(sx / count), static_cast<float>(sy / count)}; }
};

std::string key(const doc::Binding& b) { return std::to_string(b.device.value) + "/" + b.name; }

struct Probe {
  Ui u;
  const doc::ModuleInfo& m;
  doc::DeviceId mod, lfo;
  std::vector<std::string>& failed;
  int covered = 0;

  Probe(const doc::ModuleInfo& info, std::vector<std::string>& f)
      : m(info), failed(f) {
    REQUIRE(u.d.enableGpu().ok());  // (a display lays its controls out when it paints: an EQ's nodes)
    mod = placeEntry(u, u.spot(3, 0), m.name, std::string(doc::kModuleItemPrefix) + std::string(m.key));
    const Node& n = u.node(mod);
    lfo = placeEntry(u, {n.x - 170.0f, n.y + 30.0f}, "LFO", "module:lfo");
    REQUIRE(lfo != mod);
  }
  const Node& node() const { return u.node(mod); }
  // The view at `zoom` with world point `w` at device point `at`.
  void look(double zoom, graph::Point2 w, Vec2 at) {
    const IRect cr = u.view().canvas().rect();
    circuit::CircuitCanvas::View v;
    v.zoom = zoom;
    v.x = w.x - (at.x - static_cast<float>(cr.x)) / zoom;
    v.y = w.y - (at.y - static_cast<float>(cr.y)) / zoom;
    u.view().canvas().setView(v);
    settle(u);
  }
  bool visible(Vec2 p, float margin = 8.0f) const {
    const IRect cr = u.view().canvas().rect();
    return p.x > cr.x + margin && p.y > cr.y + margin && p.x < cr.x + cr.w - margin && p.y < cr.y + cr.h - margin;
  }
  // The control under device point `p` on the module's face (none: an unbound binding).
  doc::Binding controlAt(Vec2 p) const {
    const auto& c = u.view().canvas();
    if (c.faceParamAt(p).param.empty() || c.edgeAt(p) != kNone || c.pinAt(p).valid()) return {};
    const doc::Binding b = u.view().controlAt(p);
    if (!b.device.valid()) return {};
    const doc::DeviceLoc l = doc::findDevice(*u.ctx.doc(), b.device);
    if (l.device == nullptr || (b.device != mod && !doc::groupContains(l.track->devices, mod, b.device))) return {};
    return b;
  }
  // Every control the face shows (zoom 1; the face scanned in tiles the canvas can show).
  std::vector<Control> controls() {
    std::map<std::string, Control> found;
    const IRect cr = u.view().canvas().rect();
    const float tw = static_cast<float>(cr.w) - 40.0f, th = static_cast<float>(cr.h) - 40.0f;
    const Node n = node();
    for (float ty = n.y - 10.0f; ty < n.y + n.h + 10.0f; ty += th)
      for (float tx = n.x - 10.0f; tx < n.x + n.w + 10.0f; tx += tw) {
        look(1.0, {tx, ty}, {static_cast<float>(cr.x) + 20.0f, static_cast<float>(cr.y) + 20.0f});
        (void)u.d.render();
        const float wx1 = std::min(tx + tw, n.x + n.w + 10.0f), wy1 = std::min(ty + th, n.y + n.h + 10.0f);
        for (float y = ty; y < wy1; y += 2.0f)
          for (float x = tx; x < wx1; x += 2.0f) {
            const doc::Binding b = controlAt(u.view().canvas().toDevice({x, y}));
            if (!b.device.valid()) continue;
            Control& c = found[key(b)];
            c.b = b;
            c.sx += x, c.sy += y, ++c.count;
            c.x0 = std::min(c.x0, x), c.y0 = std::min(c.y0, y), c.x1 = std::max(c.x1, x), c.y1 = std::max(c.y1, y);
          }
      }
    std::vector<Control> out;
    for (auto& [k, c] : found) out.push_back(c);
    return out;
  }
  std::string label(const Control& c) const {
    const doc::DeviceLoc l = doc::findDevice(*u.ctx.doc(), c.b.device);
    return std::string(m.name) + " / " + (l.device != nullptr ? l.device->name : std::string("?")) + "." + c.b.name;
  }
  // The world point of control `c` nearest its centre where the canvas finds it (in the current view).
  std::optional<graph::Point2> grip(const Control& c) const {
    const graph::Point2 o = c.centre();
    std::optional<graph::Point2> best;
    float bd = 1e9f;
    for (float y = c.y0; y <= c.y1; y += 1.0f)
      for (float x = c.x0; x <= c.x1; x += 1.0f) {
        const float d = (x - o.x) * (x - o.x) + (y - o.y) * (y - o.y);
        if (d >= bd) continue;
        const doc::Binding b = controlAt(u.view().canvas().toDevice({x, y}));
        if (b.device == c.b.device && b.name == c.b.name) best = graph::Point2{x, y}, bd = d;
      }
    return best;
  }
  doc::WireId newWire(const std::vector<doc::WireId>& before) const {
    for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc()))
      if (std::find(before.begin(), before.end(), w.id) == before.end()) return w.id;
    return {};
  }
  const doc::Wire* wire(doc::WireId id) const { return doc::findWire(*u.ctx.doc(), id); }
  // A point of the cable's range ring / band near control `c` (in the current view) where a drag changes its depth,
  // and the direction that did. Tried nearest the control first.
  std::optional<std::pair<Vec2, Vec2>> ring(const Control& c, doc::WireId cable, double zoom) {
    const auto& cv = u.view().canvas();
    const Vec2 a = cv.toDevice({c.x0, c.y0}), b = cv.toDevice({c.x1, c.y1}), o = cv.toDevice(c.centre());
    const float pad = 26.0f * static_cast<float>(zoom);
    // (a ring under the cable's plug is the ring's: MD.4)
    std::vector<Vec2> pts;
    for (float y = a.y - pad; y <= b.y + pad; y += 2.0f)
      for (float x = a.x - pad; x <= b.x + pad; x += 2.0f)
        if (visible({x, y}) && cv.faceDepthAt({x, y}) && cv.edgeAt({x, y}) == kNone) pts.push_back({x, y});
    std::sort(pts.begin(), pts.end(), [&](Vec2 p, Vec2 q) {
      return std::hypot(p.x - o.x, p.y - o.y) < std::hypot(q.x - o.x, q.y - o.y);
    });
    found_ = pts.size();
    // (spread out over the ring, nearest first: at most 8 tries; a cable's plug may lie on the ring's nearest points)
    const Vec2 dirs[] = {{0.0f, -1.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {-1.0f, 0.0f}};
    const size_t stride = std::max<size_t>(2, pts.size() / 8);
    int tries = 0;
    for (size_t i = 0; i < pts.size() && tries < 8; i += stride, ++tries)
      for (const Vec2 d : dirs) {
        const size_t h0 = u.history();
        const double d0 = wire(cable)->amount;
        u.d.advance(0.8);
        u.d.move(pts[i]);
        u.d.down(pts[i]);
        const int dragKind = static_cast<int>(u.view().canvas().drag());
        for (int k = 1; k <= 4; ++k) u.d.move({pts[i].x + d.x * 6.0f * k, pts[i].y + d.y * 6.0f * k});
        u.d.up({pts[i].x + d.x * 24.0f, pts[i].y + d.y * 24.0f});
        settle(u);
        const bool moved = wire(cable) != nullptr && wire(cable)->amount != d0;
        const bool oneStep = u.history() == h0 + 1;
        const size_t dh = u.history() - h0;
        while (u.history() > h0) REQUIRE(u.ctx.store().undo());
        settle(u);
        if (moved && oneStep) return std::make_pair(pts[i], d);
        ringWhy_ = std::string(moved ? "moved" : "still") + " +" + std::to_string(dh) + " canvas drag " + std::to_string(dragKind) + " node " + std::to_string(cv.nodeAt(pts[i])) + " at " + std::to_string(pts[i].x) + "," + std::to_string(pts[i].y);
        if (moved) break;
      }
    return std::nullopt;
  }

  size_t found_ = 0;  // the ring points the last ring() found
  std::string ringWhy_;
  void run() {
    const std::vector<Control> cs = controls();
    MESSAGE(m.name << ": " << cs.size() << " controls");
    for (const Control& c : cs) {
      doc::Wire probe;
      probe.from = lfo;
      probe.to = c.b.device;
      probe.param = c.b.name;
      if (!doc::knobTarget(*u.ctx.doc(), probe)) continue;  // not a knob a Depth cable can drive
      check(c);
    }
  }

  void check(const Control& c) {
    const std::string name = label(c);
    const size_t h0 = u.history();
    // The cable: dragged from the LFO's output onto the control, both on screen at zoom 1 (else zoomed out to fit).
    const uint32_t ln = u.pp().nodeOf(lfo);
    REQUIRE(ln != kNone);
    const graph::Point2 out = u.view().canvas().portWorld(ln, 0, false);
    const IRect cr = u.view().canvas().rect();
    // (the two in the middle of the canvas: its top edge holds the lanes' rulers)
    const float span = std::max(std::abs(c.centre().x - out.x) + 80.0f, 1.0f), spanY = std::abs(c.centre().y - out.y) + 80.0f;
    const double fit = std::min({1.0, (cr.w - 300.0) / span, (cr.h - 300.0) / spanY});
    look(fit, {(out.x + c.centre().x) * 0.5f, (out.y + c.centre().y) * 0.5f},
         {static_cast<float>(cr.x) + cr.w * 0.5f, static_cast<float>(cr.y) + cr.h * 0.5f});
    (void)u.d.render();
    const std::optional<graph::Point2> g = grip(c);
    if (!g) {
      failed.push_back(name + ": not found again to drop a cable on (zoom " + std::to_string(fit) + ")");
      return;
    }
    // The LFO's output where the canvas has it now (its ports orbit its plate, facing what is round it; animated).
    u.d.advance(0.6);
    std::optional<Vec2> port;
    {
      const auto& cv = u.view().canvas();
      const Node& ln0 = u.pp().nodes[ln];
      const Vec2 a0 = cv.toDevice({ln0.x - 24.0f, ln0.y - 24.0f}), a1 = cv.toDevice({ln0.x + ln0.w + 24.0f, ln0.y + ln0.h + 24.0f});
      for (float y = a0.y; y <= a1.y && !port; y += 2.0f)
        for (float x = a0.x; x <= a1.x && !port; x += 2.0f)
          if (const ProjectCanvas::PinHit ph = cv.pinAt({x, y}); ph.valid() && !ph.input && ph.node == ln && visible({x, y})) port = Vec2{x, y};
    }
    if (!port) {
      failed.push_back(name + ": (test) the LFO's output is not on screen");
      return;
    }
    std::vector<doc::WireId> before;
    for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc())) before.push_back(w.id);
    std::string phases;
    {
      const Vec2 a = *port, b = u.view().canvas().toDevice(*g);
      u.d.move(a);
      {
        const auto& cv = u.view().canvas();
        const ProjectCanvas::PinHit ph = cv.pinAt(a);
        phases += "[pin " + std::to_string(ph.valid()) + " node " + std::to_string(ph.node) + " in " + std::to_string(ph.input) +
                  " lfo " + std::to_string(u.pp().nodeOf(lfo)) + " nodeAt " + std::to_string(cv.nodeAt(a)) + " edge " +
                  std::to_string(cv.edgeAt(a)) + " face " + std::to_string(cv.faceDepthAt(a)) + "]";
      }
      u.d.down(a);
      phases += std::to_string(static_cast<int>(u.view().canvas().drag()));
      for (int k = 1; k <= 12; ++k) {
        const float t = static_cast<float>(k) / 12.0f;
        u.d.move({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t});
      }
      phases += "," + std::to_string(static_cast<int>(u.view().canvas().drag()));
      u.d.up(b);
    }
    settle(u);
    const doc::WireId cable = newWire(before);
    const doc::Wire* w = cable.valid() ? wire(cable) : nullptr;
    if (w == nullptr || w->to != c.b.device || w->param != c.b.name) {
      std::string what = "nothing";
      if (w != nullptr) {
        const doc::DeviceLoc l = doc::findDevice(*u.ctx.doc(), w->to);
        what = (l.device != nullptr ? l.device->name : std::string("?")) + "." + w->param;
      }
      const doc::Binding at = u.view().controlAt(u.view().canvas().toDevice(*g));
      const Vec2 gd = u.view().canvas().toDevice(*g), od = *port;
      const char* ref = u.view().canvas().wireRefusal(gd);
      if (auto* l = dynamic_cast<Label*>(u.d.find("main/status-bar/message"))) what += " status '" + l->text() + "'";
      {
        doc::Wire t;
        t.from = lfo;
        t.to = c.b.device;
        t.param = c.b.name;
        auto e = doc::ops::connect(*u.ctx.doc(), u.ctx.store().ids(), t);
        what += e.ok() ? " (ops::connect ok)" : " (ops::connect: " + e.error().message + ")";
      }
      what += " drag states " + phases + " overlays " + std::to_string(u.shell->overlay().childCount());
      what += " from (" + std::to_string(od.x) + "," + std::to_string(od.y) + ") to (" + std::to_string(gd.x) + "," + std::to_string(gd.y) +
              ") refusal: " + (ref != nullptr ? ref : "-");
      failed.push_back(name + ": a cable dropped on it does not drive it (made: " + what + "; under the drop: " + at.name +
                       " @" + std::to_string(at.device.value) + ", zoom " + std::to_string(fit) + ")");
      while (u.history() > h0) REQUIRE(u.ctx.store().undo());
      settle(u);
      return;
    }
    if (w->law != doc::WireLaw::Depth || w->amount != doc::kDefaultWireAmount) {
      failed.push_back(name + ": the cable is not Depth 0.5");
      while (u.history() > h0) REQUIRE(u.ctx.store().undo());
      settle(u);
      return;
    }
    bool ok = true;
    for (const double zoom : {1.0, 2.0}) {
      const IRect r = u.view().canvas().rect();
      look(zoom, c.centre(), {static_cast<float>(r.x) + r.w * 0.5f, static_cast<float>(r.y) + r.h * 0.5f});
      (void)u.d.render();  // (as the app paints before the user can press: what a control drew decides what it hits)
      const std::optional<std::pair<Vec2, Vec2>> at = ring(c, cable, zoom);
      if (!at) {
        failed.push_back(name + ": no range ring to drag at zoom " + std::to_string(static_cast<int>(zoom)) + " (" +
                         std::to_string(found_) + " ring points found; " + ringWhy_ + ")");
        ok = false;
        break;
      }
      // Alt+click on it: the polarity flips (one step).
      const bool bi0 = wire(cable)->bipolar;
      const size_t hz = u.history();
      u.d.advance(0.6);
      u.d.click(at->first, mod::kAlt);
      settle(u);
      if (wire(cable)->bipolar == bi0 || u.history() != hz + 1) {
        failed.push_back(name + ": Alt+click on its ring does not flip the polarity at zoom " + std::to_string(static_cast<int>(zoom)));
        ok = false;
      }
      while (u.history() > hz) REQUIRE(u.ctx.store().undo());
      settle(u);
    }
    if (ok) ++covered;
    while (u.history() > h0) REQUIRE(u.ctx.store().undo());
    settle(u);
  }
};

}  // namespace

TEST_CASE("MD.4 rings everywhere: every built-in module's automatable controls take a dropped LFO cable (Depth 0.5) and show its ring; ring drag = depth, Alt+click = polarity; zoom 1 and 2, real dispatch" *
          doctest::test_suite("slow")) {
  std::vector<std::string> failed;
  int total = 0;
  const char* only = std::getenv("PQ_MD4_ONLY");  // (debugging: one module by name)
  for (const doc::ModuleInfo& m : doc::moduleInfos()) {
    if (only != nullptr && m.name != std::string_view(only)) continue;
    CAPTURE(m.name);
    Probe p(m, failed);
    p.run();
    total += p.covered;
  }
  std::ostringstream s;
  for (const std::string& f : failed) s << "\n  " << f;
  MESSAGE("controls with a working ring: " << total);
  CHECK_MESSAGE(failed.empty(), failed.size() << " controls without a working range ring:" << s.str());
}

// WT.6 (docs/plans/WT.md "WT.6" 2): the Wavetable's second knob row — pd / drive / bias were in a popup panel and took
// no cables; now each takes a cable dragged from an LFO (a Depth 0.5 cable into the engine's param: the audio-rate
// response is the app's mod-all sweep) and shows its ring (drag = depth, Alt+click = polarity) at zoom 1 and 2.
TEST_CASE("MD.4 rings (WT.6): the Wavetable's pd / drive / bias take a dropped LFO cable and show its ring — real dispatch") {
  const doc::ModuleInfo* wt = nullptr;
  for (const doc::ModuleInfo& m : doc::moduleInfos())
    if (m.key == "wavetable") wt = &m;
  REQUIRE(wt != nullptr);
  std::vector<std::string> failed;
  Probe p(*wt, failed);
  const auto cs = p.controls();
  int checked = 0;
  for (const char* name : {"pd", "drive", "bias"}) {
    CAPTURE(name);
    const auto c = std::find_if(cs.begin(), cs.end(), [&](const auto& k) { return k.b.name == name; });
    REQUIRE_MESSAGE(c != cs.end(), "no " << name << " control on the Wavetable's panel");
    p.check(*c);
    ++checked;
  }
  std::ostringstream s;
  for (const std::string& f : failed) s << "; " << f;
  CHECK_MESSAGE(failed.empty(), s.str());
  CHECK(p.covered == checked);
}

// BR22.G: the Stereo Imager's Scale lies on its left edge, right beside the LFO placed there. The pull out of the LFO's
// output runs along the LFO's edge first (a port slide) and ends on Scale less than kPortLeavePx from that edge: it is a
// cable onto Scale, not a slide of the LFO's port.
TEST_CASE("MD.4 rings (BR22.G): a cable pulled along the LFO's edge onto the Stereo Imager's Scale beside it drives it — real dispatch") {
  const doc::ModuleInfo* imager = nullptr;
  for (const doc::ModuleInfo& m : doc::moduleInfos())
    if (m.name == std::string_view("Stereo Imager")) imager = &m;
  REQUIRE(imager != nullptr);
  std::vector<std::string> failed;
  Probe p(*imager, failed);
  const auto cs = p.controls();
  const auto c = std::find_if(cs.begin(), cs.end(), [&](const auto& k) { return p.label(k) == "Stereo Imager / Scale.value"; });
  REQUIRE(c != cs.end());
  p.check(*c);
  std::ostringstream s;
  for (const std::string& f : failed) s << "; " << f;
  CHECK_MESSAGE(failed.empty(), s.str());
  CHECK(p.covered == 1);
}

namespace {

// Module `key`'s panel alone (2×), Depth cables from an LFO into the controls `wire` picks, nothing selected (MD.3: the
// idle rings).
struct Cable {
  doc::Binding to;
  double depth = 0.5;
  bool bipolar = false;
};
Image ringImage(const char* key, const std::function<std::vector<Cable>(const doc::Project&, doc::DeviceId)>& wire) {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Rings");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  auto add = [&](const char* id) {
    auto e = doc::ops::addDevice(*st.current(), st.ids(), t->tracks.at(0), id, doc::DeviceKind::AudioEffect, doc::ops::kOffPath);
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    return e->devices.at(0);
  };
  const doc::DeviceId g = add(key);
  if (doc::eqInfo(*st.current(), g)) test_blocks::openStrip(st, g);  // EQ.7: the rings on a band's column too
  const doc::DeviceId lfo = add("module:lfo");
  for (const Cable& c : wire(*st.current(), g)) {
    REQUIRE(c.to.device.valid());
    auto w = doc::ops::connectDepthWire(*st.current(), st.ids(), lfo, std::string(doc::kMainPort), c.to.device, c.to.name, c.depth, c.bipolar);
    REQUIRE_MESSAGE(w.ok(), (w.ok() ? std::string() : w.error().message));
    REQUIRE(st.dispatch(w->command).ok());
  }
  const doc::Panel* p = doc::findDevice(*ctx.doc(), g).device->panel.get();
  REQUIRE(p != nullptr);
  constexpr float kScale = 2.0f;
  TestDriver d(static_cast<uint32_t>(p->width * kScale), static_cast<uint32_t>(p->height * kScale), kScale);
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g, false),
                                                   panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }));
  host = &d.setRoot<panel::PanelHost>("panel", std::move(f));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.05);
  (void)d.render();  // (a display lays its nodes out in its first paint; the rings follow them)
  host->notifyChanged();
  d.advance(0.05);
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  Image out = std::move(*img);
  d.tree().setRoot(std::make_unique<Widget>());
  return out;
}

// The binding of the first element of kind `kind` on group `g`'s panel bound to a control.
doc::Binding elementBinding(const doc::Project& p, doc::DeviceId g, std::string_view kind) {
  const doc::Panel* panel = doc::findDevice(p, g).device->panel.get();
  REQUIRE(panel != nullptr);
  for (const doc::PanelElement& e : panel->elements)
    if (e.kind == kind && e.binding() != nullptr && e.binding()->kind == doc::BindingKind::Control) return *e.binding();
  FAIL("no " << kind << " element");
  return {};
}

}  // namespace

TEST_CASE("MD.4 rings everywhere: goldens — the Delay Tap's time slider, a discrete control, an EQ node") {
  // The Delay Tap's tempo slider: a unipolar range along its groove.
  checkImage("depth-ring-delay-time", ringImage("module:delay_tap", [](const doc::Project& p, doc::DeviceId g) {
               return std::vector<Cable>{{elementBinding(p, g, "temposlider"), 0.3, false}};
             }));
  // A stepped control (the LFO's first menu): its band on the steps the modulation switches over.
  checkImage("depth-ring-discrete", ringImage("module:lfo", [](const doc::Project& p, doc::DeviceId g) {
               return std::vector<Cable>{{elementBinding(p, g, "menu"), 0.4, true}};
             }));
  // An EQ's second band: its Frequency's band under its node along the plot (bipolar), its Gain's ring round it.
  checkImage("depth-ring-eq-node", ringImage("module:eq", [](const doc::Project& p, doc::DeviceId g) {
               const std::optional<doc::EqInfo> eq = doc::eqInfo(p, g);
               REQUIRE(eq.has_value());
               REQUIRE(eq->bands[0].size() >= 2);
               const doc::BandInfo& b = eq->bands[0][1];
               return std::vector<Cable>{{doc::controlBinding(b.frequency, std::string(doc::kValueParam)), 0.15, true},
                                         {doc::controlBinding(b.gain, std::string(doc::kValueParam)), 0.3, false}};
             }));
}

TEST_CASE("MD.4 ring grab: 2 units past the outermost ring (no empty slot), at least 4 device px outward at a small zoom") {
  // A knob's track: first ring at radius 20, one cable; points straight up from the centre.
  const DepthTrack t = DepthTrack::rotary({0.0f, 0.0f}, 20.0f, 0.75f * 3.14159265f, 1.5f * 3.14159265f, 200.0f);
  auto hits = [&](float r, size_t n, float ppu) { return depthArcAt(t, {0.0f, -r}, n, ppu).has_value(); };
  for (const float ppu : {0.5f, 1.0f, 2.0f}) {
    CAPTURE(ppu);
    const float out = std::max(2.0f, kDepthGrabPx / ppu);  // units past the outermost ring
    CHECK(hits(20.0f, 1, ppu));
    CHECK(hits(20.0f + out - 0.1f, 1, ppu));
    CHECK_FALSE(hits(20.0f + out + 0.1f, 1, ppu));
    if (ppu >= 1.0f) CHECK_FALSE(hits(20.0f + kDepthStep + 2.0f, 1, ppu));  // (before: a whole empty slot further)
    CHECK(hits(20.0f - 1.9f, 1, ppu));  // inward: 2 units, whatever the zoom
    CHECK_FALSE(hits(20.0f - 2.1f, 1, ppu));
    CHECK(hits(20.0f + 2.0f * kDepthStep + out - 0.1f, 3, ppu));  // three rings: past the third
    CHECK_FALSE(hits(20.0f + 2.0f * kDepthStep + out + 0.1f, 3, ppu));
  }
}

TEST_CASE("MD.4 ring repaint: a third stacked ring and the panel's own rings are inside the damage of a depth change") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Repaint");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  auto add = [&](const char* id) {
    auto e = doc::ops::addDevice(*st.current(), st.ids(), t->tracks.at(0), id, doc::DeviceKind::AudioEffect, doc::ops::kOffPath);
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    return e->devices.at(0);
  };
  const doc::DeviceId g = add("module:lfo");
  const doc::DeviceId srcs[3] = {add("module:lfo"), add("module:lfo"), add("module:lfo")};  // (one cable per source and param)
  const doc::Panel* panel = doc::findDevice(*ctx.doc(), g).device->panel.get();
  REQUIRE(panel != nullptr);
  const doc::Binding knob = elementBinding(*ctx.doc(), g, "knob"), menu = elementBinding(*ctx.doc(), g, "menu");
  std::vector<doc::WireId> knobWires, menuWires;
  for (int k = 0; k < 3; ++k)
    for (const auto& [b, out] : {std::pair{knob, &knobWires}, std::pair{menu, &menuWires}}) {
      auto w = doc::ops::connectDepthWire(*st.current(), st.ids(), srcs[k], std::string(doc::kMainPort), b.device, b.name, 0.2 + 0.1 * k);
      REQUIRE(w.ok());
      REQUIRE(st.dispatch(w->command).ok());
      out->push_back(w->wires.at(0));
    }
  panel::GroupPanelFace f(panel::docPanelSource(ctx, g, false), panel::makeDocPanelTarget(ctx, g, []() -> Widget* { return nullptr; }));
  (void)f.sync();
  std::vector<Rect> rects;
  (void)f.changedRects(rects);  // (the keys)
  rects.clear();
  (void)f.changedRects(rects);
  auto elementOf = [&](const doc::Binding& b) -> Rect {
    for (size_t i = 0; i < f.elementCount(); ++i)
      if (f.element(i).binding() != nullptr && *f.element(i).binding() == b) return f.element(i).rect();
    FAIL("no element");
    return {};
  };
  auto covered = [&](const Rect& want) {
    Rect u{1e9f, 1e9f, -1e9f, -1e9f};
    for (const Rect& r : rects) u = {std::min(u.x0, r.x0), std::min(u.y0, r.y0), std::max(u.x1, r.x1), std::max(u.y1, r.y1)};
    return u.x0 <= want.x0 && u.y0 <= want.y0 && u.x1 >= want.x1 && u.y1 >= want.y1;
  };
  for (const auto& [b, wires] : {std::pair{knob, knobWires}, std::pair{menu, menuWires}}) {
    auto e = doc::ops::setWireAmount(*ctx.doc(), wires[2], -0.4);
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    rects.clear();
    REQUIRE(f.changedRects(rects));
    const Rect r = elementOf(b);
    if (b == knob) {  // the knob's own three rings and the outermost's handle
      const float out = 3.0f * kDepthStep + kDepthHandle;
      CHECK(covered({r.x0 - out, r.y0 - out, r.x1 + out, r.y1 + out}));
    } else {  // the panel's rings for the menu: where genericDepthTrack puts the third
      DepthTrack tr = genericDepthTrack({0.0f, 0.0f, r.x1 - r.x0, r.y1 - r.y0});
      tr.translate({r.x0, r.y0});
      CHECK(covered(tr.bounds(3)));
    }
  }
}

