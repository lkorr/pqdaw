// ZW.1 / ZW.2: the sample window (pq/views/audio_clip/sample_window.h) on the audio fixture, through the real pointer and key
// dispatch: with the preference on, a click on an audio clip opens the panel in a window under it (no popup, the detail
// view on the devices), clear of the clip and joined to it by the lens; a drag over part of a clip shows that part, the
// rest dimmed, and edits the whole clip; several clips: the cards alone, a turned knob shifts each, its end and a typed
// value make them equal, one undo step each. It follows (stays put, unless the clip comes under it). ZW.6: it stays up while
// anything is pressed, dragged or selected; × or Ctrl+Alt+E closes it and keeps it closed until the key or a double-click. The
// preference off brings the popup and the docked panel back. Nowhere to go: docked for that selection. The placement and the lens's faces on their own.
// Goldens: one clip, part of one, several.

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/audio_clip.h"
#include "pq/document/edit_clips.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/radial_menu.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/audio_clip/audio_clip_view.h"
#include "pq/views/audio_clip/clip_controls.h"
#include "pq/views/audio_clip/clip_edits.h"
#include "pq/views/audio_clip/sample_window.h"
#include "pq/views/fake_transport.h"
#include "pq/views/piano_roll/clip_window.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "pq/views/waveforms.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr Ticks kBar = kTicksPerWhole;
constexpr const char* kArr = "main/body/top/track-area/arrangement";
constexpr double kPxPerBar = 200.0;

struct Fixture {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d;
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  AudioClipView* panel = nullptr;
  SampleWindows* win = nullptr;
  explicit Fixture(uint32_t w = 1280, uint32_t h = 1000, bool on = true) : d(w, h) {
    REQUIRE(ctx.openProject(views::test::fixtureDir("audio")).ok());
    ctx.setShelved(kNothingShelved);  // SV.1: the pictures have the status bar's Device button
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    panel = findAudioClipView(*shell);
    REQUIRE(panel != nullptr);
    win = sampleWindows(*shell);
    REQUIRE(win != nullptr);
    if (on) setZoom(true);
    arr->setTimeView(-0.05 * static_cast<double>(kBar), kPxPerBar / static_cast<double>(kBar));
    d.tree().layoutNow();
    d.step();
  }
  ~Fixture() { d.tree().setRoot(std::make_unique<Widget>()); }

  void setZoom(bool on) {
    ViewPrefs p = ctx.viewPrefs();
    p.sampleWindow = on;
    ctx.setViewPrefs(p);
    settle();
  }
  size_t history() const { return ctx.store().history().cursor(); }
  doc::ClipRef clip(std::string_view trackName, size_t i) const {
    doc::ClipRef r{};
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (!r.clip.valid() && t.name == trackName && i < t.clips.size()) r = {t.id, t.clips[i].id};
    });
    REQUIRE(r.clip.valid());
    return r;
  }
  const doc::AudioClip& get(const doc::ClipRef& r) const {
    const doc::AudioClip* c = clip_edits::findAudioClip(*ctx.doc(), r);
    REQUIRE(c != nullptr);
    return *c;
  }
  Vec2 title(const doc::ClipRef& r, Ticks dt) {
    const IRect box = arr->clipRect(r);
    REQUIRE_FALSE(box.empty());
    return {arr->xOfTick(static_cast<double>(get(r).start + dt)) + 0.5f, static_cast<float>(box.y + 7)};
  }
  Vec2 body(const doc::ClipRef& r, Ticks dt) {
    const IRect box = arr->clipRect(r);
    return {arr->xOfTick(static_cast<double>(get(r).start + dt)) + 0.5f, static_cast<float>(box.y + box.h * 2 / 3)};
  }
  void park() {  // the window where the user put it, below the rows
    ViewPrefs p = ctx.viewPrefs();
    p.clipWindowPlaced = true;
    p.clipWindowX = 40.0f, p.clipWindowY = 560.0f, p.clipWindowW = 800.0f, p.clipWindowH = 400.0f;
    ctx.setViewPrefs(p);
  }
  void settle() {
    d.tree().layoutNow();
    d.advance(0.3);  // the frame grows
    d.tree().layoutNow();
    d.step();
  }
  void click(const doc::ClipRef& r, Ticks dt = kBar / 2) {
    d.click(title(r, dt));
    settle();
  }
  SampleWindow& window() {
    REQUIRE(win->window() != nullptr);
    REQUIRE(win->shown());
    return *win->window();
  }
  bool clear(const IRect& of) { return intersect(window().rect(), of).empty(); }
  Vec2 centre(const Widget& w) const {
    const IRect r = w.rect();
    REQUIRE_FALSE(r.empty());
    return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)};
  }
  // The panel's control of this kind and name.
  template <class W>
  static W* named(Widget& in, std::string_view name) {
    for (size_t i = 0; i < in.childCount(); ++i) {
      Widget& c = in.child(i);
      if (auto* w = dynamic_cast<W*>(&c); w != nullptr && c.name() == name) return w;
      if (W* w = named<W>(c, name)) return w;
    }
    return nullptr;
  }
  template <class W>
  W& control(std::string_view name) {
    W* w = named<W>(window().view(), name);
    REQUIRE_MESSAGE(w != nullptr, "no control " << std::string(name));
    return *w;
  }
  void press(std::string_view name) {
    d.click(centre(control<audio_clip::Chip>(name)));
    d.step();
  }
  // A drag on a knob, up `px`.
  void turn(std::string_view name, float px) {
    const Vec2 c = centre(control<audio_clip::ClipKnob>(name));
    d.drag(c, {c.x, c.y - px}, 6);
    d.step();
  }
  void select(std::vector<doc::ClipRef> clips) {
    for (size_t i = 0; i < clips.size(); ++i) d.click(title(clips[i], kBar / 2), i == 0 ? mod::kNone : mod::kCtrl);
    settle();
  }
};

void checkGolden(const char* scene) {
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, views::test::fixtureDir("audio"), 1280, 1000, {}, o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + scene + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(scene) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(scene, *img, *ref, true, &d));
  MESSAGE(std::string(scene) << ": " << pq::ui::test::describe(d));
}

}  // namespace

TEST_CASE("sample window: the placement: below the highlight, else above, else beside, never over it") {
  const IRect area{0, 0, 1200, 900};
  const ISize size{600, 400}, least{300, 250};
  const float none = std::numeric_limits<float>::quiet_NaN();
  auto at = [&](const IRect& clear, float x) { return sampleWindowPlace(area, clear, x, size, least, 30); };
  CHECK(at({500, 100, 200, 60}, 600.0f) == IRect{300, 190, 600, 400});  // centred on the press, below
  CHECK(at({500, 100, 200, 60}, none) == IRect{300, 190, 600, 400});    // nowhere pressed: on the highlight
  CHECK(at({0, 100, 200, 60}, 20.0f) == IRect{0, 190, 600, 400});       // clamped at the side
  CHECK(at({1000, 100, 200, 60}, 1190.0f) == IRect{600, 190, 600, 400});
  CHECK(at({500, 500, 200, 60}, 600.0f) == IRect{300, 590, 600, 310});  // less room below: lower, not above
  CHECK(at({500, 640, 200, 60}, 600.0f) == IRect{300, 210, 600, 400});  // too little: above
  CHECK(at({0, 100, 500, 700}, 200.0f) == IRect{530, 100, 600, 400});   // full height: beside it, on the wider side
  CHECK(at({750, 100, 450, 700}, 900.0f) == IRect{120, 100, 600, 400});
  CHECK_FALSE(at({100, 100, 1000, 700}, 600.0f).has_value());           // nowhere
  CHECK_FALSE(sampleWindowPlace({0, 0, 250, 900}, {0, 0, 50, 50}, 20.0f, size, least, 30).has_value());
}

TEST_CASE("sample window: the lens draws only what turns away from the clip") {
  const Rect clip{500, 100, 700, 160};
  using J = SampleLens::Join;
  auto same = [](J a, J b) { return a.faces == b.faces && a.corners == b.corners; };
  CHECK(same(SampleLens::joinOf(clip, {300, 200, 900, 600}), {2 | 4 | 8, 15}));  // wider, below: both sides and the bottom
  CHECK(same(SampleLens::joinOf(clip, {520, 200, 680, 600}), {4, 15}));          // narrower, below: the bottom alone, every line
  CHECK(same(SampleLens::joinOf(clip, {600, 200, 1200, 600}), {2 | 4, 15}));
  CHECK(same(SampleLens::joinOf({}, {600, 200, 1200, 600}), {0, 0}));
}

TEST_CASE("sample window (real dispatch): a click on an audio clip opens the panel under it, joined to it; the popup and "
          "the docked panel are off") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0), vox = f.clip("Vox", 0), keys = f.clip("Keys", 0);
  CHECK(f.win->window() == nullptr);
  const size_t h0 = f.history();
  const Vec2 p = f.title(beat, kBar / 2);
  CHECK(f.d.down(p));
  CHECK_FALSE(f.win->shown());  // not while the button is down
  f.d.up(p);
  f.settle();
  SampleWindow& w = f.window();
  CHECK(f.arr->clipMenu() == nullptr);
  CHECK(f.history() == h0);
  const IRect box = f.arr->clipRect(beat), r = w.rect();
  CHECK(f.clear(box));
  CHECK(r.y > box.bottom());  // below it
  CHECK(r.right() <= f.arr->lanesViewport().right());  // the track headers stay in reach
  CHECK(r.y - box.bottom() < 60);
  CHECK(&w.view() == f.panel);  // the docked panel itself
  CHECK(w.view().clipRef().clip == beat.clip);
  CHECK(w.title() == "Drums \xC2\xB7 beat");
  CHECK(w.note().find("kHz") != std::string::npos);
  CHECK(f.win->lens().to() == r);
  CHECK(f.win->lens().from() == intersect(box, f.arr->lanesViewport()));
  CHECK_FALSE(f.win->lens().growing());
  CHECK_FALSE(f.d.step());  // idle: no frames
  // The waveform over the cards, both inside the window; the view on what the clip plays.
  const IRect wave = w.view().sampleRect(), cards = w.view().box().rect();
  CHECK(wave.h > 100);
  CHECK(wave.bottom() <= cards.y);
  CHECK(cards.bottom() <= r.bottom());
  // The keyboard stays with the arrangement: its keys work.
  CHECK_FALSE(f.d.tree().focus() == nullptr);
  CHECK_FALSE(w.isAncestorOf(*f.d.tree().focus()));

  // The same clip clicked elsewhere: the window stays; another clip: it moves there, one window.
  f.click(beat, kBar / 4);
  CHECK(f.window().rect() == r);
  f.click(vox);
  CHECK(f.window().view().clipRef().clip == vox.clip);
  CHECK(f.clear(f.arr->clipRect(vox)));
  CHECK(f.d.tree().root() != nullptr);
  // ZW.6: a MIDI clip (its editor docked): no audio selected, the window stays on the sample it had.
  f.d.click({f.arr->xOfTick(static_cast<double>(kBar / 2)), static_cast<float>(f.arr->clipRect(keys).y + 7)});
  f.settle();
  CHECK(f.window().view().clipRef().clip == vox.clip);
  CHECK(f.win->lens().to() == f.window().rect());
  CHECK(f.clear(f.arr->clipRect(vox)));
  CHECK(f.clear(f.arr->clipRect(keys)));  // (what is highlighted stays in view)
}

TEST_CASE("sample window (real dispatch): its controls edit the clip, one undo step each") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);
  f.click(beat);
  size_t h = f.history();
  f.turn("gain", 40.0f);
  CHECK(f.get(beat).gainDb > 0.5f);
  CHECK(f.history() == ++h);
  f.press("beats");
  CHECK(f.get(beat).warp == doc::AudioWarp::Beats);
  CHECK(f.history() == ++h);
  f.press("reverse");
  CHECK(f.get(beat).reverse);
  f.press("reverse");
  CHECK_FALSE(f.get(beat).reverse);
  h += 2;
  // A double-click on the waveform: a warp marker, as docked.
  const IRect s = f.window().view().sampleRect();
  f.d.doubleClick({static_cast<float>(s.x + s.w / 3), static_cast<float>(s.y + s.h / 2)});
  f.d.step();
  CHECK(f.get(beat).markers.size() >= 1);
  CHECK(f.history() == ++h);
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  CHECK(f.win->shown());
}

TEST_CASE("sample window (real dispatch): a drag over part of a clip shows that part, the rest dimmed; the edits are the whole "
          "clip's") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);  // one bar, warp Off
  const Vec2 a = f.body(beat, kBar / 4), b = f.body(beat, kBar / 2);
  CHECK(f.d.down(a));
  for (int i = 1; i <= 4; ++i) f.d.move({a.x + (b.x - a.x) * 0.25f * static_cast<float>(i), a.y});
  CHECK_FALSE(f.win->shown());
  f.d.up(b);
  f.settle();
  SampleWindow& w = f.window();
  REQUIRE(f.arr->selection().range);
  const auto hx = w.view().highlightX();
  REQUIRE(hx.has_value());
  const IRect s = w.view().sampleRect();
  CHECK(hx->first > static_cast<float>(s.x));  // some of the rest shows on both sides
  CHECK(hx->second < static_cast<float>(s.right()));
  CHECK(hx->second - hx->first > 0.6f * static_cast<float>(s.w));
  // The bar's second quarter: from a quarter of what the clip plays to its half (a constant tempo).
  const doc::AudioClip& c = f.get(beat);
  const doc::SampleRef* sample = doc::findSample(*f.ctx.doc(), c.sample);
  REQUIRE(sample != nullptr);
  CHECK(hx->first == doctest::Approx(w.view().xOfFrame(c.contentStartFrame + 0.25 * c.seconds * sample->rate)).epsilon(0.01));
  CHECK(hx->second == doctest::Approx(w.view().xOfFrame(c.contentStartFrame + 0.5 * c.seconds * sample->rate)).epsilon(0.01));
  // The lens stands on the highlighted part, and the window is clear of it.
  CHECK(std::abs(f.win->lens().from().x - static_cast<int32_t>(a.x)) <= 2);
  CHECK(f.clear(f.arr->clipRect(beat)));
  CHECK(w.note().find("whole clip") != std::string::npos);
  const Ticks length = c.length;
  f.turn("gain", 40.0f);
  CHECK(f.get(beat).gainDb > 0.5f);
  CHECK(f.get(beat).length == length);  // not split
}

TEST_CASE("sample window (QZ.1, real dispatch): right-click, Quantize on a highlighted part moves the hits in it alone") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);  // one bar at 120 BPM, a hit every 1/8
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), f.get(beat).sample);
  REQUIRE(s != nullptr);
  const double rate = s->rate;
  doc::AudioClip c = f.get(beat);
  c.contentStartFrame = 0.06 * rate;  // every hit 60 ms early
  c.seconds -= 0.06;
  REQUIRE(f.ctx.store().dispatch(doc::SetAudioClip{beat, std::make_shared<const doc::AudioClip>(doc::syncedClip(*f.ctx.doc()->timeline, c))}).ok());
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 3;
  f.ctx.setGrid(g);
  const Vec2 a = f.body(beat, kBar / 4), b = f.body(beat, kBar / 2);
  CHECK(f.d.down(a));
  for (int i = 1; i <= 4; ++i) f.d.move({a.x + (b.x - a.x) * 0.25f * static_cast<float>(i), a.y});
  f.d.up(b);
  f.settle();
  REQUIRE(f.window().view().highlightX().has_value());
  const IRect w = f.window().view().sampleRect();
  f.d.click({static_cast<float>(w.x + w.w / 2), static_cast<float>(w.y + w.h / 2)}, mod::kNone, PointerButton::Right);
  f.d.step();
  auto* m = dynamic_cast<Menu*>(f.shell->overlay().top());
  REQUIRE(m != nullptr);
  int32_t item = -1;
  for (size_t i = 0; i < m->items().size(); ++i)
    if (m->items()[i].label == "Quantize") item = static_cast<int32_t>(i);
  REQUIRE(item >= 0);
  const IRect r = m->itemRect(item);
  const size_t h = f.history();
  f.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
  f.settle();
  CHECK(f.history() == h + 1);
  const doc::AudioClip& q = f.get(beat);
  const auto songAt = [&](double seconds) { return static_cast<double>(q.start - q.contentStart) + doc::warpContentAt(q, rate, seconds * rate); };
  const auto wasAt = [&](double seconds) { return static_cast<double>(q.start) + (seconds - 0.06) * 2.0 * static_cast<double>(kPpq); };
  const double near = 0.02 * 2.0 * static_cast<double>(kPpq);  // (a transient is found within a few ms of its hit)
  CHECK(std::abs(songAt(0.50) - 1.0 * static_cast<double>(kPpq)) < near);  // the part's two lines: 1.2 and 1.2.3
  CHECK(std::abs(songAt(0.75) - 1.5 * static_cast<double>(kPpq)) < near);
  for (const double t : {0.06, 0.25, 1.25, 1.5, 1.75}) {
    CAPTURE(t);
    CHECK(std::abs(songAt(t) - wasAt(t)) < near);
  }
}

TEST_CASE("sample window (real dispatch): several clips: the cards alone; a turned knob shifts each, its end, a typed value "
          "and a reset make them equal, one undo step each") {
  Fixture f;
  const doc::ClipRef a = f.clip("Drums", 0), b = f.clip("Drums", 1), v = f.clip("Vox", 0);  // 0, -6 and +6 dB; Off, Off, Re-Pitch
  f.select({a, b, v});
  REQUIRE(f.arr->selection().clips.size() == 3);
  SampleWindow& w = f.window();
  CHECK(w.view().several());
  CHECK(w.title() == "3 audio clips");
  CHECK_FALSE(w.view().find("sample")->visible());
  CHECK(w.rect().h < 200);
  for (const doc::ClipRef& r : {a, b, v}) CHECK(f.clear(f.arr->clipRect(r)));
  auto& gain = f.control<audio_clip::ClipKnob>("gain");
  CHECK(gain.mixed());
  CHECK(gain.readout() == "-6.0 \xE2\x80\xA6 6.0 dB");
  // A drag: each by as much, one step.
  size_t h = f.history();
  f.turn("gain", 20.0f);
  const float by = f.get(a).gainDb;
  CHECK(by > 0.3f);
  CHECK(f.get(b).gainDb == doctest::Approx(-6.0f + by));
  CHECK(f.get(v).gainDb == doctest::Approx(6.0f + by));
  CHECK(f.history() == ++h);
  // Typed: all of them, the first one's own value too (which it has already).
  f.d.tree().setFocus(&gain);
  f.d.press("3");  // (a digit opens the entry)
  REQUIRE(gain.typingIn());
  f.d.press("Return");
  f.d.step();
  for (const doc::ClipRef& r : {a, b, v}) CHECK(f.get(r).gainDb == doctest::Approx(3.0f));
  CHECK_FALSE(gain.mixed());
  CHECK(f.history() == ++h);
  REQUIRE(f.ctx.store().undo());
  --h;
  f.d.step();
  CHECK(gain.mixed());
  // To the end of the range: all at the end; within the same drag back again they part as they were.
  const Vec2 c = f.centre(gain);
  CHECK(f.d.down(c));
  f.d.move({c.x, c.y - 900.0f});
  for (const doc::ClipRef& r : {a, b, v}) CHECK(f.get(r).gainDb == doc::kMaxClipGainDb);
  f.d.move({c.x, c.y - 840.0f});
  CHECK(f.get(a).gainDb < doc::kMaxClipGainDb);
  CHECK(f.get(a).gainDb - f.get(b).gainDb == doctest::Approx(6.0f));
  f.d.move({c.x, c.y - 900.0f});
  f.d.up({c.x, c.y - 900.0f});
  f.d.step();
  for (const doc::ClipRef& r : {a, b, v}) CHECK(f.get(r).gainDb == doc::kMaxClipGainDb);
  REQUIRE(f.ctx.store().undo());
  f.d.step();
  // Reset (Delete on the knob): 0 for all, though the first one may be there already.
  f.d.tree().setFocus(&gain);
  f.d.press("Delete");
  f.d.step();
  for (const doc::ClipRef& r : {a, b, v}) CHECK(f.get(r).gainDb == 0.0f);

  // Transpose: the Off clips move, the Re-Pitch one (which has none) keeps its own.
  const doc::AudioTranspose kept = f.get(v).transpose;
  f.turn("transpose", 40.0f);
  CHECK(f.get(a).transpose != doc::AudioTranspose{});
  CHECK(f.get(a).transpose == f.get(b).transpose);
  CHECK(f.get(v).transpose == kept);

  // Options: Warp is on for one of three: outlined, and a press gives it to all.
  auto& warp = f.control<audio_clip::Chip>("warp");
  CHECK_FALSE(warp.on());
  CHECK(warp.mixed());
  h = f.history();
  f.d.click(f.centre(warp));
  f.d.step();
  for (const doc::ClipRef& r : {a, b, v}) CHECK(doc::isWarped(f.get(r).warp));
  CHECK(f.get(v).warp == doc::AudioWarp::RePitch);  // (one that was warped keeps its mode)
  CHECK(warp.on());
  CHECK(f.history() == h + 1);
  // A mode for all: its card shows, its settings go to all of them.
  f.press("beats");
  for (const doc::ClipRef& r : {a, b, v}) CHECK(f.get(r).warp == doc::AudioWarp::Beats);
  f.settle();
  f.press("1-8");
  for (const doc::ClipRef& r : {a, b, v}) CHECK(f.get(r).warpParams.beatsGranulation == kPpq / 2);
}

TEST_CASE("sample window: a transpose moved with the first clip's keeps each clip's unit and distance") {
  using doc::AudioTranspose;
  auto steps = [](int32_t n) {
    AudioTranspose t;
    t.unit = doc::TransposeUnit::Steps;
    t.steps = n;
    return t;
  };
  auto ratio = [](int64_t n, int64_t d) {
    AudioTranspose t;
    t.unit = doc::TransposeUnit::Ratio;
    t.ratio = tuning::Rational(n, d);
    return t;
  };
  const std::optional<tuning::Tuning> none;  // semitones
  CHECK(clip_edits::movedTranspose(none, steps(0), steps(2), none, steps(5)) == steps(7));
  CHECK(clip_edits::movedTranspose(none, ratio(1, 1), ratio(3, 2), none, ratio(5, 4)) == ratio(15, 8));
  CHECK(clip_edits::movedTranspose(none, AudioTranspose::inCents(0), AudioTranspose::inCents(50), none, AudioTranspose::inCents(100)) ==
        AudioTranspose::inCents(150));
  CHECK(clip_edits::movedTranspose(none, steps(0), steps(2), none, AudioTranspose::inCents(110)) == steps(3));
  CHECK(clip_edits::movedTranspose(none, steps(0), steps(20), none, AudioTranspose::inCents(4000)).steps == 48);  // the limit
}

TEST_CASE("sample window (real dispatch): it stays put, gets out of a clip's way, and × closes it for good") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);
  f.click(beat);
  const IRect r0 = f.window().rect();
  // Scrolled in time a little: the window stays, the lens follows the clip.
  const IRect from0 = f.win->lens().from();
  f.arr->setTimeView(0.1 * static_cast<double>(kBar), kPxPerBar / static_cast<double>(kBar));
  f.settle();
  CHECK(f.window().rect() == r0);
  CHECK(f.win->lens().from() != from0);
  CHECK(f.win->lens().from() == intersect(f.arr->clipRect(beat), f.arr->lanesViewport()));
  // Out of view: the lens goes, the window stays.
  f.arr->setTimeView(20.0 * static_cast<double>(kBar), kPxPerBar / static_cast<double>(kBar));
  f.settle();
  CHECK(f.win->shown());
  CHECK(f.win->lens().from().empty());
  f.arr->setTimeView(-0.05 * static_cast<double>(kBar), kPxPerBar / static_cast<double>(kBar));
  f.settle();
  // A clip move: it stays up while that runs (ZW.6), clear of the clip after it.
  const Vec2 a = f.title(beat, kBar / 2);
  CHECK(f.d.down(a));
  f.d.move({a.x + 30.0f, a.y});
  f.d.move({a.x + 60.0f, a.y});
  f.d.step();
  CHECK(f.win->shown());
  CHECK(f.win->lens().from() == intersect(f.arr->clipRect(beat), f.arr->lanesViewport()));
  f.d.press("Escape");
  f.d.up({a.x + 60.0f, a.y});
  f.settle();
  CHECK(f.win->shown());
  CHECK(f.clear(f.arr->clipRect(beat)));
  // Moved by its title: it stays where it was put. Its size stays the setting's.
  const IRect r1 = f.window().rect();
  const Vec2 t{static_cast<float>(r1.x + 80), static_cast<float>(r1.y + 12)};
  f.d.drag(t, {t.x + 40.0f, t.y + 30.0f});
  f.settle();
  CHECK(f.window().rect().x == r1.x + 40);
  CHECK(f.window().rect().y == r1.y + 30);
  CHECK(f.ctx.viewPrefs().clipWindowW == 0.0f);
  CHECK(f.ctx.viewPrefs().clipWindowPlaced);
  // Resized at the corner: remembered.
  const IRect r2 = f.window().rect();
  f.d.drag({static_cast<float>(r2.right() - 3), static_cast<float>(r2.bottom() - 3)}, {static_cast<float>(r2.right() - 63), static_cast<float>(r2.bottom() - 23)});
  f.settle();
  CHECK(f.window().rect().w == r2.w - 60);
  CHECK(f.ctx.viewPrefs().clipWindowW == static_cast<float>(r2.w - 60));
  CHECK(f.ctx.viewPrefs().clipWindowH == static_cast<float>(r2.h - 20));
  // Esc does not close it; × does, for good (ZW.6): a click does not bring it back, a double-click does.
  f.d.press("Escape");
  f.d.step();
  const doc::ClipRef vox = f.clip("Vox", 0);
  f.click(vox);
  f.d.click(f.centre(f.window().closeButton()));
  f.settle();
  CHECK(f.win->window() == nullptr);
  f.arr->setTimeView(-0.1 * static_cast<double>(kBar), kPxPerBar / static_cast<double>(kBar));
  f.settle();
  CHECK(f.win->window() == nullptr);
  f.click(vox);
  f.click(beat);
  CHECK(f.win->window() == nullptr);
  CHECK(f.arr->clipMenu() == nullptr);
  CHECK_FALSE(f.ctx.viewPrefs().clipWindowOpen);
  f.d.doubleClick(f.title(vox, kBar / 2));
  f.settle();
  CHECK(f.window().view().clipRef().clip == vox.clip);
  CHECK(f.ctx.viewPrefs().clipWindowOpen);
}

TEST_CASE("sample window (real dispatch): no room for it: the docked panel for that selection; the preference off: the popup") {
  Fixture f(1280, 560);  // too low for a waveform window above or below the lanes, the clip too wide for one beside it
  const doc::ClipRef beat = f.clip("Drums", 0), vox = f.clip("Vox", 0);
  f.arr->setTimeView(0.0, 1100.0 / static_cast<double>(2 * kBar));
  f.settle();
  // (Every row that cannot hold it docks; one that can shows it clear of the clip.)
  f.click(vox);
  if (f.win->window() == nullptr) {
    CHECK(f.ctx.sampleDocked());
    CHECK(f.panel->parent() == &f.shell->slot(ShellSlot::ClipDetail));
    CHECK(f.ctx.detailMode() == DetailMode::Clip);
    CHECK(f.panel->clipRef().clip == vox.clip);
  } else {
    CHECK(f.clear(f.arr->clipRect(vox)));
  }
  f.setZoom(false);
  CHECK(f.win->window() == nullptr);
  CHECK_FALSE(f.ctx.sampleDocked());
  f.click(beat);
  CHECK(f.win->window() == nullptr);
  CHECK(f.arr->clipPopupShown());
  // On with a clip selected: the window comes at once, the popup goes.
  Fixture g(1280, 1000, false);
  g.click(g.clip("Drums", 0));
  CHECK(g.arr->clipPopupShown());
  g.setZoom(true);
  CHECK(g.win->shown());
  CHECK(g.arr->clipMenu() == nullptr);
}

TEST_CASE("sample window (ZW.6): its clip deleted, it stays up and says what to do; the next sample shows in it") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);
  f.click(beat);
  const IRect at = f.window().rect();
  f.d.press("Delete");
  f.settle();
  CHECK(clip_edits::findAudioClip(*f.ctx.doc(), beat) == nullptr);
  CHECK(f.window().rect() == at);
  CHECK(f.window().title() == "Sample");
  CHECK_FALSE(f.window().view().visible());
  CHECK(f.win->lens().to().empty());
  CHECK_FALSE(f.d.step());  // idle
  REQUIRE(f.ctx.store().undo());
  f.settle();
  f.click(beat);
  CHECK(f.window().view().visible());
  CHECK(f.window().view().clipRef().clip == beat.clip);
}

TEST_CASE("sample view: docked, its clip goes while the start marker or the playhead lies in it: the lines go with it") {
  for (const bool playing : {false, true}) {
    CAPTURE(playing);
    Fixture f(1280, 1000, false);  // (the detail panel: it goes on naming the clip that is gone)
    const doc::ClipRef beat = f.clip("Drums", 0);
    f.ctx.setDetailVisible(true);
    f.ctx.setDetailMode(DetailMode::Clip);
    f.ctx.setDetailClip(beat);
    f.settle();
    REQUIRE(f.panel->parent() == &f.shell->slot(ShellSlot::ClipDetail));
    REQUIRE(f.panel->visible());
    const Ticks start = f.get(beat).start, length = f.get(beat).length;
    if (playing) {
      CHECK(f.d.press("Space") == KeyResult::Action);
      f.port.setPlayheadTick(start + length / 2);
    } else {  // a click in the sample puts the marker there
      const IRect s = f.panel->sampleRect();
      f.d.click({static_cast<float>(s.x + s.w / 2), static_cast<float>(s.y + s.h / 2)});
      CHECK(f.ctx.startMarker() > start);
      CHECK(f.ctx.startMarker() < start + length);
    }
    f.settle();
    REQUIRE(f.ctx.store().dispatch(doc::ops::deleteClips(*f.ctx.doc(), std::vector<doc::ClipRef>{beat})->command).ok());
    CHECK_FALSE(f.panel->visible());
    f.ctx.setStartMarker(0);  // (the transport's news: the old line would be erased)
    f.settle();
    REQUIRE(f.ctx.store().undo());
    f.settle();
    CHECK(f.panel->visible());
    CHECK(f.panel->clipRef().clip == beat.clip);
  }
}

TEST_CASE("sample window (ZW.6, real dispatch): open, it stays up through every press, highlight and drag, and changes over once, "
          "at the release") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0), vox = f.clip("Vox", 0);
  f.park();
  f.click(beat);
  SampleWindow* const w = &f.window();
  REQUIRE(f.clear(f.arr->clipRect(vox)));
  // Up in every frame of a gesture, the same window, on the clip it had until the button goes up.
  auto gesture = [&](Vec2 from, Vec2 to, const doc::ClipRef& had) {
    auto up = [&] {
      f.d.tree().layoutNow();
      f.d.step();
      CHECK(f.win->window() == w);
      CHECK(f.win->shown());
    };
    auto same = [&] {
      up();
      CHECK(w->view().clipRef().clip == had.clip);
      CHECK_FALSE(f.win->lens().from().empty());
    };
    f.d.down(from);
    same();
    for (int i = 1; i <= 4; ++i) {
      f.d.move({from.x + (to.x - from.x) * 0.25f * static_cast<float>(i), from.y + (to.y - from.y) * 0.25f * static_cast<float>(i)});
      same();
    }
    f.d.up(to);
    up();
    f.settle();
    up();
  };
  const IRect lanes = f.arr->lanesViewport();
  const float empty = f.arr->xOfTick(static_cast<double>(4 * kBar)) + 20.0f;
  REQUIRE(empty < static_cast<float>(lanes.right()));
  const float voxY = f.body(vox, kBar / 4).y;
  // A highlight from empty lane space over the other clip: it goes on with its clip, then shows that one.
  gesture({empty, voxY}, f.body(vox, kBar / 4), beat);
  CHECK(w->view().clipRef().clip == vox.clip);
  // A click on empty lane space: nothing selected, the window stays on the clip.
  f.d.click({empty, voxY});
  f.settle();
  CHECK(f.arr->selection().clips.empty());
  CHECK(f.window().view().clipRef().clip == vox.clip);
  // A highlight over empty space alone.
  gesture({empty, voxY}, {empty + 60.0f, voxY}, vox);
  CHECK(w->view().clipRef().clip == vox.clip);
  // A highlight over part of another clip: that part, the rest dimmed.
  gesture(f.body(beat, kBar / 4), f.body(beat, kBar / 2), vox);
  CHECK(w->view().clipRef().clip == beat.clip);
  // A clip moved, and moved back.
  const Vec2 t = f.title(vox, kBar / 4);
  gesture(t, {t.x + static_cast<float>(kPxPerBar), t.y}, beat);
  CHECK(w->view().clipRef().clip == vox.clip);
  CHECK(f.win->lens().from() == intersect(f.arr->clipRect(vox), lanes));
  // Esc drops the selection, not the window.
  f.d.press("Escape");
  f.settle();
  CHECK(f.arr->selection().clips.empty());
  CHECK(f.win->shown());
}

TEST_CASE("sample window (ZW.6, real dispatch): Ctrl+Alt+E closes it and keeps it closed, and opens it again; the piano roll's "
          "window too") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0), vox = f.clip("Vox", 0), keys = f.clip("Keys", 0);
  auto toggle = [&] {
    CHECK(f.d.press("Ctrl+Alt+E") == KeyResult::Action);
    f.settle();
  };
  auto clickKeys = [&] {
    f.d.click({f.arr->xOfTick(static_cast<double>(kBar / 2)), static_cast<float>(f.arr->clipRect(keys).y + 7)});
    f.settle();
  };
  f.park();
  // Nothing selected yet: it opens empty, and takes the first sample clicked.
  toggle();
  CHECK(f.window().title() == "Sample");
  f.click(beat);
  CHECK(f.window().view().clipRef().clip == beat.clip);
  const IRect at = f.window().rect();
  // Closed, clicks and highlights leave it closed; the keys stay with the arrangement.
  toggle();
  CHECK(f.win->window() == nullptr);
  CHECK(f.win->lens().to().empty());
  f.click(vox);
  f.d.drag(f.body(beat, kBar / 4), f.body(beat, kBar / 2));
  f.settle();
  CHECK(f.win->window() == nullptr);
  // Again: the one selected last.
  f.click(beat);
  toggle();
  CHECK(f.window().view().clipRef().clip == beat.clip);
  CHECK(f.window().rect() == at);
  // Pressed while the keyboard is in the window: it goes back to the arrangement.
  f.d.tree().setFocus(f.window().view().find("sample"));
  toggle();
  CHECK(f.win->window() == nullptr);
  CHECK(f.d.tree().focus() == f.d.find(kArr));
  // With the piano roll floating it is the same window: a MIDI clip clicked does not open it either, the key does.
  ViewPrefs p = f.ctx.viewPrefs();
  p.floatingClipEditor = true;
  f.ctx.setViewPrefs(p);
  f.settle();
  ClipWindows& notes = *clipWindows(*f.shell);
  clickKeys();
  CHECK(notes.windows().empty());
  toggle();
  REQUIRE(notes.windows().size() == 1);
  CHECK(f.win->window() == nullptr);
  toggle();
  CHECK(notes.windows().empty());
  CHECK(f.win->window() == nullptr);
  // Both docked: the key has nothing to do.
  p = f.ctx.viewPrefs();
  p.floatingClipEditor = p.sampleWindow = false;
  f.ctx.setViewPrefs(p);
  f.settle();
  CHECK(f.d.press("Ctrl+Alt+E") != KeyResult::Action);
}

TEST_CASE("sample window (ZW.4, real dispatch): dragged over its clip it stays there, and the next clip opens there; a "
          "double-click on the title gives the place up") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0), vox = f.clip("Vox", 0);
  f.click(beat);
  const IRect r0 = f.window().rect(), box = f.arr->clipRect(beat);
  REQUIRE(f.clear(box));
  // The first drag ever, onto the clip, step by step: it follows the pointer the whole way.
  const Vec2 t{static_cast<float>(r0.x + 80), static_cast<float>(r0.y + 12)};
  const float up = static_cast<float>(r0.y - box.y);
  CHECK(f.d.down(t));
  for (int i = 1; i <= 4; ++i) {
    f.d.move({t.x, t.y - up * 0.25f * static_cast<float>(i)});
    f.d.step();
    f.d.tree().layoutNow();
    CHECK(f.window().rect().y == r0.y - static_cast<int32_t>(std::lround(up * 0.25f * static_cast<float>(i))));
  }
  f.d.up({t.x, t.y - up});
  f.settle();
  const IRect put = f.window().rect();
  CHECK(put.y == box.y);
  CHECK_FALSE(f.clear(box));
  // Closed, another clip (reached past the window), opened again: it opens there, though that covers things.
  f.d.click(f.centre(f.window().closeButton()));
  f.settle();
  REQUIRE(f.win->window() == nullptr);
  f.click(vox);
  f.d.press("Ctrl+Alt+E");
  f.settle();
  CHECK(f.window().rect() == put);
  // The title double-clicked: by the clip again.
  f.d.doubleClick({static_cast<float>(put.x + 80), static_cast<float>(put.y + 12)});
  f.settle();
  CHECK_FALSE(f.ctx.viewPrefs().clipWindowPlaced);
  CHECK(f.clear(f.arr->clipRect(vox)));
}

TEST_CASE("sample window (ZW.4, real dispatch): the piano roll's window and it are one place: the one opened takes over there, "
          "the join gliding on") {
  Fixture f;
  ViewPrefs p = f.ctx.viewPrefs();
  p.floatingClipEditor = true;
  f.ctx.setViewPrefs(p);
  f.settle();
  ClipWindows& notes = *clipWindows(*f.shell);
  const doc::ClipRef beat = f.clip("Drums", 0), keys = f.clip("Keys", 0);
  auto clickKeys = [&] { f.d.click({f.arr->xOfTick(static_cast<double>(kBar / 2)), static_cast<float>(f.arr->clipRect(keys).y + 7)}); };
  // By the clip, and put somewhere by the user: the same place for both.
  f.click(beat);
  const IRect r0 = f.window().rect();
  f.d.drag({static_cast<float>(r0.x + 80), static_cast<float>(r0.y + 12)}, {static_cast<float>(r0.x + 60), static_cast<float>(r0.y + 52)});
  f.settle();
  const IRect put = f.window().rect();
  clickKeys();
  f.d.tree().layoutNow();
  CHECK(f.win->window() == nullptr);
  REQUIRE(notes.windows().size() == 1);
  auto* lens = dynamic_cast<SampleLens*>(f.shell->slot(ShellSlot::Cables).find("clip-lens-1"));
  REQUIRE(lens != nullptr);
  CHECK(lens->gliding());  // from the audio clip
  CHECK_FALSE(lens->growing());
  f.settle();
  CHECK(notes.windows()[0]->rect() == put);
  CHECK(lens->from() == intersect(f.arr->clipRect(keys), f.arr->lanesViewport()));
  // And back.
  f.click(beat);
  CHECK(notes.windows().empty());
  CHECK(f.window().rect() == put);
  // A pinned roll keeps its clip and its place.
  clickKeys();
  f.settle();
  REQUIRE(notes.windows().size() == 1);
  notes.windows()[0]->setPinned(true);
  f.click(beat);
  CHECK(notes.windows().size() == 1);
  CHECK(f.win->shown());
}

TEST_CASE("sample window (ZW.5, real dispatch): a track's highlighted clips side by side; a click edits one alone, All every one; "
          "a cut stays in the window") {
  Fixture f;
  const doc::ClipRef a = f.clip("Drums", 0), b = f.clip("Drums", 1);
  f.select({a, b});
  SampleWindow& w = f.window();
  REQUIRE(w.view().grouped());
  REQUIRE(w.view().groupClips().size() == 2);
  CHECK_FALSE(w.view().active().has_value());
  CHECK(w.title() == "Drums \xC2\xB7 2 clips");
  CHECK_FALSE(w.view().find("sample")->visible());
  Widget* t1 = w.view().find("group/tile-1");
  Widget* t2 = w.view().find("group/tile-2");
  REQUIRE(t1 != nullptr);
  REQUIRE(t2 != nullptr);
  CHECK(t1->rect().right() <= t2->rect().x);
  // All: a knob moves both, one step.
  size_t h = f.history();
  const float ga = f.get(a).gainDb, gb = f.get(b).gainDb;
  f.turn("gain", 20.0f);
  const float by = f.get(a).gainDb - ga;
  CHECK(by > 0.3f);
  CHECK(f.get(b).gainDb - gb == doctest::Approx(by));
  CHECK(f.history() == ++h);
  // The second one pressed: it alone, in the arrangement too; the window and what it shows stay.
  const IRect r = w.rect();
  f.d.click(f.centre(*t2));
  f.settle();
  REQUIRE(f.window().view().grouped());
  CHECK(f.window().rect() == r);
  REQUIRE(f.panel->active().has_value());
  CHECK(f.panel->active()->clip == b.clip);
  REQUIRE(f.arr->selection().clips.size() == 1);
  CHECK(f.arr->selection().clips[0].clip == b.clip);
  CHECK(f.ctx.startMarker() > f.get(b).start);
  const float a1 = f.get(a).gainDb, b1 = f.get(b).gainDb;
  f.turn("gain", 20.0f);
  CHECK(f.get(a).gainDb == a1);
  CHECK(f.get(b).gainDb > b1);
  // Ctrl+E: cut where it was clicked; three clips to click between.
  f.d.click(f.centre(*t2));
  f.d.step();
  const Ticks at = f.ctx.startMarker();
  (void)f.d.press("Ctrl+E");
  f.settle();
  REQUIRE(f.window().view().grouped());
  REQUIRE(f.panel->groupClips().size() == 3);
  CHECK(f.get(f.panel->groupClips()[2]).start == at);
  CHECK(f.panel->active()->clip == f.panel->groupClips()[2].clip);
  // All again: every one selected.
  f.press("all");
  f.settle();
  CHECK_FALSE(f.panel->active().has_value());
  CHECK(f.arr->selection().clips.size() == 3);
  CHECK(f.window().view().grouped());
}

TEST_CASE("sample window (BR25.D): a reversed clip in the group shows its samples mirrored") {
  Fixture f;
  const doc::ClipRef a = f.clip("Drums", 1), rev = f.clip("Drums", 2);
  REQUIRE(f.get(rev).reverse);
  f.d.click(f.title(a, kBar / 2));
  f.d.click(f.title(rev, kBar / 4), mod::kCtrl);
  f.settle();
  REQUIRE(f.d.enableGpu().ok());
  REQUIRE(f.window().view().grouped());
  // Per column of the reversed clip's tile, how many of its lower half's pixels are the waveform's.
  const Rgba ink = lerp(hex(f.get(rev).colour.rgb), rgba(255, 255, 255), 0.16f);
  const auto profile = [&] {
    f.settle();
    auto img = f.d.render();
    REQUIRE(img.ok());
    const Widget* t = f.window().view().find("group/tile-2");
    REQUIRE(t != nullptr);
    const IRect r = t->rect();
    REQUIRE(r.w > 60);
    std::vector<int> n(static_cast<size_t>(r.w), 0);
    for (int32_t x = 0; x < r.w; ++x)
      for (int32_t y = r.y + r.h / 2; y < r.bottom(); ++y) {
        const uint8_t* px = img->pixel(static_cast<uint32_t>(r.x + x), static_cast<uint32_t>(y));
        if (std::abs(int(px[0]) - int(redOf(ink))) + std::abs(int(px[1]) - int(greenOf(ink))) + std::abs(int(px[2]) - int(blueOf(ink))) < 60)
          ++n[static_cast<size_t>(x)];
      }
    return n;
  };
  const std::vector<int> back = profile();
  REQUIRE(clip_edits::setReverse(f.ctx, rev, false));
  const std::vector<int> fwd = profile();
  REQUIRE(back.size() == fwd.size());
  int lit = 0, same = 0, straight = 0;
  const size_t n = back.size();
  for (size_t i = 3; i + 3 < n; ++i) {  // (the ends: the region's edge lines)
    lit += fwd[i] > 3 ? 1 : 0;
    same += std::abs(back[n - 1 - i] - fwd[i]) <= 2 ? 1 : 0;
    straight += std::abs(back[i] - fwd[i]) <= 2 ? 1 : 0;
  }
  MESSAGE("mirrored ", same, ", not mirrored ", straight, " of ", n - 6, " columns; ", lit, " with sound");
  CHECK(lit > 20);
  CHECK(static_cast<double>(same) > 0.93 * static_cast<double>(n - 6));
  CHECK(static_cast<double>(straight) < 0.9 * static_cast<double>(n - 6));
}

TEST_CASE("sample window (audit views-3): the stretch tint of a reversed clip in the group lies on its own side, a speed in each segment") {
  Fixture f;
  const doc::ClipRef a = f.clip("Drums", 1), rev = f.clip("Drums", 2);
  REQUIRE(clip_edits::setWarp(f.ctx, rev, doc::AudioWarp::Beats));
  // Twice as fast from an eighth to the middle, half as fast from there to seven eighths.
  doc::AudioClip c = f.get(rev);
  REQUIRE(c.reverse);
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), c.sample);
  REQUIRE(s != nullptr);
  const double fpt = doc::framesPerContentTick(s->rate, c.sourceBpm), part = 0.375 * static_cast<double>(c.length);
  c.contentStart = 0;
  c.loop.enabled = false;
  c.markers = {{4000.0, c.length / 8}, {4000.0 + 2.0 * fpt * part, c.length / 2}, {4000.0 + 2.5 * fpt * part, 7 * c.length / 8}};
  REQUIRE(f.ctx.store().dispatch(doc::SetAudioClip{rev, std::make_shared<const doc::AudioClip>(c)}).ok());
  f.d.click(f.title(a, kBar / 2));
  f.d.click(f.title(rev, kBar / 4), mod::kCtrl);
  f.settle();
  REQUIRE(f.d.enableGpu().ok());
  REQUIRE(f.window().view().grouped());
  const auto tile = [&] {
    const Widget* t = f.window().view().find("group/tile-2");
    REQUIRE(t != nullptr);
    return t->rect();
  };
  for (int i = 0; i < 20 && tile().w < 260; ++i) {  // zoomed in about its right end
    const IRect r = tile();
    f.d.wheel({static_cast<float>(r.right() - 2), static_cast<float>(r.y + r.h / 2)}, 1.0f);
    f.settle();
  }
  REQUIRE(tile().w >= 260);
  f.d.move({4.0f, 4.0f});
  for (const bool back : {true, false}) {
    CAPTURE(back);
    if (f.get(rev).reverse != back) REQUIRE(clip_edits::setReverse(f.ctx, rev, back));
    f.settle();
    auto img = f.d.render();
    REQUIRE(img.ok());
    const IRect r = tile();
    struct Look {
      double red = 0.0;  // red over blue, on average
      int bright = 0;    // pixels well over the usual one: the number
    };
    // The warp strip's upper two thirds between two places of the clip (eighths of its content), clear of the markers.
    const auto look = [&](int from, int to) {
      int32_t x0 = r.x + (back ? 8 - to : from) * r.w / 8, x1 = r.x + (back ? 8 - from : to) * r.w / 8;
      x0 += 7, x1 -= 7;
      REQUIRE(x1 > x0);
      std::vector<int> light;
      Look l;
      for (int32_t y = r.y + 1; y < r.y + 11; ++y)
        for (int32_t x = x0; x < x1; ++x) {
          const uint8_t* px = img->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
          l.red += static_cast<double>(int(px[0]) - int(px[2]));
          light.push_back(int(px[0]) + int(px[1]) + int(px[2]));
        }
      l.red /= static_cast<double>(light.size());
      std::vector<int> sorted = light;
      std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2), sorted.end());
      const int usual = sorted[sorted.size() / 2];
      for (const int v : light) l.bright += v > usual + 90 ? 1 : 0;
      return l;
    };
    const Look before = look(0, 1), fast = look(1, 4), slow = look(4, 7), after = look(7, 8);
    MESSAGE("red over blue: ", before.red, ", ", fast.red, " | ", slow.red, ", ", after.red, "; number pixels ", fast.bright, ", ", slow.bright);
    CHECK(fast.red > slow.red + 20.0);
    CHECK(before.red > after.red + 20.0);  // (the ends go on as their neighbours)
    CHECK(fast.bright >= 8);
    CHECK(slow.bright >= 8);
  }
}

TEST_CASE("sample window (ZW.4, real dispatch): clips on two tracks with a MIDI clip among them: one window, the audio ones edited "
          "together") {
  Fixture f;
  const doc::ClipRef a = f.clip("Drums", 0), v = f.clip("Vox", 0), keys = f.clip("Keys", 0);
  ViewPrefs p = f.ctx.viewPrefs();
  p.floatingClipEditor = true;
  f.ctx.setViewPrefs(p);
  f.d.click({f.arr->xOfTick(static_cast<double>(kBar / 2)), static_cast<float>(f.arr->clipRect(keys).y + 7)});
  f.d.click(f.title(a, kBar / 2), mod::kCtrl);
  f.d.click(f.title(v, kBar / 2), mod::kCtrl);
  f.settle();
  REQUIRE(f.arr->selection().clips.size() == 3);
  SampleWindow& w = f.window();
  CHECK(clipWindows(*f.shell)->windows().empty());
  CHECK(w.view().several());
  CHECK_FALSE(w.view().grouped());
  CHECK(w.title() == "2 audio clips");
  const size_t h = f.history();
  f.press("beats");
  CHECK(f.get(a).warp == doc::AudioWarp::Beats);
  CHECK(f.get(v).warp == doc::AudioWarp::Beats);
  CHECK(f.history() == h + 1);
}

TEST_CASE("sample window (ZW.4, real dispatch): a click in the sample puts the marker there, Ctrl+E cuts there and both pieces stay in "
          "the window; a middle drag scrolls; the BPM is typed after a double-click") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);
  f.click(beat);
  const Ticks end = f.get(beat).start + f.get(beat).length;
  const IRect s = f.window().view().sampleRect();
  f.d.click({static_cast<float>(s.x + s.w / 2), static_cast<float>(s.y + s.h / 2)});
  f.settle();
  const Ticks at = f.ctx.startMarker();
  CHECK(at > f.get(beat).start);
  CHECK(at < end);
  (void)f.d.press("Ctrl+E");
  f.settle();
  CHECK(f.get(beat).start + f.get(beat).length == at);
  REQUIRE(f.window().view().grouped());
  CHECK(f.panel->groupClips().size() == 2);
  REQUIRE(f.ctx.store().undo());
  f.settle();
  f.click(beat);
  // Zoomed in with the wheel, then a middle drag: the sample follows the pointer.
  const Vec2 m{static_cast<float>(s.x + s.w / 2), static_cast<float>(s.y + s.h / 2)};
  (void)f.d.wheel(m, 5.0f);
  f.d.step();
  const float x0 = f.panel->xOfFrame(1000.0);
  f.d.drag(m, {m.x + 40.0f, m.y}, 4, mod::kNone, PointerButton::Middle);
  f.d.step();
  CHECK(f.panel->xOfFrame(1000.0) - x0 == doctest::Approx(40.0f).epsilon(0.05));
  // The BPM.
  f.press("warp");
  f.settle();
  f.d.doubleClick(f.centre(f.control<audio_clip::FillBox>("bpm")));
  CHECK(f.control<audio_clip::FillBox>("bpm").editing());
  (void)f.d.type("97");
  (void)f.d.press("Return");
  f.d.step();
  CHECK(f.get(beat).sourceBpm == doctest::Approx(97.0));
}

// BR25.D (ticket 2026-12-23_23-33-20: the user tried it here too, and it highlighted a part): Ctrl + Shift-drag on the waveform.
namespace {
constexpr Mods kSlideMods = mod::kCtrl | mod::kShift;
void slideBy(Fixture& f, Vec2 p, float dx, Mods m, bool letGo = true, uint8_t clicks = 1) {
  f.d.move(p, m);
  f.d.down(p, PointerButton::Left, m, clicks);
  f.d.move({p.x + 0.5f * dx, p.y}, m);
  f.d.move({p.x + dx, p.y}, m);
  if (letGo) f.d.up({p.x + dx, p.y}, PointerButton::Left, m, clicks);
}
}  // namespace

TEST_CASE("sample window (BR25.D, real dispatch): Ctrl + Shift-drag slides the audio under the clip with the hand, live, one undo step; "
          "Esc puts it back; a click is the click it was") {
  Fixture f;
  f.park();
  const doc::ClipRef rev = f.clip("Drums", 2);  // Off, backwards, 1 s of 2 s: the room is after what it plays
  f.click(rev, kBar / 4);
  const doc::AudioClip c0 = f.get(rev);
  REQUIRE(c0.contentStartFrame == 0.0);
  const AudioClipView& v = f.window().view();
  const IRect w = v.sampleRect();
  const Vec2 p{std::round(static_cast<float>(w.x) + 0.5f * static_cast<float>(w.w)) + 0.5f, static_cast<float>(w.y) + 0.6f * static_cast<float>(w.h)};
  const double perPx = 40000.0 / static_cast<double>(v.xOfFrame(40000.0) - v.xOfFrame(0.0));
  const float edge = v.xOfFrame(c0.contentStartFrame);
  const size_t h = f.history();
  slideBy(f, p, -40.0f, kSlideMods | mod::kAlt, false);
  CHECK(f.get(rev).contentStartFrame == doctest::Approx(40.0 * perPx).epsilon(2e-3));  // live
  CHECK(std::abs(v.xOfFrame(f.get(rev).contentStartFrame) - edge) < 1.5f);  // what it plays stays in place, the waveform went
  f.d.up({p.x - 40.0f, p.y}, PointerButton::Left, kSlideMods | mod::kAlt);
  CHECK(f.history() == h + 1);
  CHECK(f.get(rev).start == c0.start);
  CHECK(f.get(rev).length == c0.length);
  CHECK(f.get(rev).seconds == c0.seconds);
  REQUIRE(f.ctx.undo());
  CHECK(f.get(rev) == c0);
  // On the grid: whole cells of the song.
  slideBy(f, p, -100.0f, kSlideMods);
  const double sec = f.get(rev).contentStartFrame / (44100.0 * std::exp2(700.0 / 1200.0));
  const double cells = f.ctx.doc()->timeline->tempoMap.secondsToTicks(sec) / (static_cast<double>(kPpq) / 32.0);
  CHECK(cells > 0.5);
  CHECK(std::abs(cells - std::round(cells)) < 1e-3);
  REQUIRE(f.ctx.undo());
  // Esc; and the other way, where the file ends: nothing, and no step.
  slideBy(f, p, -60.0f, kSlideMods, false);
  CHECK_FALSE(f.get(rev) == c0);
  (void)f.d.press("Escape");
  f.d.up({p.x - 60.0f, p.y}, PointerButton::Left, kSlideMods);
  CHECK(f.get(rev) == c0);
  CHECK(f.history() == h);
  slideBy(f, p, 60.0f, kSlideMods);
  CHECK(f.get(rev) == c0);
  CHECK(f.history() == h);
  slideBy(f, p, -60.0f, kSlideMods, false);  // there and back
  f.d.move(p, kSlideMods);
  f.d.up(p, PointerButton::Left, kSlideMods);
  CHECK(f.get(rev) == c0);
  CHECK(f.history() == h);
  // No drag: the marker, exactly there; nothing slides.
  f.ctx.setStartMarker(0);
  slideBy(f, p, 1.0f, kSlideMods);
  CHECK(f.ctx.startMarker() > c0.start);
  CHECK(f.ctx.startMarker() < c0.start + c0.length);
  CHECK(f.get(rev) == c0);
  // All of its file in the clip: it says why nothing moves.
  f.click(f.clip("Drums", 0));
  slideBy(f, p, 80.0f, kSlideMods);
  CHECK(f.history() == h);
  CHECK(f.ctx.status().find("nothing to slide") != std::string::npos);
}

TEST_CASE("sample window (BR25.D, real dispatch): a loop slides round, also on the second of two quick drags; on a warp marker Ctrl still "
          "slides the audio under the marker alone") {
  Fixture f;
  f.park();
  const doc::ClipRef vox = f.clip("Vox", 0);
  f.click(vox, kBar);
  const doc::AudioClip c0 = f.get(vox);
  REQUIRE(c0.loop.enabled);
  const Ticks len = c0.loop.end - c0.loop.start;
  REQUIRE(c0.contentStart == c0.loop.start);
  const AudioClipView& v = f.window().view();
  const IRect w = v.sampleRect();
  const Vec2 p{std::round(static_cast<float>(w.x) + 0.4f * static_cast<float>(w.w)) + 0.5f, static_cast<float>(w.y) + 0.6f * static_cast<float>(w.h)};
  const double perPx = static_cast<double>(len) / static_cast<double>(v.xOfContent(static_cast<double>(len)) - v.xOfContent(0.0));
  slideBy(f, p, 30.0f, kSlideMods | mod::kAlt);
  CHECK(static_cast<double>(c0.loop.end - f.get(vox).contentStart) == doctest::Approx(30.0 * perPx).epsilon(2e-3));
  CHECK(f.get(vox).loop == c0.loop);
  slideBy(f, p, 30.0f, kSlideMods | mod::kAlt, true, 2);
  CHECK(static_cast<double>(c0.loop.end - f.get(vox).contentStart) == doctest::Approx(60.0 * perPx).epsilon(2e-3));
  CHECK(f.get(vox).markers == c0.markers);  // (no double click, which would set one)
  // A marker under the pointer.
  REQUIRE(f.ctx.store().dispatch(doc::ops::addWarpMarker(*f.ctx.doc(), vox, len / 2)->command).ok());
  f.settle();
  const doc::AudioClip c1 = f.get(vox);
  REQUIRE(c1.markers.size() == 1);
  slideBy(f, {v.xOfContent(static_cast<double>(len / 2)), p.y}, 30.0f, kSlideMods);
  CHECK(f.get(vox).contentStart == c1.contentStart);
  REQUIRE(f.get(vox).markers.size() == 1);
  CHECK(f.get(vox).markers[0].content == c1.markers[0].content);
  CHECK(f.get(vox).markers[0].sourceFrame < c1.markers[0].sourceFrame);
  // A click beside the selected marker lets go of it, as any click there does (Delete is the clip's again).
  REQUIRE(v.selectedWarpMarker() == 0);
  slideBy(f, {v.xOfContent(static_cast<double>(len / 2)) + 60.0f, p.y}, 0.0f, kSlideMods);
  CHECK(v.selectedWarpMarker() == -1);
}

TEST_CASE("sample window (BR25.D, real dispatch): a warped clip that reaches past its file slides at the same zoom, what it plays in place") {
  Fixture f;
  f.park();
  const doc::ClipRef vox = f.clip("Vox", 0);
  doc::AudioClip c = f.get(vox);
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), c.sample);
  REQUIRE(s != nullptr);
  const double file = doc::warpContentAt(c, s->rate, static_cast<double>(s->frames));
  c.loop.enabled = false;
  c.contentStart = static_cast<Ticks>(0.75 * file);
  REQUIRE(static_cast<double>(c.contentStart + c.length) > 1.2 * file);
  REQUIRE(f.ctx.store().dispatch(doc::SetAudioClip{vox, std::make_shared<const doc::AudioClip>(c)}).ok());
  f.click(vox, kBar);
  const AudioClipView& v = f.window().view();
  const IRect w = v.sampleRect();
  const auto start = [&] { return v.xOfContent(static_cast<double>(f.get(vox).contentStart)); };
  const auto pxPerTick = [&] { return static_cast<double>(v.xOfContent(file) - v.xOfContent(0.0)) / file; };
  // Zoomed in about the start marker, so neither end of the view stops it.
  const float y = static_cast<float>(w.y) + 0.6f * static_cast<float>(w.h);
  const double wide = pxPerTick();
  for (int i = 0; i < 40 && pxPerTick() < 3.0 * wide; ++i) f.d.wheel({start(), y}, 1.0f);
  f.settle();
  const double scale = pxPerTick();
  REQUIRE(scale >= 3.0 * wide);
  const float at = start();
  const Vec2 p{std::round(static_cast<float>(w.x) + 0.5f * static_cast<float>(w.w)) + 0.5f, y};
  for (const float dx : {40.0f, 90.0f}) {
    CAPTURE(dx);
    slideBy(f, p, dx, kSlideMods | mod::kAlt, false);
    CHECK(static_cast<double>(c.contentStart - f.get(vox).contentStart) == doctest::Approx(static_cast<double>(dx) / scale).epsilon(2e-3));
    CHECK(std::abs(start() - at) < 1.5f);
    CHECK(pxPerTick() == doctest::Approx(scale).epsilon(1e-3));
    (void)f.d.press("Escape");
    f.d.up({p.x + dx, p.y}, PointerButton::Left, kSlideMods | mod::kAlt);
    CHECK(f.get(vox) == c);
    CHECK(pxPerTick() == doctest::Approx(scale).epsilon(1e-6));
  }
}

TEST_CASE("sample window (BR25.D, real dispatch): in the group the clip pressed slides, and goes on when its loop is cut into fewer tiles under "
          "the hand") {
  Fixture f;
  f.park();
  const doc::ClipRef vox = f.clip("Vox", 0);
  const Ticks half = f.get(vox).start + kBar;
  REQUIRE(f.ctx.store().dispatch(doc::ops::splitClips(*f.ctx.doc(), f.ctx.store().ids(), std::span<const doc::ClipRef>(&vox, 1),
                                                      std::span<const Ticks>(&half, 1))->command).ok());
  const doc::ClipRef a = f.clip("Vox", 0), b = f.clip("Vox", 1);
  f.select({a, b});
  AudioClipView& v = f.window().view();
  REQUIRE(v.grouped());
  const auto tile = [&](const char* name) {
    Widget* t = v.find(std::string("group/") + name);
    REQUIRE(t != nullptr);
    REQUIRE(t->visible());
    return f.centre(*t);
  };
  // Two rounds of the loop each. One grid step later: the first clip begins in the loop's last cell, in three pieces.
  const doc::AudioClip b0 = f.get(b);
  const Ticks end = f.get(a).loop.end;
  REQUIRE(f.get(a).contentStart == 0);
  float dx = 0.0f;
  for (float d = 12.0f; d < 120.0f && f.get(a).contentStart == 0; d += 4.0f) slideBy(f, tile("tile-1"), dx = d, kSlideMods);
  const Ticks cell = end - f.get(a).contentStart;
  REQUIRE(cell > 0);
  REQUIRE(cell < end / 2);
  REQUIRE(f.panel->active().has_value());
  CHECK(f.panel->active()->clip == a.clip);
  CHECK(f.get(b) == b0);
  // Back by that step on its third tile: two pieces again, and the third place is the other clip's. The drag goes on.
  f.settle();
  const Vec2 p = tile("tile-3");
  slideBy(f, p, -dx, kSlideMods, false);
  CHECK(f.get(a).contentStart == 0);
  f.d.step();
  const auto px = static_cast<float>(static_cast<double>(cell) * static_cast<double>(v.find("group")->rect().w) / static_cast<double>(2 * kBar));
  f.d.move({p.x - 2.0f * px, p.y}, kSlideMods);
  CHECK(f.get(a).contentStart == cell);  // (two cells from the press, which was one short of the loop's end)
  f.d.up({p.x - 2.0f * px, p.y}, PointerButton::Left, kSlideMods);
  CHECK(f.get(b) == b0);
}

// ZW.7 (report 2026-12-24_09-44-15): the clips side by side are a piece of their track, larger: its grid, the playhead and the
// start marker over the gaps too, and the clips moved, trimmed and copied there as in the lanes.
namespace {
constexpr Ticks kBeat = kPpq;

// Two clips of Drums a bar apart, side by side in the window, the grid at a beat.
struct Timeline : Fixture {
  doc::ClipRef a, b;
  Ticks t0 = 0, t1 = 0;  // the stretch shown
  Timeline() : a(clip("Drums", 0)), b(clip("Drums", 1)) {
    const doc::ClipRef rest = clip("Drums", 2);
    run(doc::ops::deleteClips(*ctx.doc(), std::vector<doc::ClipRef>{rest}));
    run(doc::ops::moveClipsBy(*ctx.doc(), ctx.store().ids(), std::vector<doc::ClipRef>{b}, end(a) + kBar - get(b).start));
    GridSpec g;
    g.mode = GridMode::Fixed;
    g.fixedExp = 2;
    ctx.setGrid(g);
    park();  // (the lanes stay in reach)
    select({a, b});
    REQUIRE(window().view().grouped());
    all();
  }
  void run(const doc::ops::EditResult& e) {
    REQUIRE(e.ok());
    REQUIRE(ctx.store().dispatch(e->command).ok());
  }
  Ticks end(const doc::ClipRef& r) const { return get(r).start + get(r).length; }
  void all() { t0 = get(a).start, t1 = end(b); }
  IRect group() {
    const Widget* g = window().view().find("group");
    REQUIRE(g != nullptr);
    return g->rect();
  }
  int32_t top() { return group().y + 16; }        // under the ruler: the names
  float nameY() { return static_cast<float>(top() + 9); }
  float bodyY() { return static_cast<float>(group().bottom() - 20); }
  double k() { return static_cast<double>(group().w) / static_cast<double>(t1 - t0); }
  float x(Ticks t) { return static_cast<float>(static_cast<double>(group().x) + static_cast<double>(t - t0) * k()); }
  Vec2 name(const doc::ClipRef& r, Ticks dt = kBeat) { return {x(get(r).start + dt) + 0.5f, nameY()}; }
  // A drag of `dx` px, held.
  void hold(Vec2 p, float dx, Mods m = mod::kNone) {
    d.move(p, m);
    REQUIRE(d.down(p, PointerButton::Left, m));
    for (const float u : {0.4f, 0.8f, 1.0f}) d.move({p.x + u * dx, p.y}, m);
  }
  void drag(Vec2 p, float dx, Mods m = mod::kNone) {
    hold(p, dx, m);
    d.up({p.x + dx, p.y}, PointerButton::Left, m);
    settle();
  }
  float px(Ticks dt) { return static_cast<float>(static_cast<double>(dt) * k()); }
  size_t clips() const { return doc::findTrackPtr(*ctx.doc(), a.track)->clips.size(); }
};

int far(const uint8_t* px, Rgba c) {
  return std::abs(int(px[0]) - int(redOf(c))) + std::abs(int(px[1]) - int(greenOf(c))) + std::abs(int(px[2]) - int(blueOf(c)));
}
}  // namespace

TEST_CASE("sample window (ZW.7): the playhead and the start marker are drawn over the gap between two clips too, also when a loop jumps "
          "back in it; only their columns are painted again") {
  Timeline f;
  REQUIRE(f.d.enableGpu().ok());
  const Ticks gap = f.end(f.a);
  f.ctx.setStartMarker(gap + kBeat);
  CHECK(f.d.press("Space") == KeyResult::Action);
  const Rgba line = f.d.resources().theme->arrangement.playhead;
  const IRect g = f.group();
  // The line's columns at a tick: how many of the lane's pixels there are the playhead's.
  const auto drawn = [&](const Image& img, Ticks t) {
    int n = 0;
    const auto x = static_cast<uint32_t>(std::lround(f.x(t)));
    for (int32_t y = f.top(); y < g.bottom(); ++y) n += far(img.pixel(x, static_cast<uint32_t>(y)), line) < 12 ? 1 : 0;
    return n;
  };
  for (const Ticks t : {gap + 2 * kBeat, gap + 3 * kBeat, gap + kBeat + 60, f.get(f.b).start + kBeat, gap + kBeat / 2}) {  // (the last ones: back, as a loop's end takes it)
    CAPTURE(t);
    f.port.setPlayheadTick(t);
    f.d.advance(0.2);
    f.d.tree().damage().clear();
    auto img = f.d.render();
    REQUIRE(img.ok());
    CHECK(drawn(*img, t) == g.bottom() - f.top());
    const auto mx = static_cast<uint32_t>(std::lround(f.x(gap + kBeat)));  // the marker, paler, stays
    CHECK(far(img->pixel(mx, static_cast<uint32_t>(f.bodyY())), f.d.resources().theme->arrangement.lane) > 40);
  }
  // A line moved: its two columns, no more.
  f.d.advance(0.2);
  f.d.tree().damage().clear();
  f.ctx.setStartMarker(gap + 2 * kBeat);
  REQUIRE_FALSE(f.d.tree().damage().full());
  int some = 0;
  for (const ClipRect& r : f.d.tree().damage().rects())
    if (r.y1 > f.top() && r.y0 >= g.y && r.x1 > g.x && r.x0 < g.right()) {
      ++some;
      CHECK(r.x1 - r.x0 <= 12);
    }
  CHECK(some == 2);
}

TEST_CASE("sample window (ZW.7): the arrangement's grid lies behind the gaps and through the clips: a line at every beat, thinned out as there") {
  Timeline f;
  REQUIRE(f.d.enableGpu().ok());
  const Ticks gap = f.end(f.a);
  f.ctx.setStartMarker(f.t1 + 8 * kBar);  // (out of the picture)
  f.settle();
  // The columns of the gap that carry a dashed line (a pixel wide), as ticks.
  const auto lines = [&] {
    auto img = f.d.render();
    REQUIRE(img.ok());
    std::vector<double> at;
    const auto x0 = static_cast<int32_t>(f.x(gap)) + 3, x1 = static_cast<int32_t>(f.x(f.get(f.b).start)) - 3;
    const auto y0 = static_cast<uint32_t>(f.bodyY()) - 60;
    for (int32_t x = x0; x < x1; ++x) {
      int n = 0;
      const auto lum = [&](int32_t col, uint32_t y) { return far(img->pixel(static_cast<uint32_t>(col), y), rgba(0, 0, 0)); };
      for (uint32_t y = y0; y < y0 + 60; ++y) n += lum(x, y) != lum(x - 1, y) && lum(x, y) != lum(x + 1, y) ? 1 : 0;
      if (n >= 20) at.push_back(static_cast<double>(f.t0) + (x - f.group().x) / f.k());
    }
    return at;
  };
  const std::vector<double> beats = lines();
  for (Ticks t = gap + kBeat; t < gap + kBar; t += kBeat) {
    CAPTURE(t);
    CHECK(std::any_of(beats.begin(), beats.end(), [&](double x) { return std::abs(x - static_cast<double>(t)) * f.k() < 1.5; }));
  }
  CHECK(beats.size() == 3);
  GridSpec g = f.ctx.grid();
  g.fixedExp = 3;  // eighths
  f.ctx.setGrid(g);
  f.settle();
  CHECK(lines().size() == 7);
  g.fixedExp = 6;  // sixty-fourth triplets: closer than the arrangement draws them, so what its rule makes of it
  g.tuplet = 3;
  f.ctx.setGrid(g);
  f.settle();
  const double scale = static_cast<double>(f.d.tree().scale());
  REQUIRE(f.k() / scale * static_cast<double>(kTicksPerWhole / 96) < 4.0);
  size_t want = 0;
  for (const GridLine& l : Grid::adaptive(6.0, f.ctx.doc()->timeline->sigMap, f.k() / scale).lines(gap + 1, f.get(f.b).start)) want += l.tick > gap ? 1 : 0;
  CHECK(want > 7);
  CHECK(lines().size() == want);
}

TEST_CASE("sample window (ZW.7, real dispatch): a name dragged by a beat moves the clip by one, one undo step takes it back; meanwhile the "
          "stretch shown, the window and the lens stay, after it the stretch is what the clips span") {
  Timeline f;
  const Ticks a0 = f.get(f.a).start, b0 = f.get(f.b).start;
  f.d.click(f.name(f.b));  // the second alone
  f.settle();
  REQUIRE(f.panel->active().has_value());
  CHECK(f.panel->active()->clip == f.b.clip);
  CHECK(f.ctx.startMarker() == b0);  // (as on its title in the lanes)
  const size_t h = f.history();
  const IRect win = f.window().rect(), g = f.group();
  auto* lens = dynamic_cast<SampleLens*>(f.shell->slot(ShellSlot::Cables).find("sample-lens"));
  REQUIRE(lens != nullptr);
  const IRect from = lens->from();
  const Widget* t2 = f.window().view().find("group/tile-2");
  REQUIRE(t2 != nullptr);
  const int32_t left = t2->rect().x;
  const Vec2 p = f.name(f.b);
  f.hold(p, f.px(kBeat) + 4.0f);  // to the right: past the end of the stretch
  f.d.step();
  CHECK(f.history() == h);
  CHECK(f.get(f.b).start == b0);
  CHECK(static_cast<double>(t2->rect().x - left) == doctest::Approx(f.px(kBeat)).epsilon(0.02));
  CHECK(t2->rect().right() == g.right());  // (the rest is out of the stretch)
  CHECK(lens->from() == from);
  CHECK(f.window().rect() == win);
  f.d.up({p.x + f.px(kBeat) + 4.0f, p.y});
  f.settle();
  CHECK(f.history() == h + 1);
  CHECK(f.get(f.b).start == b0 + kBeat);
  CHECK(f.get(f.a).start == a0);
  CHECK(f.ctx.startMarker() == b0 + kBeat);  // (SEL.1: with what was moved, as in the lanes)
  REQUIRE(f.window().view().grouped());
  CHECK(f.window().rect() == win);
  CHECK(f.panel->groupClips().size() == 2);
  CHECK(f.panel->active()->clip == f.b.clip);
  CHECK(t2->rect().right() == g.right());
  f.all();
  CHECK(static_cast<double>(t2->rect().x) == doctest::Approx(f.x(f.get(f.b).start)).epsilon(0.01));
  CHECK(lens->from().w > from.w);
  REQUIRE(f.ctx.store().undo());
  f.settle();
  CHECK(f.get(f.b).start == b0);
  CHECK(f.ctx.startMarker() == b0);
  CHECK(f.window().view().grouped());
  CHECK(t2->rect().x == left);
  CHECK(lens->from() == from);
  // Shift: off the grid. Esc: nothing.
  f.all();
  f.drag(f.name(f.b), f.px(kBeat / 3), mod::kNone);
  CHECK(f.get(f.b).start == b0);
  f.d.move(f.name(f.b));
  f.d.down(f.name(f.b));
  const Vec2 q = f.name(f.b);
  f.d.move({q.x + 20.0f, q.y}, mod::kShift);
  f.d.move({q.x + 40.0f, q.y}, mod::kShift);
  f.d.up({q.x + 40.0f, q.y}, PointerButton::Left, mod::kShift);
  f.settle();
  const Ticks free = f.get(f.b).start - b0;
  CHECK(static_cast<double>(free) == doctest::Approx(40.0 / f.k()).epsilon(0.05));
  CHECK(free % kBeat != 0);
  REQUIRE(f.ctx.store().undo());
  f.settle();
  f.all();
  const size_t h1 = f.history();
  f.hold(f.name(f.b), f.px(-kBeat));
  CHECK(t2->rect().x < left);
  (void)f.d.press("Escape");
  f.d.up({10.0f, 10.0f});
  f.settle();
  CHECK(f.history() == h1);
  CHECK(f.get(f.b).start == b0);
  CHECK(t2->rect().x == left);
}

TEST_CASE("sample window (ZW.7, real dispatch): several names chosen are edited and dragged together; a click on a body, its name again "
          "and All do what they did") {
  Timeline f;
  // A third one after the second, so that two are some and not all.
  f.run(doc::ops::duplicateClips(*f.ctx.doc(), f.ctx.store().ids(), std::vector<doc::ClipRef>{f.b}, true));
  const doc::ClipRef c = f.clip("Drums", 2);
  f.select({f.a, f.b, c});
  f.t1 = f.end(c);
  REQUIRE(f.panel->groupClips().size() == 3);
  CHECK_FALSE(f.panel->active().has_value());
  f.d.click(f.name(f.a));
  f.settle();
  CHECK(f.panel->active()->clip == f.a.clip);
  f.d.click(f.name(f.b), mod::kCtrl);
  f.settle();
  CHECK_FALSE(f.panel->active().has_value());
  REQUIRE(f.panel->chosen().size() == 2);
  CHECK(f.panel->clips().size() == 2);
  CHECK(f.window().title() == "Drums \xC2\xB7 2 of 3 clips");
  const float gc = f.get(c).gainDb, ga = f.get(f.a).gainDb;
  f.turn("gain", 20.0f);
  CHECK(f.get(f.a).gainDb > ga);
  CHECK(f.get(c).gainDb == gc);
  const Ticks a0 = f.get(f.a).start, b0 = f.get(f.b).start, c0 = f.get(c).start, len = f.get(c).length;
  const size_t h = f.history();
  f.drag(f.name(f.a), f.px(kBeat));
  CHECK(f.history() == h + 1);
  CHECK(f.get(f.a).start == a0 + kBeat);
  CHECK(f.get(f.b).start == b0 + kBeat);
  // The third one is covered by a beat: cut, as in the arrangement.
  CHECK(f.get(c).start == c0 + kBeat);
  CHECK(f.get(c).length == len - kBeat);
  REQUIRE(f.ctx.store().undo());
  f.settle();
  CHECK(f.get(f.a).start == a0);
  CHECK(f.get(f.b).start == b0);
  CHECK(f.get(c).length == len);
  CHECK(f.panel->chosen().size() == 2);
  // A body: that one alone, the marker there.
  f.d.click({f.x(b0 + kBar / 2), f.bodyY()});
  f.settle();
  REQUIRE(f.panel->active().has_value());
  CHECK(f.panel->active()->clip == f.b.clip);
  CHECK(f.ctx.startMarker() > b0);
  f.d.click(f.name(f.b));  // its name again: all
  f.settle();
  CHECK_FALSE(f.panel->active().has_value());
  CHECK(f.panel->chosen().empty());
  CHECK(f.arr->selection().clips.size() == 3);
  // Clips taken out of the choice by hand in the lanes: the window shows what is highlighted there, as for any selection made there.
  f.d.click(f.name(f.a));
  f.d.click(f.name(f.b), mod::kCtrl);
  f.settle();
  REQUIRE(f.panel->groupClips().size() == 3);
  f.d.click(f.title(f.a, kBar / 4), mod::kCtrl);
  f.settle();
  CHECK_FALSE(f.window().view().grouped());
  CHECK(f.panel->clipRef().clip == f.b.clip);
  f.select({f.a, f.b, c});
  REQUIRE(f.panel->groupClips().size() == 3);
  f.d.click(f.name(f.a));
  f.press("all");
  f.settle();
  CHECK_FALSE(f.panel->active().has_value());
  CHECK(f.arr->selection().clips.size() == 3);
  f.drag(f.name(f.a), f.px(kBeat));  // while it is All: every one of them, as every one is selected in the lanes
  CHECK(f.get(f.a).start == a0 + kBeat);
  CHECK(f.get(f.b).start == b0 + kBeat);
  CHECK(f.get(c).start == c0 + kBeat);
  CHECK(f.get(c).length == len);
  CHECK(f.panel->groupClips().size() == 3);
  CHECK_FALSE(f.panel->active().has_value());
  REQUIRE(f.ctx.store().undo());
  f.settle();
  f.d.doubleClick(f.name(f.a));  // that one by itself
  f.settle();
  CHECK_FALSE(f.window().view().grouped());
  CHECK(f.panel->clipRef().clip == f.a.clip);
}

TEST_CASE("sample window (ZW.7, real dispatch): an end trims its clip; Alt copies; Ctrl+D and Delete; one step each, and the window stays") {
  Timeline f;
  f.d.click(f.name(f.b));
  f.settle();
  const Ticks a0 = f.get(f.a).start, len = f.get(f.a).length, b0 = f.get(f.b).start;
  // The end of the first one, on its body: under the tile's pointer it is the lane's.
  const Vec2 end{f.x(a0 + len) - 3.0f, f.bodyY()};
  f.d.move(end);
  CHECK(f.d.tree().cursor() == Cursor::ResizeEW);
  // The same end under the pointer in the lanes: lit there, not in the window (which would not be told when it goes).
  REQUIRE(f.d.enableGpu().ok());
  const auto lit = [&] {
    f.d.step();
    auto img = f.d.render();
    REQUIRE(img.ok());
    return far(img->pixel(static_cast<uint32_t>(std::lround(f.x(a0 + len))) - 2, static_cast<uint32_t>(f.nameY())), f.d.resources().theme->text.primary) < 12;
  };
  CHECK(lit());
  f.d.move(f.title(f.a, len - 1));
  CHECK(f.arr->clipHover().zone == 1);
  CHECK_FALSE(lit());
  size_t h = f.history();
  f.drag(end, f.px(-kBeat));
  CHECK(f.history() == ++h);
  CHECK(f.get(f.a).start == a0);
  CHECK(f.get(f.a).length == len - kBeat);
  CHECK(f.panel->active()->clip == f.a.clip);  // (the one trimmed is the one selected)
  REQUIRE(f.ctx.store().undo());
  f.settle();
  --h;
  // Alt + a drag into the gap: a copy, on show and the one edited.
  const Ticks gap = b0 - (a0 + len);
  REQUIRE(gap >= kBar);
  const size_t n = f.clips();
  f.hold(f.name(f.b), f.px(-kBeat), mod::kAlt);
  f.d.step();
  CHECK(f.clips() == n);
  CHECK(f.window().view().find("group/tile-3") != nullptr);  // (what the copy leaves of the second one)
  f.d.up({f.name(f.b).x + f.px(-kBeat), f.nameY()}, PointerButton::Left, mod::kAlt);
  f.settle();
  CHECK(f.history() == ++h);
  CHECK(f.clips() == n + 1);
  REQUIRE(f.panel->groupClips().size() == 3);
  REQUIRE(f.panel->active().has_value());
  CHECK(f.panel->active()->clip != f.a.clip);
  CHECK(f.panel->active()->clip != f.b.clip);
  CHECK(f.get(*f.panel->active()).start == b0 - kBeat);
  REQUIRE(f.ctx.store().undo());
  f.settle();
  --h;
  REQUIRE(f.panel->groupClips().size() == 2);
  f.all();
  // Ctrl+D: after the last one: the stretch grows to it.
  f.d.click(f.name(f.b));
  f.settle();
  if (!f.panel->active()) f.d.click(f.name(f.b));
  (void)f.d.press("Ctrl+D");
  f.settle();
  CHECK(f.history() == ++h);
  REQUIRE(f.panel->groupClips().size() == 3);
  REQUIRE(f.window().view().grouped());
  const doc::ClipRef copy = f.panel->groupClips()[2];
  CHECK(f.get(copy).start == f.end(f.b));
  CHECK(f.panel->active()->clip == copy.clip);
  f.t1 = f.end(copy);
  // Delete, after a click in its body: that one goes, the stretch is the other two's again.
  f.d.click({f.x(f.get(copy).start + f.get(copy).length / 2), f.bodyY()});
  f.settle();
  (void)f.d.press("Delete");
  f.settle();
  CHECK(f.history() == ++h);
  CHECK(f.clips() == n);
  REQUIRE(f.window().view().grouped());
  CHECK(f.panel->groupClips().size() == 2);
  f.all();
  CHECK(static_cast<double>(f.window().view().find("group/tile-2")->rect().x) == doctest::Approx(f.x(b0)).epsilon(0.01));
}

TEST_CASE("sample window (ZW.7 + QZ.1, real dispatch): the name of one clip clicked, Ctrl+U quantizes that clip alone, one undo step; with All "
          "it is both") {
  Timeline f;
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 3;
  f.ctx.setGrid(g);
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), f.get(f.b).sample);
  REQUIRE(s != nullptr);
  for (const doc::ClipRef& r : {f.a, f.b}) {  // a hit every 1/8, each 60 ms early
    REQUIRE(f.get(r).sample == s->id);
    doc::AudioClip c = f.get(r);
    c.contentStartFrame = 0.06 * s->rate;
    c.seconds -= 0.06;
    REQUIRE(f.ctx.store().dispatch(doc::SetAudioClip{r, std::make_shared<const doc::AudioClip>(doc::syncedClip(*f.ctx.doc()->timeline, c))}).ok());
  }
  f.settle();
  f.all();
  REQUIRE(f.window().view().grouped());
  f.d.click(f.name(f.b));
  f.settle();
  REQUIRE(f.panel->active().has_value());
  CHECK(f.panel->active()->clip == f.b.clip);
  const doc::AudioClip a0 = f.get(f.a), b0 = f.get(f.b);
  const size_t h = f.history();
  CHECK(f.d.press("Ctrl+U") != KeyResult::Unhandled);
  f.settle();
  CHECK(f.history() == h + 1);
  CHECK(f.get(f.a) == a0);
  const doc::AudioClip& q = f.get(f.b);
  CHECK(q.start == b0.start);
  REQUIRE_FALSE(q.markers.empty());
  const double near = 0.02 * 2.0 * static_cast<double>(kPpq);  // (a transient is found within a few ms of its hit)
  for (const double t : {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75}) {
    CAPTURE(t);
    CHECK(std::abs(static_cast<double>(q.start - q.contentStart) + doc::warpContentAt(q, s->rate, t * s->rate) - static_cast<double>(q.start) -
                   t * 2.0 * static_cast<double>(kPpq)) < near);  // at 120 BPM
  }
  CHECK(f.window().view().grouped());
  CHECK(f.panel->active()->clip == f.b.clip);  // (and it is still the one that is edited)
  REQUIRE(f.ctx.store().undo());
  f.settle();
  CHECK(f.get(f.b) == b0);
  CHECK(f.get(f.a) == a0);
  // All: both, still one step.
  f.press("all");
  f.settle();
  REQUIRE_FALSE(f.panel->active().has_value());
  const size_t h1 = f.history();
  CHECK(f.d.press("Ctrl+U") != KeyResult::Unhandled);
  f.settle();
  CHECK(f.history() == h1 + 1);
  CHECK_FALSE(f.get(f.a).markers.empty());
  CHECK_FALSE(f.get(f.b).markers.empty());
}

TEST_CASE("sample window (ZW.7, real dispatch): a click between the clips places the start marker on the grid, as on the track; a drag there "
          "selects time") {
  Timeline f;
  const Ticks gap = f.end(f.a);
  const size_t h = f.history();
  f.d.click(f.name(f.b));
  f.settle();
  f.d.click({f.x(gap + kBeat) + f.px(kBeat) * 0.3f, f.bodyY()});
  f.settle();
  CHECK(f.ctx.startMarker() == gap + kBeat);
  CHECK(f.arr->selection().clips.empty());
  REQUIRE(f.arr->selection().time.has_value());
  CHECK(f.arr->selection().time->start == gap + kBeat);
  REQUIRE(f.window().view().grouped());
  CHECK(f.panel->groupClips().size() == 2);
  CHECK_FALSE(f.panel->active().has_value());  // (all of them are edited)
  f.drag({f.x(gap + kBeat), f.bodyY()}, f.px(2 * kBeat));
  REQUIRE(f.arr->selection().range);
  CHECK(f.arr->selection().time->start == gap + kBeat);
  CHECK(f.arr->selection().time->end == gap + 3 * kBeat);
  CHECK(f.ctx.startMarker() == gap + kBeat);
  f.drag({f.x(gap + 3 * kBeat), f.bodyY()}, f.px(-kBeat));  // to the left: the marker at the time's start all the same
  CHECK(f.arr->selection().time->start == gap + 2 * kBeat);
  CHECK(f.ctx.startMarker() == gap + 2 * kBeat);
  CHECK(f.window().view().grouped());
  CHECK(f.history() == h);
}

// ZW.8 (ticket 2026-12-24_10-05-51): the window shows the warped sound, as its track does, while it changes too.
namespace {
// Stands in for the app's clip render: the second beat of the clip alone sounds (the sample has a hit on every one). Held while the
// gate is shut.
struct FakeWaves {
  std::atomic<int> calls{0};
  std::atomic<bool> gate{true};
  ClipWaveFn fn() {
    return [this](const doc::Project& p, const ClipWaveRequest& q) -> Result<std::vector<std::vector<float>>> {
      ++calls;
      while (!gate.load()) {
        if (q.cancel != nullptr && q.cancel->load()) return Error{ErrorCode::Unknown, "cancelled", {}};
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      const doc::AudioClip* c = clip_edits::findAudioClip(p, q.clip);
      if (c == nullptr) return Error{ErrorCode::NotFound, "no clip", {}};
      const TempoMap& tm = p.timeline->tempoMap;
      const SampleTime s0 = tm.ticksToSamples(c->start, q.config.sampleRate);
      const auto at = [&](Ticks t) { return tm.ticksToSamples(c->start + t, q.config.sampleRate) - s0; };
      std::vector<std::vector<float>> out(2, std::vector<float>(static_cast<size_t>(at(c->length)), 0.0f));
      for (int64_t i = at(kBeat); i < at(2 * kBeat); ++i)
        out[0][static_cast<size_t>(i)] = out[1][static_cast<size_t>(i)] = (i & 16) != 0 ? 0.9f : -0.9f;
      return out;
    };
  }
};
// The app's UI poster: what other threads hand to this one waits for pump().
struct Posted {
  std::mutex m;
  std::vector<std::function<void()>> q;
  ViewContext::UiPoster poster() {
    return [this](std::function<void()> f) {
      std::lock_guard<std::mutex> l(m);
      q.push_back(std::move(f));
    };
  }
  void pump() {
    std::vector<std::function<void()>> run;
    {
      std::lock_guard<std::mutex> l(m);
      run.swap(q);
    }
    for (auto& f : run) f();
  }
};
AudioClipView::SampleView painted(Fixture& f) {
  f.d.tree().invalidateAll();
  f.d.step();
  return f.window().view().sampleView();
}
// How much of the columns between content ticks a and b has the waveform's ink a third above the middle of the upper lane.
double inked(Fixture& f, const doc::ClipRef& r, double a, double b) {
  (void)painted(f);
  auto img = f.d.render();
  REQUIRE(img.ok());
  const AudioClipView& v = f.window().view();
  const Rgba ink = lerp(hex(f.get(r).colour.rgb), rgba(255, 255, 255), 0.16f);
  const IRect s = v.sampleRect();
  const int32_t y = s.y + s.h / 6, x0 = static_cast<int32_t>(std::ceil(v.xOfContent(a))), x1 = static_cast<int32_t>(std::floor(v.xOfContent(b)));
  REQUIRE(x1 - x0 > 20);
  int n = 0;
  for (int32_t x = x0; x < x1; ++x) n += far(img->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y)), ink) < 90 ? 1 : 0;
  return static_cast<double>(n) / static_cast<double>(x1 - x0);
}
}  // namespace

TEST_CASE("sample window (ZW.8, real dispatch): a stretched clip shows what its track shows, from one render; while a warp marker is dragged the "
          "last render goes with it, until the new one is there: the sample never flashes up in between") {
  Fixture f;
  f.park();
  const doc::ClipRef beat = f.clip("Drums", 0);
  f.click(beat);
  REQUIRE(f.d.enableGpu().ok());
  FakeWaves fw;
  Waveforms& waves = f.ctx.waveforms();
  waves.setClipRenderer(fw.fn());
  AudioClipView::SampleView s = painted(f);
  CHECK(s.fromFile > 0);  // not warped: the sample, as ever
  CHECK(s.fromRender == 0);
  CHECK(fw.calls == 0);
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 2;
  f.ctx.setGrid(g);
  REQUIRE(clip_edits::setWarp(f.ctx, beat, doc::AudioWarp::Beats));
  const doc::ops::EditResult marker = doc::ops::addWarpMarker(*f.ctx.doc(), beat, 2 * kBeat);
  REQUIRE(marker.ok());
  REQUIRE(f.ctx.store().dispatch(marker->command).ok());
  f.settle();
  s = painted(f);
  CHECK(s.fromRender > 0);
  CHECK(s.fromLast == 0);
  CHECK_FALSE(s.rendering);
  const uint32_t raw = s.fromFile;  // the margins of the view
  const int before = fw.calls;
  (void)painted(f);
  CHECK(fw.calls == before);
  const auto k = static_cast<double>(kBeat);
  CHECK(inked(f, beat, 0.02 * k, 0.95 * k) < 0.02);
  CHECK(inked(f, beat, 1.05 * k, 1.95 * k) > 0.8);
  CHECK(inked(f, beat, 2.05 * k, 3.95 * k) < 0.02);
  // The marker at the third beat dragged a beat on, with the renders held: the beat that sounds is stretched with it, at every step.
  Posted ui;
  f.ctx.setUiPoster(ui.poster());
  fw.gate = false;
  const uint64_t done = waves.rendersDone();
  const AudioClipView& v = f.window().view();
  const IRect strip = v.warpStripRect();
  const Vec2 p{v.warpMarkerX(0), static_cast<float>(strip.y) + 0.5f * static_cast<float>(strip.h)};
  const float dx = v.xOfContent(3.0 * k) - v.xOfContent(2.0 * k);
  f.d.move(p);
  REQUIRE(f.d.down(p));
  for (const float u : {0.4f, 0.7f, 1.0f}) {
    CAPTURE(u);
    f.d.move({p.x + u * dx, p.y});
    s = painted(f);
    if (f.get(beat).markers.size() < 3) continue;  // (not a grid step yet)
    CHECK(s.fromLast > 0);
    CHECK(s.fromRender == 0);
    CHECK(s.fromFile <= raw + 2);
    CHECK(s.rendering);
  }
  REQUIRE(f.get(beat).markers.size() == 3);  // (its ends held: ZW.4)
  CHECK(f.get(beat).markers[1].content == 3 * kBeat);
  CHECK(inked(f, beat, 0.02 * k, 1.4 * k) < 0.02);
  CHECK(inked(f, beat, 1.6 * k, 2.9 * k) > 0.8);
  CHECK(inked(f, beat, 3.1 * k, 3.95 * k) < 0.02);
  f.d.up({p.x + dx, p.y});
  s = painted(f);
  CHECK(s.fromLast > 0);
  // It is there: the clip's second beat again, one render for the window and the track.
  fw.gate = true;
  REQUIRE(waves.waitRendersIdle());
  ui.pump();
  s = painted(f);
  CHECK(s.fromRender > 0);
  CHECK(s.fromLast == 0);
  CHECK(s.fromFile <= raw + 2);
  CHECK_FALSE(s.rendering);
  CHECK(waves.rendersDone() == done + 1);
  CHECK(inked(f, beat, 1.05 * k, 1.95 * k) > 0.8);
  CHECK(inked(f, beat, 2.1 * k, 2.9 * k) < 0.02);
  // Zoomed in to single samples: the render's own.
  const IRect w = v.sampleRect();
  for (int i = 0; i < 40; ++i) (void)f.d.wheel({v.xOfContent(1.5 * k), static_cast<float>(w.y + w.h / 2)}, 1.0f);
  s = painted(f);
  CHECK(s.fromRender > 0);
  CHECK(s.fromFile == 0);
  CHECK(s.signal.level == -1);
  CHECK(waves.rendersDone() == done + 1);
  f.ctx.setUiPoster({});
}

TEST_CASE("sample window (ZW.8, real dispatch): the wave grows and shrinks with the clip's gain while the knob is turned, as on the track, and is a "
          "flat line at -inf; nothing is rendered for it") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  FakeWaves fw;
  f.ctx.waveforms().setClipRenderer(fw.fn());
  const doc::ClipRef beat = f.clip("Drums", 0);
  f.park();
  f.click(beat);
  REQUIRE(f.get(beat).gainDb == 0.0f);
  for (const doc::AudioWarp mode : {doc::AudioWarp::Tones, doc::AudioWarp::Off}) {
    CAPTURE(static_cast<int>(mode));
    REQUIRE(clip_edits::setWarp(f.ctx, beat, mode));
    f.settle();
    const AudioClipView& v = f.window().view();
    const Rgba ink = lerp(hex(f.get(beat).colour.rgb), rgba(255, 255, 255), 0.16f);
    // The highest column of the upper lane, in rows, as the last step left the picture.
    const auto height = [&] {
      f.d.step();
      auto img = f.d.render();
      REQUIRE(img.ok());
      const IRect s = v.sampleRect();
      int most = 0;
      for (int32_t x = s.x + 4; x < s.right() - 4; ++x) {
        int n = 0;
        for (int32_t y = s.y; y < s.y + s.h / 2; ++y) n += far(img->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y)), ink) < 40 ? 1 : 0;
        most = std::max(most, n);
      }
      return most;
    };
    const int full = height();
    REQUIRE(full > 30);
    const int calls = fw.calls;
    const Vec2 c = f.centre(f.control<audio_clip::ClipKnob>("gain"));
    f.d.move(c);
    REQUIRE(f.d.down(c));
    int last = full;
    for (const float px : {10.0f, 20.0f, 30.0f}) {  // in the hand
      f.d.move({c.x, c.y + px});
      const float db = f.get(beat).gainDb;
      REQUIRE(db < -0.5f);
      REQUIRE(db > doc::kMinClipGainDb);
      const int h = height();
      CAPTURE(db);
      CHECK(h < last);
      CHECK(std::abs(static_cast<float>(h) - static_cast<float>(full) * doc::audioClipGain(db)) < 3.0f);
      last = h;
      // One number, the knob's and the one over the wave. (400 px are 94 dB: at 30 px the knob's double is -7.0499..., the clip's float -7.05.)
      const std::string said = f.control<audio_clip::ClipKnob>("gain").readout();
      CHECK(said == clip_edits::formatGain(db));
    }
    f.d.move({c.x, c.y + 2000.0f});
    CHECK(f.get(beat).gainDb == doc::kMinClipGainDb);
    CHECK(height() <= 4);
    f.d.up({c.x, c.y + 2000.0f});
    REQUIRE(f.ctx.undo());
    CHECK(height() == full);
    CHECK(fw.calls == calls);
  }
}

TEST_CASE("sample window (ZW.8, real dispatch): clips side by side are their renders too; one dragged by its name takes its picture along") {
  Timeline f;
  REQUIRE(f.d.enableGpu().ok());
  FakeWaves fw;
  f.ctx.waveforms().setClipRenderer(fw.fn());
  const std::vector<doc::ClipRef> both{f.a, f.b};
  REQUIRE(clip_edits::setWarp(f.ctx, std::span<const doc::ClipRef>(both), doc::AudioWarp::Tones));
  f.settle();
  AudioClipView::SampleView s = painted(f);
  CHECK(s.fromRender > 0);
  CHECK(s.fromFile == 0);
  CHECK(s.fromLast == 0);
  const Vec2 p = f.name(f.b);
  f.d.click(p);  // it alone (All: both would go)
  f.settle();
  Posted ui;  // from here on a render has to come first
  f.ctx.setUiPoster(ui.poster());
  fw.gate = false;
  f.hold(p, f.px(-kBeat));
  s = painted(f);
  CHECK(s.fromLast > 0);  // the one in the hand: not the document's clip, nothing is rendered for it
  CHECK(s.fromRender > 0);  // the other
  CHECK(s.fromFile == 0);
  f.d.up({p.x + f.px(-kBeat), p.y});
  s = painted(f);
  CHECK(s.fromLast > 0);
  CHECK(s.fromFile == 0);
  fw.gate = true;
  REQUIRE(f.ctx.waveforms().waitRendersIdle());
  ui.pump();
  s = painted(f);
  CHECK(s.fromLast == 0);
  CHECK(s.fromFile == 0);
  f.ctx.setUiPoster({});
}

TEST_CASE("sample window (ZW.8b, real dispatch): of one clip, a faint line wherever a dragged warp marker stops between the beats; too dense to tell "
          "apart, they are thinned out; none with the grid off") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  const doc::ClipRef beat = f.clip("Drums", 0);
  f.park();
  f.click(beat);
  REQUIRE(clip_edits::setWarp(f.ctx, beat, doc::AudioWarp::Beats));
  const doc::ops::EditResult made = doc::ops::addWarpMarker(*f.ctx.doc(), beat, 2 * kBeat);
  REQUIRE(made.ok());
  REQUIRE(f.ctx.store().dispatch(made->command).ok());
  f.settle();
  AudioClipView& v = f.window().view();
  const double x0 = v.xOfContent(0.0), px = (v.xOfContent(static_cast<double>(kBeat)) - x0) / static_cast<double>(kBeat);
  GridSpec off;
  off.off = true;
  // The content ticks of the columns that are another colour than with the grid off (the beats' lines are the same).
  const auto lines = [&](const GridSpec& g) {
    const auto shot = [&](const GridSpec& s) {
      f.ctx.setGrid(s);
      f.settle();
      auto img = f.d.render();
      REQUIRE(img.ok());
      return std::move(*img);
    };
    const Image none = shot(off), some = shot(g);
    const IRect w = v.sampleRect();
    std::vector<double> at;
    for (int32_t x = w.x; x < w.right(); ++x) {
      bool line = false;
      for (int32_t y = w.y; y < w.bottom() && !line; ++y) {
        const uint8_t* a = some.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        line = !std::equal(a, a + 3, none.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y)));
      }
      if (line) at.push_back((static_cast<double>(x) - x0) / px);
    }
    return at;
  };
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 4;  // sixteenths
  std::vector<double> at = lines(g);
  const auto shown = [&](Ticks t) { return std::any_of(at.begin(), at.end(), [&](double u) { return std::abs(u - static_cast<double>(t)) * px < 1.01; }); };
  for (Ticks t = kBeat / 4; t < 4 * kBeat; t += kBeat / 4) {
    CAPTURE(t);
    CHECK(shown(t) == (t % (kBeat / 2) != 0));  // (the beats' lines are there either way; on each off-beat a hit has its transient's)
  }
  // The marker dragged: it stops on one of them.
  const IRect strip = v.warpStripRect();
  const float y = static_cast<float>(strip.y) + 0.5f * static_cast<float>(strip.h);
  f.d.drag({v.warpMarkerX(0), y}, {v.xOfContent(2.3 * static_cast<double>(kBeat)), y}, 6);
  f.settle();
  const std::vector<doc::WarpMarker>& m = f.get(beat).markers;
  CHECK(std::any_of(m.begin(), m.end(), [](const doc::WarpMarker& w) { return w.content == 9 * kBeat / 4; }));
  CHECK(shown(9 * kBeat / 4));
  REQUIRE(f.ctx.undo());
  f.settle();
  // Sixty-fourth triplets, zoomed out until they are less than 4 px apart.
  g.fixedExp = 6;
  g.tuplet = 3;
  const double scale = static_cast<double>(f.d.tree().scale()), cell = static_cast<double>(kTicksPerWhole / 96);
  const bool dense = px / scale * cell < 4.0;
  at = lines(g);
  REQUIRE(at.size() > 4);
  for (size_t i = 1; i < at.size(); ++i) CHECK((at[i] - at[i - 1]) * px / scale > (dense ? 5.0 : 3.0));
}

namespace {
struct HitLineCase {  // ZW.8b
  // The line within 5 px of x in the rows [y0, y1): how many columns are not the colour of the one 11 px on, the first of them, its
  // colour, how far that is from the ground's, and whether it is in every row (the song's grid is dashed).
  struct Line {
    int n = 0;
    int32_t at = -1;
    int colour = -1, ink = 0;
    bool whole = true;
  };
  static Line lineAt(const Image& img, float x, int32_t y0, int32_t y1) {
    Line l;
    const auto px = [&](int32_t col, int32_t y) { return img.pixel(static_cast<uint32_t>(col), static_cast<uint32_t>(y)); };
    const auto mid = static_cast<int32_t>(std::lround(x));
    for (int32_t col = mid - 5; col <= mid + 5; ++col) {
      int rows = 0;
      for (int32_t y = y0; y < y1; ++y) {
        const uint8_t *p = px(col, y), *q = px(mid + 11, y);
        const int away = std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2]);
        if (away == 0) continue;
        ++rows;
        if (l.at < 0) l.at = col, l.ink = away, l.colour = (p[0] << 16) | (p[1] << 8) | p[2];
      }
      if (rows == 0) continue;
      ++l.n;
      if (col == l.at) l.whole = rows == y1 - y0;
    }
    return l;
  }
  static int stronger(const Line& a, const Line& b) { return a.ink > b.ink ? a.colour : b.colour; }
  static Image shot(Fixture& f) {
    f.settle();
    auto img = f.d.render();
    REQUIRE(img.ok());
    return std::move(*img);
  }
  static void set(Fixture& f, const doc::ClipRef& r, const doc::AudioClip& c) {
    REQUIRE(f.ctx.store().dispatch(doc::SetAudioClip{r, std::make_shared<const doc::AudioClip>(doc::syncedClip(*f.ctx.doc()->timeline, c))}).ok());
  }
  static constexpr double kEarly = 0.06;  // s: the hits off the grid, so that each line is there alone
};
}  // namespace

TEST_CASE_FIXTURE(HitLineCase, "sample window (ZW.8b): a hit on a grid line or beside it is one line with it, at the hit, in the stronger ink of the two") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  const doc::ClipRef beat = f.clip("Drums", 0);
  const doc::ops::EditResult del = doc::ops::deleteClips(*f.ctx.doc(), std::vector<doc::ClipRef>{f.clip("Drums", 1), f.clip("Drums", 2)});
  REQUIRE(del.ok());
  REQUIRE(f.ctx.store().dispatch(del->command).ok());
  f.park();
  f.click(beat);
  REQUIRE(clip_edits::setWarp(f.ctx, beat, doc::AudioWarp::Beats));
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 2;
  f.ctx.setGrid(g);
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), f.get(beat).sample);
  REQUIRE(s != nullptr);
  const double rate = s->rate;
  const auto put = [&](double early, double slower) {  // from beat 2 on, 0.5 s of it a beat (or two): the bar at beat 4 lies inside
    doc::AudioClip c = f.get(beat);
    c.length = kBar;
    c.contentStart = 2 * kBeat;
    c.markers = {{early * rate, 2 * kBeat}, {(early + 1.75 / slower) * rate, 11 * kBeat / 2}};  // (each has a line of its own: on no beat below)
    c.gainDb = -12.0f;  // (its wave stays clear of the highest rows)
    set(f, beat, c);
    return shot(f);
  };
  const AudioClipView& v = f.window().view();
  const auto at = [&](double beats) { return v.xOfContent(beats * static_cast<double>(kBeat)); };
  for (const double slower : {1.0, 2.0}) {
    CAPTURE(slower);
    const Image on = put(0.0, slower);
    std::vector<float> xOn;
    for (int k = 0; k < 6; ++k) xOn.push_back(at(k));
    const Image off = put(kEarly, slower);  // (the view goes with the audio's start)
    const IRect r = v.sampleRect(), foot = v.warpStripRect();
    int beatInk = 0, barInk = 0;
    for (const int k : {3, 4, 5}) {
      CAPTURE(k);
      const float x = xOn[static_cast<size_t>(k)];
      const Line one = lineAt(on, x, r.y + 2, r.y + 10), grid = lineAt(off, at(k), r.y + 2, r.y + 10), hit = lineAt(off, at(k - 2.0 * slower * kEarly), r.y + 2, r.y + 10);
      REQUIRE(grid.n == 1);
      REQUIRE(hit.n == 1);
      CHECK(one.n == 1);
      CHECK(one.colour == (k == 4 ? grid : hit).colour);  // a bar stays a bar; a beat's line is fainter than a hit's here
      CHECK(one.at == lineAt(on, x, foot.bottom() - 2, foot.bottom()).at);  // where its tick stands
      (k == 4 ? barInk : beatInk) = one.ink;
    }
    // (Half as fast, the blue of the stretch brings the ground so near to the grid's colour that a bar's own line is fainter than a hit's.)
    if (slower == 1.0) CHECK(barInk > beatInk);
  }
}

TEST_CASE_FIXTURE(HitLineCase, "sample window (ZW.8b): clips side by side: a hit and the song's line beside it are one line, at the hit; the song's own stays above the "
                                  "waveform") {
  Timeline f;
  REQUIRE(f.d.enableGpu().ok());
  f.run(doc::ops::moveClipsBy(*f.ctx.doc(), f.ctx.store().ids(), std::vector<doc::ClipRef>{f.b}, -2 * kBeat));  // a bar begins in its middle
  f.ctx.setStartMarker(f.t1 + 8 * kBar);  // (out of the picture)
  GridSpec g = f.ctx.grid();
  g.fixedExp = 4;
  f.ctx.setGrid(g);
  f.all();
  REQUIRE(f.get(f.b).gainDb < -5.0f);  // (its wave stays clear of the lowest rows)
  const Image on = shot(f);
  const Widget* tile = f.window().view().find("group/tile-2");
  REQUIRE(tile != nullptr);
  const IRect r = tile->rect();
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), f.get(f.b).sample);
  REQUIRE(s != nullptr);
  doc::AudioClip c = f.get(f.b);
  c.contentStartFrame = kEarly * s->rate;
  set(f, f.b, c);
  const Image off = shot(f);
  REQUIRE(tile->rect() == r);  // (the same view)
  const Ticks b0 = f.get(f.b).start;
  const int32_t y0 = r.bottom() - 14, y1 = r.bottom() - 2;
  int beatInk = 0, barInk = 0;
  for (Ticks t = b0 + kBeat / 2; t < b0 + 7 * kBeat / 2; t += kBeat / 2) {  // a hit at each
    CAPTURE(t - b0);
    const float x = f.x(t), early = x - f.px(static_cast<Ticks>(2.0 * kEarly * static_cast<double>(kBeat)));
    const Line one = lineAt(on, x, y0, y1), grid = lineAt(off, x, y0, y1), hit = lineAt(off, early, y0, y1), above = lineAt(on, x, r.y + 2, r.y + 14);
    REQUIRE(grid.n == 1);
    REQUIRE_FALSE(grid.whole);
    REQUIRE(hit.n == 1);
    REQUIRE(hit.whole);
    CHECK(one.n == 1);
    CHECK(one.whole);
    CHECK(one.colour == stronger(grid, hit));
    CHECK(above.n == 1);
    CHECK_FALSE(above.whole);
    if (t % kBar == 0) barInk = one.ink;
    else if (t % kBeat == 0) beatInk = one.ink;
    const Line between = lineAt(on, f.x(t + kBeat / 4), y0, y1);  // no hit there: the song's own
    CHECK(between.n == 1);
    CHECK_FALSE(between.whole);
  }
  CHECK(barInk > beatInk);
  CHECK(beatInk > 0);
}

TEST_CASE("render: sample-window (one clip, joined by the lens) matches the golden image") { checkGolden("sample-window"); }
TEST_CASE("render: sample-window-part (part of a clip: the rest dimmed) matches the golden image") { checkGolden("sample-window-part"); }
TEST_CASE("render: sample-window-group (two clips of a track, the second one edited) matches the golden image") { checkGolden("sample-window-group"); }
TEST_CASE("render: sample-window-empty (open with nothing selected) matches the golden image") { checkGolden("sample-window-empty"); }
TEST_CASE("render: sample-window-several (the cards of three clips) matches the golden image") { checkGolden("sample-window-several"); }
TEST_CASE("render: sample-window-quantize (QZ.1: Quantize Settings over the waveform, previewing on 1/16) matches the golden image") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  f.click(f.clip("Drums", 0));
  f.window().view().quantize(true);
  f.settle();
  auto* m = dynamic_cast<RadialMenu*>(f.shell->overlay().top());
  REQUIRE(m != nullptr);
  const int32_t i = m->find("grid/1/16");
  REQUIRE(i >= 0);
  f.d.click(m->centreOf(i));
  f.d.move({4.0f, 990.0f});
  f.settle();
  f.d.tree().invalidateAll();
  f.d.step();
  const auto img = f.d.render();
  REQUIRE(img.ok());
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/sample-window-quantize.png");
  if (!ref) (void)writePng("sample-window-quantize.actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  CHECK(pq::ui::test::matchesGolden("sample-window-quantize", *img, *ref));
}
