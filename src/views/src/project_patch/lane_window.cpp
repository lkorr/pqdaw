// The project patch view's band lanes (TL.1, SPEC §15 2026-11-08 "track lanes in the circuit view"; before it the
// T5.x-one-circuit lane windows): every band ends in its track's lane — bar and beat lines, the clips in their colours
// with their names, MIDI notes, audio waveforms, the playhead — over the shared time window (ViewContext::timeWindow, the
// arrangement's too). See pq/views/project_patch/project_patch_view.h.
//
// TX.lane-edit: with the arrangement next to the view (the app, its scenes) a lane is the arrangement's editing surface
// (lane_edit.cpp) and is drawn by the arrangement's own clip painters (src/arrangement/lane_paint.h: paintClip,
// paintAudioClip) on the lane's time axis, without its TileAtlas tiles (keyed by the arrangement's zoom) — so the
// selection outline, the hovered part, audio fades / gain handles, drag previews and the time selection look the same in
// both views; in automation mode the envelopes are the arrangement's bands. A view without an arrangement (tests of the
// model alone) has the plain drawing the track nodes have too (clip_miniature.h).
//
// What is reused: the MIDI notes are the arrangement's clip previews (arrangement::Model::preview: per clip snapshot
// and tuning, notes as content ticks with a normalised row, independent of the zoom), so a clip shown in both views is
// resolved once; the clip index per track (Model::clips) finds a lane's clips by binary search; audio clips use the
// arrangement's audio layouts and the waveform overviews (pq/views/waveforms.h) through ui::drawWaveform, whose cost is
// the visible columns only. Painting is limited to the damaged rect (the canvas's clip) and the lanes that meet it.

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "../arrangement/internal.h"
#include "../arrangement/lane_paint.h"
#include "../common/paint.h"
#include "../common/selected_track.h"
#include "clip_miniature.h"
#include "internal.h"
#include "pq/ui/theme.h"
#include "pq/views/arrangement/arrangement.h"

namespace pq::views::project_patch {

using ui::Rect;
using ui::Rgba;

void paintLanes(ui::PaintContext& ctx, const ProjectCanvas& canvas, ProjectPatchView& view) {
  if (ctx.res.theme == nullptr) return;
  const ui::Theme& th = *ctx.res.theme;
  const ProjectPatch& pp = view.patch();
  if (pp.scoped || view.embedded()) return;
  // TL.1: the shared window; the ticks painted are whole ticks around it (the axis keeps its exact start).
  const double origin = view.laneStart(), spanD = view.laneSpan();
  if (!(spanD > 0.0)) return;
  const Ticks start = static_cast<Ticks>(std::floor(origin)), end = static_cast<Ticks>(std::ceil(origin + spanD));
  const ui::IRect clip = ui::intersect(ctx.clip, canvas.rect());
  ui::DrawList& dl = ctx.dl;
  const doc::Project& p = *view.context().doc();
  const TimeSigMap& sig = p.timeline->sigMap;
  ArrangementView* arr = view.arrangement();
  arrangement::Model* model = arr != nullptr ? &arr->model() : nullptr;
  // TX.lane-edit: with the arrangement next to the view the windows are its editing surface, drawn by its painters.
  auto* surf = static_cast<LaneEditSurface*>(view.laneSurface());
  const arrangement::Editor* ed = surf != nullptr ? &arr->editor() : nullptr;
  bool begun = false;
  const float us = ctx.scale.factor;
  const float line = std::max(1.0f, std::round(us));
  const bool fonts = ctx.res.uiFonts != nullptr && ctx.res.text != nullptr;
  const ui::FontId font = fonts ? ctx.res.uiFonts->small : ui::kNoFont;
  const float px = fonts ? static_cast<float>(ctx.res.text->metrics(font).pixelSize) : 11.0f;
  const bool near = canvas.lod() == circuit::CircuitCanvas::Lod::Near;
  const Rgba gridBar = ui::mulAlpha(th.arrangement.gridLine, 1.0f), gridBeat = ui::mulAlpha(th.arrangement.gridLine, 0.45f);
  // TX.block-drag: a band dragged by its title has its lane drawn with it (the canvas's lifted pass), not here; TX.drag-grow:
  // a band shifted down by a growing band above it has its lane where its strip is drawn now.
  const uint8_t layer = canvas.paintLayer();
  const bool liftPass = layer != 0;
  if (model != nullptr && !liftPass) model->overlay.reset(dl.targetWidth(), dl.targetHeight());  // audio fades / handles of this paint
  bool anyWindow = false;
  // Bar and beat lines over a lane's (or sub-lane's) body: every lane spans the same x range on one time axis.
  const int64_t bar0 = sig.ticksToBarBeat(std::max<Ticks>(0, start)).bar;
  auto gridLines = [&](const Rect& body) {
    const double k = static_cast<double>(body.x1 - body.x0) / spanD;
    auto X = [&](Ticks tick) { return body.x0 + static_cast<float>((static_cast<double>(tick) - origin) * k); };
    for (int64_t bar = bar0;; ++bar) {
      const Ticks bt = sig.barToTicks(bar);
      if (bt >= end) break;
      const TimeSignature ts = sig.signatureAt(bt);
      if (static_cast<double>(bt) >= origin) dl.addVLine(std::round(X(bt)), body.y0, body.y1, gridBar, line);
      const Ticks beat = ticksPerBeat(ts);
      if (static_cast<double>(beat) * k >= 6.0 * static_cast<double>(us))
        for (int32_t b = 1; b < ts.numerator; ++b) {
          const Ticks at = bt + beat * b;
          if (at >= end) break;
          if (static_cast<double>(at) > origin) dl.addVLine(std::round(X(at)), body.y0, body.y1, gridBeat, line);
        }
    }
  };

  // TL.4: a lane's (or sub-lane's) background exactly as an arrangement track's: the lane colour, the selected tracks'
  // lighter, the alternate-bar shading and the dashed grid (the arrangement's paintGrid at this lane's zoom).
  // CPU: a lane a few px tall (a project fitted far out) is its fill alone: no grid to read there.
  const float minGridH = 6.0f * us;
  auto background = [&](const Rect& r, Rgba fill, bool selected) {
    dl.addRectFilled(r, fill);
    if (selected) dl.addRectFilled(r, th.arrangement.laneSelected);
    if (r.y1 - r.y0 < minGridH) return;
    if (arr == nullptr || model == nullptr) {
      gridLines(r);
      return;
    }
    const ui::IRect br = toIRect(r), bc = ui::intersect(br, clip);
    if (bc.empty()) return;
    const double k = static_cast<double>(r.x1 - r.x0) / spanD;
    arrangement::LanePaint gp{ctx, th, *model, *arr, p, br, bc, k, origin,
                              static_cast<Ticks>(std::floor(origin + (static_cast<double>(bc.x - br.x) - 1.0) / k)),
                              static_cast<Ticks>(std::ceil(origin + (static_cast<double>(bc.right() - br.x) + 1.0) / k)), 0};
    gp.arrangementLanes = false;
    arrangement::paintGrid(gp, r.y0, r.y1);
  };
  ui::Widget* laneRuler = view.laneRuler();

  for (uint32_t bi = 0; bi < pp.bands.size(); ++bi) {
    const Band& band = pp.bands[bi];
    if (band.laneH <= 0.0f || (canvas.bandLifted(bi) ? 1 : 0) != layer) continue;
    const ProjectCanvas::WorldRect now = canvas.bandNow(bi);
    const float dy = now.y1 - (band.y + band.h);  // TX.drag-grow: shifted with its strip
    const Rect whole = laneStripDevice(canvas, pp, band, dy);
    if (!overlaps(whole, clip) || whole.x1 - whole.x0 < 2.0f || whole.y1 - whole.y0 < 1.0f) continue;
    const Rect body = laneBodyDevice(canvas, pp, band, dy);
    const doc::Track* t = view.bandTrack(bi);
    if (t == nullptr) continue;
    ++view.mutableStats().lanesPainted;
    anyWindow = true;
    // TL.4: its compact scrub ruler along the top (the top ruler's numbers, start marker and playhead).
    // CPU: under 5 px it is a strip in the ruler's colour (no ticks to read: 64 lanes fitted far out cost nothing more).
    if (const Rect rr = laneRulerDevice(canvas, pp, band, dy); laneRuler != nullptr && rr.y1 - rr.y0 >= 5.0f * us)
      paintLaneRuler(*laneRuler, ctx, ui::intersect(toIRect(rr), canvas.rect()), bi);
    else if (rr.y1 > rr.y0)
      dl.addRectFilled(rr, th.arrangement.ruler);
    if (!(body.y1 - body.y0 >= 1.0f) || !overlaps(body, clip)) continue;
    const bool trackOn = band.active && !t->mixer.mute;
    const double k = static_cast<double>(body.x1 - body.x0) / spanD;  // device px per tick
    const int32_t row = surf != nullptr ? surf->rowOfBand(bi) : -1;
    const bool editing = row >= 0 && model != nullptr;
    // TX.lane-edit: the arrangement's selected tracks are lighter here too (one selection).
    const bool selected = editing && ed->trackSelected(t->id), alone = selected && ed->tracksSelected();
    background(body, th.arrangement.lane, selected && !alone);
    if (alone) selected_track::lane(dl, th, body);
    if (!hasClipRow(band)) continue;  // TL.1: a group / return / master lane (its automation: its sub-lanes, TL.2)

    // Clips.
    if (model != nullptr && !begun) {
      model->beginPaint(0);  // unlimited builds: a window shows a few clips
      begun = true;
    }
    const float titleH = laneClipTitleH(body.y1 - body.y0, us);

    if (editing) {
      // TX.lane-edit: the arrangement's clip painters over this window's time axis (no tiles: they are the arrangement's
      // zoom), the selection outline, the hovered part, audio handles; then the time selection and a drag's previews.
      const ui::IRect br = toIRect(body);
      const ui::IRect bc = ui::intersect(br, clip);
      if (bc.empty()) continue;
      const ArrangementRow& arow = surf->rows()[static_cast<size_t>(row)];
      arrangement::LanePaint lp{ctx, th, *model, *arr, p, br, bc, k, origin,
                                static_cast<Ticks>(std::floor(origin + (static_cast<double>(bc.x - br.x) - 1.0) / k)),
                                static_cast<Ticks>(std::ceil(origin + (static_cast<double>(bc.right() - br.x) + 1.0) / k)),
                                static_cast<int32_t>(titleH)};
      lp.arrangementLanes = false;
      if (fonts && titleH >= px + 1.0f) {
        lp.font = font;
        const auto cap = static_cast<int32_t>(std::lround(0.727 * static_cast<double>(px)));
        lp.baselineOff = (lp.titleH + cap + 1) / 2;
      }
      const float top = body.y0, bottom = body.y1;
      const arrangement::ClipIndex& ix = model->clips(*t);
      const auto [wFrom, wTo] = model->writtenWindow(*t, lp.from, lp.to);  // GR.13
      const auto [a, b] = ix.visible(wFrom, wTo);
      const arrangement::Editor::HoverPart& hp = ed->hoverPart();
      const bool hoverRow = !ed->dragging() && hp.ref.clip.valid() && hp.ref.track == t->id;
      for (size_t j = a; j < b; ++j) {
        const doc::ClipSlot& slot = t->clips[j];
        if (ed->hiddenWhileDragging(slot.id)) continue;  // drawn at its drag target below
        if (j > 0 && ix.start[j] < ix.maxEnd[j - 1]) arrangement::flushTiles(lp);  // overlapping: the earlier one complete
        const int hover = hoverRow && slot.id == hp.ref.clip ? hp.zone : arrangement::kNoHover;
        if (slot.audio) arrangement::paintAudioClip(lp, arow, slot.audio, ed->geomOf(slot), top, bottom, trackOn, ed->selected(slot.id), hover, t->clips, j);
        else arrangement::paintClip(lp, arow, slot.clip, top, bottom, trackOn, ed->geomOf(slot), ed->selected(slot.id), hover);
      }
      for (size_t j = b; j < t->clips.size() && j < b + 2; ++j)  // a crossfade X reaching back into the painted part
        if (const doc::AudioClipPtr& next = t->clips[j].audio; next && !ed->hiddenWhileDragging(t->clips[j].id))
          arrangement::paintAudioCrossfade(lp, arow, next, top, bottom, ed->selected(t->clips[j].id) || (hoverRow && t->clips[j].id == hp.ref.clip));
      arrangement::flushTiles(lp);
      // The time selection (the insert marker a line) over the selected tracks' windows, as in the arrangement.
      if (const auto& ts = ed->selection().time; ts && ed->showTimeSelection() && ed->trackSelected(t->id)) {
        // BR.ui (user bug 2026-11-13_17-17-10, "the playhead leaves behind a ton of glitchy lines"): the marker is a line at
        // its own column, clipped to the painted columns — never moved to their left edge (a playhead column's partial
        // repaint drew one there each frame: the trail).
        const bool marker = ts->end <= ts->start;
        const float mx = std::floor(lp.X(static_cast<double>(ts->start)));
        const float x0 = std::max(static_cast<float>(bc.x), mx);
        const float x1 = std::min(static_cast<float>(bc.right()), marker ? mx + std::max(1.0f, std::round(us))
                                                                         : std::floor(lp.X(static_cast<double>(ts->end))));
        if (x1 > x0) dl.addRectFilled({x0, top, x1, bottom}, ui::withAlpha(th.clip.selectedBorder, marker ? 200 : 46));
      }
      if (ed->dragSurface() == surf)
        for (const arrangement::DragClip& dc : ed->dragClips()) {
          int32_t ri = 0;
          arrangement::ClipGeom g;
          if (!ed->preview(dc, ri, g) || ri != row) continue;
          if (dc.clip.audio) arrangement::paintAudioClip(lp, arow, dc.clip.audio, g, top, bottom, trackOn, true, arrangement::kNoHover, {}, 0);
          else arrangement::paintClip(lp, arow, dc.clip.clip, top, bottom, trackOn, g, true);
          arrangement::flushTiles(lp);
        }
      continue;
    }

    paintClips({.dl = dl, .th = th, .ctx = view.context(), .model = model, .track = *t, .tuning = view.bandTuning(bi), .body = body, .clip = clip,
                .start = origin, .span = spanD, .sounds = trackOn, .scale = us, .look = ClipLook::Lane, .titleH = titleH,
                .text = fonts ? &ctx : nullptr, .font = font, .fontPx = px});
  }
  // TL.2: the automation sub-lanes under the lanes (the arrangement's lane colour, its bar lines, a separator under each,
  // the parameter's name at the top left; framed in the track's colour as its lane). Their envelopes: paintSurface below.
  const auto subs = view.subLanes();
  bool anySub = false;
  for (size_t i = 0; i < subs.size(); ++i) {
    const ProjectPatchView::SubLane& sl = subs[i];
    if (sl.band >= pp.bands.size() || (canvas.bandLifted(sl.band) ? 1 : 0) != layer) continue;
    const Band& band = pp.bands[sl.band];
    const float dy = canvas.bandNow(sl.band).y1 - (band.y + band.h);
    const Rect r = snapRect(canvas.deviceRect(band.laneX0, sl.y + dy, band.laneX1 - band.laneX0, sl.h));
    if (!overlaps(r, clip) || r.x1 - r.x0 < 2.0f || r.y1 - r.y0 < 2.0f) continue;
    anySub = true;
    background(r, th.automation.lane, false);  // TL.4: the arrangement's automation lane look
    dl.addRectFilled({r.x0, r.y0, r.x1, r.y0 + line}, th.arrangement.separator);
    // TL.5: the pin first (filled: pinned; outlined: the track's follow lane), the name after it.
    float lx = r.x0 + 2.0f * us;
    if (const std::optional<Rect> pin = view.subLanePinDevice(i)) {
      const bool pinned = arr != nullptr && sl.band < pp.bands.size() && arr->automation().pinned(pp.bands[sl.band].track, sl.param);
      dl.addRoundedRectFilled(*pin, 2.0f * us, th.surface.sunken);
      paintLanePin(dl, *pin, pinned, pinned ? th.automation.line : th.automation.laneHeaderText, us);
      lx = pin->x1 + 2.0f * us;
    }
    if (fonts && near && r.y1 - r.y0 >= px + 4.0f * us) {
      const std::string label = paramName(p, sl.param, view.context().deviceLibrary());
      const float w = std::min(r.x1 - lx - 2.0f * us, 10.0f * px);
      const float tw = std::min(w, static_cast<float>(ctx.res.text->shape(font, label).advance) + 6.0f * us);
      const float y0 = r.y0 + 2.0f * us, y1 = y0 + px + 2.0f * us;
      if (w > 4.0f * us) {
        dl.addRoundedRectFilled({lx, y0, lx + tw, y1}, 2.0f * us, th.surface.sunken);
        paint::text(ctx, font, toIRect({lx + 3.0f * us, y0, lx + w, y1}), label, th.automation.line, ui::TextAlign::Left);
      }
    }
  }
  // TL.4: each lane framed as a track (with its sub-lanes): a dark inset line round it, its track's colour down its
  // left edge, outside it (the arrangement's header colour bar), a separator between its ruler and its clip row.
  for (uint32_t bi = 0; bi < pp.bands.size(); ++bi) {
    const Band& band = pp.bands[bi];
    if (band.laneH <= 0.0f || (canvas.bandLifted(bi) ? 1 : 0) != layer || view.bandTrack(bi) == nullptr) continue;
    const float dy = canvas.bandNow(bi).y1 - (band.y + band.h);
    const Rect a = laneAreaDevice(canvas, pp, band, dy);
    if (!overlaps({a.x0 - 6.0f * us, a.y0 - 2.0f, a.x1 + 2.0f, a.y1 + 2.0f}, clip) || a.x1 - a.x0 < 2.0f) continue;
    const Rect rl = laneRulerDevice(canvas, pp, band, dy);
    if (!band.folded) dl.addRectFilled({a.x0, rl.y1 - line, a.x1, rl.y1}, th.arrangement.separator);
    dl.addRectStroke({a.x0 - line, a.y0 - line, a.x1 + line, a.y1 + line}, ui::rgba(0, 0, 0, 150), line);
    dl.addRectStroke(a, ui::withAlpha(th.arrangement.separator, 200), line);
    if (band.folded) continue;  // CI.1: its header is in the track's colour
    const float bar = std::max(line, std::round(3.0f * us));
    dl.addRectFilled({a.x0 - line - bar, a.y0 - line, a.x0 - line, a.y1 + line}, ui::mulAlpha(ui::hex(band.colour), band.active ? 1.0f : 0.4f));
  }

  // Their envelopes (the arrangement's bands on this surface; not in the lifted pass: a band dragged by its title has its
  // sub-lanes drawn empty until it lands).
  if (surf != nullptr && anySub && !liftPass && !arr->automation().mode()) arr->automation().paintSurface(ctx, *surf, clip);
  if (!anyWindow && !anySub) return;

  // TX.lane-edit: in automation mode the chosen parameter's envelope over each lane's clips (the arrangement's bands, on
  // this surface), and its name at the lane's top right. (TL.2: paintSurface draws the sub-lanes' envelopes too.)
  if (surf != nullptr && arr->automation().mode() && !liftPass) {
    arr->automation().paintSurface(ctx, *surf, clip);
    if (fonts && near && anyWindow)
      for (int32_t r = 0; r < static_cast<int32_t>(surf->rows().size()); ++r) {
        const Rect body = surf->body(r);
        if (!overlaps(body, clip) || body.y1 - body.y0 < px + 4.0f * us) continue;
        const std::string label = paramShortName(p, arr->automation().chosen(surf->rows()[static_cast<size_t>(r)].id), view.context().deviceLibrary());
        const float w = std::min(body.x1 - body.x0, 8.0f * px);
        // TMM.13-fix2 (MM review contrast table): on a dark pad as wide as the name.
        const float tw = std::min(w, static_cast<float>(ctx.res.text->shape(font, label).advance) + 6.0f * us);
        const float y0 = body.y0 + 2.0f * us, y1 = y0 + px + 2.0f * us;
        ctx.dl.addRoundedRectFilled({body.x1 - tw - 3.0f * us, y0, body.x1 - 1.0f * us, y1}, 2.0f * us, th.surface.sunken);
        paint::text(ctx, font, toIRect({body.x1 - w - 2.0f * us, y0, body.x1 - 2.0f * us, y1}), label, th.automation.line, ui::TextAlign::Right);
      }
  }

  // The playheads, on top (every lane, its clip row or not).
  if (const std::optional<Ticks>& ph = view.lanePlayhead(); ph && static_cast<double>(*ph) >= origin && static_cast<double>(*ph) < origin + spanD)
    for (uint32_t bi = 0; bi < pp.bands.size(); ++bi) {
      const Band& band = pp.bands[bi];
      if (band.laneH <= 0.0f || view.bandTrack(bi) == nullptr || (canvas.bandLifted(bi) ? 1 : 0) != layer) continue;
      const float dy = canvas.bandNow(bi).y1 - (band.y + band.h);
      const Rect body = laneAreaDevice(canvas, pp, band, dy);  // TL.2: down its sub-lanes too
      if (!overlaps(body, clip) || body.x1 - body.x0 < 2.0f || body.y1 - body.y0 < 1.0f) continue;
      const float x = lanePlayheadX(body, static_cast<double>(*ph), origin, spanD);
      dl.addRectFilled({x, body.y0, x + std::max(1.0f, std::round(us)), body.y1}, th.arrangement.playhead);
    }
}

}  // namespace pq::views::project_patch
