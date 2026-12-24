// BR22.A (bug batch 2026-12-21): windows, keys and small UI, through the real pointer and key dispatch of the shell:
//   S tapped solos the selected tracks from any view; held for a drag it never does; a text field keeps it.
//   Ctrl+D held goes on duplicating. Tab opens the picker of the view under the pointer, wherever the focus is.
//   Floating windows: a press raises one, a new one opens on top, menus stay above them all; Preferences moves.
//   A track clicked beside the floating circuit is shown there and unfolded; only what such a click unfolded folds again.
//   A cable dropped on empty canvas goes when its node menu is dismissed, by any button.
//   The send boxes show at a row's default and least height.

#include <doctest/doctest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/browser/sample_picker.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/piano_roll/clip_window.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/views/project_patch/circuit_window.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

Vec2 mid(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }

// Three MIDI tracks (Keys, Bass, Lead), Keys with a one-bar clip and an LFO block; `returns` return tracks.
struct Fx {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  FakeAudioPrefsPort audio = FakeAudioPrefsPort::studio();
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  ProjectPatchView* view = nullptr;
  doc::TrackId keys, bass, lead;
  doc::ClipRef clip;

  doc::ops::Edit run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return *e;
  }
  doc::TrackId track(doc::TrackKind k, doc::TrackId after, const char* name) {
    return run(doc::ops::createTrack(*ctx.doc(), ctx.store().ids(), k, after, name)).tracks.at(0);
  }
  explicit Fx(int returns = 0) {
    ctx.setDeviceLibrary(&library());
    ctx.setAudioPrefs(&audio);
    keys = track(doc::TrackKind::Midi, {}, "Keys");
    bass = track(doc::TrackKind::Midi, keys, "Bass");
    lead = track(doc::TrackKind::Midi, bass, "Lead");
    clip = run(doc::ops::insertEmptyClip(*ctx.doc(), ctx.store().ids(), keys, 0, kTicksPerWhole, "Riff")).clips.at(0);
    for (int i = 0; i < returns; ++i) (void)track(doc::TrackKind::Return, {}, "");
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view = findProjectPatch(*shell);
    REQUIRE(view != nullptr);
    arr = dynamic_cast<ArrangementView*>(shell->slot(ShellSlot::TrackArea).find("arrangement"));
    REQUIRE(arr != nullptr);
  }
  ~Fx() { d.tree().setRoot(std::make_unique<Widget>()); }

  const doc::Track& tr(doc::TrackId t) const { return *doc::findTrackPtr(*ctx.doc(), t); }
  bool soloed(doc::TrackId t) const { return tr(t).mixer.solo; }
  size_t history() const { return ctx.store().history().cursor(); }
  Vec2 headerPoint(doc::TrackId t) const {
    TrackHeader* h = arr->header(t);
    REQUIRE(h != nullptr);
    return {static_cast<float>(h->rect().x) + 30.0f, static_cast<float>(h->rect().y) + 6.0f};
  }
  void clickHeader(doc::TrackId t, Mods m = mod::kNone) {
    const Widget* hit = d.widgetAt(headerPoint(t));
    REQUIRE_MESSAGE((hit != nullptr && hit->name() != "overlay"), (hit ? hit->path() : std::string()));
    d.click(headerPoint(t), m);
    if (m == mod::kNone) CHECK_MESSAGE(ctx.selectedTrack() == t, (hit ? hit->path() : std::string()));
    d.advance(0.5);  // (the next click is no double click)
  }
  CircuitWindow& openCircuit() {
    ViewPrefs p = ctx.viewPrefs();
    p.circuitMode = CircuitMode::Floating;
    p.circuitWindowX = 20.0f, p.circuitWindowY = 150.0f, p.circuitWindowW = 760.0f, p.circuitWindowH = 520.0f;  // left of the headers
    ctx.setViewPrefs(p);
    CHECK(d.press("Ctrl+W") == KeyResult::Action);
    d.step();
    CircuitWindow* w = circuitWindows(*shell)->window();
    REQUIRE(w != nullptr);
    return *w;
  }
  // A point of the circuit canvas with nothing on it (below the last band's blocks or right of them).
  Vec2 emptyPoint(float skipX = 0.0f) const {
    const ProjectCanvas& c = view->canvas();
    const IRect r = c.rect();
    for (float y = static_cast<float>(r.y) + 60.0f; y < static_cast<float>(r.bottom()) - 40.0f; y += 12.0f)
      for (float x = static_cast<float>(r.x) + 40.0f + skipX; x < static_cast<float>(r.right()) - 260.0f; x += 12.0f) {
        const Vec2 p{x, y};
        if (c.nodeAt(p) == kNone && c.hitTest(p).kind == circuit::CanvasHit::Kind::None && view->laneAt(p) == kNone && c.bandAt(p) != kNone)
          return p;
      }
    FAIL("no empty point on the canvas");
    return {};
  }
  circuit::NodeMenu* nodeMenu() const { return dynamic_cast<circuit::NodeMenu*>(shell->overlay().top()); }
};

size_t orderOf(const OverlayLayer& o, const Widget& w) {
  for (size_t i = 0; i < o.childCount(); ++i)
    if (&o.child(i) == &w) return i;
  FAIL("not in the overlay");
  return 0;
}

}  // namespace

// ---- S (2026-12-21_22-12-25) -------------------------------------------------------------------------------------------

TEST_CASE("BR22.A: S tapped solos the selected tracks, one undo step; held (repeats, a drag) it does not") {
  Fx f;
  f.clickHeader(f.keys);
  f.clickHeader(f.bass, mod::kCtrl);
  const size_t h0 = f.history();
  CHECK(f.d.keyDown('s') == KeyResult::Action);
  CHECK_FALSE(f.soloed(f.keys));  // at the release
  f.d.keyUp('s');
  CHECK(f.soloed(f.keys));
  CHECK(f.soloed(f.bass));
  CHECK_FALSE(f.soloed(f.lead));
  CHECK(f.history() == h0 + 1);
  // Another selection: that one instead.
  f.clickHeader(f.lead);
  f.d.press("S");
  CHECK_FALSE(f.soloed(f.keys));
  CHECK_FALSE(f.soloed(f.bass));
  CHECK(f.soloed(f.lead));
  // Held: the repeats do nothing, the release runs it once.
  f.d.keyDown('s');
  for (int i = 0; i < 5; ++i) f.d.keyDown('s', mod::kNone, true);
  CHECK(f.soloed(f.lead));
  f.d.keyUp('s');
  CHECK_FALSE(f.soloed(f.lead));
  // Held through a press: a hold, not a tap.
  f.d.keyDown('s');
  f.clickHeader(f.keys);
  f.d.keyUp('s');
  CHECK_FALSE(f.soloed(f.keys));
  // Another key in between: neither.
  f.d.keyDown('s');
  f.d.keyDown(key::kDown);
  f.d.keyUp(key::kDown);
  f.d.keyUp('s');
  doc::forEachTrack(*f.ctx.doc(), [](const doc::Track& t, const doc::Track*) { CHECK_FALSE(t.mixer.solo); });
}

TEST_CASE("BR22.A: S in the floating circuit — a tap solos, S + drag resizes a block and never solos") {
  Fx f;
  f.run(doc::ops::addDevice(*f.ctx.doc(), f.ctx.store().ids(), f.keys, "atom:gain", doc::DeviceKind::AudioEffect));
  f.d.step();
  f.clickHeader(f.keys);
  f.openCircuit();
  ProjectCanvas& c = f.view->canvas();
  REQUIRE(f.d.tree().focus() == &c);
  f.d.press("S");
  CHECK(f.soloed(f.keys));
  f.d.press("S");
  CHECK_FALSE(f.soloed(f.keys));
  // S + drag on a block.
  std::optional<Vec2> at;
  uint32_t node = kNone;
  f.d.keyDown('s');
  const ProjectPatch& pp = f.view->patch();
  for (uint32_t i = 0; i < pp.nodes.size() && !at; ++i) {
    const Vec2 p = c.toDevice({pp.nodes[i].x + pp.nodes[i].w * 0.5f, pp.nodes[i].y + pp.nodes[i].h * 0.5f});
    if (pp.nodes[i].kind == NodeKind::Device && c.rect().contains(p) && c.resizableAt(p) == i) at = p, node = i;
  }
  REQUIRE(at.has_value());
  const float w0 = pp.nodes[node].w;
  f.d.down(*at);
  CHECK(c.drag() != ProjectCanvas::Drag::None);
  for (int i = 1; i <= 4; ++i) f.d.move({at->x + 12.0f * static_cast<float>(i), at->y + 12.0f * static_cast<float>(i)});
  f.d.up({at->x + 48.0f, at->y + 48.0f});
  f.d.keyUp('s');
  f.view->sync();
  CHECK(f.view->patch().nodes[node].w > w0);
  CHECK_FALSE(f.soloed(f.keys));
}

TEST_CASE("BR22.A: a text field and the computer keyboard keep their S") {
  Fx f;
  f.clickHeader(f.keys);
  f.d.press("Ctrl+R");  // rename
  REQUIRE(f.d.tree().focus() != nullptr);
  REQUIRE(f.d.tree().focus()->acceptsTextInput());
  f.d.keyDown('s');
  f.d.type("s");
  f.d.keyUp('s');
  CHECK_FALSE(f.soloed(f.keys));
  f.d.press("Return");
  CHECK(f.tr(f.keys).name == "s");
  f.clickHeader(f.keys);
  f.d.click(f.d.center("main/control-bar/computer-keyboard"));
  REQUIRE(f.ctx.computerKeyboard().active());
  const size_t n = f.port.calls.size();
  f.d.keyDown('s');
  f.d.keyUp('s');
  CHECK_FALSE(f.soloed(f.keys));
  CHECK(f.port.calls.size() > n);  // its note
}

// ---- held Ctrl+D (21-23-01), Tab (21-49-35) -----------------------------------------------------------------------------

TEST_CASE("BR22.A: Ctrl+D held goes on duplicating") {
  Fx f;
  f.arr->selectClips(std::vector<doc::ClipRef>{f.clip}, true);
  f.d.tree().setFocus(f.arr);
  REQUIRE(f.tr(f.keys).clips.size() == 1);
  f.d.keyDown('d', mod::kCtrl);
  for (int i = 0; i < 3; ++i) f.d.keyDown('d', mod::kCtrl, true);
  f.d.keyUp('d', mod::kCtrl);
  CHECK(f.tr(f.keys).clips.size() == 5);
}

TEST_CASE("BR22.A: Tab opens the picker of the view under the pointer, whatever has the focus") {
  Fx f;
  f.clickHeader(f.keys);
  f.openCircuit();
  f.clickHeader(f.keys);  // the focus: the arrangement
  REQUIRE(f.d.tree().focus() != &f.view->canvas());
  f.d.move(f.emptyPoint());
  f.d.press("Tab");
  f.d.step();
  CHECK(f.nodeMenu() != nullptr);
  CHECK(dynamic_cast<SamplePicker*>(f.shell->overlay().top()) == nullptr);
  f.d.press("Escape");
  f.d.step();
  REQUIRE(f.nodeMenu() == nullptr);
  // The other way round: the focus in the circuit, the pointer over the arrangement.
  f.d.tree().setFocus(&f.view->canvas());
  f.d.move(f.headerPoint(f.bass));
  f.d.press("Tab");
  f.d.step();
  CHECK(dynamic_cast<SamplePicker*>(f.shell->overlay().top()) != nullptr);
}

// ---- windows (22-27-41, 22-43-37) ---------------------------------------------------------------------------------------

TEST_CASE("BR22.A: floating windows — a new one opens on top, a press anywhere in one raises it, menus stay above") {
  Fx f;
  ViewPrefs p = f.ctx.viewPrefs();
  p.floatingClipEditor = true;
  f.ctx.setViewPrefs(p);
  f.clickHeader(f.keys);
  CircuitWindow& circuit = f.openCircuit();
  OverlayLayer& o = f.shell->overlay();
  ClipWindow* clip = clipWindows(*f.shell)->show(f.clip, false);
  REQUIRE(clip != nullptr);
  f.d.step();
  CHECK(orderOf(o, *clip) > orderOf(o, circuit));
  f.d.press("Ctrl+,");
  f.d.step();
  PreferencesWindow* prefs = openPreferencesWindow(o);
  REQUIRE(prefs != nullptr);
  CHECK(orderOf(o, *prefs) > orderOf(o, *clip));
  // Preferences moves by its title.
  const IRect r0 = prefs->rect();
  const Vec2 title{static_cast<float>(r0.x) + 90.0f, static_cast<float>(r0.y) + 0.5f * FloatingWindow::kTitleH};
  f.d.drag(title, {title.x + 60.0f, title.y + 40.0f}, 4);
  f.d.step();
  CHECK(prefs->rect().x == r0.x + 60);
  CHECK(prefs->rect().y == r0.y + 40);
  // A press inside each of the others (its content, not its title) raises it.
  const auto freePoint = [&](Widget& w) {
    const IRect r = w.rect();
    for (int32_t y = r.y + 30; y < r.bottom() - 8; y += 6)
      for (int32_t x = r.x + 8; x < r.right() - 8; x += 6) {
        const Vec2 q{static_cast<float>(x), static_cast<float>(y)};
        const Widget* hit = f.d.tree().hitTest(q);
        if (hit != nullptr && w.isAncestorOf(*hit)) return q;
      }
    FAIL("covered");
    return Vec2{};
  };
  f.d.click(freePoint(circuit), mod::kNone, PointerButton::Middle);
  f.d.step();
  CHECK(orderOf(o, circuit) > orderOf(o, *prefs));
  CHECK(orderOf(o, circuit) > orderOf(o, *clip));
  // Shown again: on top, though it was open.
  CHECK(clipWindows(*f.shell)->show(f.clip, false) == clip);
  CHECK(orderOf(o, *clip) > orderOf(o, circuit));
  // A menu opened from the lowest window is above every window; closing that window leaves the others.
  f.d.click(freePoint(*prefs));
  f.d.step();
  CHECK(orderOf(o, *prefs) > orderOf(o, *clip));
  Dropdown* dd = prefs->outputChooser();
  f.d.click(mid(dd->rect()));
  f.d.step();
  auto* menu = dynamic_cast<Menu*>(o.top());
  REQUIRE(menu != nullptr);
  CHECK(orderOf(o, *menu) > orderOf(o, *prefs));
  f.d.press("Escape");
  f.d.step();
  CHECK(openPreferencesWindow(o) == prefs);
  f.d.click(mid(prefs->closeButton().rect()));
  f.d.step();
  CHECK(openPreferencesWindow(o) == nullptr);
  CHECK(circuitWindows(*f.shell)->window() == &circuit);
  CHECK(clipWindows(*f.shell)->windows().size() == 1);
}

// ---- a track clicked beside the floating circuit (22-35-10) ----------------------------------------------------------------

TEST_CASE("BR22.A: a track clicked beside the floating circuit is shown and unfolded there; the click's own unfolding ends") {
  Fx f;
  f.view->setAllTracks(true);  // CV.2: the folds of the whole project
  f.clickHeader(f.keys);
  f.openCircuit();
  REQUIRE_FALSE(f.view->bandFolded(f.keys));
  REQUIRE(f.view->bandFolded(f.bass));
  const doc::Snapshot doc = f.ctx.doc();
  const size_t h0 = f.history();
  const auto inView = [&](doc::TrackId t) {
    const Band& b = f.view->patch().bands[f.view->patch().bandOf(t)];
    const Vec2 p = f.view->canvas().toDevice({b.x0 + 40.0f, b.y + 0.5f * b.h});
    return f.view->canvas().rect().contains(p);
  };
  f.clickHeader(f.bass);
  CHECK_FALSE(f.view->bandFolded(f.bass));
  CHECK(f.view->bandFolded(f.keys));  // unfolded by the window's opening only
  CHECK(inView(f.bass));
  f.clickHeader(f.lead);
  CHECK_FALSE(f.view->bandFolded(f.lead));
  CHECK(f.view->bandFolded(f.bass));
  CHECK(inView(f.lead));
  // The user folds and unfolds Lead in the circuit: it is theirs, and stays open.
  const auto clickFold = [&] {
    const Band& b = f.view->patch().bands[f.view->patch().bandOf(f.lead)];
    const LaneRect r = ProjectCanvas::foldButtonRect(b);
    const Vec2 p = f.view->canvas().toDevice({0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)});
    REQUIRE(f.view->canvas().rect().contains(p));
    f.d.click(p);
    f.d.advance(0.5);
  };
  clickFold();
  REQUIRE(f.view->bandFolded(f.lead));
  f.view->setBandFolded(f.lead, false);
  f.clickHeader(f.keys);
  CHECK_FALSE(f.view->bandFolded(f.keys));
  CHECK_FALSE(f.view->bandFolded(f.lead));
  f.clickHeader(f.bass);
  CHECK(f.view->bandFolded(f.keys));
  CHECK_FALSE(f.view->bandFolded(f.lead));
  CHECK(f.ctx.doc() == doc);
  CHECK(f.history() == h0);
}

// ---- the dropped cable (22-33-40) ------------------------------------------------------------------------------------------

TEST_CASE("BR22.A: a cable dropped on empty canvas goes when its node menu is dismissed — by any button or Esc, also after "
          "the circuit moved into its window mid-animation") {
  Fx f;
  const doc::DeviceId gain =
      f.run(doc::ops::addDevice(*f.ctx.doc(), f.ctx.store().ids(), f.keys, "atom:gain", doc::DeviceKind::AudioEffect)).devices.at(0);
  f.d.step();
  f.clickHeader(f.keys);
  f.openCircuit();
  f.view->canvas().setCablesAnimated(true);
  // Closed and opened again with a frame of the canvas's asked for (a cable swinging): the view moves home and back.
  f.view->canvas().requestFrame();
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.view->canvas().requestFrame();
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.advance(0.2);
  ProjectCanvas& c = f.view->canvas();
  for (const int how : {0, 1, 2, 3}) {
    CAPTURE(how);
    const uint32_t n = f.view->patch().nodeOf(gain);
    REQUIRE(n != kNone);
    REQUIRE_FALSE(f.view->patch().nodes[n].outputs.empty());
    const Vec2 jack = c.toDevice(c.portWorld(n, 0, false));
    REQUIRE(c.rect().contains(jack));
    const Vec2 to = f.emptyPoint();
    f.d.move(jack);
    f.d.down(jack);
    for (int i = 1; i <= 6; ++i) {
      const float t = static_cast<float>(i) / 6.0f;
      f.d.move({jack.x + (to.x - jack.x) * t, jack.y + (to.y - jack.y) * t});
      f.d.step();
    }
    CHECK(c.looseCable());
    f.d.up(to);
    f.d.step();
    circuit::NodeMenu* m = f.nodeMenu();
    REQUIRE(m != nullptr);
    CHECK(c.looseCable());  // it hangs there while the menu is up
    if (how == 3) {
      f.d.press("Escape");
    } else {
      const IRect r = c.rect(), mr = m->rect();
      Vec2 out{static_cast<float>(r.x) + 20.0f, static_cast<float>(r.bottom()) - 60.0f};
      if (mr.contains(out)) out.x = static_cast<float>(r.right()) - 20.0f;
      REQUIRE_FALSE(mr.contains(out));
      f.d.click(out, mod::kNone, how == 0 ? PointerButton::Left : how == 1 ? PointerButton::Middle : PointerButton::Right);
    }
    f.d.step();
    f.d.step();
    CHECK(f.nodeMenu() == nullptr);
    CHECK_FALSE(c.looseCable());
    if (how == 2 && dynamic_cast<Menu*>(f.shell->overlay().top())) f.d.press("Escape");  // the canvas's own menu
    f.d.advance(0.5);
  }
}

// ---- the sends (22-44-26) --------------------------------------------------------------------------------------------------

TEST_CASE("BR22.A: the send boxes show in the track header at a row's default and at its least height") {
  for (const int returns : {1, 3, 4}) {
    CAPTURE(returns);
    Fx f(returns);
    f.d.step();
    for (const bool least : {false, true}) {
      CAPTURE(least);
      if (least) {
        f.arr->setTrackHeight(f.keys, 1.0f);
        f.arr->setTrackHeight(f.ctx.doc()->returns[0]->id, 1.0f);
        f.d.step();
      }
      const auto check = [&](TrackHeader* h, size_t want) {
        REQUIRE(h != nullptr);
        MixerStrip* s = nullptr;
        std::vector<Widget*> stack{h};
        while (!stack.empty() && !s) {
          Widget* w = stack.back();
          stack.pop_back();
          s = dynamic_cast<MixerStrip*>(w);
          for (size_t i = 0; i < w->childCount(); ++i) stack.push_back(&w->child(i));
        }
        REQUIRE(s != nullptr);
        REQUIRE(s->sendCount() == want);
        for (size_t i = 0; i < want; ++i) {
          const DragBox* b = s->send(i);
          CHECK(b->visible());
          CHECK(b->rect().h >= 10);
          CHECK(b->rect().w >= 10);
          CHECK(b->rect().y >= h->rect().y);
          CHECK(b->rect().bottom() <= h->rect().bottom());
          CHECK(f.d.tree().hitTest(mid(b->rect())) == b);  // nothing over it
        }
      };
      check(f.arr->header(f.keys), static_cast<size_t>(returns));
      check(f.arr->header(f.ctx.doc()->returns[0]->id), static_cast<size_t>(returns) - 1);
    }
  }
}

// ---- the theme (22-42-41) --------------------------------------------------------------------------------------------------

TEST_CASE("BR22.A: Ribbon & Silicon — a switch that is on is a warm white, not the record red") {
  const auto t = loadTheme(std::string(PQ_TEST_DATA_DIR) + "/../assets/themes/ribbon-silicon.json");
  REQUIRE_MESSAGE(t.ok(), (t.ok() ? "" : t.error().message));
  CHECK(t->accent.activator != t->accent.arm);
  CHECK(t->accent.activator == t->mixer.activatorOn);
  CHECK(t->accent.activator == t->device.activatorOn);
}
