// AF.5: the icon of a track's render (common/render_mark.h) in the track header and the mixer strip, through a real shell:
// what it shows, that it never moves nor moves anything, when frames are drawn, its tooltip and clicks, frozen by hand, and
// a golden with every state.
#include <doctest/doctest.h>

#include <algorithm>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/common/render_mark.h"
#include "../ui/golden_check.h"
#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "pq/graph/types.h"
#include "pq/ui/controls.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/shell/shell.h"
#include "pq/views/track_renders.h"
#include "pq/views/view_context.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using G = RenderMark::Glyph;
using S = TrackRender::State;

namespace {

struct Fx {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d;
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  TrackRenders::States states;

  explicit Fx(uint32_t height = 800) : d{1280, height} {
    REQUIRE(ctx.openProject(views::test::fixtureDir("mixer")).ok());
    ctx.setShelved(kNothingShelved);  // SV.1: the mixer view's strips; the picture has the status bar's Device button
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    REQUIRE(arr != nullptr);
    d.tree().layoutNow();
    settle();
  }
  ~Fx() { d.tree().setRoot(std::make_unique<Widget>()); }
  void settle() { d.advance(1.0); }

  doc::TrackId id(std::string_view name) const {
    doc::TrackId found;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (!found.valid() && t.name == name) found = t.id;
    });
    REQUIRE_MESSAGE(found.valid(), name);
    return found;
  }
  void set(std::string_view name, S state, uint8_t percent = 0, std::string why = {}) {
    const uint32_t t = id(name).value;
    std::erase_if(states, [&](const auto& e) { return e.first == t; });
    if (state != S::None) states.emplace_back(t, TrackRender{state, percent, std::move(why)});
    std::sort(states.begin(), states.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    ctx.renders()->set(states);
  }
  TrackHeader& header(std::string_view name) {
    TrackHeader* h = arr->header(id(name));
    REQUIRE(h != nullptr);
    return *h;
  }
  RenderMark& mark(std::string_view name) {
    auto* m = dynamic_cast<RenderMark*>(header(name).find("render-mark"));
    REQUIRE(m != nullptr);
    return *m;
  }
  // Every widget of a header but the icon, with its place.
  std::vector<std::pair<const Widget*, IRect>> places(std::string_view name) {
    d.tree().layoutNow();
    std::vector<std::pair<const Widget*, IRect>> out;
    const auto walk = [&](const auto& self, const Widget& w) -> void {
      for (size_t i = 0; i < w.childCount(); ++i) {
        const Widget& c = w.child(i);
        if (dynamic_cast<const RenderMark*>(&c) != nullptr || dynamic_cast<const RenderReason*>(&c) != nullptr) continue;
        if (c.visible()) out.emplace_back(&c, c.rect());
        self(self, c);
      }
    };
    walk(walk, header(name));
    return out;
  }
  uint64_t frames(double seconds) {
    const uint64_t n = d.framesDrawn();
    d.advance(seconds);
    return d.framesDrawn() - n;
  }
};

const std::pair<S, G> kAll[] = {{S::Waiting, G::Waiting}, {S::Rendering, G::Filling}, {S::Ready, G::Ready},
                                {S::Playing, G::Playing}, {S::Failed, G::Failed},     {S::None, G::None}};

}  // namespace

TEST_CASE("render mark: one place in every state, also in a low row and with the lanes toggle; no control moves or is covered") {
  Fx f;
  for (const float height : {68.0f, 60.0f, 20.0f}) {
    CAPTURE(height);
    if (height < 60.0f) {  // a row with sends is no lower than 60 (ArrangementView::rowHeights): without returns there are none
      const auto e = doc::ops::deleteTracks(*f.ctx.doc(), std::vector{f.id("A Reverb"), f.id("B Delay")});
      REQUIRE(e.ok());
      REQUIRE(f.ctx.store().dispatch(e->command).ok());
    }
    f.arr->setTrackHeight(f.id("Bass"), height);
    f.settle();
    REQUIRE(f.arr->trackHeight(f.id("Bass")) == height);
    REQUIRE(f.header("Bass").rect().h == static_cast<int32_t>(height));
    const auto before = f.places("Bass");
    const IRect at = f.header("Bass").renderMarkRect();
    REQUIRE_FALSE(at.empty());
    CHECK(f.header("Bass").titleRect().contains({static_cast<float>(at.x), static_cast<float>(at.y)}));
    for (const auto& [state, glyph] : kAll) {
      f.set("Bass", state, 40, "why");
      CHECK(f.mark("Bass").glyph() == glyph);
      CHECK(f.places("Bass") == before);
      CHECK(f.mark("Bass").rect() == at);
    }
    for (const auto& [w, r] : before)
      if (dynamic_cast<const Control*>(w) != nullptr) CHECK_MESSAGE(intersect(r, at).empty(), w->name());
    f.arr->automation().setMode(true);  // the lanes toggle comes
    f.settle();
    REQUIRE(f.header("Bass").lanesToggle().visible());
    CHECK(f.header("Bass").renderMarkRect() == at);
    CHECK(intersect(f.header("Bass").lanesToggle().rect(), at).empty());
    f.arr->automation().setMode(false);
    f.settle();
  }
}

TEST_CASE("render mark: frames only while it turns, ten a second and its rectangle; none idle, folded away or hidden") {
  Fx f;
  CHECK(f.frames(3.0) == 0);
  for (const auto& [state, glyph] : kAll) {
    CAPTURE(static_cast<int>(state));
    f.set("Piano", state, 40, "why");
    CHECK(f.frames(0.5) >= 1);
    CHECK(f.frames(3.0) == 0);  // also waiting, and a ring that does not get on
  }
  f.set("Piano", S::Rendering, 40);
  f.settle();
  f.set("Piano", S::Rendering, 41);  // no step of the ring: the tooltip only
  CHECK(f.frames(0.5) == 0);
  CHECK(f.mark("Piano").tooltip().find("41 %") != std::string_view::npos);
  f.set("Piano", S::Rendering, 90);
  CHECK(f.frames(0.5) == 1);
  // Turning.
  f.set("Piano", S::Rendering, TrackRender::kUnknown);
  CHECK(f.mark("Piano").glyph() == G::Turning);
  f.d.advance(0.5);
  const uint64_t turning = f.frames(3.0);
  CHECK(turning >= 27);
  CHECK(turning <= 31);
  const IRect at = f.mark("Piano").rect();
  bool damaged = false;
  for (int k = 0; k < 40 && !damaged; ++k) {
    f.d.tree().setNow(f.d.now() + 0.01 * k);
    f.d.tree().update(f.d.now() + 0.01 * k);
    IRect rects[Damage::kMaxRects];
    int64_t area = 0;
    if (f.d.tree().damageRects(rects, area) == 0) continue;
    damaged = true;
    CHECK(area <= static_cast<int64_t>(at.w + 4) * (at.h + 4));
  }
  CHECK(damaged);
  // Its group folded: no header, no frames; unfolded it turns again.
  f.settle();
  f.arr->toggleFold(f.id("Keys"));
  f.settle();
  CHECK(f.frames(3.0) == 0);
  f.arr->toggleFold(f.id("Keys"));
  f.settle();
  CHECK(f.frames(3.0) >= 27);
  // The window minimised.
  f.d.tree().setPresented(false);
  f.settle();
  CHECK(f.frames(3.0) == 0);
  f.d.tree().setPresented(true);
  f.settle();
  CHECK(f.frames(3.0) >= 27);
}

TEST_CASE("render mark: one icon asks for the progress while something is under way, none when it is over or off screen") {
  Fx f;
  int asked = 0;
  f.ctx.renders()->setRefresh([&] { ++asked; });
  f.settle();
  CHECK(asked == 0);
  f.set("Bass", S::Waiting);
  f.set("Piano", S::Waiting);
  f.d.advance(3.0);
  CHECK(asked >= 4);
  CHECK(asked <= 7);  // twice a second, not once per icon
  asked = 0;
  f.set("Bass", S::Playing);
  f.set("Piano", S::Rendering, 10);
  f.d.advance(3.0);
  CHECK(asked >= 11);  // the other one took over
  CHECK(asked <= 16);
  f.set("Piano", S::Failed, 0, "why");
  f.settle();
  asked = 0;
  f.d.advance(3.0);
  CHECK(asked == 0);
  f.set("Bass", S::Waiting);
  f.d.tree().setPresented(false);
  f.settle();
  asked = 0;
  f.d.advance(3.0);
  CHECK(asked == 0);
}

TEST_CASE("render mark: its tooltip under the pointer says what happens and why; a click there selects the track") {
  Fx f;
  OverlayLayer* layer = OverlayLayer::of(*f.arr);
  REQUIRE(layer != nullptr);
  const auto tip = [&] {
    f.d.leave();
    f.d.step();
    const IRect r = f.mark("Bass").rect();
    f.d.move({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    f.d.advance(1.0);
    return std::string(layer->tooltipText());
  };
  CHECK(tip().empty());  // it plays live: nothing to say
  f.set("Bass", S::Waiting);
  CHECK(tip().find("Waiting") != std::string::npos);
  f.set("Bass", S::Rendering, 42);
  CHECK(tip().find("42 %") != std::string::npos);
  f.set("Bass", S::Ready);
  CHECK(tip().find("playing live right now") != std::string::npos);
  f.set("Bass", S::Playing);
  CHECK(tip().find("its recording plays instead") != std::string::npos);
  f.set("Bass", S::Failed, 0, "freeze: the disk is full");
  CHECK(tip() == "Could not be flattened, it plays live: the disk is full");
  CHECK(f.header("Bass").tooltip().empty());  // at the icon only
  const IRect r = f.mark("Bass").rect();
  f.d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
  f.d.step();
  CHECK(f.ctx.selectedTrack() == f.id("Bass"));
}

TEST_CASE("render mark: a heavy track that is never flattened says why in its title's tooltip, without an icon or a frame") {
  Fx f;
  OverlayLayer* layer = OverlayLayer::of(*f.arr);
  REQUIRE(layer != nullptr);
  const auto middle = [&] {  // of the title, on the name
    const IRect t = f.header("Bass").titleRect();
    return Vec2{static_cast<float>(t.x) + 0.5f * static_cast<float>(t.w), static_cast<float>(t.y) + 0.5f * static_cast<float>(t.h)};
  };
  const auto tip = [&] {
    f.d.leave();
    f.d.step();
    f.d.move(middle());
    f.d.advance(1.0);
    return std::string(layer->tooltipText());
  };
  CHECK(tip().empty());
  f.d.leave();
  f.settle();
  const uint64_t drawn = f.d.framesDrawn();
  f.set("Bass", S::Never, 0, "it uses a plugin");
  f.settle();
  CHECK(f.d.framesDrawn() == drawn);
  CHECK(f.mark("Bass").glyph() == G::None);
  CHECK(tip() == "Not flattened: it uses a plugin");
  f.d.click(middle());
  f.d.step();
  CHECK(f.ctx.selectedTrack() == f.id("Bass"));
  f.set("Bass", S::None);
  CHECK(tip().empty());
}

TEST_CASE("render mark: the reason over the title leaves the fold triangle and the lanes toggle their clicks") {
  Fx f;
  const auto click = [&](const Control& c) {
    REQUIRE(c.visible());
    const IRect r = c.rect();
    f.d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    f.settle();
  };
  f.set("Drums", S::Never, 0, "why");
  f.set("Keys", S::Never, 0, "why");
  f.arr->automation().setMode(true);
  f.settle();
  const size_t lanes = f.arr->laneRows().size();
  click(f.header("Drums").lanesToggle());
  CHECK(f.arr->laneRows().size() != lanes);
  click(f.header("Drums").lanesToggle());
  CHECK(f.arr->laneRows().size() == lanes);
  REQUIRE(f.arr->header(f.id("Piano")) != nullptr);
  click(f.header("Keys").foldButton());
  CHECK(f.arr->header(f.id("Piano")) == nullptr);
  click(f.header("Keys").foldButton());
  CHECK(f.arr->header(f.id("Piano")) != nullptr);
}

TEST_CASE("render mark: freezing by hand uses the same icon at the same place, waiting and filling; it wins over the other") {
  Fx f;
  FreezeView now;
  uint64_t gen = 1;
  f.ctx.setFreezeSource({[&] { return gen; }, [&](doc::TrackId) { return now; }, [](doc::TrackId) { return graph::kNone; }});
  const IRect at = f.header("Bass").renderMarkRect();
  f.set("Bass", S::Playing);
  REQUIRE(f.ctx.store().dispatch(doc::SetTrackFrozen{f.id("Bass"), true}).ok());
  const auto show = [&](FreezeView v) {
    now = std::move(v);
    ++gen;
    (void)f.ctx.pollFreeze();
    f.d.step();
  };
  show({FreezeView::State::Rendering, 0.0f, {}, true});
  CHECK(f.mark("Bass").glyph() == G::Waiting);
  show({FreezeView::State::Rendering, 0.1f, {}, false});
  CHECK(f.mark("Bass").glyph() == G::Filling);
  const uint32_t step = f.mark("Bass").step();
  show({FreezeView::State::Rendering, 0.8f, {}, false});
  CHECK(f.mark("Bass").step() > step);
  CHECK(f.header("Bass").tooltip().find("80 %") != std::string_view::npos);
  show({FreezeView::State::Failed, 0.0f, "disk full", false});
  CHECK(f.mark("Bass").glyph() == G::Failed);
  show({FreezeView::State::Ready, 1.0f, {}, false});
  CHECK(f.mark("Bass").glyph() == G::Playing);
  CHECK(f.header("Bass").freezeBadgeRect() == at);
  CHECK(f.frames(2.0) == 0);
}

TEST_CASE("render mark: the mixer strip shows the same, in its title; the strip's controls stay where they are") {
  Fx f;
  MixerView* mixer = findMixer(*f.shell);
  REQUIRE(mixer != nullptr);
  mixer->setShown(true);
  f.settle();
  MixerStrip* strip = mixer->strip(f.id("Bass"));
  REQUIRE(strip != nullptr);
  auto* mark = dynamic_cast<RenderMark*>(strip->find("render-mark"));
  REQUIRE(mark != nullptr);
  const IRect at = mark->rect();
  REQUIRE_FALSE(at.empty());
  CHECK(at.bottom() <= strip->rect().y + 20);
  CHECK(at.right() <= strip->rect().right());
  for (const auto& [state, glyph] : kAll) {
    f.set("Bass", state, 40, "why");
    f.settle();
    CHECK(mark->glyph() == glyph);
    CHECK(mark->rect() == at);
  }
  f.set("Bass", S::Rendering, TrackRender::kUnknown);
  f.settle();
  CHECK(f.frames(3.0) >= 27);
  MixerStrip* group = mixer->strip(f.id("Keys"));
  REQUIRE(group != nullptr);
  CHECK(group->find("render-mark") == nullptr);
}

TEST_CASE("render mark: drawn in every theme: the full snowflake stands out, the faint one too, and they differ") {
  Fx f;
  REQUIRE(f.d.enableGpu().ok());
  f.set("Bass", S::Playing);
  f.set("Drums", S::Ready);
  for (const ThemePreset& p : themePresets()) {
    CAPTURE(std::string(p.id));
    auto th = loadThemeChoice(p.id, {});
    REQUIRE_MESSAGE(th.ok(), (th.ok() ? "" : th.error().message));
    for (const Rgba badge : {th->track.frozen, th->code.error}) CHECK(contrastRatio(textOn(*th, badge), badge) >= 4.5);
    for (uint32_t rgb = 0; rgb < 0x1000000; rgb += 0x0B1D35) {  // any track colour
      CAPTURE(rgb);
      const Rgba fill = hex(rgb), ink = textOn(*th, fill), faint = RenderMark::faintInk(ink, fill);
      CHECK(contrastRatio(faint, fill) >= 3.0);
      CHECK(contrastRatio(ink, fill) >= 1.3 * contrastRatio(faint, fill));
    }
    REQUIRE(f.d.setTheme(std::make_shared<const Theme>(std::move(*th))).ok());
    f.settle();
    auto img = f.d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    // The strongest pixel of the icon against the title beside it.
    const auto drawn = [&](std::string_view name) {
      const IRect r = f.mark(name).rect();
      const auto at = [&](int32_t x, int32_t y) {
        const uint8_t* c = img->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        return rgba(c[0], c[1], c[2]);
      };
      const Rgba title = at(r.x - 1, r.y + r.h / 2);
      double most = 1.0;
      for (int32_t y = r.y; y < r.bottom(); ++y)
        for (int32_t x = r.x; x < r.right(); ++x) most = std::max(most, contrastRatio(at(x, y), title));
      return most;
    };
    const double full = drawn("Bass"), faint = drawn("Drums");
    CHECK(faint >= 3.0);
    CHECK(faint <= 3.6);
    CHECK(full >= 1.3 * faint);
  }
}

// Top to bottom: one track per state, a frozen one that waits, one that fills and one that is done, a group's member.
// The rows have sends, so they are 60 high at least: the window is as tall as they need.
TEST_CASE("render: render-marks: every state in the headers matches the golden image") {
  const std::pair<const char*, TrackRender> rows[] = {
      {"Waiting", {S::Waiting, 0, {}}},   {"Filling 40 %", {S::Rendering, 40, {}}}, {"Turning", {S::Rendering, TrackRender::kUnknown, {}}},
      {"Ready", {S::Ready, 0, {}}},       {"Playing", {S::Playing, 0, {}}},         {"Failed", {S::Failed, 0, "why"}},
      {"Playing, a name too long for its title", {S::Playing, 0, {}}}, {"Frozen waits", {}}, {"Frozen 70 %", {}}, {"Frozen", {}}};
  Fx f(static_cast<uint32_t>(700 + 60 * std::size(rows)));
  doc::DocumentStore& store = f.ctx.store();
  doc::TrackId after = f.id("Drums");
  std::vector<doc::TrackId> made;
  for (const auto& [name, state] : rows) {
    const auto e = doc::ops::createTrack(*store.current(), store.ids(), doc::TrackKind::Midi, after, name);
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    made.push_back(after = e->tracks.at(0));
    if (state.state != S::None) f.set(name, state.state, state.percent, state.why);
    f.arr->setTrackHeight(after, 60.0f);
  }
  f.set("Piano", S::Playing);
  const std::vector<doc::TrackId> frozen(made.end() - 3, made.end());
  f.ctx.setFreezeSource({[] { return uint64_t{1}; },
                         [&](doc::TrackId t) {
                           if (t == frozen[0]) return FreezeView{FreezeView::State::Rendering, 0.0f, {}, true};
                           if (t == frozen[1]) return FreezeView{FreezeView::State::Rendering, 0.7f, {}, false};
                           return FreezeView{FreezeView::State::Ready, 1.0f, {}, false};
                         },
                         [](doc::TrackId) { return graph::kNone; }});
  REQUIRE(f.ctx.setTracksFrozen(frozen, true));
  (void)f.ctx.pollFreeze();
  f.ctx.setStatus({});
  f.d.tree().layoutNow();
  made.push_back(f.id("Piano"));
  for (const doc::TrackId t : made) {  // none is cut off, by the window or by the returns below
    TrackHeader* h = f.arr->header(t);
    REQUIRE(h != nullptr);
    CAPTURE(h->rect().bottom());
    REQUIRE(f.d.tree().shownPart(*h, h->rect()) == h->rect());
  }
  auto img = f.d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/render-marks.png");
  if (!ref) (void)writePng("render-marks.actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff diff;
  CHECK(pq::ui::test::matchesGolden("render-marks", *img, *ref, true, &diff));
}
