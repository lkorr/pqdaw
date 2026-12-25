// See clip_miniature.h. (The note and waveform painting came from lane_window.cpp: TL.1, WF.1, GR.13, SX.3 / SX.4.)

#include "clip_miniature.h"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <vector>

#include "../arrangement/internal.h"
#include "../arrangement/lane_paint.h"
#include "../common/paint.h"
#include "../common/waveform_data.h"
#include "internal.h"
#include "pq/core/time_warp.h"
#include "pq/document/clip_time.h"
#include "pq/ui/waveform.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/view_context.h"
#include "pq/views/waveforms.h"

namespace pq::views::project_patch {

using ui::Rect;
using ui::Rgba;

namespace {

// The tuning a clip's notes resolve in: its override, else its track's (as the arrangement resolves it, so both views
// key the shared preview cache alike).
const doc::TuningDef* clipTuning(const doc::TuningDef* track, const doc::NoteClip& clip, const doc::Project& p) {
  if (clip.tuning.mode != doc::TuningMode::Inherit)
    if (const doc::TuningSlot* s = doc::findTuning(p, clip.tuning.main)) return &s->def;
  return track;
}

// Per-row runs of notes waiting to be emitted (overlapping notes on one pixel row merge: a zoomed-out window draws one
// rect per run, not per note). UI thread only; kept across paints.
struct Run {
  float x0 = 0, x1 = 0;
  bool open = false;
};
std::vector<Run>& runScratch() {
  static std::vector<Run> runs;
  return runs;
}
std::vector<uint16_t>& usedScratch() {
  static std::vector<uint16_t> used;
  return used;
}

// A MIDI clip's notes over [vx0, vx1) of its columns (cx0 = the clip's left edge, device px per tick k): the steady
// notes as rects, the moving ones as the arrangement draws them (arrangement::paintPreviewPaths).
void paintNotes(ui::DrawList& dl, const arrangement::Preview& pv, const doc::NoteClip& clip, Ticks from, Ticks to, double k, float cx0,
                float vx0, float vx1, float by0, int32_t bodyH, Rgba noteCol, float scale) {
  const int32_t noteH = std::clamp(static_cast<int32_t>(std::lround(static_cast<float>(bodyH) * pv.rowFraction)), 1, bodyH);
  const auto span = static_cast<uint32_t>(bodyH - noteH);
  std::vector<Run>& runs = runScratch();
  std::vector<uint16_t>& used = usedScratch();
  if (runs.size() < static_cast<size_t>(bodyH) + 1) runs.resize(static_cast<size_t>(bodyH) + 1);
  used.clear();
  const Rgba offCol = ui::withAlpha(noteCol, 90);
  auto flush = [&](uint16_t row) {
    Run& r = runs[row];
    if (!r.open) return;
    r.open = false;
    const float y = by0 + static_cast<float>(row);
    dl.addRectFilled({r.x0, y, r.x1, y + static_cast<float>(noteH)}, noteCol);
  };
  doc::forEachClipSegment(clip, from, to, [&](const doc::ClipSegment& seg) {
    const double segX = cx0 + static_cast<double>(seg.at - clip.start) * k;
    const Ticks lookFrom = seg.contentFrom - pv.maxLength;
    auto it = std::lower_bound(pv.notes.begin(), pv.notes.end(), lookFrom, [](const arrangement::PreviewNote& n, Ticks t) { return n.start < t; });
    for (; it != pv.notes.end() && it->start < seg.contentTo; ++it) {
      const Ticks a = std::max(it->start, seg.contentFrom), b = std::min(it->end, seg.contentTo);
      if (b <= a) continue;
      float x0 = std::round(static_cast<float>(segX + static_cast<double>(a - seg.contentFrom) * k));
      float x1 = std::round(static_cast<float>(segX + static_cast<double>(b - seg.contentFrom) * k));
      if (x1 - x0 >= 3.0f) x1 -= 1.0f;  // a pixel gap between notes wide enough
      x0 = std::max(x0, vx0);
      x1 = std::min(std::max(x1, x0 + 1.0f), vx1);
      if (x1 <= x0) continue;
      const auto row = static_cast<uint16_t>((static_cast<uint32_t>(it->y) * span + 32767u) / 65535u);
      if (it->flags & arrangement::kPreviewDisabled) {
        const float y = by0 + static_cast<float>(row);
        dl.addRectFilled({x0, y, x1, y + static_cast<float>(noteH)}, offCol);
        continue;
      }
      Run& r = runs[row];
      if (r.open && x0 <= r.x1) {
        r.x1 = std::max(r.x1, x1);
      } else {
        if (r.open) flush(row);
        else used.push_back(row);
        r = {x0, x1, true};
      }
    }
  });
  for (const uint16_t row : used) flush(row);
  const arrangement::PreviewStroke st{k, bodyH, noteH, cx0, by0, vx0, vx1, noteCol, offCol, scale};
  (void)arrangement::paintPreviewPaths(dl, pv, clip, clip.start, clip.length, from, to, st);
}

// The preview of a clip in a paint of this view's own. One the arrangement has not built yet is built now, whatever its
// paint left of its budget (few clips are looked at here). A paint is begun only for that: the cache drops what was not
// drawn for some paints, and a playhead that redraws a column of every track node is not many paints of the arrangement.
const arrangement::Preview* previewOf(arrangement::Model& m, const doc::ClipPtr& clip, const doc::TuningDef* tuning, const doc::Project& p,
                                      doc::TrackId track) {
  if (const arrangement::Preview* pv = m.cachedPreview(clip, tuning, &p)) return pv;
  m.beginPaint(0);
  return m.preview(clip, tuning, &p, track);
}

ArrangementRow rowOf(const doc::Track& t) {
  ArrangementRow row;
  row.id = t.id;
  row.track = &t;
  return row;
}

}  // namespace

void paintClips(const ClipStretch& s) {
  if (!(s.span > 0.0) || !(s.body.x1 > s.body.x0)) return;
  ui::DrawList& dl = s.dl;
  const doc::Project& p = *s.ctx.doc();
  const doc::Track& t = s.track;
  const Rect& body = s.body;
  const float us = s.scale, line = std::max(1.0f, std::round(us));
  const double k = static_cast<double>(body.x1 - body.x0) / s.span;  // device px per tick
  const auto X = [&](Ticks tick) { return body.x0 + static_cast<float>((static_cast<double>(tick) - s.start) * k); };
  const Ticks start = static_cast<Ticks>(std::floor(s.start)), end = static_cast<Ticks>(std::ceil(s.start + s.span));
  size_t i0 = 0, i1 = t.clips.size();
  if (s.model != nullptr) {
    const auto [wFrom, wTo] = s.model->writtenWindow(t, start, end);  // GR.13: audio clips where the groove plays them
    std::tie(i0, i1) = s.model->clips(t).visible(wFrom, wTo);
  }
  const ArrangementRow row = rowOf(t);
  for (size_t ci = i0; ci < i1; ++ci) {
    const doc::ClipSlot& c = t.clips[ci];
    Ticks cs = c.start(), ce = c.end();
    if (c.audio && s.model != nullptr) {
      const arrangement::AudioLayout& L = s.model->audioLayout(row, c.audio);
      cs = L.playStart;
      ce = L.playStart + L.playLength;
    }
    if (ce <= start || cs >= end) continue;
    const float cx0 = std::round(X(cs)), cx1 = std::max(cx0 + 1.0f, std::round(X(ce)));
    const float vx0 = std::max({cx0, body.x0, static_cast<float>(s.clip.x) - 1.0f});
    const float vx1 = std::min({cx1, body.x1, static_cast<float>(s.clip.right()) + 1.0f});
    if (vx1 <= vx0) continue;
    const Rgba colour = s.sounds && c.active() ? arrangement::rgbOf(c.colour()) : arrangement::inactiveColour();
    const float ty1 = body.y0 + s.titleH;
    if (s.titleH > 0.0f) dl.addRectFilled({vx0, body.y0, vx1, ty1}, colour);
    dl.addRectFilled({vx0, ty1, vx1, body.y1}, s.look == ClipLook::Lane ? arrangement::clipBodyColour(colour) : ui::lerp(s.th.face.body, colour, 0.28f));
    if (s.look == ClipLook::Lane && cx0 >= body.x0 && cx0 >= vx0) dl.addVLine(cx0, body.y0, body.y1, ui::lerp(colour, ui::rgba(0, 0, 0), 0.55f), line);
    if (s.text != nullptr && s.titleH >= s.fontPx + 1.0f && vx1 - vx0 > 12.0f * us) {  // the name, from the window's edge when the clip starts left of it
      const float x = vx0 + 3.0f * us;
      paint::text(*s.text, s.font, toIRect({x, body.y0, vx1 - 2.0f * us, ty1}), c.name(),
                  s.model != nullptr ? s.model->clipTextColour(s.th, colour) : ui::rgba(18, 18, 18), ui::TextAlign::Left);
    }
    const float by0 = ty1, by1 = body.y1 - 1.0f;
    const int32_t innerH = static_cast<int32_t>(by1 - by0);
    if (innerH < 3 || cx1 - cx0 < 3.0f || s.model == nullptr) continue;
    const Rgba ink = s.look == ClipLook::Lane ? arrangement::clipNoteColour(colour) : colour;
    if (!c.isAudio()) {
      if (c.clip->notes.empty()) continue;
      const arrangement::Preview* pv = previewOf(*s.model, c.clip, clipTuning(s.tuning, *c.clip, p), p, t.id);
      if (pv == nullptr || (pv->notes.empty() && pv->paths.empty())) continue;
      paintNotes(dl, *pv, *c.clip, std::max(start, c.start()), std::min(end, c.end()), k, cx0, vx0, vx1, by0, innerH, ink, us);
    } else {
      const doc::AudioClip& ac = *c.audio;
      if (!s.ctx.sampleAvailable(ac.sample)) continue;
      const media::WaveformOverview* ov = s.ctx.waveforms().overview(ac.sample);
      if (ov == nullptr) continue;
      const arrangement::AudioLayout& L = s.model->audioLayout(row, c.audio);
      // WF.1: the arrangement's own direct draw (the samples below the overview's resolution).
      const double cx0d = std::round(static_cast<double>(body.x0) + (static_cast<double>(cs) - s.start) * k);
      const arrangement::AudioEnvelope env = arrangement::laneAudioEnvelope(*s.model, row, t.clips, ci, p.timeline->tempoMap);
      // SX.4: a time-stretch clip from its rendered audio (the arrangement's cache).
      const arrangement::WaveSource src = arrangement::clipWaveSource(s.ctx.waveforms(), s.model->shown, t.id, L, nullptr);
      (void)arrangement::paintClipWaveform(dl, s.ctx.waveforms(), *ov, L.shown(), L, env, p.timeline->tempoMap, k, cx0d, vx0, vx1, by0, by1, ink,
                                           std::max(1.0f, us), src);
    }
  }
}

ShownClip shownClip(arrangement::Model* model, const doc::Track& track, Ticks at, bool playing) {
  ShownClip s;
  s.from = at;
  s.to = std::numeric_limits<Ticks>::max();
  const std::vector<doc::ClipSlot>& clips = track.clips;
  if (clips.empty()) return s;
  // GR.13: audio clips lie where the track's groove plays them; the document has them where they are written.
  const TimeWarp groove = model != nullptr && track.kind == doc::TrackKind::Audio ? model->trackWarp(track.id) : TimeWarp{};
  const auto played = [&](Ticks written) { return groove.identity() ? written : groove.fwd(written); };
  const Ticks w = groove.identity() ? at : groove.inv(at);
  const size_t next = static_cast<size_t>(
      std::upper_bound(clips.begin(), clips.end(), w, [](Ticks x, const doc::ClipSlot& c) { return x < c.start(); }) - clips.begin());
  size_t i = next;  // (back over those that are over: one long clip may lie under several short ones)
  while (i > 0 && clips[i - 1].end() <= w) --i;
  s.under = i > 0;
  s.index = s.under ? i - 1 : !playing ? 0 : next < clips.size() ? next : clips.size() - 1;
  const doc::ClipSlot& c = clips[s.index];
  s.start = c.start(), s.end = c.end();
  if (c.audio && model != nullptr) {
    const arrangement::AudioLayout& L = model->audioLayout(rowOf(track), c.audio);
    s.start = L.playStart, s.end = L.playStart + L.playLength;
  }
  s.end = std::max(s.end, s.start + 1);
  if (next < clips.size()) s.to = played(clips[next].start());
  if (s.under) s.to = std::min(s.to, s.end);
  s.to = std::max(s.to, at + 1);
  return s;
}

}  // namespace pq::views::project_patch
