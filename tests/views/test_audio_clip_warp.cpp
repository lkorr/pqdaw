// T6.8: warping in the audio Clip View (tests/views/fixtures/audio), every edit through real pointer / key dispatch
// (TestDriver): the warp chips' seven modes and each mode's card, the mode settings (one undo step per drag), :2 / x2,
// warp markers (double-click adds at a transient within reach, drag moves in content time keeping the source frame,
// Ctrl-drag slides the source keeping the content tick, Esc cancels, Delete and double-click remove; each one undo
// step), the right-click commands (Warp From Here, Warp as N-Bar Loop, Delete Warp Marker), the Warp preferences tab,
// and the goldens audio-clip-warp-beats / audio-clip-warp-markers. AC.look: the transpose knob (steps, periods, typed
// cents and exact ratios, the wheel, drags) and a percentage knob's lit arc.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/audio_clip.h"
#include "pq/document/commands.h"
#include "pq/document/samples.h"
#include "pq/media/waveform.h"
#include "pq/media/wav_file.h"
#include "pq/tuning/edo.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/radial_menu.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/ui/waveform.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/audio_clip/audio_clip_view.h"
#include "pq/views/audio_clip/clip_edits.h"
#include "pq/views/audio_clip/clip_controls.h"
#include "pq/views/fake_transport.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/views/sample_analysis.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "pq/views/waveforms.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr const char* kView = "main/body/bottom/detail/clip/audio-clip-view";

Vec2 mid(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }

struct Fixture {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 900};
  std::unique_ptr<Shell> shell;
  doc::ClipRef beat{};  // Drums' first clip: beat.wav (2 s, four kicks and hats), warp Off
  Fixture() {
    REQUIRE(ctx.openProject(views::test::fixtureDir("audio")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    if (auto* body = dynamic_cast<Splitter*>(d.find("main/body"))) body->setPosition(420.0f);
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.name == "Drums" && !beat.clip.valid()) beat = {t.id, t.clips.at(0).id};
    });
    REQUIRE(beat.clip.valid());
    // BR.Q: a clip's transpose starts in steps (the fixture's file says cents: this clip as a new one is).
    REQUIRE(clip_edits::setTranspose(ctx, beat, doc::AudioTranspose{}));
    ctx.setDetailVisible(true);
    ctx.setDetailClip(beat);
    d.tree().layoutNow();
    d.step();
  }
  ~Fixture() { d.tree().setRoot(std::make_unique<Widget>()); }
  size_t history() const { return ctx.store().history().cursor(); }
  AudioClipView& view() {
    AudioClipView* v = findAudioClipView(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const doc::AudioClip& clip() const {
    const doc::Track* t = doc::findTrackPtr(*ctx.doc(), beat.track);
    REQUIRE(t != nullptr);
    const int32_t i = doc::findClipIndex(*t, beat.clip);
    REQUIRE(i >= 0);
    return *t->clips[static_cast<size_t>(i)].audio;
  }
  Widget* box(std::string_view path) { return d.find(std::string(kView) + "/audio-box/props/" + std::string(path)); }
  audio_clip::Chip* chipAt(std::string_view path) { return dynamic_cast<audio_clip::Chip*>(box(path)); }
  // AC.look: clicks the chip at `path` (a real pointer press and release at its centre).
  void chip(std::string_view path) {
    d.tree().layoutNow();
    audio_clip::Chip* c = chipAt(path);
    REQUIRE_MESSAGE(c != nullptr, "no chip " << path);
    REQUIRE(isShown(c));
    d.click(mid(c->rect()));
    d.step();
    d.tree().layoutNow();
  }
  // The warp chip of a mode.
  void pick(std::string_view mode) {
    static constexpr const char* kPaths[][2] = {{"Warp", "warp/modes-1/warp"},         {"Re-Pitch", "warp/modes-1/repitch"},
                                                {"Beats", "warp/modes-1/beats"},     {"Tones", "warp/modes-1/tones"},
                                                {"Texture", "warp/modes-2/texture"}, {"Complex", "warp/modes-2/complex"},
                                                {"Complex Pro", "warp/modes-2/pro"}};
    for (const auto& p : kPaths)
      if (mode == p[0]) return chip(p[1]);
    FAIL("no warp mode " << mode);
  }
  static bool isShown(const Widget* w) {
    for (; w != nullptr; w = w->parent())
      if (!w->visible()) return false;
    return true;
  }
  // Shown: the widget and every ancestor visible (a mode's controls live in the mode card).
  bool shown(std::string_view path) {
    Widget* w = box(path);
    REQUIRE(w != nullptr);
    return isShown(w);
  }
  // A point in the waveform at content tick t (warped clips), 30 % down.
  Vec2 wave(double t) {
    d.tree().layoutNow();
    const IRect w = view().sampleRect();
    return {view().xOfContent(t), static_cast<float>(w.y) + 0.3f * static_cast<float>(w.h)};
  }
  Vec2 stripAt(float x) {
    const IRect s = view().warpStripRect();
    return {x, static_cast<float>(s.y) + 0.5f * static_cast<float>(s.h)};
  }
  Menu* rightClick(Vec2 p) {
    d.click(p, mod::kNone, PointerButton::Right);
    d.step();
    return dynamic_cast<Menu*>(shell->overlay().top());
  }
  void chooseMenu(Menu* m, std::string_view label) {
    REQUIRE(m != nullptr);
    int32_t item = -1;
    for (size_t i = 0; i < m->items().size(); ++i)
      if (m->items()[i].label.rfind(label, 0) == 0) item = static_cast<int32_t>(i);
    REQUIRE_MESSAGE(item >= 0, "no menu item " << label);
    d.click(mid(m->itemRect(item)));
    d.step();
    d.tree().layoutNow();
  }
};

}  // namespace

TEST_CASE("audio clip warp: the warp chips' seven modes, each mode's card, its settings one undo step each, :2 / x2") {
  Fixture f;
  static constexpr const char* kChips[] = {"warp/modes-1/warp",    "warp/modes-1/repitch", "warp/modes-1/beats", "warp/modes-1/tones",
                                           "warp/modes-2/texture", "warp/modes-2/complex", "warp/modes-2/pro"};
  for (size_t i = 0; i < std::size(kChips); ++i) {
    audio_clip::Chip* c = f.chipAt(kChips[i]);
    REQUIRE(c != nullptr);
    CHECK(c->text() == (i == 0 ? std::string("Warp") : std::string(kWarpModeNames[i])));
    CHECK_FALSE(c->on());  // Off: Warp dark, no mode lit
  }
  CHECK(f.clip().warp == doc::AudioWarp::Off);
  CHECK_FALSE(f.shown("mode"));  // Off has no settings: no mode card
  CHECK(f.box("clip/transpose")->enabled());

  // Beats by its chip: one step; warped from its shape (WB: the source BPM is the song's tempo, so it plays at the speed
  // it played); its card (titled Beats) with Preserve, Transient Loop and Envelope; the chip lit, and Warp.
  size_t h = f.history();
  f.pick("Beats");
  CHECK(f.clip().warp == doc::AudioWarp::Beats);
  CHECK(f.clip().sourceBpm == doctest::Approx(f.ctx.doc()->timeline->tempoMap.bpmAt(f.clip().start)));
  CHECK(f.history() == h + 1);
  CHECK(f.chipAt("warp/modes-1/beats")->on());
  CHECK(f.chipAt("warp/modes-1/warp")->on());  // WB: lit while warped
  CHECK(f.shown("mode/beats/preserve"));
  CHECK(f.shown("mode/beats/beats-loop"));
  CHECK(f.shown("mode/beats-env"));
  CHECK(dynamic_cast<audio_clip::Section*>(f.box("mode"))->title() == "Beats");
  CHECK_FALSE(f.shown("mode/grain"));
  CHECK(f.box("clip/transpose")->enabled());  // time-stretch modes transpose
  h = f.history();
  f.chip("mode/beats/preserve/transients");
  CHECK(f.clip().warpParams.beatsGranulation == 0);
  CHECK(f.chipAt("mode/beats/preserve/transients")->on());
  CHECK_FALSE(f.chipAt("mode/beats/preserve/1-16")->on());
  f.chip("mode/beats/beats-loop/back-fwd");
  CHECK(f.clip().warpParams.beatsLoop == doc::BeatsLoop::BackForward);
  CHECK(f.chipAt("mode/beats/beats-loop/back-fwd")->on());
  CHECK(f.history() == h + 2);
  f.chip("mode/beats/preserve/1-8");
  CHECK(f.clip().warpParams.beatsGranulation == kPpq / 2);
  f.chip("mode/beats/preserve/transients");
  // The envelope knob: a drag is one undo step.
  h = f.history();
  const Vec2 ec = mid(f.box("mode/beats-env")->rect());
  f.d.drag(ec, {ec.x, ec.y + 40.0f}, 8);
  CHECK(f.clip().warpParams.beatsEnvelope < 100.0f);
  CHECK(f.history() == h + 1);

  // Texture: grain and flux; Tones: grain only; Complex Pro: formants and envelope; Complex: no card; Re-Pitch greys
  // the transpose.
  f.pick("Texture");
  CHECK(f.shown("mode/grain"));
  CHECK(f.shown("mode/flux"));
  CHECK_FALSE(f.shown("mode/beats/preserve"));
  h = f.history();
  const Vec2 fc = mid(f.box("mode/flux")->rect());
  f.d.drag(fc, {fc.x, fc.y - 30.0f}, 6);
  CHECK(f.clip().warpParams.flux > 0.0f);
  CHECK(f.history() == h + 1);
  CHECK(f.clip().warpParams.beatsGranulation == 0);  // every mode's settings are kept
  f.pick("Tones");
  CHECK(f.shown("mode/grain"));
  CHECK_FALSE(f.shown("mode/flux"));
  f.pick("Complex Pro");
  CHECK(f.shown("mode/formants"));
  CHECK(f.shown("mode/env-order"));
  CHECK_FALSE(f.shown("mode/grain"));
  h = f.history();
  const Vec2 oc = mid(f.box("mode/env-order")->rect());
  f.d.drag(oc, {oc.x, oc.y + 30.0f}, 6);
  CHECK(f.clip().warpParams.envelope < 128.0f);
  CHECK(f.history() == h + 1);
  f.pick("Complex");
  CHECK(f.clip().warp == doc::AudioWarp::Complex);
  CHECK_FALSE(f.shown("mode"));
  f.pick("Re-Pitch");
  CHECK_FALSE(f.box("clip/transpose")->enabled());

  // :2 and x2: one step each, exact; Loop lights its chip.
  const double bpm = f.clip().sourceBpm;
  h = f.history();
  f.chip("warp/tempo/halve");
  CHECK(f.clip().sourceBpm == bpm / 2.0);
  f.chip("warp/tempo/double");
  f.chip("warp/tempo/double");
  CHECK(f.clip().sourceBpm == bpm * 2.0);
  CHECK(f.history() == h + 3);
  const bool looped = f.clip().loop.enabled;
  f.chip("warp/tempo/loop");
  CHECK(f.clip().loop.enabled == !looped);
  CHECK(f.chipAt("warp/tempo/loop")->on() == !looped);
  f.pick("Warp");  // the toggle: off again
  CHECK(f.clip().warp == doc::AudioWarp::Off);
  CHECK_FALSE(f.chipAt("warp/modes-1/warp")->on());
  CHECK_FALSE(f.box("warp/tempo/halve")->enabled());
  CHECK_FALSE(f.box("warp/tempo/bpm")->enabled());
}

TEST_CASE("AC.look: the transpose knob - Up / Down one step of the clip's tuning, Shift one period, typed cents and "
          "exact ratios, the wheel, drags; each one undo step") {
  Fixture f;
  auto* knob = dynamic_cast<audio_clip::ClipKnob*>(f.box("clip/transpose"));
  REQUIRE(knob != nullptr);
  CHECK(f.clip().warp == doc::AudioWarp::Off);  // Off plays the transpose
  REQUIRE(f.clip().transpose.unit == doc::TransposeUnit::Steps);  // (the keys step in the transpose's unit)
  f.d.tree().layoutNow();
  // A click focuses it (no change, no step).
  size_t h = f.history();
  f.d.click(mid(knob->dialRect()));
  REQUIRE(knob->focused());
  CHECK(f.history() == h);

  // Up: one step of the clip's tuning (the fixture's 12-EDO: 100 c), stored as Steps. One undo step.
  CHECK(f.d.press("Up") == KeyResult::Widget);
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Steps);
  CHECK(f.clip().transpose.steps == 1);
  CHECK(knob->value() == doctest::Approx(100.0));
  CHECK(knob->readout() == "+1 stp");
  CHECK(f.history() == h + 1);
  // Shift+Up: an octave (12 steps of 12-EDO).
  f.d.press("Shift+Up");
  CHECK(f.clip().transpose.steps == 13);
  CHECK(knob->value() == doctest::Approx(1300.0));
  f.d.press("Shift+Down");
  f.d.press("Down");
  CHECK(f.clip().transpose.steps == 0);
  CHECK(f.history() == h + 4);

  // Typed while focused: "5/4" is stored as the exact ratio and reads with its true size (386.31 c).
  h = f.history();
  f.d.press("5");
  REQUIRE(knob->typingIn());
  f.d.type("/4");
  f.d.press("Enter");
  CHECK_FALSE(knob->typingIn());
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Ratio);
  CHECK(f.clip().transpose.ratio == tuning::Rational(5, 4));
  CHECK(knob->value() == doctest::Approx(386.3137).epsilon(1e-6));
  CHECK(knob->readout() == "5/4 \xC2\xB7 386.3 \xC2\xA2");
  CHECK(f.history() == h + 1);
  // BR.Q (was: the next degree, as Steps): Up / Down keep the unit — from 5/4 (386.3 c) the small ratio nearest one
  // step (100 c) up, 4/3 (498 c); Down from there the one nearest 398 c.
  f.d.press("Up");
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Ratio);
  CHECK(f.clip().transpose.ratio == tuning::Rational(4, 3));
  f.d.press("Down");
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Ratio);  // (19/15, 409 c: the small ratio nearest 398 c)
  CHECK(knob->value() < 450.0);
  CHECK(knob->value() > 350.0);
  // In cents: 1 c a press.
  f.d.press("1");
  f.d.type("50c");
  f.d.press("Enter");
  f.d.press("Up");
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Cents);
  CHECK(f.clip().transpose.cents == doctest::Approx(151.0));
  // Shift+Up on a ratio keeps it exact: 5/4 -> 5/2.
  f.d.press("5");
  f.d.type("/4");
  f.d.press("Enter");
  f.d.press("Shift+Up");
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Ratio);
  CHECK(f.clip().transpose.ratio == tuning::Rational(5, 2));

  // Ctrl+click opens the type-in with the current value selected (SW.7: a double-click resets); "386.3c" stores cents.
  h = f.history();
  f.d.click(mid(knob->dialRect()), mod::kCtrl);
  REQUIRE(knob->typingIn());
  CHECK(knob->typeInBuffer().text() == "5/2");
  f.d.type("386.3c");
  f.d.press("Enter");
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Cents);
  CHECK(f.clip().transpose.cents == doctest::Approx(386.3));
  CHECK(knob->readout() == "+386.3 \xC2\xA2");
  CHECK(f.history() == h + 1);
  // Nonsense changes nothing; Esc cancels the type-in.
  h = f.history();
  f.d.press("7");
  f.d.type("x");
  f.d.press("Enter");
  CHECK(f.clip().transpose.cents == doctest::Approx(386.3));
  f.d.press("7");
  f.d.press("Escape");
  CHECK_FALSE(knob->typingIn());
  CHECK(f.history() == h);
  // Delete: back to 0.
  f.d.press("Delete");
  CHECK(knob->value() == 0.0);
  CHECK(f.history() == h + 1);
  // SW.7 (SW-A-14): a double-click is 0 too, no type-in.
  f.d.click(mid(knob->dialRect()), mod::kCtrl);
  f.d.type("3");
  f.d.press("Enter");
  REQUIRE(knob->value() != 0.0);
  f.d.doubleClick(mid(knob->dialRect()));
  CHECK(knob->value() == 0.0);
  CHECK_FALSE(knob->typingIn());

  // The wheel: one step per notch, a run of notches one undo step.
  h = f.history();
  f.d.wheel(mid(knob->dialRect()), 1.0f);
  f.d.wheel(mid(knob->dialRect()), 1.0f);
  f.d.advance(1.0);  // the run ends
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Steps);
  CHECK(f.clip().transpose.steps == 2);
  CHECK(f.history() == h + 1);

  // A drag moves in steps of the tuning (whole Steps); Shift-drag is fine, in free cents. One step each.
  h = f.history();
  const Vec2 c = mid(knob->dialRect());
  f.d.drag(c, {c.x, c.y - 40.0f}, 8);
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Steps);
  CHECK(f.clip().transpose.steps > 2);
  CHECK(f.history() == h + 1);
  const double before = knob->value();
  f.d.drag(c, {c.x, c.y - 7.0f}, 7, mod::kShift);
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Cents);
  CHECK(knob->value() > before);
  CHECK(knob->value() < before + 100.0);
  CHECK(f.history() == h + 2);
}

TEST_CASE("SW-A-03 (real dispatch): Ctrl+Z right after a wheel undoes the run; a drag right after it is its own step") {
  Fixture f;
  auto* knob = dynamic_cast<audio_clip::ClipKnob*>(f.box("clip/transpose"));
  REQUIRE(knob != nullptr);
  f.d.tree().layoutNow();
  const Vec2 c = mid(knob->dialRect());
  f.d.move(c);
  const size_t h = f.history();
  f.d.wheel(c, 1.0f);
  f.d.wheel(c, 1.0f);
  CHECK(f.ctx.store().inGesture());  // the run is open (its timer has not fired)
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);  // the key commits the run, then undoes it
  CHECK_FALSE(f.ctx.store().inGesture());
  CHECK(f.history() == h);
  CHECK(knob->value() == 0.0);
  CHECK(f.d.tree().wheelRun() == nullptr);
  f.d.advance(1.0);  // the old run's timer is gone: nothing more happens
  CHECK(f.history() == h);
  // A wheel run, then a drag within the run's 0.4 s: two undo steps.
  f.d.wheel(c, 1.0f);
  f.d.drag(c, {c.x, c.y - 40.0f}, 8);
  CHECK(f.history() == h + 2);
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);
  CHECK(f.clip().transpose.steps == 1);  // the drag undone, the wheel's notch kept
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);
  CHECK(knob->value() == 0.0);
}

TEST_CASE("AC.fix: Shift+Up / Down is an octave whatever the tuning (31-EDO: 31 steps; Bohlen-Pierce: +1200 c)") {
  Fixture f;
  auto* knob = dynamic_cast<audio_clip::ClipKnob*>(f.box("clip/transpose"));
  REQUIRE(knob != nullptr);
  f.d.tree().layoutNow();
  f.d.click(mid(knob->dialRect()));
  REQUIRE(knob->focused());
  // The clip's tuning slot.
  const doc::Snapshot snap = f.ctx.doc();
  const std::optional<doc::TrackPath> tp = doc::findTrack(*snap, f.beat.track);
  REQUIRE(tp.has_value());
  const doc::TuningDef* def = doc::audioClipTuning(*snap, *tp, f.clip());
  REQUIRE(def != nullptr);
  doc::TuningId tid;
  for (const doc::TuningSlotPtr& slot : *snap->tunings)
    if (&slot->def == def) tid = slot->id;
  REQUIRE(tid.valid());
  auto retune = [&](tuning::Edo e) {
    doc::TuningDef d;
    d.system = e;
    REQUIRE(f.ctx.store().dispatch(doc::SetTuningDef{tid, d}).ok());
    f.d.step();
  };
  // 31-EDO: an octave is 31 steps (stays Steps).
  retune(*tuning::Edo::make(31));
  REQUIRE(f.clip().transpose.unit == doc::TransposeUnit::Steps);  // (BR.Q: the default unit)
  f.d.press("Shift+Up");
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Steps);
  CHECK(f.clip().transpose.steps == 31);
  CHECK(knob->value() == doctest::Approx(1200.0));
  f.d.press("Shift+Down");
  CHECK(f.clip().transpose.steps == 0);
  // Bohlen-Pierce (13 steps of 3/1): not its 1902 c period but an octave, in cents.
  retune(*tuning::Edo::make(13, tuning::Rational(3)));
  f.d.press("Up");
  f.d.press("Up");
  REQUIRE(f.clip().transpose.steps == 2);
  const double two = knob->value();
  f.d.press("Shift+Up");
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Cents);
  CHECK(knob->value() == doctest::Approx(two + 1200.0));
  f.d.press("Shift+Down");
  CHECK(knob->value() == doctest::Approx(two));
  // A ratio is multiplied by 2/1 exactly.
  f.d.press("5");
  f.d.type("/4");
  f.d.press("Enter");
  f.d.press("Shift+Up");
  CHECK(f.clip().transpose.unit == doc::TransposeUnit::Ratio);
  CHECK(f.clip().transpose.ratio == tuning::Rational(5, 2));
}

TEST_CASE("AC.fix: at the default panel height (240 px) the cards flow into columns, every mode's controls inside the view") {
  Fixture f;
  auto* body = dynamic_cast<Splitter*>(f.d.find("main/body"));
  REQUIRE(body != nullptr);
  auto inside = [&](const char* path) {
    const IRect v = f.view().rect();
    const IRect r = f.box(path)->rect();
    CAPTURE(path);
    CHECK(r.w > 0);
    CHECK(r.x >= v.x);
    CHECK(r.y >= v.y);
    CHECK(r.right() <= v.right());
    CHECK(r.bottom() <= v.bottom());
  };
  body->setPosition(240.0f);
  f.d.tree().layoutNow();
  for (const char* mode : {"Beats", "Tones", "Texture", "Complex Pro"}) {
    CAPTURE(mode);
    f.pick(mode);
    for (const char* p : {"clip/transpose", "clip/gain", "warp/modes-2/pro", "warp/tempo/loop", "mode"}) inside(p);
    // The waveform keeps its room.
    CHECK(f.view().sampleRect().w >= 240);
  }
  inside("mode/formants");
  inside("mode/env-order");
  // Side by side: the mode card right of the Clip card.
  CHECK(f.box("mode")->rect().x > f.box("clip")->rect().right());
  // Tall enough for the stack: one column again (every card at the same x, the box its usual width).
  body->setPosition(440.0f);
  f.d.tree().layoutNow();
  CHECK(f.box("mode")->rect().x == f.box("clip")->rect().x);
  CHECK(f.box("warp")->rect().x == f.box("clip")->rect().x);
  CHECK(f.box("mode")->rect().bottom() <= f.view().rect().bottom());
}

TEST_CASE("AC.look: a percentage knob lights its arc in proportion to its value (the fill indicator)") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  f.pick("Beats");
  auto* env = dynamic_cast<audio_clip::ClipKnob*>(f.box("mode/beats-env"));
  REQUIRE(env != nullptr);
  // The pixels in the dial lit in the theme's face.value (the arc; the value text is below the dial).
  auto lit = [&](float pct) {
    doc::WarpParams p = f.clip().warpParams;
    p.beatsEnvelope = pct;
    (void)f.view().setWarpParams(p);
    CHECK(env->value() == doctest::Approx(pct));
    CHECK(env->normalized() == doctest::Approx(pct / 100.0));
    f.d.tree().layoutNow();
    auto img = f.d.render();
    REQUIRE(img.ok());
    const IRect r = env->dialRect();
    const Rgba accent = f.d.resources().theme->face.value;
    int n = 0;
    for (int32_t y = r.y; y < r.bottom(); ++y)
      for (int32_t x = r.x; x < r.right(); ++x) {
        const uint8_t* px = img->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        if (std::abs(int(px[0]) - int(redOf(accent))) <= 12 && std::abs(int(px[1]) - int(greenOf(accent))) <= 12 &&
            std::abs(int(px[2]) - int(blueOf(accent))) <= 12)
          ++n;
      }
    return n;
  };
  const int full = lit(100.0f), half = lit(50.0f), quarter = lit(25.0f), none = lit(0.0f);
  MESSAGE("lit px: 100 % ", full, ", 50 % ", half, ", 25 % ", quarter, ", 0 % ", none);
  CHECK(full > 50);
  CHECK(half == doctest::Approx(0.5 * full).epsilon(0.2));
  CHECK(quarter == doctest::Approx(0.25 * full).epsilon(0.35));
  CHECK(none < full / 20);
}

// BR25.D (ticket 12-23_22-36-58): the view drew 25 ms envelopes of the sample, a pale peak body and an RMS core over it.
TEST_CASE("audio clip view: the waveform is the sample's own values in one ink, whole and zoomed in, warp Off and stretched "
          "between markers: what ui::drawWaveform makes of the file's samples and nothing else") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  REQUIRE(clip_edits::setFadesMs(f.ctx, f.beat, 0.0, 0.0));  // (a fade's shade lies over the waveform)
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), f.clip().sample);
  REQUIRE(s != nullptr);
  const double rate = s->rate;
  const media::SampleWindow* read = f.ctx.waveforms().window(s->id, 0, s->frames);
  REQUIRE(read != nullptr);
  const media::SampleWindow file = *read;  // a copy: the view reads windows of its own
  REQUIRE(file.channels == 2);
  REQUIRE(file.frames == s->frames);
  WaveformData data;
  data.channels = 2;
  data.frames = static_cast<uint64_t>(file.frames);
  data.samples = {0, file.frames, {file.channel(0), file.channel(1)}};

  const auto check = [&](const char* what) {
    f.d.tree().layoutNow();
    f.d.step();
    auto img = f.d.render();
    REQUIRE(img.ok());
    const AudioClipView& v = f.view();
    const IRect w = v.sampleRect();
    REQUIRE(w.w > 200);
    REQUIRE(w.h > 60);
    // What it should be: the shared renderer's coverage, a linear piece per stretch between the markers.
    std::vector<uint8_t> want(static_cast<size_t>(w.w) * static_cast<size_t>(w.h), 0);
    WaveformDraw d;
    d.gain = (0.25f * static_cast<float>(w.h) - 3.0f) / (0.25f * static_cast<float>(w.h));
    const auto piece = [&](double fa, double fb, double pa, double pb) {  // px in the rect
      const double ia = std::ceil(pa - 0.5), ib = std::ceil(pb - 0.5);
      if (ib <= ia) return;
      const double k = (fb - fa) / (pb - pa);
      d.rect = {static_cast<float>(ia), 0.0f, static_cast<float>(ib), static_cast<float>(w.h)};
      d.frame0 = fa + (ia - pa) * k;
      d.frame1 = fa + (ib - pa) * k;
      (void)rasterWaveform(data, d, want.data(), static_cast<uint32_t>(w.w), static_cast<uint32_t>(w.h), static_cast<uint32_t>(w.w));
    };
    const doc::AudioClip& c = f.clip();
    const auto width = static_cast<double>(w.w);
    float xa = 0.0f, xb = 0.0f;  // the part the clip plays; the rest of the file is drawn in a paler ink
    std::vector<float> lines;    // what stands over the waveform: the start marker, the part's ends, the warp markers
    if (c.warp == doc::AudioWarp::Off) {
      const AudioClipView::SampleView z = v.sampleView();
      xa = v.xOfFrame(c.contentStartFrame);
      xb = v.xOfFrame(c.contentStartFrame + c.seconds * rate);
      piece(z.z0 * static_cast<double>(file.frames), z.z1 * static_cast<double>(file.frames), 0.0, width);
    } else {
      REQUIRE_FALSE(c.loop.enabled);
      xa = v.xOfContent(static_cast<double>(c.contentStart));
      xb = v.xOfContent(static_cast<double>(c.contentStart + c.length));
      for (size_t i = 0; i < c.markers.size(); ++i) lines.push_back(std::round(v.warpMarkerX(i)));
      const double x0 = static_cast<double>(v.xOfContent(0.0)) - w.x, x1 = static_cast<double>(v.xOfContent(static_cast<double>(c.length))) - w.x;
      const double perPx = static_cast<double>(c.length) / (x1 - x0);
      std::vector<double> cuts{-x0 * perPx};
      for (const doc::WarpMarker& m : c.markers) cuts.push_back(static_cast<double>(m.content));
      cuts.push_back((width - x0) * perPx);
      for (size_t i = 0; i + 1 < cuts.size(); ++i)
        piece(doc::warpFrameAt(c, rate, cuts[i]), doc::warpFrameAt(c, rate, cuts[i + 1]), x0 + cuts[i] / perPx, x0 + cuts[i + 1] / perPx);
    }
    xa = std::round(xa), xb = std::round(xb);
    lines.push_back(xa);
    lines.push_back(xa + 1.0f);
    lines.push_back(xb - 1.0f);
    // What it is: how far each pixel is from the field (0) towards the ink (1).
    const Rgba field = f.d.resources().theme->face.body, ink = lerp(hex(c.colour.rgb), rgba(255, 255, 255), 0.16f);
    const Rgba rest = lerp(field, hex(c.colour.rgb), 0.3f);
    const float r0 = static_cast<float>(redOf(field)), g0 = static_cast<float>(greenOf(field)), b0 = static_cast<float>(blueOf(field));
    const float dr = static_cast<float>(redOf(ink)) - r0, dg = static_cast<float>(greenOf(ink)) - g0, db = static_cast<float>(blueOf(ink)) - b0;
    int solid = 0, solidOk = 0, pale = 0, paleOk = 0, dark = 0, darkOk = 0;
    for (int32_t y = 0; y < w.h; ++y) {
      const float lane = 0.5f * static_cast<float>(w.h), fromZero = std::fmod(static_cast<float>(y) + 0.5f, lane) - 0.5f * lane;
      if (std::abs(fromZero) < 2.0f || std::abs(fromZero) > 0.5f * lane - 2.0f) continue;  // the zero lines, the lanes' separator
      for (int32_t x = 3; x + 3 < w.w; ++x) {  // (the region's edge lines)
        const uint8_t* p = img->pixel(static_cast<uint32_t>(w.x + x), static_cast<uint32_t>(w.y + y));
        const float at = ((static_cast<float>(p[0]) - r0) * dr + (static_cast<float>(p[1]) - g0) * dg + (static_cast<float>(p[2]) - b0) * db) /
                         (dr * dr + dg * dg + db * db);
        const uint8_t cov = want[static_cast<size_t>(y) * static_cast<size_t>(w.w) + static_cast<size_t>(x)];
        const auto dx = static_cast<float>(w.x + x);
        if (cov >= 250 && std::find(lines.begin(), lines.end(), dx) != lines.end()) continue;
        if (cov >= 250 && dx >= xa && dx < xb) {
          ++solid;
          solidOk += at > 0.93f ? 1 : 0;
        } else if (cov >= 250) {
          ++pale;
          paleOk += std::abs(int(p[0]) - int(redOf(rest))) <= 8 && std::abs(int(p[1]) - int(greenOf(rest))) <= 8 &&
                            std::abs(int(p[2]) - int(blueOf(rest))) <= 8
                        ? 1
                        : 0;
        } else if (cov == 0) {
          ++dark;
          darkOk += at < 0.35f ? 1 : 0;  // (the field's tint, the grid's and the transients' lines are fainter than this)
        }
      }
    }
    MESSAGE(what, ": ", solidOk, " of ", solid, " px solid, ", paleOk, " of ", pale, " px of the part not played pale, ", darkOk, " of ", dark, " px dark");
    CHECK(solid > 500);
    CHECK(dark > 5000);
    CHECK(static_cast<double>(solidOk) > 0.97 * solid);
    CHECK(static_cast<double>(paleOk) >= 0.97 * pale);
    CHECK(static_cast<double>(darkOk) > 0.98 * dark);
    return pale;
  };
  CHECK(check("warp Off, whole") == 0);  // (it plays all of the file)
  const IRect w = f.view().sampleRect();
  const Vec2 p{f.view().xOfFrame(0.27 * static_cast<double>(s->frames)), static_cast<float>(w.y) + 0.3f * static_cast<float>(w.h)};
  for (int i = 0; i < 6; ++i) (void)f.d.wheel(p, 1.0f);
  CHECK(f.view().sampleView().z1 - f.view().sampleView().z0 < 0.8);
  CHECK(check("warp Off, zoomed in") == 0);
  for (int i = 0; i < 40; ++i) (void)f.d.wheel(p, -1.0f);
  // Two markers on kicks, the second one dragged: the stretch between them at another speed, and so the file before and
  // after them: its ends lie outside what the clip plays.
  f.pick("Beats");
  f.d.doubleClick(f.wave(doc::warpContentAt(f.clip(), rate, 0.5 * rate)));
  f.d.doubleClick(f.wave(doc::warpContentAt(f.clip(), rate, rate)));
  REQUIRE(f.clip().markers.size() == 2);
  const float mx = f.view().xOfContent(static_cast<double>(f.clip().markers[1].content));
  f.d.drag(f.stripAt(mx), f.stripAt(mx + 90.0f), 6);
  REQUIRE(f.clip().markers.size() == 2);
  f.d.move({4.0f, 4.0f});
  CHECK(check("stretched between markers") > 300);
}

TEST_CASE("audio clip warp: markers through real dispatch — add at a transient, drag, Ctrl-drag, Esc, Delete, "
          "double-click remove; each one undo step") {
  Fixture f;
  f.pick("Beats");
  AudioClipView& v = f.view();
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), f.clip().sample);
  REQUIRE(s != nullptr);
  const double rate = s->rate;
  CHECK(v.warpStripRect().h > 0);
  CHECK(f.clip().markers.empty());

  // The sample's transients (beat.wav: a kick every half second): the analysis ran (synchronously in tests).
  const SampleAnalysisResult* an = f.ctx.sampleAnalysis().get(f.clip().sample);
  REQUIRE(an != nullptr);
  REQUIRE(an->transients != nullptr);
  REQUIRE(an->transients->onsets.size() >= 4);
  // The kick nearest 1 s.
  double kick = an->transients->onsets[0];
  for (const double o : an->transients->onsets)
    if (std::abs(o - rate) < std::abs(kick - rate)) kick = o;
  CHECK(std::abs(kick - rate) < 0.02 * rate);
  const double kickContent = doc::warpContentAt(f.clip(), rate, kick);

  // Double-click 2 px off the kick: the marker lands on the transient. One step.
  size_t h = f.history();
  const Vec2 near = f.wave(kickContent);
  f.d.doubleClick({near.x + 2.0f, near.y});
  REQUIRE(f.clip().markers.size() == 1);
  CHECK(f.clip().markers[0].content == static_cast<Ticks>(std::llround(kickContent)));
  CHECK(f.clip().markers[0].sourceFrame == doctest::Approx(doc::warpFrameAt(f.clip(), rate, static_cast<double>(std::llround(kickContent)))));
  CHECK(f.history() == h + 1);
  CHECK(v.selectedWarpMarker() == 0);
  // Two more by double-click, near 0.3 s and 1.7 s of the source.
  f.d.doubleClick(f.wave(doc::warpContentAt(f.clip(), rate, 0.30 * rate)));
  f.d.doubleClick(f.wave(doc::warpContentAt(f.clip(), rate, 1.70 * rate)));
  REQUIRE(f.clip().markers.size() == 3);
  CHECK(f.history() == h + 3);

  // Drag the middle marker (the kick) half a beat later: its content tick moves (1/16 snapped), its frame stays, the
  // others unchanged. One step.
  const std::vector<doc::WarpMarker> m0 = f.clip().markers;
  h = f.history();
  const float x1 = v.warpMarkerX(1);
  const float dx = v.xOfContent(static_cast<double>(m0[1].content + kPpq / 2)) - x1;
  f.d.drag(f.stripAt(x1), f.stripAt(x1 + dx), 6);
  REQUIRE(f.clip().markers.size() == 3);
  CHECK(f.clip().markers[1].sourceFrame == m0[1].sourceFrame);
  CHECK(f.clip().markers[1].content != m0[1].content);
  CHECK(f.clip().markers[1].content % (kPpq / 4) == 0);
  CHECK(std::abs(f.clip().markers[1].content - (m0[1].content + kPpq / 2)) <= kPpq / 4);
  CHECK(f.clip().markers[0] == m0[0]);
  CHECK(f.clip().markers[2] == m0[2]);
  CHECK(f.history() == h + 1);

  // Ctrl-drag it left: the audio slides left with the pointer, so later source sits under the marker (its frame grows);
  // its content tick stays. One step.
  const doc::WarpMarker m1 = f.clip().markers[1];
  h = f.history();
  const float x1b = v.warpMarkerX(1);
  f.d.drag(f.stripAt(x1b), f.stripAt(x1b - 25.0f), 5, mod::kCtrl);
  CHECK(f.clip().markers[1].content == m1.content);
  CHECK(f.clip().markers[1].sourceFrame > m1.sourceFrame);
  CHECK(f.history() == h + 1);

  // Esc during a drag: back as it was, no step, capture released.
  const std::vector<doc::WarpMarker> m2 = f.clip().markers;
  h = f.history();
  const float x2 = v.warpMarkerX(2);
  f.d.move(f.stripAt(x2));
  f.d.down(f.stripAt(x2));
  f.d.move(f.stripAt(x2 + 20.0f));
  f.d.move(f.stripAt(x2 + 40.0f));
  CHECK(v.dragging());
  CHECK(f.clip().markers != m2);
  CHECK(f.d.press("Escape") == KeyResult::Widget);
  CHECK(f.clip().markers == m2);
  CHECK(f.history() == h);
  CHECK_FALSE(f.d.tree().captured());
  f.d.up(f.stripAt(x2 + 40.0f));
  CHECK(f.history() == h);

  // A click selects marker 2; Delete removes it. One step.
  f.d.click(f.stripAt(v.warpMarkerX(2)));
  CHECK(v.selectedWarpMarker() == 2);
  CHECK(f.history() == h);  // a click without a move records nothing
  f.d.press("Delete");
  CHECK(f.clip().markers.size() == 2);
  CHECK(f.history() == h + 1);
  // Double-click on marker 0 removes it. One step.
  f.d.doubleClick(f.stripAt(v.warpMarkerX(0)));
  CHECK(f.clip().markers.size() == 1);
  CHECK(f.history() == h + 2);
  // Undo brings each back.
  REQUIRE(f.ctx.undo());
  CHECK(f.clip().markers.size() == 2);
}

TEST_CASE("audio clip warp (audit views-2, real dispatch): a click on a warp marker, the start marker or the loop whose hand shakes "
          "moves nothing and records nothing; from 3 px on it is a drag") {
  Fixture f;
  f.pick("Beats");
  AudioClipView& v = f.view();
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 1;  // 1/2 note: everything below lies off it
  f.ctx.setGrid(g);
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), f.clip().sample);
  REQUIRE(s != nullptr);
  const auto put = [&](const doc::AudioClip& c) {
    REQUIRE(f.ctx.store().dispatch(doc::SetAudioClip{f.beat, std::make_shared<const doc::AudioClip>(c)}).ok());
    f.d.tree().layoutNow();
    f.d.step();
  };
  doc::AudioClip c0 = f.clip();
  c0.contentStart = kPpq / 3;
  c0.loop = {true, 2 * kPpq / 3, 8 * kPpq / 3};
  const Ticks one = 6 * kPpq / 5;
  c0.markers = {{doc::warpFrameAt(c0, s->rate, static_cast<double>(one)), one}};  // (alone: its drag pins both ends too)
  put(c0);
  REQUIRE(f.clip() == c0);
  const size_t h = f.history();
  const auto shaken = [&](Vec2 p, Mods m = mod::kNone) {
    for (const float by : {1.0f, -1.0f, 2.0f, -2.5f}) {
      CAPTURE(by);
      f.d.move(p, m);
      f.d.down(p, PointerButton::Left, m);
      f.d.move({p.x + by, p.y}, m);
      f.d.advance(0.05);
      CHECK(f.clip() == c0);
      f.d.up({p.x + by, p.y}, PointerButton::Left, m);
      f.d.step();
      CHECK(f.clip() == c0);
      CHECK(f.history() == h);
      CHECK_FALSE(f.ctx.store().inGesture());
    }
  };
  const IRect ru = v.rulerRect();
  const auto ruler = [&](Ticks t) { return Vec2{v.xOfContent(static_cast<double>(t)), static_cast<float>(ru.y) + 0.5f * static_cast<float>(ru.h)}; };
  shaken(f.stripAt(v.warpMarkerX(0)));
  CHECK(v.selectedWarpMarker() == 0);  // the click it was
  shaken(f.wave(static_cast<double>(one)));
  shaken(f.stripAt(v.warpMarkerX(0)), mod::kCtrl);
  shaken(ruler(c0.contentStart));
  shaken(ruler(c0.loop.start));
  shaken(ruler(c0.loop.end));
  shaken(ruler(3 * kPpq / 2));  // the loop as a whole
  // Two markers more: then only the one dragged would move.
  c0.markers = {{0.1 * s->rate, kPpq / 5}, c0.markers[0], {1.7 * s->rate, 17 * kPpq / 5}};
  put(c0);
  const size_t h3 = f.history();
  const Vec2 p = f.stripAt(v.warpMarkerX(1));
  f.d.move(p);
  f.d.down(p);
  f.d.move({p.x + 2.0f, p.y});
  CHECK(f.clip() == c0);
  f.d.move({p.x + 40.0f, p.y});  // a drag, measured from the press
  CHECK(f.clip().markers.size() == 3);
  CHECK(f.clip().markers[1].content % (2 * kPpq) == 0);
  f.d.up({p.x + 40.0f, p.y});
  CHECK(f.history() == h3 + 1);
}

TEST_CASE("audio clip warp (audit views-2, real dispatch): a shaken click on a marker at the display's side does not scroll the view") {
  Fixture f;
  f.pick("Beats");
  AudioClipView& v = f.view();
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), f.clip().sample);
  REQUIRE(s != nullptr);
  const IRect w = v.sampleRect();
  // A marker a pixel inside the right side, zoomed in about it: there is more of the file past the side.
  doc::AudioClip c0 = f.clip();
  const double a = static_cast<double>(v.xOfContent(0.0)), perPx = 4.0 * kPpq / (static_cast<double>(v.xOfContent(4.0 * kPpq)) - a);
  const auto at = static_cast<Ticks>(std::llround((static_cast<double>(w.right()) - 1.0 - a) * perPx));
  c0.markers = {{doc::warpFrameAt(c0, s->rate, static_cast<double>(at)), at}};
  REQUIRE(f.ctx.store().dispatch(doc::SetAudioClip{f.beat, std::make_shared<const doc::AudioClip>(c0)}).ok());
  f.d.tree().layoutNow();
  f.d.step();
  const float y = static_cast<float>(w.y) + 0.5f * static_cast<float>(w.h);
  for (int i = 0; i < 10; ++i) (void)f.d.wheel({v.warpMarkerX(0), y}, 1.0f);
  f.d.step();
  const Vec2 p = f.stripAt(v.warpMarkerX(0));
  REQUIRE(p.x > static_cast<float>(w.right()) - 2.0f);
  REQUIRE(p.x < static_cast<float>(w.right()));
  const double z0 = v.sampleView().z0;
  REQUIRE(v.sampleView().z1 < 1.0);
  const size_t h = f.history();
  f.d.move(p);
  f.d.down(p);
  f.d.move({p.x + 2.5f, p.y});
  f.d.advance(0.1);
  CHECK(v.sampleView().z0 == z0);
  CHECK(f.clip() == c0);
  f.d.up({p.x + 2.5f, p.y});
  CHECK(f.history() == h);
}

TEST_CASE("OPT B3: a fader's step does not paint the sample again; an edit of the clip after it does, from the song as it is now") {
  Fixture f;
  f.d.step();
  const IRect w = f.view().sampleRect();
  REQUIRE(w.w > 0);
  const auto damaged = [&] {
    const Damage& d = f.d.tree().damage();
    if (d.full()) return true;
    for (const ClipRect& r : d.rects())
      if (static_cast<int32_t>(r.x0) < w.right() && static_cast<int32_t>(r.x1) > w.x && static_cast<int32_t>(r.y0) < w.bottom() &&
          static_cast<int32_t>(r.y1) > w.y)
        return true;
    return false;
  };
  f.d.tree().damage().clear();
  for (int i = 1; i <= 3; ++i) {
    REQUIRE(f.ctx.store().dispatch(doc::SetTrackVolume{f.beat.track, -1.0f * static_cast<float>(i)}).ok());
    CHECK_FALSE(damaged());
  }
  doc::AudioTranspose t = f.clip().transpose;
  t.unit = doc::TransposeUnit::Steps;
  t.steps = 3;
  REQUIRE(clip_edits::setTranspose(f.ctx, f.beat, t));
  CHECK(damaged());
  f.d.step();
  REQUIRE(f.ctx.undo());  // (the clip again, then the fader: each from the song shown last)
  CHECK(damaged());
  f.d.step();
  f.d.tree().damage().clear();
  REQUIRE(f.ctx.undo());
  CHECK_FALSE(damaged());
}

TEST_CASE("audio clip view (audit views-4): a zoomed-in paint goes through the transients in view alone, warp Off and warped") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  AudioClipView& v = f.view();
  const SampleAnalysisResult* an = f.ctx.sampleAnalysis().get(f.clip().sample);
  REQUIRE(an != nullptr);
  REQUIRE(an->transients != nullptr);
  const std::vector<double>& onsets = an->transients->onsets;
  REQUIRE(onsets.size() >= 4);
  const auto painted = [&] {
    f.d.tree().invalidateAll();
    f.d.step();
    auto img = f.d.render();
    REQUIRE(img.ok());
    return v.sampleView().onsets;
  };
  for (const bool warped : {false, true}) {
    CAPTURE(warped);
    if (warped) f.pick("Beats");
    CHECK(painted() == onsets.size());  // all of the file
    const IRect w = v.sampleRect();
    const double hit = onsets[onsets.size() / 2];
    const Vec2 p{v.xOfFrame(hit), static_cast<float>(w.y) + 0.5f * static_cast<float>(w.h)};
    for (int i = 0; i < 12; ++i) (void)f.d.wheel(p, 1.0f);
    const uint32_t seen = painted();
    uint32_t inView = 0, near = 0;  // in the display; within two pixels of it
    for (const double o : onsets) {
      const float x = v.xOfFrame(o);
      if (x >= static_cast<float>(w.x) && x < static_cast<float>(w.right())) ++inView;
      if (x >= static_cast<float>(w.x) - 2.0f && x < static_cast<float>(w.right()) + 2.0f) ++near;
    }
    CHECK(inView >= 1);
    CHECK(seen >= inView);
    CHECK(seen <= near);
    CHECK(seen < onsets.size());
    for (int i = 0; i < 20; ++i) (void)f.d.wheel(p, -1.0f);
  }
}

TEST_CASE("audio clip warp (SW.7 SW-A-12, real dispatch): a warp marker drag snaps to the user's grid (not a fixed 1/16); "
          "Shift held mid-drag moves it off the grid") {
  Fixture f;
  f.pick("Beats");
  AudioClipView& v = f.view();
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 1;  // 1/2 note: kPpq * 2
  f.ctx.setGrid(g);
  constexpr Ticks kCell = kPpq * 2;
  const doc::SampleRef* smp = doc::findSample(*f.ctx.doc(), f.clip().sample);
  REQUIRE(smp != nullptr);
  f.d.doubleClick(f.wave(doc::warpContentAt(f.clip(), smp->rate, 0.6 * smp->rate)));
  REQUIRE(f.clip().markers.size() == 1);
  const doc::WarpMarker m0 = f.clip().markers[0];
  const float x0 = v.warpMarkerX(0);
  const float dx = v.xOfContent(static_cast<double>(m0.content) + 1.3 * static_cast<double>(kPpq)) - x0;  // 1.3 quarters
  REQUIRE(dx > 8.0f);
  f.d.drag(f.stripAt(x0), f.stripAt(x0 + dx), 6);
  // ZW.4 (ticket 2026-12-23_18-18-29): the clip's only marker dragged: the ends of what plays are pinned in the same step,
  // so the audio on both sides stretches (it was only shifted before, and one marker was left).
  auto dragged = [&]() -> const doc::WarpMarker& {
    REQUIRE(v.selectedWarpMarker() >= 0);
    return f.clip().markers[static_cast<size_t>(v.selectedWarpMarker())];
  };
  CHECK(f.clip().markers.size() == 3);
  CHECK(f.clip().markers.front().content < m0.content);
  CHECK(dragged().content % kCell == 0);  // on the half-note grid, not 1/16
  CHECK(dragged().content != m0.content);
  REQUIRE(f.ctx.undo());
  REQUIRE(f.clip().markers.size() == 1);
  REQUIRE(f.clip().markers[0].content == m0.content);
  // Shift held from mid-drag: exactly where the pointer went (a tick's rounding).
  f.d.move(f.stripAt(x0));
  f.d.down(f.stripAt(x0));
  f.d.move(f.stripAt(x0 + dx * 0.5f));
  f.d.move(f.stripAt(x0 + dx), mod::kShift);
  f.d.up(f.stripAt(x0 + dx), PointerButton::Left, mod::kShift);
  const Ticks moved = dragged().content - m0.content;
  CHECK(moved % (kPpq / 4) != 0);  // neither the grid nor the old fixed 1/16
  CHECK(std::abs(static_cast<double>(moved) - 1.3 * static_cast<double>(kPpq)) < 0.05 * static_cast<double>(kPpq));
}

TEST_CASE("audio clip warp: right-click — Warp From Here, Warp as N-Bar Loop (an Off clip in the default mode), "
          "Delete Warp Marker; each one undo step") {
  Fixture f;
  AudioClipView& v = f.view();
  ViewPrefs prefs = f.ctx.viewPrefs();
  prefs.defaultWarpMode = doc::AudioWarp::Tones;
  f.ctx.setViewPrefs(prefs);
  // Off: Warp From Here is disabled; Warp as N-Bar Loop warps the clip's 2 s as one bar at 120 BPM in Tones.
  const IRect w = v.sampleRect();
  Menu* m = f.rightClick({static_cast<float>(w.x + w.w / 3), static_cast<float>(w.y + w.h / 2)});
  REQUIRE(m != nullptr);
  REQUIRE(m->items().size() >= 2);
  CHECK(m->items()[0].label == "Warp From Here");
  CHECK_FALSE(m->items()[0].enabled);
  CHECK(m->items()[1].label == "Warp as 1-Bar Loop");
  size_t h = f.history();
  f.chooseMenu(m, "Warp as");
  CHECK(f.clip().warp == doc::AudioWarp::Tones);
  CHECK(f.clip().loop.enabled);
  CHECK(f.clip().loop.end - f.clip().loop.start == kTicksPerWhole);
  CHECK(f.clip().sourceBpm == doctest::Approx(120.0).epsilon(1e-6));
  CHECK(f.history() == h + 1);

  // A marker, then Warp From Here on it at the detected tempo (beat.wav's kicks: 120 BPM).
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), f.clip().sample);
  REQUIRE(s != nullptr);
  const double c1 = doc::warpContentAt(f.clip(), s->rate, 0.5 * s->rate);
  f.d.doubleClick(f.wave(c1));
  REQUIRE(f.clip().markers.size() >= 1);
  const size_t before = f.clip().markers.size();
  h = f.history();
  const int32_t sel = v.selectedWarpMarker();
  REQUIRE(sel >= 0);
  m = f.rightClick(f.stripAt(v.warpMarkerX(static_cast<size_t>(sel))));
  REQUIRE(m != nullptr);
  CHECK(m->items().back().label == "Delete Warp Marker");
  const double detected = v.detectedBpm();
  MESSAGE("beat.wav detected at ", detected, " BPM");
  f.chooseMenu(m, "Warp From Here");
  CHECK(f.history() == h + 1);
  CHECK(f.clip().markers.size() >= 1);
  (void)before;
  // Delete Warp Marker from the menu.
  h = f.history();
  const size_t n = f.clip().markers.size();
  m = f.rightClick(f.stripAt(v.warpMarkerX(0)));
  f.chooseMenu(m, "Delete Warp Marker");
  CHECK(f.clip().markers.size() == n - 1);
  CHECK(f.history() == h + 1);
}

// QZ.1: beat.wav (kicks and hats every 0.25 s at 120 BPM, the song's tempo) read from 60 ms in: every hit is 60 ms early.
struct EarlyBeat : Fixture {
  std::vector<double> onsets;
  double rate = 48000.0;
  EarlyBeat() {
    doc::AudioClip c = clip();
    rate = doc::findSample(*ctx.doc(), c.sample)->rate;
    c.contentStartFrame = 0.06 * rate;
    c.seconds -= 0.06;
    REQUIRE(ctx.store().dispatch(doc::SetAudioClip{beat, std::make_shared<const doc::AudioClip>(doc::syncedClip(*ctx.doc()->timeline, c))}).ok());
    const SampleAnalysisResult* an = ctx.sampleAnalysis().get(c.sample);
    REQUIRE(an != nullptr);
    REQUIRE(an->transients != nullptr);
    onsets = an->transients->onsets;
    GridSpec g;
    g.mode = GridMode::Fixed;
    g.fixedExp = 3;  // 1/8: 0.25 s
    ctx.setGrid(g);
    d.tree().layoutNow();
    d.step();
  }
  double songAt(double frame) const { return static_cast<double>(clip().start - clip().contentStart) + doc::warpContentAt(clip(), rate, frame); }
  // How far the hits the clip plays from `from` to `to` (song ticks) lie from the lines `cell` apart: the farthest one.
  double farthest(double cell, double from = 0.0, double to = 1e18) const {
    double worst = 0.0;
    int n = 0;
    for (const double o : onsets) {
      const double t = songAt(o);
      if (t < static_cast<double>(clip().start) + 0.1 * cell || t >= static_cast<double>(clip().start + clip().length) - 0.5 * cell || t < from || t >= to) continue;
      worst = std::max(worst, std::abs(t - std::round(t / cell) * cell));
      ++n;
    }
    CHECK(n >= 2);
    return worst;
  }
  RadialMenu* popover() {
    d.advance(0.3);
    d.step();
    return dynamic_cast<RadialMenu*>(shell->overlay().openCount() ? shell->overlay().top() : nullptr);
  }
  void press(std::string_view item) {
    RadialMenu* m = popover();
    REQUIRE(m != nullptr);
    const int32_t i = m->find(item);
    REQUIRE_MESSAGE(i >= 0, "no item " << item);
    d.click(m->centreOf(i));
    d.step();
  }
};

TEST_CASE("audio clip quantize (QZ.1, real dispatch): right-click, Quantize: an Off clip's transients onto the grid, one undo "
          "step; Ctrl+U the same; no grid: nothing, and why") {
  EarlyBeat f;
  AudioClipView& v = f.view();
  constexpr double kCell = static_cast<double>(kPpq) / 2.0;
  const doc::Snapshot before = f.ctx.store().current();
  size_t h = f.history();
  const IRect w = v.sampleRect();
  const Vec2 at{static_cast<float>(w.x + w.w / 3), static_cast<float>(w.y + w.h / 2)};
  Menu* m = f.rightClick(at);
  REQUIRE(m != nullptr);
  f.chooseMenu(m, "Quantize");  // (the last item that begins so: Quantize Settings)
  REQUIRE(f.popover() != nullptr);
  CHECK(f.d.press("Escape") != KeyResult::Unhandled);
  f.d.step();
  CHECK(f.ctx.store().current() == before);
  CHECK(f.history() == h);
  // Quantize itself.
  m = f.rightClick(at);
  REQUIRE(m != nullptr);
  int32_t item = -1;
  for (size_t i = 0; i < m->items().size(); ++i)
    if (m->items()[i].label == "Quantize") item = static_cast<int32_t>(i);
  REQUIRE(item >= 0);
  CHECK(m->items()[static_cast<size_t>(item)].enabled);
  f.d.click(mid(m->itemRect(item)));
  f.d.step();
  CHECK(f.clip().warp == doc::AudioWarp::Beats);
  CHECK(f.farthest(kCell) < 2.0);
  CHECK((f.clip().start - f.clip().contentStart) % (kPpq / 2) == 0);
  CHECK(f.history() == h + 1);
  const std::vector<doc::WarpMarker> markers = f.clip().markers;
  REQUIRE(f.ctx.undo());
  CHECK(f.clip().warp == doc::AudioWarp::Off);
  // Ctrl+U with the waveform in focus (a click on it).
  f.d.click(at);
  f.d.step();
  h = f.history();
  CHECK(f.d.press("Ctrl+U") == KeyResult::Widget);
  CHECK(f.clip().markers == markers);
  CHECK(f.history() == h + 1);
  CHECK(f.d.press("Ctrl+U") == KeyResult::Widget);  // on their lines already
  CHECK(f.history() == h + 1);
  REQUIRE(f.ctx.undo());
  GridSpec off = f.ctx.grid();
  off.off = true;
  f.ctx.setGrid(off);
  h = f.history();
  f.d.press("Ctrl+U");
  CHECK(f.history() == h);
  CHECK(f.ctx.status().find("grid is off") != std::string::npos);
}

TEST_CASE("audio clip quantize (QZ.1, real dispatch): Quantize Settings: heard at once, each change from the clip as it was; "
          "Cancel brings clip and settings back; Apply is one undo step and Quantize's settings from then on") {
  EarlyBeat f;
  AudioClipView& v = f.view();
  const doc::Snapshot before = f.ctx.store().current();
  const size_t h = f.history();
  const IRect w = v.sampleRect();
  f.d.click({static_cast<float>(w.x + w.w / 3), static_cast<float>(w.y + w.h / 2)});
  f.d.step();
  REQUIRE(f.d.press("Ctrl+Shift+U") == KeyResult::Widget);
  RadialMenu* m = f.popover();
  REQUIRE(m != nullptr);
  CHECK(m->bands());
  CHECK(f.ctx.store().inGesture());
  CHECK(f.farthest(static_cast<double>(kPpq) / 2.0) < 2.0);
  f.press("grid/1/16T");
  const std::vector<doc::WarpMarker> triplets = f.clip().markers;
  CHECK(f.farthest(static_cast<double>(kPpq) / 6.0) < 2.0);
  f.press("grid/1/8");
  CHECK(f.clip().markers != triplets);
  CHECK(f.farthest(static_cast<double>(kPpq) / 2.0) < 2.0);  // (from the clip as it was)
  f.press("cancel");
  CHECK_FALSE(f.ctx.store().inGesture());
  CHECK(f.ctx.store().current() == before);
  CHECK(f.history() == h);
  CHECK(f.ctx.viewPrefs().audioQuantizeDivision == 0);
  // Applied.
  REQUIRE(f.d.press("Ctrl+Shift+U") == KeyResult::Widget);
  f.press("grid/1/16T");
  f.press("apply");
  CHECK_FALSE(f.ctx.store().inGesture());
  CHECK(f.clip().markers == triplets);
  CHECK(f.history() == h + 1);
  CHECK(f.ctx.viewPrefs().audioQuantizeDivision == 6);
  CHECK(f.ctx.viewPrefs().audioQuantizeAmount == 100);
  REQUIRE(f.ctx.undo());
  CHECK(f.ctx.store().current() == before);
  CHECK(f.d.press("Ctrl+U") == KeyResult::Widget);
  CHECK(f.clip().markers == triplets);
}

TEST_CASE("audio clip warp: the Warp preferences tab sets ViewPrefs through its controls") {
  Fixture f;
  FakeAudioPrefsPort port = FakeAudioPrefsPort::studio();
  PreferencesWindow* w = openPreferences(f.shell->overlay(), port, &f.ctx);
  REQUIRE(w != nullptr);
  f.d.tree().layoutNow();
  Widget* tab = w->find("body/tabs/warp");
  REQUIRE(tab != nullptr);
  f.d.click(mid(tab->rect()));
  f.d.tree().layoutNow();
  CHECK(w->tab() == PreferencesWindow::Tab::Warp);
  CHECK_FALSE(f.ctx.viewPrefs().autoWarpLongSamples);
  REQUIRE(w->autoWarpToggle() != nullptr);
  f.d.click(mid(w->autoWarpToggle()->rect()));
  CHECK(f.ctx.viewPrefs().autoWarpLongSamples);
  Dropdown* dd = w->defaultWarpChooser();
  REQUIRE(dd != nullptr);
  CHECK(dd->items().at(static_cast<size_t>(dd->index())) == "Beats");
  f.d.click(mid(dd->rect()));
  f.d.step();
  auto* menu = dynamic_cast<Menu*>(f.shell->overlay().top());
  REQUIRE(menu != nullptr);
  int32_t complexItem = -1;
  for (size_t i = 0; i < menu->items().size(); ++i)
    if (menu->items()[i].label == "Complex") complexItem = static_cast<int32_t>(i);
  REQUIRE(complexItem >= 0);
  f.d.click(mid(menu->itemRect(complexItem)));
  f.d.step();
  CHECK(f.ctx.viewPrefs().defaultWarpMode == doc::AudioWarp::Complex);
}

TEST_CASE("SW-A-16 (real dispatch): Shift+Tab in the preferences window moves the focus back, not the detail view") {
  Fixture f;
  FakeAudioPrefsPort port = FakeAudioPrefsPort::studio();
  PreferencesWindow* w = openPreferences(f.shell->overlay(), port, &f.ctx);
  REQUIRE(w != nullptr);
  f.d.tree().layoutNow();
  Widget* tab = w->find("body/tabs/warp");
  REQUIRE(tab != nullptr);
  f.d.click(mid(tab->rect()));
  f.d.tree().layoutNow();
  Dropdown* dd = w->defaultWarpChooser();
  REQUIRE(dd != nullptr);
  f.d.tree().setFocus(dd, true);
  const DetailMode mode = f.ctx.detailMode();
  CHECK(f.d.press("Shift+Tab") == KeyResult::Focus);
  CHECK(f.ctx.detailMode() == mode);
  CHECK(f.d.tree().focus() != dd);
  CHECK(f.d.press("Tab") == KeyResult::Focus);
  CHECK(f.d.tree().focus() == dd);
}

TEST_CASE("T6.7b: the Record preferences tab sets ViewPrefs::recordOffsetMs (typed, clamped to +-100 ms)") {
  Fixture f;
  FakeAudioPrefsPort port = FakeAudioPrefsPort::studio();
  PreferencesWindow* w = openPreferences(f.shell->overlay(), port, &f.ctx);
  REQUIRE(w != nullptr);
  f.d.tree().layoutNow();
  Widget* tab = w->find("body/tabs/record");
  REQUIRE(tab != nullptr);
  f.d.click(mid(tab->rect()));
  f.d.tree().layoutNow();
  CHECK(w->tab() == PreferencesWindow::Tab::Record);
  DragBox* box = w->recordOffsetBox();
  REQUIRE(box != nullptr);
  CHECK(box->value() == 0.0);
  auto type = [&](const char* text) {
    f.d.click(mid(box->rect()), mod::kCtrl);  // SW.7: Ctrl+click types (a double-click resets)
    REQUIRE(box->editing());
    f.d.type(text);  // the type-in opens with its text selected
    f.d.press("Enter");
  };
  type("2.5");
  CHECK(f.ctx.viewPrefs().recordOffsetMs == doctest::Approx(2.5f));
  type("-1.25");
  CHECK(f.ctx.viewPrefs().recordOffsetMs == doctest::Approx(-1.25f));
  type("500");
  CHECK(f.ctx.viewPrefs().recordOffsetMs == doctest::Approx(100.0f));
}

TEST_CASE("AS.1: the Record tab's Autosave switch sets ViewPrefs::autosave (on by default)") {
  Fixture f;
  FakeAudioPrefsPort port = FakeAudioPrefsPort::studio();
  PreferencesWindow* w = openPreferences(f.shell->overlay(), port, &f.ctx);
  REQUIRE(w != nullptr);
  f.d.tree().layoutNow();
  Widget* tab = w->find("body/tabs/record");
  REQUIRE(tab != nullptr);
  f.d.click(mid(tab->rect()));
  f.d.tree().layoutNow();
  Toggle* t = w->autosaveToggle();
  REQUIRE(t != nullptr);
  CHECK(f.ctx.viewPrefs().autosave);
  CHECK(t->on());
  f.d.click(mid(t->rect()));
  CHECK_FALSE(f.ctx.viewPrefs().autosave);
  CHECK_FALSE(t->on());
  f.d.click(mid(t->rect()));
  CHECK(f.ctx.viewPrefs().autosave);
}

namespace {

void checkGolden(const char* scene) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, views::test::fixtureDir("audio"), w, h, {}, o);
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

TEST_CASE("render: audio-clip-warp-beats (Beats, Preserve Transients: the mode rows, transients, beat grid) matches the golden") {
  checkGolden("audio-clip-warp-beats");
}

TEST_CASE("render: audio-clip-warp-markers (Complex Pro, three markers, the middle one moved) matches the golden") {
  checkGolden("audio-clip-warp-markers");
}

TEST_CASE("render: audio-clip-warp-short (Complex Pro at the default panel height: the cards in columns) matches the golden") {
  checkGolden("audio-clip-warp-short");
}

// BR25.D: far out the overview draws, but a stretch pulled long enough to be finer than it wants its samples: they were
// asked for by the view's average, and it stood in steps of a bucket.
TEST_CASE("audio clip view: one stretch between markers that is finer than the overview is drawn from the samples") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  const std::filesystem::path dir(views::test::tempDir("clip_view_long"));
  const std::filesystem::path wav = dir / "long.wav";
  std::vector<std::vector<float>> ch(1, std::vector<float>(960'000));  // 20 s
  for (size_t i = 0; i < ch[0].size(); ++i) ch[0][i] = 0.6f * std::sin(static_cast<float>(i % 480) * 0.0130899694f);
  REQUIRE(media::writeWav(wav, ch, 48000).ok());
  const std::u8string w8 = wav.generic_u8string();
  doc::SampleRef s;
  s.path.assign(reinterpret_cast<const char*>(w8.data()), w8.size());
  const auto ident = doc::fileIdentity(s.path);
  REQUIRE(ident.ok());
  s.id = f.ctx.store().ids().sample();
  s.size = ident->size;
  s.contentHash = ident->hash;
  s.frames = static_cast<int64_t>(ch[0].size());
  s.rate = 48000.0;
  s.channels = 1;
  s.displayName = "long";
  REQUIRE(f.ctx.store().dispatch(doc::AddSample{s}).ok());
  const auto show = [&](std::vector<doc::WarpMarker> markers) {
    doc::AudioClip c = f.clip();
    c.sample = s.id;
    c.warp = doc::AudioWarp::Beats;
    c.sourceBpm = 120.0;
    c.markers = std::move(markers);
    REQUIRE(f.ctx.store().dispatch(doc::SetAudioClip{f.beat, std::make_shared<const doc::AudioClip>(std::move(c))}).ok());
    f.d.tree().layoutNow();
    f.d.step();
    const double fpp = static_cast<double>(s.frames) / f.view().sampleRect().w;
    REQUIRE(fpp > 512.0);  // on average the overview is fine enough
    auto img = f.d.render();
    REQUIRE(img.ok());
    return f.view().sampleView().signal;  // (of the widest part: a piece, cut where the clip's four beats end)
  };
  // At one speed all along: 40 beats of 24000 frames.
  CHECK(show({{0.0, 0}, {960'000.0, 40 * kPpq}}).level >= 0);
  // The second beat pulled over 60, the others as they were: 24000 frames over more than half of the view. (Over 40 its
  // part past the four beats was a little narrower than the 38 beats behind it, which rightly come from the overview.)
  const WaveformStats st = show({{0.0, 0}, {24'000.0, kPpq}, {48'000.0, 61 * kPpq}, {960'000.0, 99 * kPpq}});
  CHECK(st.columns > 200);
  CHECK(st.level == -1);
}
