// The Visualizer's parts together: what one of them does to what another one shows. (Each by itself: the other test_visualizer_*.)
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/svf_design.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;

namespace {

// Drums (Kick, Snare), Bass and Pad, with the chains of the master and of Drums. The port's list follows the document at once, as
// VisualizerService's does when it is asked; `changed` comes when the test says so.
struct Whole : vtest::Stage {
  static constexpr uint32_t kChains = 1000;  // the numbers of their prints, away from the tracks'
  ViewContext::Subscription sub;
  VisualizerWindow* w = nullptr;
  doc::TrackId drums, kick, snare, bass, pad;
  Whole() : vtest::Stage(1100, 600) {
    drums = add("Drums", doc::TrackKind::Group), kick = add("Kick", doc::TrackKind::Audio, drums), snare = add("Snare", doc::TrackKind::Audio, drums);
    bass = add("Bass", doc::TrackKind::Audio), pad = add("Pad", doc::TrackKind::Audio);
    list();
    sub = ctx.subscribe([this](const doc::StoreEvent&) { list(); });
    w = &open({0.0f, 0.0f, 1000.0f, 420.0f});
    d.advance(0.1);
  }
  doc::TrackId add(const std::string& name, doc::TrackKind kind, doc::TrackId parent = {}) {
    doc::Track t = doc::makeTrack(ctx.store().ids().track(), kind, name);
    const doc::TrackId id = t.id;
    REQUIRE(ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), parent}).ok());
    return id;
  }
  void list() {
    port.list.clear();
    port.chains.clear();
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track* parent) {
      if (t.kind == doc::TrackKind::Master) return;
      VisualizerSource s;
      s.source = t.id.value, s.track = t.id, s.name = t.name, s.rgb = 0x8499F0;
      if (parent != nullptr) s.parent = parent->id;
      s.group = t.kind == doc::TrackKind::Group;
      s.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
      const doc::TrackId into = parent != nullptr ? parent->id : ctx.doc()->master->id;
      VisualizerChain& c = port.chains[into.value];
      c.track = into;
      c.before = kChains + 4 * into.value, c.after = c.before + 1, c.gain = c.before + 2, c.added = c.before + 3;
      c.paint = s.paint;
      c.members.push_back(s.source);
      port.list.push_back(std::move(s));
    });
  }
  size_t named(const std::string& n) const {
    const auto& items = w->legend().items();
    const auto it = std::find_if(items.begin(), items.end(), [&](const Legend::Item& i) { return i.name == n; });
    REQUIRE_MESSAGE(it != items.end(), n);
    return static_cast<size_t>(it - items.begin());
  }
  Vec2 name(const std::string& n) const { return vtest::centre(w->legend().itemRect(named(n))); }
  void press(const char* button) {
    const Widget* b = w->find(button);
    if (b == nullptr) b = w->tools().find(button);
    REQUIRE_MESSAGE(b != nullptr, button);
    d.click(vtest::centre(b->rect()));
  }
  // Beside the names, over nothing.
  Vec2 beside() const { return {static_cast<float>(w->legend().rect().right()) - 2.0f, vtest::centre(w->legend().rect()).y}; }
  size_t dimmed() const {
    const auto s = w->print().sources();
    return static_cast<size_t>(std::count_if(s.begin(), s.end(), [](const PrintPicture::Source& x) { return x.dimmed; }));
  }
  Vec2 at(double beat, double hz) const {
    return {w->print().xOfTick(beat * static_cast<double>(kPpq)), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))};
  }
  // What the picture does to a track's sound around `beat`: the furthest any row is from its own level, dB.
  double mostDb(size_t source, double beat) const {
    const RowGainPtr g = w->print().sources()[source].now;
    if (g == nullptr) return 0.0;
    alignas(32) std::array<float, kRows> f{};
    (void)g->over(beat * static_cast<double>(kPpq), beat * static_cast<double>(kPpq) + static_cast<double>(dsp::PrintStore::kColumnTicks), f.data());
    double most = 0.0;
    for (const float v : f) most = std::max(most, std::fabs(10.0 * std::log10(static_cast<double>(std::max(v, 1e-12f)))));
    return most;
  }
  bool summed() const { return w->soundToggle(VisualizerWindow::Sound::Summed).enabled(); }
};

}  // namespace

TEST_CASE("visualizer whole: a name that is pointed at while the names change lets go of the others") {
  for (const int what : {0, 1, 2}) {
    CAPTURE(what);
    Whole s;
    s.d.move(s.name("Bass"));
    REQUIRE(s.dimmed() == 2);
    // From the keyboard or a controller: the hand rests.
    if (what == 0) REQUIRE(s.ctx.store().dispatch(doc::RenameTrack{s.pad, "Strings"}).ok());
    if (what == 1) (void)s.add("Lead", doc::TrackKind::Audio);
    if (what == 2) REQUIRE(s.ctx.store().dispatch(doc::RemoveTrack{s.drums}).ok());
    s.port.changed();
    s.d.advance(0.1);
    s.d.move(s.beside());
    CHECK(s.dimmed() == 0);
    s.d.move({900.0f, 590.0f});  // (out of the window)
    CHECK(s.dimmed() == 0);
    // It is there again at the next name.
    s.d.move(s.name("Bass"));
    CHECK(s.dimmed() == s.w->drawn().size() - 1);
    s.d.move(s.beside());
    CHECK(s.dimmed() == 0);
  }
}

TEST_CASE("visualizer whole: with After off again there is the sum, also when what the chain adds was looked at") {
  Whole s;
  s.press("summed");
  s.press("after");
  const uint32_t chain = Whole::kChains + 4 * s.ctx.doc()->master->id.value;
  REQUIRE(s.w->print().picture().chain().sum == chain + 1);
  s.d.click(s.name("Added"));
  REQUIRE_FALSE(s.summed());  // (that is one sound)
  s.press("after");
  CHECK(s.w->drawn().size() == 3);
  CHECK(s.summed());
  CHECK(s.w->print().picture().chain().sum == chain);
}

TEST_CASE("visualizer whole: a track that was shown alone goes into a group: all is shown, and their sum") {
  Whole s;
  s.press("summed");
  s.d.click(s.name("Pad"));
  REQUIRE(s.w->drawn().size() == 1);
  REQUIRE_FALSE(s.summed());
  doc::Track g = doc::makeTrack(s.ctx.store().ids().track(), doc::TrackKind::Group, "Keys");
  REQUIRE(s.ctx.store().dispatch(doc::GroupTracks{{s.pad}, std::make_shared<const doc::Track>(std::move(g))}).ok());
  s.port.changed();
  CHECK(s.w->drawn().size() == 3);
  CHECK(s.summed());
  CHECK(s.w->print().picture().chain().sum == Whole::kChains + 4 * s.ctx.doc()->master->id.value);
}

TEST_CASE("visualizer whole: between two strokes that wait for their bands the picture is as it was") {
  Whole s;
  for (const VisualizerSource& v : s.port.list) vtest::print(s.port.store, v.source, 1, "Pad", 0.0, 16.0);
  s.w->print().setTimeView(0.0, s.w->print().plotRect().w / (16.0 * static_cast<double>(kPpq)));
  s.d.click(s.name("Bass"));
  s.press("eq-brush");
  s.w->brush().turnMs = 0.0;  // (neither is found while this looks)
  // One pass is 1 dB (VS.16; 0.9945 is measured there): none of the strokes is lost (0), nor do two of them add up (2).
  const auto onePass = [&](double beat) { return s.mostDb(0, beat) > 0.9 && s.mostDb(0, beat) < 1.1; };
  s.d.drag(s.at(2.0, 400.0), s.at(3.0, 900.0));
  CHECK(onePass(2.5));
  CHECK(s.mostDb(0, 8.0) == 0.0);
  s.d.drag(s.at(13.0, 400.0), s.at(14.0, 900.0));
  REQUIRE(s.w->brush().waiting() == 2);
  REQUIRE(s.w->print().sources().size() == 1);
  for (double beat = 5.0; beat < 11.0; beat += 0.5) {
    CAPTURE(beat);
    CHECK(onePass(2.5));  // (looked at in between, as the picture does)
    CHECK(onePass(13.5));
    CHECK(s.mostDb(0, beat) == 0.0);
  }
}

TEST_CASE("visualizer whole: a control of the strip that is held while the track is frozen: let go, nothing stays open") {
  for (const char* view : {"flat", "turned", "front"}) {
    CAPTURE(view);
    Whole s;
    s.d.click(s.name("Bass"));
    s.press("eq-line");
    const Vec2 middle = vtest::centre(s.w->print().plotRect());
    s.d.click(middle);
    s.port.changed();
    s.press(view);
    REQUIRE(doc::paintEqs(*s.ctx.doc(), s.bass).size() == 1);
    REQUIRE(s.w->lines().selected().valid());
    auto* strength = dynamic_cast<Fader*>(s.w->tools().find("strength"));
    REQUIRE(strength != nullptr);
    const Vec2 thumb = vtest::centre(strength->thumbRect());
    s.d.down(thumb);
    s.d.move({thumb.x + 12.0f, thumb.y});
    REQUIRE(s.ctx.store().inGesture());
    REQUIRE(s.ctx.store().dispatch(doc::SetTrackFrozen{s.bass, true}).ok());  // (its render is done just now)
    s.d.up({thumb.x + 12.0f, thumb.y});
    CHECK_FALSE(s.ctx.store().inGesture());
    s.port.changed();
    CHECK(s.ctx.store().canUndo());
  }
}

TEST_CASE("visualizer whole: drawn right after an undo that brings a track back, a line is on the track the tool names") {
  Whole s;
  REQUIRE(s.ctx.store().dispatch(doc::RemoveTrack{s.kick}).ok());
  s.port.changed();
  s.w->drawOn(s.snare, {});
  s.port.changed();
  s.d.advance(0.1);
  s.d.click(s.name("Snare"));
  REQUIRE(s.w->tools().mode() == PlotMode::EqLine);
  REQUIRE(s.w->target().track == s.snare);
  // Kick is there again, before Snare, and the pointer goes from the name into the picture: `changed` comes after that.
  REQUIRE(s.ctx.store().undo());
  REQUIRE(doc::findTrackPtr(*s.ctx.doc(), s.kick) != nullptr);
  s.d.click(vtest::centre(s.w->print().plotRect()));
  CHECK(s.w->target().track == s.snare);
  CHECK(doc::paintEqs(*s.ctx.doc(), s.snare).size() == 1);
  CHECK(doc::paintEqs(*s.ctx.doc(), s.kick).empty());
  // Then the window hears of it: the group shows two tracks, more than when the tool was taken, so it is put away.
  s.port.changed();
  CHECK(s.w->tools().mode() == PlotMode::Find);
  CHECK(s.w->print().tool() == nullptr);
  CHECK(s.w->legend().items().size() == 2);
}

namespace {
// Another view of the program, which has the keys.
struct Elsewhere : Widget {
  int keys = 0;
  Elsewhere() : Widget("elsewhere") { setFocusable(true), setHittable(false); }
  bool onKey(const KeyEvent& e) override { return e.down && e.key == key::kDelete && ++keys > 0; }
};
}  // namespace

TEST_CASE("visualizer whole: after a press on one of its buttons Delete is the selected line's, and Space and Ctrl+Z are the program's") {
  for (const bool from : {false, true})
    for (const std::string button : {"turned", "front", "flat", "marks", "summed", "after", "show-stereo"}) {
      CAPTURE(from);
      CAPTURE(button);
      Whole s;
      Keymap keys;
      REQUIRE(keys.bind("global", "Space", "transport.playStop").ok());
      REQUIRE(keys.bind("global", "Ctrl+Z", "edit.undo").ok());
      s.d.tree().setKeymap(&s.ctx.actions(), &keys);
      auto& other = s.d.tree().root()->add<Elsewhere>();
      s.d.click(s.name("Bass"));
      s.press("eq-line");
      s.d.click(vtest::centre(s.w->print().plotRect()));
      s.port.changed();
      const auto lines = [&] {
        const auto eqs = doc::paintEqs(*s.ctx.doc(), s.bass);
        return eqs.empty() ? size_t{0} : eqs[0].bands.size();
      };
      REQUIRE(lines() == 1);
      REQUIRE(s.w->lines().selected().valid());
      if (from) s.d.tree().setFocus(&other);  // (as after a click in the arrangement)
      s.press(button.c_str());
      s.d.advance(0.1);
      REQUIRE(s.w->lines().selected().valid());
      CHECK(s.d.press("Space") == KeyResult::Action);
      CHECK(s.ctx.playing());
      CHECK(s.d.press("Space") == KeyResult::Action);
      (void)s.d.press("Delete");
      CHECK(lines() == 0);
      CHECK(other.keys == 0);
      CHECK(s.d.press("Ctrl+Z") == KeyResult::Action);
      CHECK(lines() == 1);
    }
}

TEST_CASE("visualizer whole: a press on a tool takes the keys from the view that had them: Delete takes nothing away there") {
  for (const std::string button : {"find", "eq-line", "eq-brush"}) {
    CAPTURE(button);
    Whole s;
    auto& other = s.d.tree().root()->add<Elsewhere>();
    s.d.click(s.name("Bass"));
    s.d.tree().setFocus(&other);
    s.press(button.c_str());
    (void)s.d.press("Delete");
    CHECK(other.keys == 0);
  }
}

TEST_CASE("visualizer whole: what was played and had to be forgotten is not called not played yet") {
  vtest::Stage s(1280, 800, 1.0f, 3000000);  // (about 50 beats of one track in full, some 500 in the coarsest columns)
  s.stereo = true;
  s.track("One", 0xEF7B7B), s.track("Two", 0x4BB416), s.track("Three", 0x8499F0);
  constexpr auto kBeat = static_cast<double>(kPpq);
  dsp::SourceColumn c;
  c.power.fill(1e-3f);
  c.frames = 512.0, c.silent = false;
  const auto print = [&](uint32_t source, double from, double to) { s.port.store.write(source, from * kBeat, to * kBeat, 1, c), s.port.store.flush(source); };
  print(0, 0.0, 16.0);
  for (double beat = 100.0; beat < 1800.0; beat += 4.0) print(1, beat, beat + 4.0);
  REQUIRE(s.port.store.view().revision(0, 100) == 0);
  VisualizerWindow& w = s.open({0.0f, 0.0f, 1280.0f, 800.0f});
  s.d.advance(0.5);
  CHECK(w.stereo().empty() == StereoPane::Empty::GivenUp);
  s.ctx.setStartMarker(static_cast<Ticks>(40.0 * kBeat));
  s.d.advance(0.5);
  CHECK(w.stereo().empty() == StereoPane::Empty::NotPrinted);
  s.bars(w, 0, 16);
  s.d.step();
  const auto box = [&](double from, double to) {
    s.d.drag({w.print().xOfTick(from * kBeat), w.print().yOfRow(dsp::sourceRowOf(200.0f))}, {w.print().xOfTick(to * kBeat), w.print().yOfRow(dsp::sourceRowOf(5000.0f))}, 6, mod::kShift);
    s.d.advance(0.2);
  };
  const auto says = [&](std::string_view text) {
    return std::any_of(w.readout().remarks().begin(), w.readout().remarks().end(), [&](const std::string& r) { return r.find(text) != std::string::npos; });
  };
  box(2.0, 14.0);
  REQUIRE(w.readout().shares().missing == 1.0f);
  CHECK(w.readout().shares().gaveUp == 1.0f);
  CHECK(says("It was played"));
  CHECK_FALSE(says("Not played"));
  box(20.0, 32.0);  // there nothing ever was
  CHECK(w.readout().shares().gaveUp == 0.0f);
  CHECK(says("Not played yet"));
  // With one that is known there: which of the others were heard once, and which were not.
  print(2, 0.0, 16.0);
  s.port.changed();
  box(2.0, 14.0);
  CHECK(w.readout().shares().missing == 0.0f);
  CHECK(says("No longer in memory here, so not counted (play it again): One"));
  CHECK(says("Not heard here yet, so not counted: Two"));
}

TEST_CASE("visualizer whole: one of several is a lighter field in one frame, the tool in hand the only one that is orange") {
  Whole s;
  Image img = s.picture();
  const Theme* th = s.d.resources().theme;  // (there once it was drawn)
  REQUIRE(th != nullptr);
  const auto toggle = [&](const char* name) {
    const Widget* b = s.w->find(name);
    if (b == nullptr) b = s.w->tools().find(name);
    REQUIRE(b != nullptr);
    return dynamic_cast<const Toggle*>(b);
  };
  // The ground of a button: beside its text, inside the frame.
  const auto ground = [&](const char* name) {
    const IRect r = toggle(name)->rect();
    const uint8_t* p = img.pixel(static_cast<uint32_t>(r.x + 3), static_cast<uint32_t>(r.y + r.h / 2));
    return rgba(p[0], p[1], p[2]);
  };
  const auto looks = [&](std::initializer_list<const char*> choices, const char* tool) {
    s.d.leave();
    img = s.picture();
    for (const char* n : choices) {
      CAPTURE(n);
      CHECK(ground(n) == (toggle(n)->on() ? th->surface.raised : th->control.fill));
    }
    for (const char* n : {"find", "eq-line", "eq-brush"}) {
      CAPTURE(n);
      CHECK(ground(n) == (std::string(n) == tool ? th->accent.activator : th->control.fill));
    }
  };
  looks({"show-stereo", "show-spectrogram", "flat", "turned", "front", "find-brush", "find-region"}, "find");
  s.d.click(vtest::centre(toggle("eq-brush")->rect()));
  s.d.advance(0.1);
  s.d.click(vtest::centre(toggle("boost")->rect()));
  looks({"show-stereo", "show-spectrogram", "flat", "turned", "front", "static", "dynamic", "cut", "boost", "erase"}, "eq-brush");
  // Beside a High Pass there is neither Cut nor Boost: Erase is switched on and off by itself, and looks like it.
  PaintSettings to = s.w->tools().settings();
  for (const uint32_t shape : {static_cast<uint32_t>(dsp::SvfMode::Highpass), PaintSettings{}.shape}) {
    CAPTURE(shape);
    to.shape = shape;
    s.w->tools().setSettings(to);
    s.d.advance(0.1);
    const bool alone = shape != PaintSettings{}.shape;
    REQUIRE(toggle("cut")->visible() == !alone);
    for (const bool on : {true, false}) {
      s.d.click(vtest::centre(toggle(on || alone ? "erase" : "boost")->rect()));
      s.d.leave();
      img = s.picture();
      REQUIRE(toggle("erase")->on() == on);
      CHECK(ground("erase") == (!on ? th->control.fill : alone ? th->accent.activator : th->surface.raised));
    }
  }
  // They touch: there is no gap in which a click does nothing.
  const std::vector<std::vector<const char*>> frames{{"find", "eq-line", "eq-brush"}, {"static", "dynamic"}, {"cut", "boost", "erase"}, {"show-stereo", "show-spectrogram"}, {"flat", "turned", "front"}, {"find-brush", "find-region"}};
  for (const auto& f : frames)
    for (size_t i = 1; i < f.size(); ++i) CHECK(toggle(f[i])->rect().x == toggle(f[i - 1])->rect().right());
  // Only what changed is painted again, and it is as if all were.
  s.d.click(vtest::centre(toggle("eq-line")->rect()));
  s.d.leave();
  const Image part = s.picture();
  s.w->markDirty();
  const Image whole = s.picture();
  CHECK(part.rgba == whole.rgba);
}
