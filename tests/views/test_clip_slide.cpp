// BR25.D (ticket 2026-12-23_23-33-20: "Ctrl shift clicking on a sample and dragging should scrub it through the timeline that it's a
// part of if it's displaying a shorter segment of the sample"): Live's Ctrl + Shift-drag on a clip's body, through the window's
// dispatch: what the clip plays moves with the pointer under bounds that stay, by grid steps, with Alt too to the tick; every
// selected clip with it, notes and audio, one undo step on release and nothing in the document before; Esc puts it back; a
// click is Ctrl's. While dragging the lanes show what the release leaves.

#include <doctest/doctest.h>

#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
#include <tuple>

#include "pq/core/time.h"
#include "pq/document/commands.h"
#include "pq/document/edit_clips.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr Ticks kBar = kTicksPerWhole;
constexpr double kPxPerBar = 200.0;  // the grid's cell: an eighth, 25 px
constexpr Ticks kCell = kBar / 8;
constexpr Mods kSlide = mod::kCtrl | mod::kShift;

struct Fixture {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 900};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  Fixture() {
    REQUIRE(ctx.openProject(views::test::fixtureDir("audio")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    REQUIRE(arr != nullptr);
    ViewPrefs p = ctx.viewPrefs();
    p.sampleWindow = false;  // (it opens over the lanes for a selected audio clip)
    ctx.setViewPrefs(p);
    arr->setTimeView(-0.2 * static_cast<double>(kBar), kPxPerBar / static_cast<double>(kBar));
    d.tree().layoutNow();
    d.step();
  }
  ~Fixture() { d.tree().setRoot(std::make_unique<Widget>()); }

  doc::ClipRef clip(std::string_view name, size_t i) const {
    doc::ClipRef r{};
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (!r.clip.valid() && t.name == name && i < t.clips.size()) r = {t.id, t.clips[i].id};
    });
    REQUIRE_MESSAGE(r.clip.valid(), std::string(name));
    return r;
  }
  const doc::ClipSlot& slot(const doc::ClipRef& r) const {
    const doc::Track* t = doc::findTrackPtr(*ctx.doc(), r.track);
    REQUIRE(t != nullptr);
    const int32_t i = doc::findClipIndex(*t, r.clip);
    REQUIRE(i >= 0);
    return t->clips[static_cast<size_t>(i)];
  }
  size_t history() const { return ctx.store().history().cursor(); }
  bool selected(const doc::ClipRef& r) const {
    for (const doc::ClipRef& s : arr->selection().clips)
      if (s.clip == r.clip) return true;
    return false;
  }
  // In the clip's body, `dt` ticks into it.
  Vec2 body(const doc::ClipRef& r, Ticks dt) {
    const IRect box = arr->clipRect(r);
    REQUIRE_FALSE(box.empty());
    return {std::round(arr->xOfTick(static_cast<double>(slot(r).start() + dt))) + 0.5f, static_cast<float>(box.y + box.h * 2 / 3) + 0.5f};
  }
  void grab(Vec2 p, float dx, Mods m) {  // pressed at p and moved, not let go
    d.move(p, m);
    d.down(p, PointerButton::Left, m);
    d.move({p.x + 0.5f * dx, p.y}, m);
    d.move({p.x + dx, p.y}, m);
  }
  Image shot() {
    auto img = d.render();
    REQUIRE(img.ok());
    return std::move(*img);
  }
};

// The part of the pixels in `r` that differ between two pictures.
double differing(const Image& a, const Image& b, const IRect& r) {
  int n = 0;
  for (int32_t y = r.y; y < r.bottom(); ++y)
    for (int32_t x = r.x; x < r.right(); ++x) {
      const uint8_t* p = a.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
      const uint8_t* q = b.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
      n += std::abs(int(p[0]) - int(q[0])) + std::abs(int(p[1]) - int(q[1])) + std::abs(int(p[2]) - int(q[2])) > 60 ? 1 : 0;
    }
  return static_cast<double>(n) / (static_cast<double>(r.w) * static_cast<double>(r.h));
}

}  // namespace

TEST_CASE("clip slide (real dispatch): notes move with the pointer by grid steps, with Alt to the tick; bounds stay; one undo step on release") {
  Fixture f;
  const doc::ClipRef keys = f.clip("Keys", 0);
  const doc::NoteClip c0 = *f.slot(keys).clip;
  const size_t h = f.history();
  const doc::Snapshot before = f.ctx.doc();
  const Vec2 p = f.body(keys, kBar / 2);
  f.grab(p, 60.0f, kSlide);  // 2.4 cells
  CHECK(f.ctx.doc() == before);  // the document follows on release
  f.d.up({p.x + 60.0f, p.y}, PointerButton::Left, kSlide);
  CHECK(f.history() == h + 1);
  CHECK(f.slot(keys).clip->contentStart == c0.contentStart - 2 * kCell);
  CHECK(f.slot(keys).clip->start == c0.start);
  CHECK(f.slot(keys).clip->length == c0.length);
  CHECK(f.selected(keys));
  // Off the grid, the other way.
  f.grab(p, -31.0f, kSlide | mod::kAlt);
  f.d.up({p.x - 31.0f, p.y}, PointerButton::Left, kSlide | mod::kAlt);
  CHECK(f.history() == h + 2);
  CHECK(static_cast<double>(f.slot(keys).clip->contentStart - (c0.contentStart - 2 * kCell)) ==
        doctest::Approx(31.0 / kPxPerBar * static_cast<double>(kBar)).epsilon(1e-3));
  REQUIRE(f.ctx.undo());
  REQUIRE(f.ctx.undo());
  CHECK(f.slot(keys).clip->contentStart == c0.contentStart);
  // Esc: as it was; so does a drag there and back.
  f.grab(p, 80.0f, kSlide);
  (void)f.d.press("Escape");
  f.d.up({p.x + 80.0f, p.y}, PointerButton::Left, kSlide);
  CHECK(f.history() == h);
  f.grab(p, 80.0f, kSlide);
  f.d.move(p, kSlide);
  f.d.up(p, PointerButton::Left, kSlide);
  CHECK(f.history() == h);
  CHECK(f.slot(keys).clip->contentStart == c0.contentStart);
}

TEST_CASE("clip slide (real dispatch): audio plays earlier parts of its file as it is pulled to the right (reversed: later ones), as far as it goes; "
          "one that shows all of its file stays") {
  Fixture f;
  const doc::ClipRef rev = f.clip("Drums", 2), whole = f.clip("Drums", 0);
  REQUIRE(f.slot(rev).audio->reverse);
  // 1 s at +7 semitones out of 2 s, from the file's start, backwards: to the right there is room, to the left none.
  const doc::AudioClip c0 = *f.slot(rev).audio;
  REQUIRE(c0.contentStartFrame == 0.0);
  const Vec2 p = f.body(rev, kBar / 4);
  const size_t h = f.history();
  f.d.click(p);
  f.grab(p, -50.0f, kSlide);
  f.d.up({p.x - 50.0f, p.y}, PointerButton::Left, kSlide);
  CHECK(f.history() == h);
  CHECK(f.selected(rev));  // (a drag that could not go anywhere is no click)
  f.grab(p, 25.0f, kSlide);
  f.d.up({p.x + 25.0f, p.y}, PointerButton::Left, kSlide);
  CHECK(f.history() == h + 1);
  const doc::AudioClip& c1 = *f.slot(rev).audio;
  const double speed = 44100.0 * std::exp2(700.0 / 1200.0), cell = f.ctx.doc()->timeline->tempoMap.ticksToSeconds(kCell);
  CHECK(c1.contentStartFrame == doctest::Approx(cell * speed).epsilon(1e-6));
  CHECK(c1.start == c0.start);
  CHECK(c1.length == c0.length);
  CHECK(c1.seconds == c0.seconds);
  f.grab(p, 90.0f, kSlide);  // to the file's end
  f.d.up({p.x + 90.0f, p.y}, PointerButton::Left, kSlide);
  CHECK(f.slot(rev).audio->contentStartFrame == doctest::Approx(88200.0 - speed * c0.seconds).epsilon(1e-6));
  // All of the file in view: nothing to slide, and the status line says so.
  const size_t h2 = f.history();
  const Vec2 q = f.body(whole, kBar / 2);
  f.grab(q, 60.0f, kSlide);
  CHECK(f.ctx.status().find("nothing to slide") != std::string::npos);
  f.d.up({q.x + 60.0f, q.y}, PointerButton::Left, kSlide);
  CHECK(f.history() == h2);
}

TEST_CASE("clip slide (real dispatch): every selected clip slides, one undo step; a clip outside the selection is taken alone; Ctrl + Shift + click "
          "toggles; edges and handles in the body slide too") {
  Fixture f;
  const doc::ClipRef keys = f.clip("Keys", 0), vox = f.clip("Vox", 0), rev = f.clip("Drums", 2);
  const Ticks vox0 = f.slot(vox).audio->contentStart, keys0 = f.slot(keys).clip->contentStart;
  const size_t h = f.history();
  f.d.click(f.body(keys, kBar / 2));
  f.d.click(f.body(vox, kBar), kSlide);  // a click: into the selection
  CHECK(f.selected(keys));
  CHECK(f.selected(vox));
  Vec2 p = f.body(vox, kBar);
  f.grab(p, 50.0f, kSlide);
  f.d.up({p.x + 50.0f, p.y}, PointerButton::Left, kSlide);
  CHECK(f.history() == h + 1);
  CHECK(f.slot(keys).clip->contentStart == keys0 - 2 * kCell);
  // Looped (content 0 to half a bar): round the loop.
  const doc::ClipLoop loop = f.slot(vox).audio->loop;
  REQUIRE(loop.enabled);
  const Ticks len = loop.end - loop.start;
  CHECK(f.slot(vox).audio->contentStart == loop.start + ((vox0 - loop.start - 2 * kCell) % len + len) % len);
  CHECK(f.selected(keys));
  CHECK(f.selected(vox));
  f.d.click(f.body(vox, kBar), kSlide);  // and out of it
  CHECK_FALSE(f.selected(vox));
  CHECK(f.selected(keys));
  // A click whose hand slips is a click: the clip joins the clips selected, or leaves them; nothing slides.
  const Vec2 v = f.body(vox, kBar);
  for (const bool in : {true, false}) {
    f.grab(v, 5.0f, kSlide);
    f.d.up({v.x + 5.0f, v.y}, PointerButton::Left, kSlide);
    CHECK(f.selected(vox) == in);
    CHECK(f.selected(keys));
    CHECK(f.history() == h + 1);
  }
  // Another clip pressed: that one alone, at its very edge too.
  const Ticks keys1 = f.slot(keys).clip->contentStart;
  const IRect box = f.arr->clipRect(rev);
  p = {static_cast<float>(box.x) + 2.5f, static_cast<float>(box.bottom()) - 8.5f};
  f.grab(p, 25.0f, kSlide);
  f.d.up({p.x + 25.0f, p.y}, PointerButton::Left, kSlide);
  CHECK(f.history() == h + 2);
  CHECK(f.arr->selection().clips.size() == 1);
  CHECK(f.selected(rev));
  CHECK(f.slot(rev).audio->contentStartFrame > 0.0);
  CHECK(f.slot(rev).start() == 5 * kBar / 2);
  CHECK(f.slot(keys).clip->contentStart == keys1);
}

TEST_CASE("clip slide (real dispatch): a frozen track's clip stays, and the drag says why") {
  Fixture f;
  const doc::ClipRef keys = f.clip("Keys", 0);
  REQUIRE(f.ctx.store().dispatch(doc::SetTrackFrozen{keys.track, true}).ok());
  f.d.tree().layoutNow();
  f.d.step();
  const doc::Snapshot before = f.ctx.doc();
  const Vec2 p = f.body(keys, kBar / 2);
  f.grab(p, 60.0f, kSlide);
  f.d.up({p.x + 60.0f, p.y}, PointerButton::Left, kSlide);
  CHECK(f.ctx.doc() == before);
  CHECK_FALSE(f.ctx.status().empty());
  f.grab(p, 5.0f, kSlide);  // slipped: a click, which the freeze does not keep from selecting
  const bool was = f.selected(keys);
  f.d.up({p.x + 5.0f, p.y}, PointerButton::Left, kSlide);
  CHECK(f.selected(keys) != was);
}

TEST_CASE("clip slide (real dispatch): while dragging the lanes show what the release leaves (notes, a looped clip, a reversed one)") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  for (const auto& [name, i, dx] : {std::tuple{"Keys", size_t{0}, 50.0f}, {"Vox", size_t{0}, 50.0f}, {"Drums", size_t{2}, 25.0f}}) {
    INFO(std::string(name));
    const doc::ClipRef r = f.clip(name, i);
    const Vec2 p = f.body(r, kBar / 4);
    f.d.click(p);  // selected, as the drag leaves it
    f.d.advance(1.0);
    f.d.step();
    const IRect box = f.arr->clipRect(r);
    const IRect in{box.x + 2, box.y + box.h / 3, box.w - 4, box.h - box.h / 3 - 3};
    const Image was = f.shot();
    f.grab(p, dx, kSlide);
    f.d.step();
    const Image during = f.shot();
    f.d.up({p.x + dx, p.y}, PointerButton::Left, kSlide);
    f.d.advance(1.0);
    f.d.step();
    const Image after = f.shot();
    const double moved = differing(was, during, in), settled = differing(during, after, in);  // (the release may draw a tile: its edges)
    CAPTURE(moved);
    CAPTURE(settled);
    CHECK(moved > 0.01);
    CHECK(settled < 0.25 * moved);
    REQUIRE(f.ctx.undo());
    f.d.advance(1.0);
    f.d.step();
    CHECK(differing(was, f.shot(), in) < 0.25 * moved);
    f.d.advance(1.0);
  }
}
