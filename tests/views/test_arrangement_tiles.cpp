// T3.8-fix1: arrangement clip previews through the tile atlas. Tiles draw exactly the pixels of the direct path
// (one rect per note run) at 1×, 1.5× and 2× UI scale, at near and far zoom, for muted (grey), selected, looped and
// deactivated content; partial repaints equal a full repaint while zooming (stale tiles stretched), after the zoom
// settles (tiles rebuilt), while scrolling and after a mute; tile memory stays at the atlas bound over zoom sweeps
// down to the minimum zoom, and every settled repaint draws every preview from its exact tile.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iterator>
#include <memory>
#include <ostream>
#include <span>
#include <string>
#include <vector>

#include "../document/groove_util.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/ui/image.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/renderer.h"
#include "pq/ui/scene_textures.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/tile_atlas.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "arrangement_fixture.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr const char* kArr = "main/body/top/track-area/arrangement";
namespace am = arrangement_metrics;

// A shell over a project, painted into offscreen targets through a real renderer (validation on).
struct Rig {
  std::unique_ptr<GpuContext> gpu;
  std::unique_ptr<Renderer> renderer;
  SceneTextures tex;
  PaintResources res, resNoTiles;
  FakeTransport port;
  ViewContext ctx{port};
  UiTree tree;
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  std::unique_ptr<OffscreenTarget> partial, full;
  DrawList dl;
  uint32_t w = 0, h = 0;
  double now = 0.0;
  uint64_t partialFrames = 0;

  Rig(uint32_t lw, uint32_t lh, float scale, const char* fixture) {
    GpuOptions o;
    o.validation = true;
    auto g = GpuContext::create(o);
    REQUIRE_MESSAGE(g.ok(), (g.ok() ? "" : g.error().message));
    gpu = std::move(*g);
    auto r = Renderer::create(*gpu, OffscreenTarget::kFormat, 1);
    REQUIRE(r.ok());
    renderer = std::move(*r);
    auto t = createSceneTextures(*renderer, UiScale(scale));
    REQUIRE(t.ok());
    tex = std::move(*t);
    res = paintResources(tex);
    resNoTiles = res;
    resNoTiles.tiles = nullptr;
    if (fixture) REQUIRE(ctx.openProject(views::test::fixtureDir(fixture)).ok());
    const UiScale s(scale);
    w = static_cast<uint32_t>(s.px(static_cast<float>(lw)));
    h = static_cast<uint32_t>(s.px(static_cast<float>(lh)));
    tree.setViewport(w, h, s);
    tree.setResources(&res);
  }
  void install() {
    auto sh = Shell::create(tree, ctx);
    REQUIRE(sh.ok());
    shell = std::move(*sh);
    tree.layoutNow();
    arr = dynamic_cast<ArrangementView*>(tree.find(kArr));
    REQUIRE(arr != nullptr);
    auto p = OffscreenTarget::create(*gpu, w, h, 1);
    auto f = OffscreenTarget::create(*gpu, w, h, 1);
    REQUIRE((p.ok() && f.ok()));
    partial = std::move(*p);
    full = std::move(*f);
  }
  // install() with a view scene's setup (pq/views/view_scenes.h) instead of the bare shell.
  void installScene(std::string_view scene) {
    auto sh = buildViewScene(scene, tree, ctx);
    REQUIRE_MESSAGE(sh.ok(), (sh.ok() ? "" : sh.error().message));
    shell = std::move(*sh);
    tree.layoutNow();
    arr = dynamic_cast<ArrangementView*>(tree.find(kArr));
    REQUIRE(arr != nullptr);
    auto p = OffscreenTarget::create(*gpu, w, h, 1);
    auto f = OffscreenTarget::create(*gpu, w, h, 1);
    REQUIRE((p.ok() && f.ok()));
    partial = std::move(*p);
    full = std::move(*f);
  }
  ~Rig() {
    if (shell) tree.setRoot(std::make_unique<Widget>());
  }
  Image drawFull(OffscreenTarget& target, const PaintResources& r) {
    tex.text->beginFrame();
    dl.reset(w, h);
    tree.paint(dl, r, now);
    const DrawLayer layer{&dl, kTransientLayer, 0};
    FrameDesc fd;
    fd.layers = {&layer, 1};
    fd.clear = kSceneClearColor;
    REQUIRE(target.draw(*renderer, fd).ok());
    auto img = target.read();
    REQUIRE(img.ok());
    return std::move(*img);
  }
  // One frame as the window loop runs it: update, then paint and render the damage into `partial`.
  void frame() {
    now += 1.0 / 144.0;
    tree.update(now);
    const Damage& d = tree.damage();
    if (!d.needsFrame()) return;
    tex.text->beginFrame();
    dl.reset(w, h);
    const DrawLayer layer{&dl, kTransientLayer, 0};
    FrameDesc fd;
    fd.layers = {&layer, 1};
    fd.clear = kSceneClearColor;
    if (d.full()) {
      tree.paint(dl, res, now);
      REQUIRE(partial->draw(*renderer, fd).ok());
      return;
    }
    ClipRect rects[Damage::kMaxRects];
    const uint32_t n = views::test::paintDamage(tree, dl, res, now, rects);
    fd.full = false;
    fd.damage = {rects, n};
    REQUIRE(partial->draw(*renderer, fd).ok());
    ++partialFrames;
  }
  // Frames until nothing more is requested (previews and tiles built, the settle repaint done).
  void settle(int maxFrames = 600) {
    for (int i = 0; i < maxFrames && (i == 0 || tree.needsFrame() || arr->zooming()); ++i) frame();
  }
  // The partial target against a full repaint now, over the whole shell. (Until T3.x-fix-paint this compared only
  // the arrangement: the control bar's grid label, which a zoom changes, painted an antialiased pixel past its rect,
  // Q103 / M3 review M13. Text helpers now cut glyph ink to the widget, so the label is covered too.)
  void comparePartial(const std::string& what) {
    auto pa = partial->read();
    REQUIRE(pa.ok());
    const Image b = drawFull(*full, res);
    const Image& a = *pa;
    const ImageDiff diff = compareImages(a, b, 0);
    if (diff.pixelsOverTolerance != 0) {
      (void)writePng(what + ".partial.png", a);
      (void)writePng(what + ".full.png", b);
    }
    CHECK_MESSAGE(diff.pixelsOverTolerance == 0, what << ": " << diff.pixelsOverTolerance << " px differ");
  }
  // A full repaint from tiles against one with the notes drawn directly (no tile atlas).
  // expectTiles: false where every clip is wider than a tile (drawn directly in both paints). channelTol (bug-curve-
  // render): 0 — rects are the same pixels either way; a few levels where moving notes are anti-aliased strokes, which
  // a tile has rasterised on the CPU (pq/ui/raster.h) and the direct path draws on the GPU: the feathered edge pixels of
  // the same geometry may round a few levels apart.
  void compareDirect(const std::string& what, bool expectTiles = true, uint32_t channelTol = 0) {
    const Image a = drawFull(*full, res);
    const auto st = arr->stats();
    if (expectTiles) CHECK_MESSAGE(st.tilesDrawn > 0, what);
    CHECK_MESSAGE(st.tilesMissing == 0, what);
    CHECK_MESSAGE(st.tilesStale == 0, what);
    const Image b = drawFull(*partial, resNoTiles);
    CHECK_MESSAGE(arr->stats().tilesDrawn == 0, what);
    CHECK_MESSAGE(arr->stats().noteRectsEmitted > 0, what);
    const ImageDiff diff = compareImages(a, b, channelTol);
    if (diff.pixelsOverTolerance != 0) {
      (void)writePng(what + ".tiles.png", a);
      (void)writePng(what + ".direct.png", b);
    }
    CHECK_MESSAGE(diff.pixelsOverTolerance == 0, what << ": " << diff.pixelsOverTolerance << " px differ (max " << diff.maxChannelDiff << ")");
    // The direct paint must not leave a frame request behind.
    (void)drawFull(*partial, res);
  }
};

int32_t rowNamed(ArrangementView& arr, std::string_view n) {
  const auto rows = arr.rows();
  for (size_t i = 0; i < rows.size(); ++i)
    if (rows[i].track->name == n) return static_cast<int32_t>(i);
  return -1;
}

}  // namespace

TEST_CASE("render: preview tiles draw exactly the direct path's pixels (1x, 1.5x, 2x; near and far zoom; muted, selected)") {
  for (const float scale : {1.0f, 1.5f, 2.0f}) {
    CAPTURE(scale);
    Rig rig(1280, 800, scale, "arrangement");
    rig.install();
    ArrangementView& arr = *rig.arr;
    const double base = arr.pxPerTick();
    for (const double zoom : {1.0, 0.45, 3.0}) {
      CAPTURE(zoom);
      arr.setTimeView(0.0, base * zoom);
      rig.settle();
      // At 3× zoom and 2× scale the fixture's clips are all wider than a tile (2046 px).
      rig.compareDirect("tiles-vs-direct-" + std::to_string(scale) + "-" + std::to_string(zoom), zoom < 3.0 || scale < 2.0f);
    }
    // Muted track (grey clips: the same mask, another colour) and a selected clip (outline over the tile).
    arr.setTimeView(0.0, base);
    const int32_t bass = rowNamed(arr, "Bass");
    REQUIRE(bass >= 0);
    const doc::TrackId bassId = arr.rows()[static_cast<size_t>(bass)].id;
    auto mute = doc::ops::toggleTracksMute(*rig.ctx.doc(), std::span<const doc::TrackId>(&bassId, 1));
    REQUIRE(mute.ok());
    REQUIRE(rig.ctx.store().dispatch(mute->command).ok());
    const doc::ClipRef sel{bassId, arr.rows()[static_cast<size_t>(bass)].track->clips[0].id};
    arr.selectClips(std::span<const doc::ClipRef>(&sel, 1), false);
    rig.settle();
    rig.compareDirect("tiles-vs-direct-muted-selected-" + std::to_string(scale));
    CHECK(rig.gpu->validationErrorCount() == 0);
  }
}

TEST_CASE("render: a clip's preview shows its notes' pitch movement — a drawn curve and a vibrato bend the note in the arrangement, tiles and direct drawing alike") {
  Rig rig(1280, 800, 1.0f, "arrangement");
  rig.install();
  ArrangementView& arr = *rig.arr;
  rig.settle();
  const int32_t bass = rowNamed(arr, "Bass");
  REQUIRE(bass >= 0);
  const ArrangementRow& row = arr.rows()[static_cast<size_t>(bass)];
  const doc::ClipRef ref{row.id, row.track->clips[0].id};
  const doc::ClipPtr clip = row.track->clips[0].clip;
  REQUIRE(clip != nullptr);
  REQUIRE(clip->notes.size() >= 2);
  const doc::Note first = *clip->notes.begin();
  const Image steady = rig.drawFull(*rig.full, rig.res);

  // The first note rises an octave over its length; another vibrates two semitones wide.
  const doc::Note second = *std::next(clip->notes.begin());
  doc::NoteVibrato vib;
  vib.depthCents = 200.0f;
  vib.rate = 6.0f;
  std::vector<doc::NoteCurves> curves{doc::NoteCurves{first.id, {{0, 0.0f, 0.0f, {}}, {first.length, 1200.0f, 0.0f, {}}}, {}, {}, {}},
                                      doc::NoteCurves{second.id, {}, {}, {}, vib}};
  std::sort(curves.begin(), curves.end(), [](const doc::NoteCurves& a, const doc::NoteCurves& b) { return a.note < b.note; });
  REQUIRE(rig.ctx.store().dispatch(doc::SetNoteCurves{ref, curves}).ok());
  rig.settle();
  const Image bent = rig.drawFull(*rig.full, rig.res);
  // Inside the bass row, over the first clip: the preview changed over several pixel rows (a slope and a wave, not
  // one flat run moved).
  const IRect lv = arr.lanesViewport();
  const uint32_t ry0 = static_cast<uint32_t>(lv.y + row.y), ry1 = static_cast<uint32_t>(lv.y + row.y + row.h);
  const uint32_t rx0 = static_cast<uint32_t>(arr.xOfTick(static_cast<double>(clip->start))), rx1 = static_cast<uint32_t>(arr.xOfTick(static_cast<double>(clip->start + clip->length)));
  uint32_t changed = 0, top = ry1, bottom = ry0;
  for (uint32_t y = ry0; y < ry1; ++y)
    for (uint32_t x = rx0; x < rx1; ++x)
      if (std::memcmp(steady.pixel(x, y), bent.pixel(x, y), 4) != 0) {
        ++changed;
        top = std::min(top, y);
        bottom = std::max(bottom, y + 1);
      }
  MESSAGE("changed in the clip: " << changed << " px over rows [" << top << ", " << bottom << ")");
  CHECK(changed > 20);
  CHECK(bottom > top + 6u);
  // bug-curve-render: the moving notes are anti-aliased strokes, rasterised into the tile and drawn directly without
  // one; the two agree up to rounding at the strokes' edges.
  CHECK(arr.stats().tilePathVertices > 0);
  (void)rig.drawFull(*rig.partial, rig.resNoTiles);
  CHECK(arr.stats().pathVertices > 0);
  rig.compareDirect("tiles-vs-direct-curves", true, 8);
  CHECK(rig.gpu->validationErrorCount() == 0);
}

// BR.D (bug report 2026-11-19_19-20-33: "visual distortions on curved midi notes when playhead moves past them"): the
// playhead's damage strips repainted each curved note cut at the strip's edge (a squared, gapped end there), leaving a
// comb of notches behind the playhead. Its movement must never change how a note looks: with the playhead before, over
// and after the notes, the partially repainted frame equals a full repaint.
TEST_CASE("render: the playhead moving over curved notes leaves them as a full repaint draws them (direct preview, partial repaints)") {
  Rig rig(1280, 800, 1.0f, "empty");
  rig.installScene("arrangement-curve-preview");
  ArrangementView& arr = *rig.arr;
  rig.settle();
  rig.comparePartial("br-d-playhead-before");
  // The scene's clip is 32 bars, 4.2 of them across: wider than any tile, drawn directly with its curves.
  (void)rig.drawFull(*rig.full, rig.res);
  CHECK(arr.stats().tilesDrawn == 0);
  CHECK(arr.stats().pathVertices > 0);
  rig.ctx.playFrom(0);
  const uint64_t before = rig.partialFrames;
  const Ticks step = kPpq / 7;  // a few px a frame, as a playing transport moves it
  int checkpoint = 0;
  for (Ticks t = 0; t <= 4 * kTicksPerWhole; t += step) {
    rig.port.setPlayheadTick(t);
    rig.frame();
    if (t >= (checkpoint + 1) * kTicksPerWhole) {
      ++checkpoint;
      rig.comparePartial("br-d-playhead-bar" + std::to_string(checkpoint));
    }
  }
  CHECK(rig.partialFrames - before > 30);  // the playhead's strips, not full repaints
  CHECK(checkpoint == 4);
  CHECK(rig.gpu->validationErrorCount() == 0);
}

TEST_CASE("render: with preview tiles, partial repaints equal a full repaint through zoom, settle, scroll and mute") {
  Rig rig(1280, 800, 1.0f, nullptr);
  views::test::buildLargeArrangement(rig.ctx.store(), 16, 200, 50);
  rig.install();
  ArrangementView& arr = *rig.arr;
  const auto& st = arr.stats();
  rig.settle();
  (void)rig.drawFull(*rig.partial, rig.res);  // the partial target starts from a full frame
  CHECK(st.tilesDrawn > 0);
  rig.comparePartial("settled");

  // Zoom out notch by notch: each frame draws the previous tiles stretched (and bodies for new clips).
  const IRect lv = arr.lanesViewport();
  const float cx = static_cast<float>(lv.x) + static_cast<float>(lv.w) * 0.4f;
  for (int i = 0; i < 5; ++i) {
    arr.zoomAt(cx, 0.8);
    rig.frame();
  }
  CHECK(arr.zooming());
  CHECK(st.tilesStale > 0);
  rig.comparePartial("zooming");
  // Settle: tiles at the new zoom are built over build-only frames, then the lanes repaint once from them.
  const uint64_t built = st.tilesBuilt;
  rig.settle();
  CHECK_FALSE(arr.zooming());
  CHECK(st.tilesBuilt > built);
  CHECK(st.tilesMissing == 0);
  CHECK(st.tilesStale == 0);
  rig.comparePartial("settled-out");

  // Scroll: newly exposed clips are drawn directly (same pixels) and get their tiles afterwards.
  for (int i = 0; i < 24; ++i) {
    arr.scrollByPx(37.0);
    rig.frame();
  }
  rig.settle();
  rig.comparePartial("scrolled");
  CHECK(st.tilesMissing == 0);

  // Mute a track: its clips turn grey (same tiles, no rebuild).
  const doc::TrackId id = arr.rows()[2].id;
  auto mute = doc::ops::toggleTracksMute(*rig.ctx.doc(), std::span<const doc::TrackId>(&id, 1));
  REQUIRE(mute.ok());
  const uint64_t builtBefore = st.tilesBuilt;
  REQUIRE(rig.ctx.store().dispatch(mute->command).ok());
  rig.settle();
  CHECK(st.tilesBuilt == builtBefore);
  rig.comparePartial("muted");

  // Zoom in past the default and settle again.
  for (int i = 0; i < 9; ++i) {
    arr.zoomAt(cx, 1.25);
    rig.frame();
  }
  rig.settle();
  rig.comparePartial("settled-in");
  CHECK(rig.partialFrames > 0);
  CHECK(rig.gpu->validationErrorCount() == 0);
}

TEST_CASE("arrangement: preview tile memory stays at the atlas bound over zoom sweeps to the minimum zoom" * doctest::test_suite("slow")) {
  TestDriver d(2560, 1440);
  FakeTransport port;
  ViewContext ctx(port);
  views::test::buildLargeArrangement(ctx.store(), 64, 200, 50);
  auto shell = Shell::create(d.tree(), ctx);
  REQUIRE(shell.ok());
  REQUIRE(d.enableGpu().ok());
  auto* arr = dynamic_cast<ArrangementView*>(d.find(kArr));
  REQUIRE(arr != nullptr);
  TileAtlas* tiles = d.resources().tiles;
  REQUIRE(tiles != nullptr);
  const auto& st = arr->stats();
  d.advance(0.5);
  const IRect lv = arr->lanesViewport();
  const float cx = static_cast<float>(lv.x) + static_cast<float>(lv.w) * 0.5f;
  size_t maxBytes = 0;
  uint32_t maxTilesDrawn = 0;
  for (int rep = 0; rep < 2; ++rep) {
    // Out to the minimum zoom, settling at every notch, then back in.
    for (int i = 0; i < 40 && arr->pxPerTick() > am::kMinPxPerTick; ++i) {
      arr->zoomAt(cx, 0.8);
      d.advance(1.0);
      CHECK_FALSE(arr->zooming());
      CHECK(st.tilesMissing == 0);
      CHECK(st.tilesStale == 0);
      CHECK(tiles->pageCount() <= tiles->maxPages());
      maxBytes = std::max(maxBytes, tiles->gpuBytes());
      maxTilesDrawn = std::max(maxTilesDrawn, st.tilesDrawn);
    }
    CHECK(arr->pxPerTick() == doctest::Approx(am::kMinPxPerTick));
    for (int i = 0; i < 40 && arr->pxPerTick() < am::kDefaultPxPerTick * 4.0; ++i) {
      arr->zoomAt(cx, 1.25);
      d.advance(1.0);
      CHECK(st.tilesMissing == 0);
      CHECK(tiles->pageCount() <= tiles->maxPages());
    }
  }
  CHECK(maxBytes <= tiles->maxGpuBytes());
  CHECK(maxTilesDrawn > 1000);
  CHECK(st.tileFailures == 0);
  MESSAGE("tile pages " << tiles->pageCount() << ", evictions " << tiles->stats().evictions << ", tiles built " << st.tilesBuilt
                        << ", most tiles drawn in one paint " << maxTilesDrawn);
  d.tree().setRoot(std::make_unique<Widget>());
}

// T5.6: audio clips' waveform tiles: partial repaints equal a full repaint (zoom, settle, scroll, hovering a handle,
// selecting: the crossfade X reaching into the previous clip included), and tiles draw the direct path's pixels except
// the few centred exactly on a strip edge (ui::rasterWaveform vs the GPU's fill rule).
TEST_CASE("render: audio clips — partial repaints equal a full repaint; tiles match direct drawing") {
  Rig rig(1280, 800, 1.0f, "audio");
  rig.install();
  ArrangementView& arr = *rig.arr;
  // WF.1: 120 px per whole note (was 300: 320 frames per px, which now draws from the samples — below twice the
  // overview's bucket — and so without tiles; this case is about the tiles).
  arr.setTimeView(-0.05 * static_cast<double>(kTicksPerWhole), 120.0 / static_cast<double>(kTicksPerWhole));
  const auto& st = arr.stats();
  rig.settle();
  (void)rig.drawFull(*rig.partial, rig.res);
  CHECK(st.tilesDrawn > 0);
  rig.comparePartial("audio-settled");
  const IRect lv = arr.lanesViewport();
  const float cx = static_cast<float>(lv.x) + static_cast<float>(lv.w) * 0.3f;
  for (int i = 0; i < 3; ++i) {
    arr.zoomAt(cx, 0.8);
    rig.frame();
  }
  rig.comparePartial("audio-zooming");
  rig.settle();
  rig.comparePartial("audio-zoomed");
  for (int i = 0; i < 3; ++i) {
    arr.zoomAt(cx, 1.25);
    rig.frame();
  }
  rig.settle();
  // Hover the second Drums clip's fade-in handle (at the crossfade), then the first clip's body: damage only.
  doc::ClipRef second{};
  doc::forEachTrack(*rig.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (t.name == "Drums" && t.clips.size() > 1) second = {t.id, t.clips[1].id};
  });
  REQUIRE(second.clip.valid());
  const Rect hr = arr.audioHandleRect(second, ArrangementView::AudioHandle::FadeIn);
  REQUIRE(hr.x1 > hr.x0);
  PointerEvent e;
  e.type = PointerType::Move;
  e.pos = {0.5f * (hr.x0 + hr.x1), 0.5f * (hr.y0 + hr.y1)};
  rig.tree.dispatchPointer(e);
  rig.frame();
  rig.comparePartial("audio-hover-handle");
  const IRect first = arr.clipRect({second.track, doc::ClipId{20}});
  e.pos = {static_cast<float>(first.x + first.w / 3), static_cast<float>(first.y + 6)};
  rig.tree.dispatchPointer(e);
  rig.frame();
  rig.comparePartial("audio-hover-title");
  for (int i = 0; i < 12; ++i) {
    arr.scrollByPx(6.0);  // (WF.1: was 23 px a step at 300 px per bar: the same share of the view)
    rig.frame();
  }
  rig.settle();
  rig.comparePartial("audio-scrolled");
  // Tiles against direct drawing.
  const Image a = rig.drawFull(*rig.full, rig.res);
  CHECK(arr.stats().tilesDrawn > 0);
  const Image b = rig.drawFull(*rig.partial, rig.resNoTiles);
  CHECK(arr.stats().tilesDrawn == 0);
  CHECK(arr.stats().wavesDirect > 0);
  const ImageDiff diff = compareImages(a, b, 2);
  if (diff.pixelsOverTolerance > 64) {
    (void)writePng("audio.tiles.png", a);
    (void)writePng("audio.direct.png", b);
  }
  CHECK_MESSAGE(diff.pixelsOverTolerance <= 64, diff.pixelsOverTolerance << " px differ");
  (void)rig.drawFull(*rig.partial, rig.res);
  CHECK(rig.gpu->validationErrorCount() == 0);
}

// BR.J (bug 2026-11-27_18-01-03: "weird artifact on 'beats warp' thing when playhead moves over it"): the processing
// tag ("WARP · Beats  +12 stp", right-aligned in the title strip) chose its layout by the columns being repainted, so
// the playhead's damage strips drew a shorter tag (or the corner mark) at other places than a full repaint: pieces of
// both were left behind the playhead. Its movement must never change the tag: partial frames equal full repaints.
TEST_CASE("render (BR.J): the playhead crossing a warped clip's tag leaves the tag as a full repaint draws it") {
  Rig rig(1280, 800, 1.0f, "audio");
  rig.install();
  ArrangementView& arr = *rig.arr;
  // 600 px a bar: the first Drums clip (a bar) wide enough for the whole tag; the "missing" clip's label too.
  arr.setTimeView(-0.05 * static_cast<double>(kTicksPerWhole), 600.0 / static_cast<double>(kTicksPerWhole));
  doc::ClipRef first{};
  Ticks start = 0, end = 0;
  doc::forEachTrack(*rig.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (t.name == "Drums" && !t.clips.empty()) {
      first = {t.id, t.clips[0].id};
      start = t.clips[0].start();
      end = t.clips[0].end();
    }
  });
  REQUIRE(first.clip.valid());
  doc::DocumentStore& st = rig.ctx.store();
  auto w = doc::ops::setAudioClipWarp(*st.current(), std::span<const doc::ClipRef>(&first, 1), doc::AudioWarp::Beats);
  REQUIRE(w.ok());
  REQUIRE(st.dispatch(w->command).ok());
  doc::AudioTranspose up;
  up.unit = doc::TransposeUnit::Steps;
  up.steps = 12;
  auto tr = doc::ops::setAudioClipTranspose(*st.current(), std::span<const doc::ClipRef>(&first, 1), up);
  REQUIRE(tr.ok());
  REQUIRE(st.dispatch(tr->command).ok());
  rig.settle();
  (void)rig.drawFull(*rig.partial, rig.res);
  rig.comparePartial("br-j-tag-before");
  rig.ctx.playFrom(start);
  const uint64_t before = rig.partialFrames;
  const Ticks step = kPpq / 48;  // ~3 px a frame at this zoom
  int checkpoint = 0;
  for (Ticks t = start; t <= end + kPpq; t += step) {
    rig.port.setPlayheadTick(t);
    rig.frame();
    if (t >= end - 4 * kPpq + checkpoint * kPpq) {  // through the clip's last bar, where the tag sits
      ++checkpoint;
      rig.comparePartial("br-j-tag-" + std::to_string(checkpoint));
    }
  }
  CHECK(rig.partialFrames - before > 30);  // the playhead's strips, not full repaints
  CHECK(checkpoint >= 4);
  CHECK(arr.clipRect(first).w >= 500);  // (the tag drawn in full, not the corner mark)
  CHECK(rig.gpu->validationErrorCount() == 0);
}

// SX.3: the waveform is drawn through the clip's envelope (fades, crossfades). A fade-handle drag builds no waveform tile
// per frame (the dragged clip draws directly, the envelope applied per column), one when it is released; tiles drawn
// with an envelope match the direct path. Logs the frame cost of the drag against the same edits outside a drag (a
// tile rebuilt every frame: how a drag ran before SX.3).
TEST_CASE("render (SX.3): a fade drag builds no tile per frame, one on release; envelope tiles match direct drawing") {
  Rig rig(1280, 800, 1.0f, "audio");
  rig.install();
  ArrangementView& arr = *rig.arr;
  arr.setTimeView(-0.05 * static_cast<double>(kTicksPerWhole), 120.0 / static_cast<double>(kTicksPerWhole));
  const auto& st = arr.stats();
  doc::ClipRef first{};
  doc::forEachTrack(*rig.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (t.name == "Drums" && !t.clips.empty()) first = {t.id, t.clips[0].id};
  });
  REQUIRE(first.clip.valid());
  arr.selectClips(std::span<const doc::ClipRef>(&first, 1), false);
  rig.settle();
  (void)rig.drawFull(*rig.partial, rig.res);
  CHECK(st.tilesDrawn > 0);
  const Rect hr = arr.audioHandleRect(first, ArrangementView::AudioHandle::FadeIn);
  REQUIRE(hr.x1 > hr.x0);
  PointerEvent e;
  e.type = PointerType::Move;
  e.pos = {0.5f * (hr.x0 + hr.x1), 0.5f * (hr.y0 + hr.y1)};
  rig.tree.dispatchPointer(e);
  rig.frame();
  e.type = PointerType::Down;
  e.button = PointerButton::Left;
  e.clickCount = 1;
  rig.tree.dispatchPointer(e);
  rig.frame();
  const uint64_t built0 = st.tilesBuilt;
  const auto wallUs = [] { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  std::vector<double> drag, edits;
  e.type = PointerType::Move;
  for (int i = 0; i < 24; ++i) {
    e.pos.x += 2.0f;
    rig.tree.dispatchPointer(e);
    const double t0 = wallUs();
    rig.frame();
    drag.push_back(wallUs() - t0);
  }
  CHECK(st.tilesBuilt == built0);
  CHECK(arr.stats().wavesDirect > 0);
  rig.comparePartial("sx3-dragging");
  e.type = PointerType::Up;
  rig.tree.dispatchPointer(e);
  rig.settle();
  CHECK(st.tilesBuilt > built0);
  CHECK(st.tilesBuilt <= built0 + 2);
  (void)rig.drawFull(*rig.partial, rig.res);  // the next paint draws the new tile
  CHECK(st.tilesMissing == 0);
  // The same kind of edit outside a drag, one per frame: each frame rebuilds the clip's tile.
  for (int i = 0; i < 24; ++i) {
    const doc::Track* t = doc::findTrackPtr(*rig.ctx.doc(), first.track);
    const doc::AudioClip& c = *t->clips[static_cast<size_t>(doc::findClipIndex(*t, first.clip))].audio;
    auto r = doc::ops::setAudioClipFades(*rig.ctx.doc(), first, {c.fadeIn.length + kTicksPerWhole / 120, c.fadeIn.curve}, c.fadeOut);
    REQUIRE(r.ok());
    REQUIRE(rig.ctx.store().dispatch(r->command).ok());
    const double t0 = wallUs();
    rig.frame();
    rig.frame();  // (the build-only frame and the repaint)
    edits.push_back(wallUs() - t0);
  }
  rig.settle();
  std::sort(drag.begin(), drag.end());
  std::sort(edits.begin(), edits.end());
  MESSAGE("SX.3 fade drag frame (direct, envelope per column): median " << drag[drag.size() / 2] << " us; an edit outside a "
          "drag (tile rebuilt): median " << edits[edits.size() / 2] << " us");
  // Tiles against direct drawing, with fades and the crossfade on the waveform.
  const Image a = rig.drawFull(*rig.full, rig.res);
  CHECK(arr.stats().tilesDrawn > 0);
  const Image b = rig.drawFull(*rig.partial, rig.resNoTiles);
  CHECK(arr.stats().tilesDrawn == 0);
  const ImageDiff diff = compareImages(a, b, 2);
  if (diff.pixelsOverTolerance > 64) {
    (void)writePng("sx3.tiles.png", a);
    (void)writePng("sx3.direct.png", b);
  }
  CHECK_MESSAGE(diff.pixelsOverTolerance <= 64, diff.pixelsOverTolerance << " px differ");
  (void)rig.drawFull(*rig.partial, rig.res);
  CHECK(rig.gpu->validationErrorCount() == 0);
}

// BR.AD (ticket 12-13_18-35-57: notes broke into fragments behind the playhead while playing). On a track with a groove
// section the notes are drawn where they play (paintDirect through the warp); each playhead strip cut its window's end
// into a long note as a note's end (a 1 px gap), so the strips the playhead left behind notched every long note. Long
// notes (Strings, Piano) and curved ones (the curve scene: the strokes follow the warp too) under a swung section: the
// strips leave exactly the pixels of a full repaint.
namespace {
void addSwing(ArrangementView& arr, ViewContext& ctx, std::string_view track, Ticks end, double swing = 0.7) {
  const auto rows = arr.rows();
  for (const ArrangementRow& r : rows) {
    if (r.track->name != track && !track.empty()) continue;
    if (r.track->clips.empty()) continue;
    doc::GrooveSection g;
    g.range = {0, end};
    g.groove.beat = swing > 0.0 ? doc::grooveSwing(doc::grooveDivide(kPpq, 2), swing) : doc::grooveDivide(kPpq, 2);
    auto e = doc::ops::addGrooveSection(*ctx.doc(), groove_test::ownGroove(ctx.store(), r.id), g);  // GL.5: its own
    REQUIRE(e.ok());
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return;
  }
  FAIL("no track " << track);
}
void playOver(Rig& rig, Ticks from, Ticks to, const std::string& what) {
  rig.settle();
  (void)rig.drawFull(*rig.partial, rig.res);
  rig.ctx.playFrom(from);
  const uint64_t before = rig.partialFrames;
  const Ticks step = kPpq / 7;  // a few px a frame, as a playing transport moves it
  int checkpoint = 0;
  for (Ticks t = from; t <= to; t += step) {
    rig.port.setPlayheadTick(t);
    rig.frame();
    if (t >= from + (checkpoint + 1) * kTicksPerWhole) {
      ++checkpoint;
      rig.comparePartial(what + std::to_string(checkpoint));
    }
  }
  CHECK(rig.partialFrames - before > 30);  // the playhead's strips, not full repaints
  CHECK(checkpoint >= 2);
}
}  // namespace

TEST_CASE("render (BR.AD): the playhead's strips over notes drawn through a groove warp equal a full repaint (long and curved notes)") {
  {
    Rig rig(1280, 800, 1.0f, "arrangement");
    rig.install();
    addSwing(*rig.arr, rig.ctx, "Strings", 16 * kTicksPerWhole);
    addSwing(*rig.arr, rig.ctx, "Piano", 16 * kTicksPerWhole);
    rig.arr->setTimeView(static_cast<double>(kTicksPerWhole), 300.0 / static_cast<double>(kTicksPerWhole));
    playOver(rig, kTicksPerWhole, 4 * kTicksPerWhole, "br-ad-long-");
    CHECK(rig.gpu->validationErrorCount() == 0);
  }
  {
    Rig rig(1280, 800, 1.0f, "empty");
    rig.installScene("arrangement-curve-preview");
    // The scene's first bar holds moving notes only (strokes, no runs): a swing there moves their pixels only if the
    // strokes follow the warp. (A straight section first: the row looks the same with either, but for the notes.)
    addSwing(*rig.arr, rig.ctx, "", kTicksPerWhole, 0.0);
    rig.settle();
    const Image straight = rig.drawFull(*rig.full, rig.res);
    REQUIRE(rig.arr->stats().pathVertices > 0);
    addSwing(*rig.arr, rig.ctx, "", kTicksPerWhole);
    rig.settle();
    const Image swung = rig.drawFull(*rig.full, rig.res);
    const ImageDiff moved = compareImages(straight, swung, 0);
    MESSAGE("BR.AD curves: " << moved.pixelsOverTolerance << " px moved by the swing");
    CHECK(moved.pixelsOverTolerance > 200);
    playOver(rig, 0, 3 * kTicksPerWhole, "br-ad-curves-");
    CHECK(rig.gpu->validationErrorCount() == 0);
  }
}

// BR.AD: a playhead strip that draws a clip approximately (here: right after a zoom, its stale tile stretched; also a
// missing preview or the fallback budget) could show another representation than the columns around it. The clip is
// then painted whole in the next frame, so it never shows two.
TEST_CASE("render (BR.AD): a playhead strip drawing a clip approximately repaints the whole clip next frame") {
  Rig rig(1280, 800, 1.0f, nullptr);
  views::test::buildLargeArrangement(rig.ctx.store(), 16, 200, 50);
  rig.install();
  ArrangementView& arr = *rig.arr;
  const auto& st = arr.stats();
  rig.settle();
  (void)rig.drawFull(*rig.partial, rig.res);
  const IRect lv = arr.lanesViewport();
  arr.zoomAt(static_cast<float>(lv.x) + 0.4f * static_cast<float>(lv.w), 0.8);
  rig.frame();
  REQUIRE(arr.zooming());
  REQUIRE(st.tilesStale > 0);
  const Ticks t0 = static_cast<Ticks>(arr.tickAtX(static_cast<float>(lv.x) + 0.5f * static_cast<float>(lv.w)));
  rig.ctx.playFrom(t0);
  // The frames from the playhead's start on (it moves on in the second): a frame painting only its strips (1–3 px
  // columns) over clips whose tiles are stale, then one repainting those clips whole. Which frame that is depends on
  // how the frames' damage merged (SW.P6: Damage cuts a rect overlapping another instead of growing both into a box
  // much larger than they cover).
  auto lanesWidest = [&] {
    int32_t widest = 0;
    for (const ClipRect& r : rig.tree.damage().rects())
      if (r.y1 > lv.y && r.y0 < lv.bottom()) widest = std::max(widest, r.x1 - r.x0);  // (over the lanes: not the readouts)
    return widest;
  };
  rig.port.setPlayheadTick(t0);
  int strips = -1, whole = -1;
  for (int i = 0; i < 12 && whole < 0; ++i) {
    if (i == 1) rig.port.setPlayheadTick(t0 + kPpq / 7);
    rig.tree.update(rig.now + 1.0 / 144.0);  // (the frame's update ahead: its damage; frame() updates at that time again)
    const int32_t widest = lanesWidest();
    if (widest > 0 && widest <= 8 && strips < 0) strips = i;
    if (widest > 20 && strips >= 0) whole = i;  // whole clips, not the playhead's columns
    REQUIRE(arr.zooming());
    rig.frame();
  }
  CHECK(strips >= 0);
  CHECK(whole > strips);
  rig.comparePartial("br-ad-stale");
  rig.settle();
  rig.comparePartial("br-ad-stale-settled");
  CHECK(rig.gpu->validationErrorCount() == 0);
}
