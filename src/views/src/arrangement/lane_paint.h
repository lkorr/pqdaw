#pragma once

// The lanes' paint pass, shared by lanes.cpp (grid, note clips, group summaries) and audio_paint.cpp (T5.6: audio
// clips with their waveforms, fades, crossfades and handles).

#include <cstdint>
#include <span>
#include <string_view>

#include "../common/hit_lines.h"
#include "internal.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/tile_atlas.h"

namespace pq::views::arrangement {

// Everything one lanes paint needs, computed once.
struct LanePaint {
  ui::PaintContext& ctx;
  const ui::Theme& th;
  Model& m;
  ArrangementView& view;
  const doc::Project& p;
  ui::IRect r;      // canvas rect
  ui::IRect c;      // visible part being painted
  double k;         // device px per tick
  double origin;
  Ticks from, to;   // ticks meeting c (a pixel of slack each side)
  int32_t titleH;
  ui::FontId font = ui::kNoFont;
  int32_t baselineOff = 0;  // title strip top → name baseline
  // TX.lane-edit: false for another surface (a lane window): no TileAtlas tiles (they are keyed by the arrangement's
  // zoom and built by its onFrame), never "zooming" (the arrangement's zoom state).
  bool arrangementLanes = true;

  float X(double tick) const noexcept { return static_cast<float>(static_cast<double>(r.x) + (tick - origin) * k); }
  ui::TileAtlas* tiles() const noexcept { return arrangementLanes ? ctx.res.tiles : nullptr; }
  bool zooming() const noexcept { return arrangementLanes && view.zooming(); }
};

// The lanes' background over [y0, y1) of the painted columns: the alternate-bar shading (grid cells of several bars
// when that coarse) and the dashed grid lines (bars, beats, the user's grid), at lp.k. TL.4: the band lanes paint theirs
// with it too (the same look). ZW.7: with `ink` the lines alone, in these colours (over the dark of a clip magnified); ZW.8b:
// with `hits` a line beside a hit's goes only down to where that one begins, which is then drawn as strong.
struct GridInk {
  ui::Rgba bar = 0, beat = 0, sub = 0;
  const HitLines* hits = nullptr;
};
void paintGrid(LanePaint& lp, float y0, float y1, const GridInk* ink = nullptr);
// Solid rects in one reservation.
void emitRects(ui::DrawList& dl, std::span<const Model::RectOut> rs);
// bug-curve-render: the moving notes of a note clip's preview (Preview::paths) as anti-aliased strokes (pq/ui/lines.h)
// through their curves, simplified in device px (views/common/pitch_path.h), as thick as a steady note's rows; a
// vibrato whose cycle is shorter than kVibratoBandPx (or two strokes) at this zoom as its band around the rest of the
// curve. The passes of a clip drawn at `start` with `timing`'s length, content start and loop, over the tick window
// [from, to) — as the steady notes' runs. A preview tile has them rasterised into its coverage (cx0 = by0 = 0, white;
// pq/ui/raster.h), the direct path draws them onto the frame: the same geometry. Returns the vertices emitted.
struct PreviewStroke {
  double k = 0.0;          // device px per tick
  int32_t bodyH = 0;       // rows of the body
  int32_t noteH = 0;       // rows of a steady note
  float cx0 = 0, by0 = 0;  // the clip's left edge and the body's top (device px)
  float xLo = 0, xHi = 0;  // the columns drawn (device px)
  ui::Rgba noteCol = 0, offCol = 0;  // an active / a deactivated note
  float scale = 1.0f;      // UI scale
  // BR.AD: the track's groove warp (null: none). The strokes are walked at their written ticks (window [from, to) in
  // written ticks) and drawn where they play: x → playedX0 + (fwd(tick) − start) · k, playedX0 = the clip start's
  // device x unrounded (as paintDirect places the runs). xLo / xHi then do not limit the walk.
  const TimeWarp* warp = nullptr;
  double playedX0 = 0.0;
};
uint32_t paintPreviewPaths(ui::DrawList& dl, const Preview& pv, const doc::NoteClip& timing, Ticks start, Ticks length, Ticks from, Ticks to,
                           const PreviewStroke& st);
// Emits the queued tile quads (one draw command per page), then the deferred rects and overlay geometry of their clips.
void flushTiles(LanePaint& lp);

// A clip's columns: its edges (cx0, cx1) and the part this paint draws (vx0, vx1); false when nothing is visible.
struct ClipCols {
  float cx0 = 0, cx1 = 0, vx0 = 0, vx1 = 0;
};
bool clipColumns(const LanePaint& lp, Ticks start, Ticks length, ClipCols& out) noexcept;
// Title strip in the clip colour with the name (sticky at the lanes' left edge), body fill; returns the title's bottom.
float paintClipChrome(LanePaint& lp, const ClipCols& cc, float top, float bottom, ui::Rgba colour, std::string_view name);
// Border (dark edges, or the selection outline) and the hover highlight (0 title, ±1 edge; kNoHover none). Deferred
// (drawn after the tile quads) when the clip's content is a queued tile.
inline constexpr int kNoHover = -2;
void paintClipBorder(LanePaint& lp, const ClipCols& cc, float top, float bottom, float titleB, bool selected, int hover,
                     bool deferred);

// A note clip at geometry `g` (its own bounds, or a drag preview's): chrome, note preview, border (selected outline,
// hover highlight; lanes.cpp). TX.lane-edit: the lane windows draw their clips with it.
void paintClip(LanePaint& lp, const ArrangementRow& row, const doc::ClipPtr& clipPtr, float top, float bottom, bool trackActive,
               const ClipGeom& g, bool selected, int hover = kNoHover);

// T5.6 (audio_paint.cpp): an audio clip at geometry `g` (its own bounds, or a drag preview's), slot `index` of `lane`
// (SX.3: its neighbours there shape its envelope: crossfades). Its waveform may be queued as a tile (its overlays then
// wait for flushTiles).
void paintAudioClip(LanePaint& lp, const ArrangementRow& row, const doc::AudioClipPtr& clip, const ClipGeom& g, float top,
                    float bottom, bool trackActive, bool selected, int hover, std::span<const doc::ClipSlot> lane, size_t index);
// SX.3: the envelope of the audio clip in slot `index` of `lane` (row `row`), its neighbours' layouts from `m`.
AudioEnvelope laneAudioEnvelope(Model& m, const ArrangementRow& row, std::span<const doc::ClipSlot> lane, size_t index,
                                const TempoMap& tm);
// The crossfade X of an audio clip whose own columns are outside the painted part (the X reaches half its length into
// the previous clip: a partial repaint of that clip must draw it again).
// `marked`: the clip is selected or hovered (the X shows; otherwise only the window's light shading).
void paintAudioCrossfade(LanePaint& lp, const ArrangementRow& row, const doc::AudioClipPtr& clip, float top, float bottom,
                         bool marked);
// GR.13: an envelope in the clip's written ticks where the clip is drawn (through its layout's warp).
AudioEnvelope playedEnvelope(AudioEnvelope e, const doc::AudioClip& c, const AudioLayout& L);
// Builds the missing waveform tiles of the visible audio clips within `texelBudget` (onFrame); false: more to build.
bool buildAudioTiles(LaneCanvas& canvas, ArrangementView& view, ui::TileAtlas& tiles, const ui::IRect& visible, size_t& texels,
                     bool& builtOne);

}  // namespace pq::views::arrangement
