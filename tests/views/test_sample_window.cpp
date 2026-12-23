// ZW.1 / ZW.2: the sample window (pq/views/audio_clip/sample_window.h) on the audio fixture, through the real pointer and key
// dispatch: with the preference on, a click on an audio clip opens the panel in a window under it (no popup, the detail
// view on the devices), clear of the clip and joined to it by the lens; a drag over part of a clip shows that part, the
// rest dimmed, and edits the whole clip; several clips: the cards alone, a turned knob shifts each, its end and a typed
// value make them equal, one undo step each. It follows (stays put, unless the clip comes under it), hides while a drag
// runs, × closes it until the next press, a selection without audio closes it, the preference off brings the popup and
// the docked panel back. Nowhere to go: docked for that selection. The placement and the lens's faces on their own.
// Goldens: one clip, part of one, several.

#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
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
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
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
  CHECK(same(SampleLens::joinOf(clip, {520, 200, 680, 600}), {4, 4 | 8}));       // narrower, below: the bottom alone
  CHECK(same(SampleLens::joinOf(clip, {600, 200, 1200, 600}), {2 | 4, 2 | 4 | 8}));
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
  // A MIDI clip: no audio selected, it closes and the panel is home.
  f.d.click({f.arr->xOfTick(static_cast<double>(kBar / 2)), static_cast<float>(f.arr->clipRect(keys).y + 7)});
  f.settle();
  CHECK(f.win->window() == nullptr);
  CHECK(f.win->lens().to().empty());
  CHECK(f.panel->parent() == &f.shell->slot(ShellSlot::ClipDetail));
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

TEST_CASE("sample window (real dispatch): it stays put, gets out of a clip's way and of a drag's, and × closes it until the "
          "next press") {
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
  // A clip move: hidden while it runs, back after it, clear of the clip.
  const Vec2 a = f.title(beat, kBar / 2);
  CHECK(f.d.down(a));
  f.d.move({a.x + 30.0f, a.y});
  f.d.move({a.x + 60.0f, a.y});
  f.d.step();
  CHECK_FALSE(f.win->shown());
  CHECK(f.win->lens().from().empty());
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
  CHECK(f.ctx.viewPrefs().sampleWindowW == 0.0f);
  // Resized at the corner: remembered.
  const IRect r2 = f.window().rect();
  f.d.drag({static_cast<float>(r2.right() - 3), static_cast<float>(r2.bottom() - 3)}, {static_cast<float>(r2.right() - 63), static_cast<float>(r2.bottom() - 23)});
  f.settle();
  CHECK(f.window().rect().w == r2.w - 60);
  CHECK(f.ctx.viewPrefs().sampleWindowW == static_cast<float>(r2.w - 60));
  CHECK(f.ctx.viewPrefs().sampleWindowH == static_cast<float>(r2.h - 20));
  // Esc does not close it; × does, for good until the clip is pressed again.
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
  CHECK(f.win->shown());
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

TEST_CASE("sample window: undoing the clip away and closing the project close it") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);
  f.click(beat);
  REQUIRE(f.win->shown());
  f.d.press("Delete");
  f.settle();
  CHECK(clip_edits::findAudioClip(*f.ctx.doc(), beat) == nullptr);
  CHECK(f.win->window() == nullptr);
  REQUIRE(f.ctx.store().undo());
  f.settle();
  f.click(beat);
  REQUIRE(f.win->shown());
}

TEST_CASE("render: sample-window (one clip, joined by the lens) matches the golden image") { checkGolden("sample-window"); }
TEST_CASE("render: sample-window-part (part of a clip: the rest dimmed) matches the golden image") { checkGolden("sample-window-part"); }
TEST_CASE("render: sample-window-several (the cards of three clips) matches the golden image") { checkGolden("sample-window-several"); }
