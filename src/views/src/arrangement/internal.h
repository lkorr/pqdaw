#pragma once

// The arrangement view's private parts (T3.8): the row/clip/preview model and the widgets the view is built from.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "pq/core/clip_envelope.h"
#include "pq/core/clip_time.h"
#include "pq/core/time_warp.h"
#include "pq/document/audio_clip.h"
#include "pq/document/clip_time.h"
#include "pq/document/edit_clips.h"
#include "pq/document/model.h"
#include "pq/document/note_bend.h"
#include "pq/document/region_groove.h"
#include "pq/tuning/tuning.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/fine_drag.h"
#include "pq/ui/tile_atlas.h"
#include "pq/ui/radial_menu.h"
#include "pq/ui/widget.h"
#include "pq/media/waveform.h"
#include "pq/views/waveforms.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/sample_drop.h"
#include "edit_surface.h"

namespace pq::views::arrangement {

struct GrooveMark;  // groove_strip.h

// TX.lane-edit: the arrangement's own lanes as an EditSurface (ArrangementView owns it).
class ArrangementSurface final : public EditSurface {
public:
  explicit ArrangementSurface(ArrangementView& view) : view_(view) {}
  ui::Widget& widget() const override;
  bool active() const override;
  std::span<const ArrangementRow> rows() const override;
  int32_t rowAt(float deviceY) const override;
  int32_t clampRow(float deviceY) const override;
  ui::IRect rowLaneRect(int32_t row) const override;
  ui::IRect viewport() const override;
  TimeAxis axis(int32_t row) const override;
  double gridPxPerTick() const override;
  int32_t clipTitleHeight(int32_t row) const override;
  bool tiles() const override { return true; }
  bool zooming() const override;
  void revealTick(Ticks t) override;
  void revealRow(int32_t row) override;
  std::span<const AutomationLaneRow> laneRows() const override;
  ui::IRect laneRect(size_t i) const override;
  std::span<const ArrangementRow> bottomRows() const override;
  ui::IRect pinnedRowRect(size_t i) const override;
  ui::IRect bottomRect() const override;
  void damageAll() override;
  // TX.lane-drop: a row (with its automation lanes) under the pointer, else below the last track (AtEnd).
  std::optional<DropSpot> dropSpotAt(ui::Vec2 device) const override;
  DropInsert dropInsert(const DropSpot& s) const override;

private:
  ArrangementView& view_;
};

// A track's clips as sorted arrays (struct of arrays), rebuilt when the track's snapshot pointer changes. Clips are
// sorted by start (the document keeps them so); maxEnd is the running maximum of the ends, so the first clip that
// reaches past a tick is a binary search even if clips overlapped.
struct ClipIndex {
  const void* node = nullptr;  // the track (or, T6.10, the take lane) snapshot it was built from
  std::vector<Ticks> start, end, maxEnd;
  // Index range of the clips meeting [from, to).
  std::pair<size_t, size_t> visible(Ticks from, Ticks to) const noexcept;
};

// One steady note of a clip's cached preview: content ticks and a vertical position (0 = top = highest pitch).
struct PreviewNote {
  Ticks start = 0;
  Ticks end = 0;
  uint16_t y = 0;      // 0 … 65535 over the clip's pitch range (top → bottom)
  uint16_t flags = 0;  // kPreviewDisabled
  uint32_t pad = 0;
};
inline constexpr uint16_t kPreviewDisabled = 1;

// bug-curve-render: a note of a clip's preview whose pitch moves (a bend, a drawn curve, a vibrato, a warp): its
// effective curve (note_bend.h, as the roll draws it and the playback plays it), drawn as an anti-aliased stroke through
// it (paintPreviewPaths). Cents, flattened once per preview (Preview::pathTolerance); a vibrato also keeps the curve
// without it and its envelope, for the band a zoom too far out for its cycles draws instead.
struct PreviewPath {
  Ticks start = 0, end = 0;
  double cents = 0.0;                 // where the note starts (its resolved pitch)
  std::vector<doc::Breakpoint> pts;   // its curve: cents over ticks from its start (straight segments, or the stored free curve)
  std::vector<doc::Breakpoint> rest;  // a vibrato's note: the curve without it (empty: straight)
  doc::VibratoEnvelope vib;
  double vibPeriod = 0.0;  // ticks; 0: no vibrato
  bool curved = false, restCurved = false;  // a point has a curvature (the stored free curve as it is)
  uint16_t flags = 0;                       // kPreviewDisabled
};

// A clip's preview rendered into the renderer's TileAtlas (T3.8-fix1): a coverage mask in clip-local device px
// (column 0 = the clip's left edge, row 0 = the top of its body) at one zoom and body height. The key is the device
// px per tick and the body height (the clip and tuning are the Preview's own key); `width` follows from them.
struct PreviewTile {
  enum class State : uint8_t { None, Ready, Failed };  // Failed: no room in the atlas at this key (drawn directly)
  ui::TileAtlas::Tile tile;
  double k = 0.0;
  int32_t width = 0;
  int32_t bodyH = 0;
  State state = State::None;
  bool matches(double k2, int32_t bodyH2) const noexcept { return k == k2 && bodyH == bodyH2; }
};

struct Preview {
  doc::ClipPtr clip;                       // keeps the clip alive: the cache key is its address
  const doc::TuningDef* tuning = nullptr;  // the tuning the pitches were resolved in (key), in …
  doc::TuningSlotPtr tuningSlot;           // … this slot. AQ.21: the keys are held: a drag's steps free the one before the
  std::shared_ptr<const doc::Timeline> timeline;  // last, and the next may be made in its memory. The project timeline a
                                                  // vibrato's period was taken from (key)
  std::vector<PreviewNote> notes;          // the steady notes, sorted by start
  Ticks maxLength = 0;                     // longest note (range lookups back off by it)
  std::vector<PreviewPath> paths;          // bug-curve-render: the moving notes, sorted by start
  Ticks maxPathLength = 0;                 // longest moving note
  double hiCents = 0.0, invRange = 0.0;    // the pitch range: y = (hiCents − cents) · invRange (0 … 1; 0: one pitch, mid)
  float rowFraction = 0.25f;               // note height as a fraction of the body height
  uint64_t lastUsed = 0;                   // Model::paintSerial of the last paint that drew it
  PreviewTile tile;                        // the last tile rendered for it (T3.8-fix1)
};

// SX.3: an audio clip's static envelope in arrangement ticks, as the clip player plays it (pq/core/clip_envelope.h is the
// law; audio_sequence.cpp builds the same windows in song samples from the lowering, doc::lowerAudioTrack): the clip
// gain, the fades clamped to the clip (fade-in first) or the 2 ms edge declick where a fade is shorter, the crossfade
// with the left neighbour centred on the boundary (it replaces this clip's fade-in, and the neighbour's fade-out),
// equal gain when the two clips continue one source law across it, else equal power.
struct AudioEnvelope {
  float gain = 1.0f;
  double bodyStart = 0, bodyEnd = 1;
  double inEnd = 0, outStart = 1;
  float inCurve = 0.0f, outCurve = 0.0f;
  double xinStart = 0, xinEnd = 0, xoutStart = 0, xoutEnd = 0;
  bool xinLinear = false, xoutLinear = false;
  // The gain at (fractional) tick t (the waveform's amplitude factor there).
  double at(double t) const noexcept { return static_cast<double>(gain) * clipEnvelopeShape(*this, t, 0.0); }
  // Whether the shape is 1 all over the tick span [a, b) (only `gain` applies there).
  bool flatOver(double a, double b) const noexcept {
    const auto meets = [&](double w0, double w1) { return w1 > w0 && w0 < b && w1 > a; };
    return !meets(bodyStart, inEnd) && !meets(outStart, bodyEnd) && !meets(xinStart, xinEnd) && !meets(xoutStart, xoutEnd);
  }
  friend bool operator==(const AudioEnvelope&, const AudioEnvelope&) = default;
};

// T5.6: an audio clip's waveform tile (as PreviewTile, keyed also by how much of the overview was built; SX.3: and by
// the envelope it was rasterised with, which a neighbour's crossfade changes without changing the clip).
struct AudioTile {
  ui::TileAtlas::Tile tile;
  double k = 0.0;
  int32_t width = 0;
  int32_t bodyH = 0;
  uint64_t built = 0;  // the overview's builtFrames when rendered
  AudioEnvelope env;
  const void* src = nullptr;  // SX.4: the overview it was rasterised from (the sample's, or a rendered waveform's)
  PreviewTile::State state = PreviewTile::State::None;
  bool matches(double k2, int32_t bodyH2, uint64_t built2, const AudioEnvelope& env2, const void* src2) const noexcept {
    return k == k2 && bodyH == bodyH2 && built == built2 && env == env2 && src == src2;
  }
};

// T5.6: how an audio clip's arrangement span maps to source frames, resolved once per clip snapshot and tempo map
// (the Steps transpose resolves through the clip's tuning, which is not per-paint work), and its tile.
struct AudioLayout {
  doc::AudioClipPtr clip;           // key (its address) and keeps it alive
  const TempoMap* tempo = nullptr;  // key, in …
  std::shared_ptr<const doc::Timeline> timeline;  // … this timeline, held as Preview's
  // AQ.21: the tuning a Steps transpose goes by (key; null: another transpose): it says how fast an unwarped clip reads its
  // file and what a warped one's rendered waveform is; and its slot, held.
  const doc::TuningDef* tuning = nullptr;
  doc::TuningSlotPtr tuningSlot;
  std::shared_ptr<const doc::SampleList> samples;  // the table that says the next four (BR25: what is in a file can change)
  uint64_t content = 0;             // the sample's contentHash (with it renderKey changes)
  double rate = 48000.0;            // the sample's rate
  int64_t frames = 1;
  uint32_t channels = 1;
  double ratio = 1.0;               // Off: transpose x detune speed ratio
  double fpt = 0.0;                 // warped: source frames per content tick (the implied segment)
  double fptMin = 0.0;              // warped: the least slope of the warp law (its markers' segments, or fpt)
  double startSec = 0.0;            // Off: tau(start)
  bool constantTempo = true;        // one tempo over the whole song (an Off or rendered clip is one linear piece)
  uint64_t renderKey = 0;           // SX.4: views::clipRenderKey (0: drawn from the source: Off, Re-Pitch)
  // GR.13: the clip as played under its track's groove (Model::audioLayout sets these from doc::audioClipWarps, the
  // builder the engine's image uses): `warp` = the clip's warp Rc (identity: unwarped), kept alive by `warpPool`;
  // `warpKey` its pieces' hash (0: unwarped; a change rebuilds the layout and its tile). The clip is DRAWN over
  // [playStart, playStart + playLength) = [Rc(start), Rc(end)) (the written clip's own span when unwarped), its
  // waveform through Rc (forEachPlayedPiece). A Warp Off clip is moved, not stretched: `drawn` is the clip moved to
  // playStart (doc::audioMovedTo: its own seconds), and what is drawn is `shown()`.
  TimeWarp warp;
  std::shared_ptr<const WarpPool> warpPool;
  uint64_t warpKey = 0;
  Ticks playStart = 0, playLength = 1;
  std::shared_ptr<const doc::AudioClip> drawn;
  const doc::AudioClip& shown() const noexcept { return drawn ? *drawn : *clip; }
  bool followsWarp() const noexcept { return !drawn && !warp.identity(); }  // (its content is read through Rc)
  uint64_t lastUsed = 0;
  AudioTile tile;
};
// GR.13: a warp at a fractional tick (linear between the whole ticks).
inline double warpFwd(const TimeWarp& w, double x) noexcept {
  if (w.identity()) return x;
  const double f = std::floor(x);
  const auto xi = static_cast<Ticks>(f);
  const double a = static_cast<double>(w.fwd(xi)), b = static_cast<double>(w.fwd(xi + 1));
  return a + (b - a) * (x - f);
}
// The layout of `clip` on `track` (no cache: drag previews, the clip view).
AudioLayout makeAudioLayout(const doc::Project& p, doc::TrackId track, const doc::AudioClipPtr& clip);

// Linear gain of a clip gain in dB (the floor is silence), as the lowering computes it (doc::audioClipGain).
inline float clipGainLinear(float db) noexcept { return doc::audioClipGain(db); }

// SX.3: the clips beside clip slot j of a lane (sorted by start) that its envelope depends on: the slot before (a
// crossfade in) and the slot after (its crossfade in is this clip's crossfade out), with their layouts.
struct AudioNeighbours {
  const doc::AudioClip* prev = nullptr;
  const AudioLayout* prevL = nullptr;
  const doc::AudioClip* next = nullptr;
  const AudioLayout* nextL = nullptr;
};
// The envelope of clip `c` (layout L) between its neighbours (none: a drag preview, no crossfade).
AudioEnvelope audioEnvelope(const doc::AudioClip& c, const AudioLayout& L, const TempoMap& tm, const AudioNeighbours& n);
// The source frame clip `c` (layout L) reads at (fractional) arrangement tick t, its law continued past its ends (as the
// clip player's during a crossfade).
double audioSourceFrameAt(const doc::AudioClip& c, const AudioLayout& L, const TempoMap& tm, double t);

// One linear piece of an audio clip's waveform: clip-local device px [xa, xb) show source frames [fa, fb) (mirrored,
// fb at xa, when reverse).
struct AudioPiece {
  double xa = 0, xb = 0;
  double fa = 0, fb = 0;
  bool reverse = false;
};

// Calls f(const AudioPiece&) for the pieces of clip `c` (layout L, device px per tick k) meeting the clip-local window
// [xFrom, xTo). Off: one piece under a single tempo, else pieces of 32 px whose ends are exact (the tempo map); warped:
// one per pass over the content (the loop) and warp-marker segment (SX.3: the law doc::warpFrameAt, as the clip view
// draws it), mirrored for a reversed clip.
template <class F>
void forEachAudioPiece(const doc::AudioClip& c, const AudioLayout& L, const TempoMap& tm, double k, double xFrom, double xTo, F&& f) {
  const double W = static_cast<double>(c.length) * k;
  xFrom = std::max(0.0, xFrom);
  xTo = std::min(W, xTo);
  if (!(xTo > xFrom) || !(k > 0.0)) return;
  if (c.warp == doc::AudioWarp::Off) {
    const double speed = L.rate * L.ratio;
    const double total = c.seconds * speed;
    auto offAt = [&](double x) {  // source frames after the content start at local x (forward)
      const double tick = static_cast<double>(c.start) + x / k;
      const double t0 = std::floor(tick);
      const double s0 = tm.ticksToSeconds(static_cast<Ticks>(t0)), s1 = tm.ticksToSeconds(static_cast<Ticks>(t0) + 1);
      return (s0 + (s1 - s0) * (tick - t0) - L.startSec) * speed;
    };
    auto emit = [&](double xa, double xb) {
      const double oa = offAt(xa), ob = offAt(xb);
      if (!c.reverse) f(AudioPiece{xa, xb, c.contentStartFrame + oa, c.contentStartFrame + ob, false});
      else f(AudioPiece{xa, xb, c.contentStartFrame + total - ob, c.contentStartFrame + total - oa, true});
    };
    if (L.constantTempo) {
      emit(xFrom, xTo);
      return;
    }
    constexpr double kStep = 32.0;
    for (double xa = std::floor(xFrom / kStep) * kStep; xa < xTo; xa += kStep) emit(std::max(xa, xFrom), std::min(xa + kStep, xTo));
    return;
  }
  // RePitch: content ticks to frames; the window mirrored for a reversed clip.
  const double a = c.reverse ? W - xTo : xFrom, b = c.reverse ? W - xFrom : xTo;
  const Ticks from = c.start + static_cast<Ticks>(std::floor(a / k)), to = c.start + static_cast<Ticks>(std::ceil(b / k)) + 1;
  const std::span<const doc::WarpMarker> mk = c.markers;
  forEachClipSegment(c.start, c.length, c.contentStart, doc::contentLoop(c), from, to, [&](const ClipSegment& seg) {
    const double x0 = static_cast<double>(seg.at - c.start) * k;
    const auto emit = [&](double ca, double cb) {
      const double xa = x0 + (ca - static_cast<double>(seg.contentFrom)) * k, xb = x0 + (cb - static_cast<double>(seg.contentFrom)) * k;
      const double fa = doc::warpFrameAt(mk, L.fpt, ca), fb = doc::warpFrameAt(mk, L.fpt, cb);
      if (!c.reverse) f(AudioPiece{xa, xb, fa, fb, false});
      else f(AudioPiece{W - xb, W - xa, fa, fb, true});
    };
    double a = static_cast<double>(seg.contentFrom);
    const auto b = static_cast<double>(seg.contentTo);
    if (mk.size() >= 2) {  // the law bends at every marker strictly inside the pass
      auto it = std::upper_bound(mk.begin(), mk.end(), seg.contentFrom,
                                 [](Ticks v, const doc::WarpMarker& m) noexcept { return v < m.content; });
      for (; it != mk.end() && it->content < seg.contentTo; ++it) {
        emit(a, static_cast<double>(it->content));
        a = static_cast<double>(it->content);
      }
    }
    emit(a, b);
  });
}

// SX.4: where a clip's waveform is drawn from: its sample's overview mapped through the clip (forEachAudioPiece), or its
// rendered audio (Waveforms::rendered; frame j = song sample ticksToSamples(start) + j: forEachRenderedPiece).
struct WaveSource {
  const RenderedWave* rendered = nullptr;
  // BR.V: the parts of the clip's running render that arrived: its frame ranges `done` are drawn from it, the rest
  // from `rendered` (the older render) or the mapped source — the clip fills in instead of changing at the end. Such a
  // clip is drawn directly, its visible columns only (no tile per part: tiles are not freed one by one); its tile is
  // built once, from the whole render.
  const PartialWave* partial = nullptr;
  const doc::Snapshot* doc = nullptr;  // the snapshot it was looked up in (a deep zoom's re-render of dropped frames)
  doc::ClipRef ref;
};

// SX.4: the pieces of a rendered clip's waveform (frames at `rate` from its start) meeting clip-local [xFrom, xTo): one
// under a single tempo, else pieces of 32 px whose ends are exact (the tempo map). Never mirrored (the render is).
// BR.AH: `tm` is the tempo map the render was made under (RenderedWave::tempo), not necessarily the song's now.
template <class F>
void forEachRenderedPiece(const doc::AudioClip& c, const TempoMap& tm, double rate, double k, double xFrom, double xTo, F&& f) {
  const double W = static_cast<double>(c.length) * k;
  xFrom = std::max(0.0, xFrom);
  xTo = std::min(W, xTo);
  if (!(xTo > xFrom) || !(k > 0.0)) return;
  const auto s0 = static_cast<double>(tm.ticksToSamples(c.start, rate));
  auto at = [&](double x) {
    const double tick = static_cast<double>(c.start) + x / k;
    const double t0 = std::floor(tick);
    const double a = tm.ticksToSeconds(static_cast<Ticks>(t0)), b = tm.ticksToSeconds(static_cast<Ticks>(t0) + 1);
    return (a + (b - a) * (tick - t0)) * rate - s0;
  };
  if (tm.segmentCount() == 1) {
    f(AudioPiece{xFrom, xTo, at(xFrom), at(xTo), false});
    return;
  }
  constexpr double kStep = 32.0;
  for (double xa = std::floor(xFrom / kStep) * kStep; xa < xTo; xa += kStep) {
    const double a = std::max(xa, xFrom), b = std::min(xa + kStep, xTo);
    f(AudioPiece{a, b, at(a), at(b), false});
  }
}

// GR.13: the PLAYED window [xFrom, xTo) (device px from the drawn clip's left edge, L.playStart) through the clip's
// warp Rc (audio_sequence.h "Clip warp": the clip offset at song tick y is Rc⁻¹(y) − start): inner(wa, wb, g) is called
// once per linear piece of Rc over the window (between two of the clip's anchors) with that piece's clip-local WRITTEN
// window, and g maps each AudioPiece the inner walk emits back to played px before calling f (linear on the piece, so
// pieces stay linear). `c` is L.shown(). Unwarped, or a Warp Off clip (moved whole: `c` is the moved clip):
// inner(xFrom, xTo, f) alone, cut at the drawn length (an Off clip the groove ends early).
template <class Inner, class F>
void forEachPlayedPiece(const doc::AudioClip& c, const AudioLayout& L, double k, double xFrom, double xTo, Inner&& inner, F&& f) {
  if (!L.followsWarp()) {
    if (L.drawn) xTo = std::min(static_cast<double>(L.playLength) * k, xTo);
    inner(xFrom, xTo, f);
    return;
  }
  xFrom = std::max(0.0, xFrom);
  xTo = std::min(static_cast<double>(L.playLength) * k, xTo);
  if (!(xTo > xFrom) || !(k > 0.0)) return;
  const auto start = static_cast<double>(c.start), played = static_cast<double>(L.playStart);
  WarpCursor cur;
  double ya = played + xFrom / k;
  const double yb = played + xTo / k;
  while (ya < yb) {
    const WarpSegment g = L.warp.segmentAtY(static_cast<Ticks>(std::floor(ya)), cur);
    const double ye = g.yEnd == kNoWarpKnot ? yb : std::min(yb, static_cast<double>(g.yEnd));
    if (!(ye > ya)) break;
    const double s = static_cast<double>(g.dx) / static_cast<double>(g.dy);
    auto written = [&](double y) { return (static_cast<double>(g.x0) + (y - static_cast<double>(g.y0)) * s - start) * k; };
    const double wa = written(ya), wb = written(ye), pa = (ya - played) * k, pb = (ye - played) * k;
    const double m = (pb - pa) / (wb - wa);
    inner(wa, wb, [&](const AudioPiece& p) {
      AudioPiece q = p;
      q.xa = pa + (p.xa - wa) * m;
      q.xb = pa + (p.xb - wa) * m;
      f(q);
    });
    ya = ye;
  }
}

// WF.1: the waveform of clip `c` (layout L, device px per tick k) drawn directly over the device columns [vx0, vx1),
// its left edge at device x `cx0` (a double: at deep zoom it is far outside the view): its linear pieces through
// ui::drawWaveform, scaled by the clip gain; below the overview's resolution the samples under the columns (a window
// asked of `waveforms`: read in the background, the overview drawn stretched meanwhile — `approx`). The arrangement's
// lanes and the project patch view's lane windows both draw with it (audio_paint.cpp).
struct ClipWaveStats {
  uint32_t columns = 0, dots = 0;
  bool approx = false, samples = false, curve = false;
};
// SX.3: multiplied by the clip's envelope `env` (its fades and crossfades) per device column, at draw time. SX.4: from
// `src.rendered` when set (`ov` is then not read), else the sample's overview `ov` mapped through the clip.
ClipWaveStats paintClipWaveform(ui::DrawList& dl, Waveforms& waveforms, const media::WaveformOverview& ov, const doc::AudioClip& c,
                                const AudioLayout& L, const AudioEnvelope& env, const TempoMap& tm, double k, double cx0, float vx0,
                                float vx1, float by0, float by1, ui::Rgba col, float lineWidth, const WaveSource& src = {});
// SX.4: the source a clip in a lane (`row`'s track) is drawn from now: its rendered waveform (or an older render while a
// new one renders, `rendering` set) for a time-stretch clip whose renderer is installed, else its sample. BR.V: `focus`
// is what the asking view shows (a render this call queues starts there).
WaveSource clipWaveSource(Waveforms& waveforms, const doc::Snapshot& shown, doc::TrackId track, const AudioLayout& L, bool* rendering,
                          const RenderFocus* focus = nullptr);
// BR.V: what the arrangement shows of the song, and its playhead (playing) or the line where the transport stands.
RenderFocus renderFocus(const ArrangementView& view, double origin, double k, int32_t widthPx);

// Fade lengths in device px as the clip player plays them (clamped: the fade-in first, then the fade-out).
struct AudioFadesPx {
  float in = 0.0f, out = 0.0f;
};
inline AudioFadesPx audioFadesPx(const doc::AudioClip& c, double k) noexcept {
  const Ticks fi = std::clamp<Ticks>(c.fadeIn.length, 0, c.length);
  const Ticks fo = std::clamp<Ticks>(c.fadeOut.length, 0, c.length - fi);
  return {static_cast<float>(static_cast<double>(fi) * k), static_cast<float>(static_cast<double>(fo) * k)};
}

// The audio handles (hit zones beyond Editor::Hit's -1 / 0 / +1 / 2): the fade-in and fade-out handles at the top of
// the body where each fade ends (the crossfade's end for a crossfaded start), the gain handle at the top centre.
inline constexpr int kZoneFadeIn = 3;
inline constexpr int kZoneFadeOut = 4;
inline constexpr int kZoneGain = 5;
struct AudioHandleRects {
  ui::Rect fadeIn{}, fadeOut{}, gain{};
  bool show = false;  // the clip is wide and tall enough for handles
};
inline AudioHandleRects audioHandles(const doc::AudioClip& c, float cx0, float cx1, float by0, float by1, double k, float scale) noexcept {
  AudioHandleRects h;
  const float hs = std::max(4.0f, std::round(6.0f * scale));
  if (cx1 - cx0 < 5.0f * hs || by1 - by0 < hs + 2.0f) return h;
  h.show = true;
  const AudioFadesPx f = audioFadesPx(c, k);
  float xin = c.crossfadeIn > 0 ? cx0 + static_cast<float>(static_cast<double>(c.crossfadeIn - c.crossfadeIn / 2) * k) : cx0 + f.in;
  xin = std::clamp(xin, cx0 + 0.5f * hs, cx1 - 1.5f * hs);
  const float xout = std::clamp(cx1 - f.out, xin + hs, cx1 - 0.5f * hs);
  const float x0 = std::round(xin - 0.5f * hs), x1 = std::round(xout - 0.5f * hs);
  h.fadeIn = {x0, by0, x0 + hs, by0 + hs};
  h.fadeOut = {x1, by0, x1 + hs, by0 + hs};
  const float mid = std::round(0.5f * (cx0 + cx1)), gw = std::round(2.5f * hs);
  h.gain = {mid - std::round(0.5f * gw), by0, mid - std::round(0.5f * gw) + gw, by0 + std::max(3.0f, std::round(0.6f * hs))};
  return h;
}

class Model {
public:
  doc::Snapshot shown;
  std::vector<ArrangementRow> rows;
  // T3.15: the automation lanes shown under the rows (in row order), and every lane of the project by parameter
  // (sorted by ParamRef; rebuilt with the rows).
  std::vector<AutomationLaneRow> laneRows;
  std::vector<TakeLaneRow> takeRows;  // T6.10: the take lanes shown under the rows (in row order)
  struct LaneEntry {
    doc::ParamRef param;
    doc::TrackId owner;
    const doc::AutomationLane* lane = nullptr;
  };
  std::vector<LaneEntry> laneIndex;
  LaneLookup lane(const doc::ParamRef& r) const noexcept {
    const auto it = std::lower_bound(laneIndex.begin(), laneIndex.end(), r,
                                     [](const LaneEntry& e, const doc::ParamRef& x) { return e.param < x; });
    return (it != laneIndex.end() && it->param == r) ? LaneLookup{it->owner, it->lane} : LaneLookup{};
  }
  int32_t contentHeight = 0;  // device px of all rows
  std::vector<ArrangementRow> bottomRows;  // returns + master (T3.10), y from the top of the pinned area
  int32_t bottomHeight = 0;                // device px of the bottom rows
  Ticks songEnd = 0;          // last clip end / loop end / last locator, at least 8 bars (rebuilt with the rows)
  ArrangementView::Stats stats;

  // The clip index of a track (by id; rebuilt when the track pointer changed).
  const ClipIndex& clips(const doc::Track& t);
  // T6.10: the clip index of a take lane (by lane id; rebuilt when the lane pointer changed).
  const ClipIndex& clips(const doc::TakeLane& l);
  // The preview of a clip resolved in `tuning` (cached by clip pointer + tuning + p's timeline), or nullptr when it is
  // not cached and this paint's build budget is spent (buildsDeferred is then set). A clip whose notes need the clip to
  // resolve (a Ratio anchored to a note, a curve record, a group) is resolved as a clip of `track` in `p`
  // (doc::resolveClipPitches: its exact pitches, and its moving notes as PreviewPath: anti-aliased strokes).
  Preview* preview(const doc::ClipPtr& clip, const doc::TuningDef* tuning, const doc::Project* p, doc::TrackId track);
  // The cached preview, or nullptr (never builds).
  Preview* cachedPreview(const doc::ClipPtr& clip, const doc::TuningDef* tuning, const doc::Project* p) noexcept;
  // Per lanes paint: resets the build budget (0 = unlimited); after it, drops old previews beyond the cache bound.
  void beginPaint(uint32_t buildBudgetNotes) noexcept;
  void endPaint();
  bool buildsDeferred = false;    // a preview was not built for lack of budget (paint again)
  bool skippedForZoom = false;    // a dense clip skipped its preview while zooming (repaint when the zoom settles)
  bool tilesAfterZoom = false;    // a paint while zooming wanted tiles at a new zoom (build them when it settles)
  // T3.8-fix1, per lanes paint: a clip wanted a tile it does not have at this key (build them once the zoom has
  // settled); a clip was drawn approximately (a stale tile stretched, or its body without notes: repaint once built);
  // note rects the fallback for missing tiles emitted.
  bool tilesMissing = false;
  bool approxDrawn = false;
  bool approxForZoom = false;  // ... of which a clip skipped only because the zoom is changing
  // ... and where: device px from the top of the lanes, over all of them (AQ.21: only that is painted again).
  int32_t approxTop = 0, approxBottom = 0;
  void drewApprox(float top, float bottom, const ui::IRect& lanes) noexcept {
    const auto y0 = static_cast<int32_t>(std::floor(top)) - 1 - lanes.y, y1 = static_cast<int32_t>(std::ceil(bottom)) + 1 - lanes.y;
    approxTop = approxBottom > approxTop ? std::min(approxTop, y0) : y0;
    approxBottom = std::max(approxBottom, y1);
    approxDrawn = true;
  }
  uint32_t fallbackRects = 0;
  // BR.AD: clips drawn approximately by a paint that covered only part of them (a playhead strip): the strip may show
  // another representation than its neighbours (stretched tile, direct rects, nothing). Their visible boxes are damaged
  // in the next frame (LaneCanvas::onFrame), so each such clip is painted whole, in one representation.
  std::vector<ui::IRect> repaintClips;
  // After a document change: drops tuning objects and, when the caches outgrew the project, entries for clips and
  // tracks that are gone.
  void afterDocumentChange(size_t clipsInProject);
  void clear();
  size_t previewCount() const noexcept { return previews_.size(); }
  void dropPreviews() noexcept {
    previews_.clear();
    cachedNotes_ = 0;
  }
  size_t cachedNotes() const noexcept { return cachedNotes_; }
  void setCacheLimit(size_t notes) noexcept { cacheLimitNotes_ = notes; }

  // T5.6: the audio layout of a clip on a row (cached by clip snapshot and tempo map).
  AudioLayout& audioLayout(const ArrangementRow& row, const doc::AudioClipPtr& clip);
  // GR.13: the track's groove warp R (identity: none). Audio clips are drawn where it puts them: clip edges at R(edge).
  TimeWarp trackWarp(doc::TrackId track);
  // GR.13: the written ticks whose audio clips may be drawn in the played window [from, to) of `track`'s lane.
  std::pair<Ticks, Ticks> writtenWindow(const doc::Track& track, Ticks from, Ticks to);
  size_t audioLayoutCount() const noexcept { return audio_.size(); }
  void dropAudioLayouts() noexcept { audio_.clear(); }
  // Overlay geometry (fade curves, crossfades, handles) of clips whose waveform is a queued tile: appended to the
  // draw list by flushTiles after the quads. Untextured geometry only.
  ui::DrawList overlay;
  ui::DrawList pathScratch;  // bug-curve-render: a tile's moving-note strokes before they are rasterised into it

  // Clip-name colour per clip colour (textOn is not for per-frame use).
  ui::Rgba clipTextColour(const ui::Theme& th, ui::Rgba fill);

  // Paint scratch (kept across frames: painting does not allocate once warm).
  struct Pending {
    int32_t x0 = 0, x1 = 0;  // clip-local columns
    bool open = false;
  };
  std::vector<Pending> pending;     // per pixel row of a clip body
  struct RectOut {
    float x0, y0, x1, y1;
    ui::Rgba col;
  };
  std::vector<RectOut> rects;  // a clip's preview rects, emitted in one reservation
  // Tile quads and the borders of their clips, emitted after the rows (grouped by tile page: one draw command per
  // page instead of two texture switches per clip; T3.8-fix1).
  struct TileQuad {
    uint32_t page;
    float x0, y0, x1, y1;
    float u0, v0, u1, v1;
    ui::Rgba col;
  };
  std::vector<TileQuad> tileQuads;
  std::vector<RectOut> deferredRects;
  std::vector<uint16_t> usedRows;
  std::vector<const doc::Track*> members;  // a group's member tracks (group summaries)
  // T6.10: buildAudioTiles' scratch (the visible audio strips: track rows and take lanes).
  struct AudioStrip {
    const ArrangementRow* row;
    const std::vector<doc::ClipSlot>* clips;
    const ClipIndex* ix;
    int32_t h;
  };
  std::vector<AudioStrip> audioStrips;

  // GR.14: a track's groove warp (identity: no section), for the note previews drawn as played.
  TimeWarp noteWarp(doc::TrackId t) {
    refreshRegionWarps();
    return regionWarps_.noteWarp(t);
  }
  // GL.7: the compile count of the groove warps (a groove automation edit moves the warped clips: they repaint).
  uint64_t regionGeneration() {
    if (shown != nullptr) refreshRegionWarps();
    return regionGen_;
  }

private:
  const tuning::Tuning* tuningFor(const doc::TuningDef* def);

  std::unordered_map<uint32_t, ClipIndex> clipIndex_;            // by raw track id
  std::unordered_map<uint32_t, ClipIndex> takeIndex_;            // T6.10: by raw take lane id
  std::unordered_map<const doc::NoteClip*, Preview> previews_;
  std::unordered_map<const doc::AudioClip*, AudioLayout> audio_;  // T5.6
  // GR.9 / GL.5: the project's groove warps, recompiled when RegionWarps::keyOf changes (as ProjectLink's);
  // regionGen_ counts the compiles.
  void refreshRegionWarps();
  // GR.13: per audio track under a groove, its clips' warps (doc::lowerAudioTrack + doc::audioClipWarps: what the
  // engine's image is built from), rebuilt when the track, the timeline or the grooves change.
  struct ClipWarpInfo {
    WarpRange range;
    uint64_t key = 0;
    Ticks playStart = 0, playLength = 1;
  };
  struct TrackClipWarps {
    const doc::Track* track = nullptr;
    const doc::Timeline* timeline = nullptr;
    uint64_t gen = 0;
    std::shared_ptr<WarpPool> pool;
    std::unordered_map<uint32_t, ClipWarpInfo> clips;  // by raw clip id (warped clips only)
  };
  std::unordered_map<uint32_t, TrackClipWarps> clipWarps_;  // by raw track id
  const TrackClipWarps* trackClipWarps(const ArrangementRow& row);
  doc::RegionWarps regionWarps_;
  const doc::Project* regionProject_ = nullptr;
  doc::RegionWarps::Key regionKey_;
  uint64_t regionGen_ = 0;
  uint64_t paintSerial_ = 0;
  uint32_t budgetLeft_ = 0;
  bool unlimited_ = true;
  bool builtThisPaint_ = false;
  void recountNotes() noexcept;
  size_t cachedNotes_ = 0;    // notes held by previews_
  size_t cacheLimitNotes_ = arrangement_metrics::kPreviewCacheNotes;
  size_t peakNotes_ = 0;      // most note rects one paint drew since the last trim
  uint64_t nextTrim_ = 0;
  std::unordered_map<const doc::TuningDef*, std::optional<tuning::Tuning>> tunings_;
  std::vector<double> centsScratch_;
  std::vector<uint8_t> movingScratch_;
  struct TextColour {
    ui::Rgba fill = 0, text = 0;
    const ui::Theme* theme = nullptr;
  };
  TextColour textColours_[16];
  uint32_t textNext_ = 0;
};

// ---- Editing (T3.9) -------------------------------------------------------------------------------------------

enum class DragKind : uint8_t {
  None,
  Move,    // the selected clips by (dt, rows); Alt held = Copy (the originals stay)
  Resize,  // one edge of every selected clip by dt
  Range,   // a time selection over rows (selects the clips it touches)
  Slide,   // BR25.D: what the selected clips play, by dt under their bounds (Ctrl + Shift on a body)
  // T5.6, audio clips (one store gesture each, edited live: the document follows the pointer, one undo step):
  Fade,    // a fade handle: its length (Alt at the press: its curve); past the edge onto an adjacent clip: a crossfade
  Gain,    // the gain handle: vertical, Shift fine
};

// Where a clip is drawn: its own bounds, or a drag preview's.
struct ClipGeom {
  Ticks start = 0;
  Ticks length = 0;
  Ticks contentStart = 0;  // (a note clip's)
  doc::AudioClipPtr slid{};  // BR25.D: an audio clip whose content is being slid, as it plays then (null: as it is)
};

// A clip of a Move / Resize / Slide drag as it was at the press, and the row it was on (T5.6: a note or an audio clip).
struct DragClip {
  doc::ClipRef ref;
  doc::ClipSlot clip;
  int32_t row = -1;
  ClipGeom slid{};  // Slide: as it is drawn now
};

// TB.10: one clipboard for all open projects (pq/views/clipboards.h); a duplicate fills one of its own.
using Clipboard = ClipClipboard;
using ClipboardEntry = ClipClipboard::Entry;

class Editor {
public:
  explicit Editor(ArrangementView& view);
  ~Editor();

  // --- selection ---
  const ArrangementView::Selection& selection() const noexcept { return sel_; }
  void setSelection(ArrangementView::Selection s, bool showInClipView);
  // SEL.1: the selection a command, an undo or a Ctrl+click ends with. Where its highlight begins at another time than the one
  // before (the copy Ctrl+D made, clips moved by keys or a drag), the start marker goes there too (ViewContext::startAtRange); not
  // while a drag is going on, which ends with a range of its own. A paste and a split leave the marker (AU.7): plain setSelection.
  void selectResult(ArrangementView::Selection s, bool showInClipView);
  bool selected(doc::ClipId id) const noexcept {
    return !ids_.empty() && std::binary_search(ids_.begin(), ids_.end(), id.value);
  }
  bool trackSelected(doc::TrackId id) const noexcept {
    return !trackIds_.empty() && std::binary_search(trackIds_.begin(), trackIds_.end(), id.value);
  }
  ArrangementView::Selection selectionOfClips(std::vector<doc::ClipRef> clips) const;
  void afterDocumentChange(const doc::StoreEvent& e);

  // --- input (LaneCanvas forwards everything but the wheel) ---
  // TX.lane-edit: on the surface bound now (Surfaces::Bind; the arrangement's when none); a gesture keeps the surface it
  // began on until it ends.
  bool pointer(const ui::PointerEvent& e);
  // GR.14: a time-selection press on a row whatever clip is under it (groove mode's row bodies); the moves and the
  // release go through pointer().
  void pressTime(const ui::PointerEvent& e);
  // The surface a drag runs on (null: no drag): its previews are drawn there only.
  const EditSurface* dragSurface() const noexcept { return drag_.kind != DragKind::None ? drag_.surface : nullptr; }
  void cancelDrag();
  bool clipDragHolds() const;  // SW-A-21: a Move / Resize drag still matches the document (rows, dragged clips)
  // SW-A-23: a modifier pressed or let go mid-drag applies at once (Alt turns a move into a copy and back), as if the
  // pointer had moved where it is.
  void modsChanged(ui::Mods m);
  // T5.12: the clips being moved leave the arrangement: a Clips drag session (pq/ui/drag.h) takes over. False when none
  // could start (the move goes on).
  bool dragClipsOut();
  // The user abandoned the drag (Esc, capture or window focus lost: T3.x-fix-edit, M3 review L19): as cancelDrag, and
  // a time-selection drag puts back the selection from before its press (not the partial band).
  void abortDrag();
  // BR25.B: what a click on a track does, the one place for all that show tracks (the headers, the mixer's strips, the
  // Visualizer's names): it selects the track; with Ctrl it adds it, or takes it out; with Shift it selects every track
  // listed from the one clicked before to it (a folded group is one; the returns and the master come after the tracks),
  // with Ctrl+Shift on top of what is selected.
  void selectTrack(doc::TrackId id, ui::Mods mods, bool takeFocus = true);
  // Tracks are what is selected: no clip, no time range and no insert marker. Ctrl+D, Ctrl+C, Ctrl+X and Delete are theirs.
  bool tracksPicked() const noexcept;
  // Arrow keys (T3.x-fix-look): the insert marker one grid cell left / right (from the time selection's start, else
  // the start marker; the selected tracks stay), the track selection one row up / down.
  void nudgeMarker(int32_t cells);
  void stepTrack(int32_t rows);
  // T4.16b keys (Live): whether Left / Right move the selected clips (clips selected, not a range drag) instead of
  // the marker; the clips by grid cells / by drag::kFineNudge (Alt) off the grid (one undo step each); Shift+Left /
  // Right move the time selection's end by a grid cell (the clips it then touches are selected, as a range drag);
  // Esc drops the clips and the time selection (the tracks stay selected).
  bool clipsNudgeable() const noexcept { return !sel_.clips.empty() && !sel_.range; }
  bool nudgeClips(int32_t cells);
  bool nudgeClipsFine(int32_t dir);
  // T4.17 (Live): Up / Down with clips selected move them to the nearest track above / below that takes every one of
  // them (MIDI clips onto MIDI tracks, audio clips onto audio tracks; groups skipped), same start, one undo step; the
  // moved clips stay selected. False when no track takes them.
  bool moveClipsRows(int32_t dir);
  // T4.17: Home / End put the insert marker at the arrangement's start / at the end of its last clip.
  void markerTo(bool end);
  void extendTime(int32_t cells);
  bool deselect();

  // --- affordances (T4.16b) ---
  // The cursor for the pointer at `p`: a drag's own, else what a press there would do (hitTest, as press()).
  ui::Cursor cursorAt(ui::Vec2 p) const;
  // The clip part a press would grab, highlighted (Live): the title strip (move) or an edge (resize). zone as Hit
  // (−1 / +1 edges, 0 title; the body selects time and is not highlighted). A change damages the two clips' boxes.
  struct HoverPart {
    doc::ClipRef ref{};
    int8_t zone = 0;
    bool operator==(const HoverPart& o) const noexcept { return ref.clip == o.ref.clip && ref.track == o.ref.track && zone == o.zone; }
  };
  const HoverPart& hoverPart() const noexcept { return hover_; }
  void hoverAt(ui::Vec2 p);
  void clearHover();

  // --- paint queries ---
  DragKind dragKind() const noexcept { return drag_.moved ? drag_.kind : DragKind::None; }
  bool dragging() const noexcept { return drag_.kind != DragKind::None; }
  uint8_t dragScrolls() const noexcept;  // AU.6: ui::Widget::dragScrolls of the widget it runs on
  // A gain or fade handle's drag (it edits the document live): ui::Widget::holdsMoves of the widget it runs on.
  bool holdsMoves() const noexcept { return drag_.kind == DragKind::Fade || drag_.kind == DragKind::Gain; }
  // A clip whose original is not drawn (it is being moved or resized: its preview is drawn instead).
  bool hiddenWhileDragging(doc::ClipId id) const noexcept {
    return drag_.moved && (drag_.kind == DragKind::Resize || (drag_.kind == DragKind::Move && !drag_.copy)) && selected(id);
  }
  // The time selection overlay is hidden while the selected clips are moved or resized (it follows them on
  // release); a copy leaves it where the originals are.
  bool showTimeSelection() const noexcept {
    return !(drag_.moved && (drag_.kind == DragKind::Resize || (drag_.kind == DragKind::Move && !drag_.copy)));
  }
  const std::vector<DragClip>& dragClips() const noexcept { return drag_.clips; }
  // BR25.D: where and how a clip of the lanes is drawn: as it is, or with the content a Slide drag gives it.
  ClipGeom geomOf(const doc::ClipSlot& c) const;
  // Preview of a dragged clip: target row and geometry (false: not drawn).
  bool preview(const DragClip& c, int32_t& row, ClipGeom& g) const noexcept;
  // ZW.7: the document as the release would leave it now, and the clips the drag has there (a copy's: new ones). nullopt: no
  // clip drag, or one that changes nothing yet. It makes the edit: once per change of dragStep, not per paint.
  struct DragResult {
    doc::Snapshot doc;
    std::vector<doc::ClipRef> clips;
  };
  std::optional<DragResult> dragResult() const;
  // Differs whenever dragResult() may.
  struct DragStep {
    DragKind kind = DragKind::None;
    Ticks dt = 0;
    int32_t drow = 0;
    bool copy = false;
    bool operator==(const DragStep&) const noexcept = default;
  };
  DragStep dragStep() const noexcept { return {dragKind(), drag_.dt, drag_.drow, drag_.copy}; }

  // --- edits ---
  bool deleteSelection();
  bool copySelection();
  bool cutSelection();
  bool paste();
  bool duplicateSelection();
  bool splitSelection();
  // ZW.4: ViewContext::pickClipTime: what a click (an empty range) or a drag on the clip's body selects.
  void pickTime(const doc::ClipRef& ref, std::optional<TickRange> r, std::optional<TickRange> group);
  bool consolidateSelection();
  bool insertMidiClip();
  bool insertTime();
  bool duplicateTime();
  bool deleteTime();
  bool loopSelection();
  bool toggleActive();
  bool reverseSelection();  // BR.E: R
  void selectAll();
  void selectTime(Ticks start, Ticks end);  // BR17.C
  bool hasClipboard() const noexcept { return !ctx_.clipboards().clips.clips.empty() || !ctx_.clipboards().tracks.set.empty(); }
  ui::Menu* openContextMenu(ui::Vec2 at);
  // SX.6: the clip popup (pq/views/audio_clip/clip_menu.h, a modeless ui::RadialMenu): open while the selection is
  // exactly one audio clip (popupTarget; invalid: none), around that clip's part on the surface it was last pressed on
  // (the arrangement's lanes or the circuit view's band lanes; that one hidden or the clip not on it: the first active
  // surface that has the clip's row — switching views moves the popup), centred on where the clip was pressed (a time in the clip; else the part's centre). syncClipPopup puts it right and runs on
  // every selection, document and time-window change and after every layout (vertical scroll, track heights): it
  // follows the clip; it is hidden while the clip is out of view and while a drag runs (popupHiddenByDrag: an editor
  // drag once it moved, an automation or take gesture, a ruler loop / locator edit; dragStateChanged, from the pointer
  // paths, syncs when that flips) and closed for any other selection. dismissClipPopup (Esc: true when it was shown)
  // closes it until the selected clips change; toggleClipPopup (Ctrl+Space) dismisses / brings it back. clipMenu: the
  // open popup, else nullptr.
  doc::ClipRef popupTarget() const;
  void syncClipPopup();
  void dragStateChanged();
  bool clipPopupShown() const noexcept;
  bool dismissClipPopup();
  void toggleClipPopup();
  ui::RadialMenu* clipMenu() const noexcept { return clipMenu_ ? *clipMenu_ : nullptr; }

  // --- tracks (T3.10, tracks.cpp) ---
  bool newTrack(doc::TrackKind kind);
  bool groupSelection();
  bool ungroupSelection();
  // BR23.A (ticket 2026-12-22_18-03-31, as in Live): a drag of a track's header moves the track (a selected one: every
  // selected track) between, into and out of groups: a line shows the place, indented to the group it is in, a frame the
  // folded group it goes into; one undo step at the release, Esc drops nothing. Returns and the master stay put.
  // A row's upper half: before it. Its lower half: after it, or first inside an open group; after the LAST track of a group
  // the half is split: inside the group, then after it (per level). A folded or empty group's middle third: into it.
  struct TrackDrop {
    doc::TrackId parent;     // invalid: the top level
    doc::TrackId before;     // invalid: at the end of the parent
    int32_t y = 0;           // the line: device px from the top of the track content
    int32_t parentRow = -1;  // the row of `parent`
    bool into = false;       // onto a folded or empty group: framed instead of a line
    friend bool operator==(const TrackDrop&, const TrackDrop&) = default;
  };
  void pressTrack(doc::TrackId id, const ui::PointerEvent& e);
  void dragTracks(ui::Vec2 pos);
  void releaseTracks();
  void cancelTrackDrag();
  bool trackPressed() const noexcept { return trackDrag_.pressed.valid(); }
  bool draggingTracks() const noexcept { return trackDrag_.moved; }
  const std::optional<TrackDrop>& trackDrop() const noexcept { return trackDrag_.drop; }
  bool deleteTracks();
  // BR25.B (pq/document/edit_track_copy.h): whole tracks — groups with their members — with all that is on them; a copy goes
  // right after the last of them (a paste: after the last selected track), and the copies are selected. One undo step.
  bool duplicateTracks();
  bool copyTracks();
  bool cutTracks();
  bool tracksSelected() const noexcept { return tracksAlone(sel_); }
  bool pasteTracks();
  bool renameSelection();
  std::vector<doc::TrackId> soloTargets() const;  // BR22.A: S
  bool soloSelection();
  bool setTracksColour(doc::Colour c);
  // FZ.3: Freeze / Unfreeze the selected tracks (groups: their members; one undo step; ViewContext::setTracksFrozen).
  // freezeItem: the menus' entry — "Unfreeze Track" when every MIDI / audio track of the selection is frozen, else
  // "Freeze Track" (disabled without one); FZ.4: then "Flatten" (enabled when every MIDI / audio track of the selection
  // is frozen and plays its render: FreezeView Ready) and "Bounce to New Track" (the active ones; the time selection's
  // range, else the whole tracks). Both start a render edit (ViewContext::startRenderEdit).
  bool freezeSelection(bool frozen);
  bool flattenSelection();
  bool bounceSelection();
  void freezeItems(std::vector<ui::MenuItem>& items);
  ui::MenuItem exportMidiItem();  // MF.3: the clip menu's Export MIDI submenu
  ui::Menu* openTrackMenu(doc::TrackId id, ui::Vec2 at);
  ui::Widget* openColourPicker(ui::Vec2 at);
  // Selects exactly these tracks (after a track edit).
  void selectTracks(std::vector<doc::TrackId> tracks);

  // Device rect of a clip on a row (window coordinates) of the current surface, and of a surface.
  ui::IRect clipBox(int32_t row, Ticks start, Ticks end) const noexcept { return clipBox(geo(), row, start, end); }
  static ui::IRect clipBox(const EditSurface& s, int32_t row, Ticks start, Ticks end) noexcept;
  // GR.13: the box of a clip as drawn (an audio clip under a groove: where the groove plays it).
  ui::IRect playedClipBox(const EditSurface& s, int32_t row, const doc::ClipSlot& c) const;
  ui::IRect playedClipBox(int32_t row, const doc::ClipSlot& c) const { return playedClipBox(geo(), row, c); }
  // The snap grid: GL.6 — inside a groove section of the grid track (the track under the pointer's last press / drag,
  // else the first selected track) the section's metric grid (trackGridSections: its beats and sub-beats), the shared
  // grid elsewhere. (Public for TF.1: the transform menu's "Grid" rate.)
  Grid grid() const noexcept;

private:
  struct Drag {
    DragKind kind = DragKind::None;
    EditSurface* surface = nullptr;  // TX.lane-edit: the surface the gesture began on
    bool moved = false;
    bool copy = false;
    doc::ops::ClipEdge edge = doc::ops::ClipEdge::End;
    ui::Vec2 press{};
    double pressTick = 0.0;  // AU.6: `press` in time: it stays there when the view scrolls or zooms
    ui::Vec2 last{};  // SW-A-23: the latest pointer position (a modifier change re-runs the drag there)
    int32_t pressRow = -1;
    Ticks origin = 0;  // snapping origin (Move: the pressed clip's start; Resize: its edge; Range: the anchor)
    Ticks dt = 0;
    int32_t drow = 0;
    Ticks minDt = 0, maxDt = 0;  // clamps (start ≥ 0, length ≥ 1)
    std::vector<DragClip> clips;
    std::vector<doc::TrackId> rowIds;  // SW-A-21: the surface's rows at the press (Move / Resize), to see them change
    std::vector<ui::IRect> damage;  // the preview's rects last frame
    // Range
    int32_t anchorRow = -1;
    bool additive = false;
    std::vector<doc::ClipRef> base;
    doc::ClipRef pressed{};  // the clip pressed (none: empty lane space)
    // A press on a clip of a multiple selection: on release without a move, select just it (Live).
    bool collapseOnClick = false;
    // TL.4: a plain click on a clip's title / edge / handle places the start marker here on release. BR25.D: so does a
    // press that moved but never changed anything (`changed`); clickInserts: off the title strip it leaves the insert
    // marker there too (Selection::insert), as a click in the body does.
    std::optional<Ticks> clickTick;
    bool clickInserts = false;
    bool changed = false;
    // T5.6 Fade / Gain: the clip, its state at the press, which handle, and how (Alt: the curve).
    doc::AudioClipPtr audio;
    int zone = 0;
    bool curve = false;
    ui::FineValue gain;  // (dB)
  };
  struct Hit {
    int32_t row = -1;
    doc::ClipRef ref{};
    const doc::ClipSlot* clip = nullptr;
    int zone = 0;  // −1 left edge, +1 right edge, 0 title strip, 2 body; T5.6 audio: kZoneFadeIn / FadeOut / Gain
    bool inBody = false;  // under the title strip (an edge or a handle there too)
  };
  Hit hitTest(ui::Vec2 p) const;
  void setHover(HoverPart h);
  // TX.lane-edit: the surface of the running gesture, else the bound one.
  EditSurface& geo() const noexcept;
  // A clip's box (with a crossfade's X) damaged on every active surface.
  void damageClip(const doc::ClipRef& ref);
  // Clips of rows r0 … r1 (with selectedTracksOnly: only the selected tracks' rows) meeting [s, e), plus `base`;
  // sorted and de-duplicated by id.
  void adoptRangeClips();  // BR.E: the time range's clips after an edit cut them at its edges
  std::vector<doc::ClipRef> clipsMeeting(int32_t r0, int32_t r1, bool selectedTracksOnly, Ticks s, Ticks e,
                                         std::vector<doc::ClipRef> base) const;
  doc::TrackId gridTrack() const noexcept;
  Ticks snapTick(Ticks t) const noexcept;
  Ticks tickAt(int32_t row, float x) const noexcept;  // on that row's time axis
  int32_t clampRow(float y) const noexcept;
  int32_t rowOf(doc::TrackId id) const noexcept;
  void press(const ui::PointerEvent& e);
  void pressLane(const ui::PointerEvent& e, int32_t row);  // empty lane space: marker / time selection
  void dragTo(const ui::PointerEvent& e);
  void release(const ui::PointerEvent& e);
  void beginClipDrag(DragKind kind, const Hit& h);
  void toggleClip(const doc::ClipRef& r);  // in or out of the selection
  // BR25.D: a Slide drag that goes its first step (false: refused), the content moved to drag_.dt, and those clips repainted.
  bool beginSlide();
  void slide();
  void damageSlide();
  // TL.4: a click on a lane's time (empty space or a clip; not a clip drag) is where Play starts: the start marker
  // there; stopped, the playhead too; playing, the next Play (or Stop, then Play) starts there.
  void placeStart(Ticks t);
  void clicked(const Drag& d, ui::Mods mods);  // a press on a clip that turned out to be a click
  // T5.6: the audio handles (one store gesture per drag).
  void beginAudioDrag(const Hit& h, ui::Mods mods);
  void audioDragTo(const ui::PointerEvent& e);
  // Trim limits of an audio clip (warp Off / unlooped RePitch: the file's ends), as deltas of its start / end edge.
  void audioTrimLimits(const doc::AudioClip& c, Ticks& minStartDt, Ticks& maxEndDt) const;
  void updateRange(ui::Vec2 p);
  doc::ops::EditResult dragEdit(const Drag& d, doc::IdSource& ids) const;  // what a Move, Resize or Slide drag comes to
  void commitDrag();
  void damageDragPreview();
  void damageSelection(const ArrangementView::Selection& a, const ArrangementView::Selection& b);
  void damageRows(const ArrangementView::Selection& s, double t0, double t1, bool fullRows);
  bool spanOf(const ArrangementView::Selection& s, double& t0, double& t1) const;
  // Selected tracks expanded to MIDI tracks (a selected group stands for its MIDI members, folded or not).
  std::vector<doc::TrackId> midiTracks() const;
  // T5.6: the same with audio tracks too (the tracks clips live on).
  std::vector<doc::TrackId> clipTracks() const;
  bool frozenTrack(doc::TrackId id) const;  // FZ.3: Track::frozen
  // AU.7: what the context menu acts on: a right press outside the selected clips and range chooses its place as a click does
  // (the clip, or the track, and the marker there), but starts no drag and leaves alone where Play starts.
  void pointMenu(const Hit& h, ui::Vec2 pos);
  // Where clips are copied from and pasted to: the MIDI and audio tracks of the rows, in order, a folded group standing for
  // its members (AU.3: they were left out, and Cut deleted what it had not copied).
  std::vector<doc::TrackId> rowClipTracks() const;
  // The place in `list` (rowClipTracks) of the first selected track, or of the first one below it (-1: none there).
  int32_t firstClipTrack(const std::vector<doc::TrackId>& list) const;
  bool dispatch(doc::Batch batch, std::string_view what);
  bool apply(const doc::ops::EditResult& e, std::string_view what, bool adoptClips);
  bool adoptTracks(const doc::ops::EditResult& e, const doc::ops::TrackCopies& made, const char* what);
  bool needRange(std::string_view what) const;
  bool fillClipboard(Clipboard& out) const;
  bool pasteAt(const Clipboard& cb, Ticks at, int32_t firstTrack, std::string_view what, bool selectRange);

  ArrangementView& view_;
  ViewContext& ctx_;
  ArrangementView::Selection sel_;
  ArrangementView::Selection pressSel_;  // the selection when the current press began (abortDrag restores it)
  Ticks pressStart_ = 0;                  // SW-A-22: the start marker then (a range press moved it; abortDrag restores it)
  std::vector<uint32_t> ids_;       // selected clip ids, sorted
  std::vector<uint32_t> trackIds_;  // selected track ids, sorted
  Drag drag_;
  int32_t gridRow_ = -1;                              // GL.6: the row of the last press / drag move (grid())
  mutable std::vector<GridSection> gridSections_;     // GL.6: grid()'s sections (the Grid points into it)
  HoverPart hover_;
  std::optional<TickRange> lastPaste_;  // the range the last paste selected (pasting again goes after it)
  std::shared_ptr<ui::RadialMenu*> clipMenu_;  // SX.2: the open clip menu (its onClosed clears it), else null
  // SX.6: the clip popup's state.
  bool popupHiddenByDrag() const noexcept;
  struct LayoutHook final : ui::TreeObserver {
    Editor& ed;
    explicit LayoutHook(Editor& e) : ed(e) {}
    void onLayout() override { ed.syncClipPopup(); }
  };
  doc::ClipRef clipMenuRef_{};      // the clip the open popup edits
  const EditSurface* clipMenuSurface_ = nullptr;  // the surface it hugs the clip on
  const EditSurface* popupSurface_ = nullptr;     // the surface the clip was last pressed on (the popup's first choice)
  EditSurface* popupSurface(doc::TrackId track) const noexcept;
  std::optional<Ticks> detailAt_;   // BR23.A: the running press on a note clip (popupPress_): where the clip view centres
  doc::ClipRef popupPress_{};       // the clip last pressed, and where in it (ticks from its start)
  double popupPressDt_ = 0.0;
  struct TrackDrag {
    doc::TrackId pressed;               // the header pressed; invalid: no press
    std::vector<doc::TrackId> tracks;   // what moves: the outermost of the selected (none: a press that drags nothing)
    ui::Vec2 press{};
    bool collapse = false;              // a click on one of several selected tracks: at the release only that one
    bool moved = false;
    std::optional<TrackDrop> drop;      // nullopt: nothing would change there
  };
  // What is selected are tracks: no clips, no time in them.
  static bool tracksAlone(const ArrangementView::Selection& s) noexcept { return s.clips.empty() && !s.time && !s.tracks.empty(); }
  TrackDrag trackDrag_;
  doc::TrackId trackAnchor_;  // BR25.B: the track clicked last without Shift
  std::optional<TrackDrop> trackDropAt(float y) const;  // y: device px from the top of the track content
  bool popupDismissed_ = false;     // Esc / Ctrl+Space, until the selected clips change
  bool popupDragHidden_ = false;    // popupHiddenByDrag at the last sync
  // ZW.1: the sample window instead of the popup (ViewContext::sampleZooms): the same syncs drive it.
  void syncSampleZoom();
  void hookLayout(ui::UiTree* tr);
  static ui::IRect highlightRect(const EditSurface& s, const ArrangementView::Selection& sel);  // its rows × its time, inside the viewport
  // ZW.6: what the window shows. It follows the selection, but only between gestures (while a button is down it goes on with
  // what it has and changes over once, at the end) and only to audio clips: without one selected it keeps what it had.
  std::vector<doc::ClipRef> zoomClips_;  // the audio clips, the one pressed last first
  ArrangementView::Selection zoomSel_;                    // the selection they are from (its highlight)
  bool zoomKept_ = false;                // no audio clip is selected now
  bool zoomPress_ = false;               // inside a press's dispatch (drag_ is not set yet when it selects)
  bool zoomStale_ = true;                // the selection or the document changed since zoomClips_ was made
  bool zoomShown_ = false;               // the window was given a target
  bool zoomPressed_ = false;             // a button was down at the last sync
  bool zoomStays_ = false;               // ZW.7: zoomGroup_ is the stretch it showed before (SampleZoom::Target::stays)
  // ZW.5: the stretch of one track the sample window shows as a group: the one a press in it kept (until the selection
  // changes otherwise), else what the selection makes (groupOf). nullopt: none.
  std::optional<TickRange> zoomGroup_, keptGroup_, nextGroup_;
  doc::TrackId keptTrack_{};
  std::optional<TickRange> groupOf(std::span<const doc::ClipRef> clips) const;
  // ZW.7: where the group's clips lay when it was last made (by id). `settled`: the stretch `was` as they lie now: what it still
  // shows of them, all of one that has moved or been trimmed since, and all of a selected one it did not have (a copy).
  std::vector<std::pair<uint32_t, TickRange>> zoomLaid_;
  TickRange settled(const doc::Track& t, TickRange was) const;
  void keepStretch();
  ArrangementView::Selection keepMade(ArrangementView::Selection s);
  uint64_t zoomSerial_ = 1;              // SampleZoom::Target::serial
  LayoutHook layoutHook_{*this};
  ui::UiTree* hookTree_ = nullptr;  // the tree layoutHook_ observes
};

// The return tracks and the master, pinned under the scrolling rows (T3.10): their lanes (BottomLanes, child 0) and
// headers, placed from ArrangementView::bottomRows().
class BottomTracks : public ui::Widget {
public:
  explicit BottomTracks(ArrangementView& view);
  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;

private:
  ArrangementView& view_;
};

// The pinned rows' lanes: lane colour, bar shading and grid (as the track lanes), selection tint, separators,
// playhead. Wheel as the lanes (Ctrl zooms, Shift scrolls time).
class BottomLanes : public ui::Widget {
public:
  explicit BottomLanes(ArrangementView& view);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override;
  void onHoverChanged(bool hovered) override;
  ui::Cursor cursorAt(ui::Vec2 p) const override;  // T4.16b: the automation-mode envelopes' parts
  bool autoScrollDrag(ui::Vec2 pos, double dt, uint8_t ways) override;  // AU.6
  uint8_t dragScrolls() const noexcept override { return view_.automation().dragScrolls(); }

private:
  ArrangementView& view_;
  ui::Mods mods_ = ui::mod::kNone;  // of the last pointer event (the cursor's modifier variants)
};

// Content of the vertical ScrollView: the lane canvas and the headers, placed from the rows.
class TrackStack : public ui::Widget {
public:
  explicit TrackStack(ArrangementView& view);
  ui::ISize contentExtent(ui::ISize viewport) const override;
  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  void paintOver(ui::PaintContext& ctx) override;  // BR23.A: where a dragged track lands

private:
  ArrangementView& view_;
};

// Clips, grid, group summaries, playhead: one virtualised widget for all rows.
struct LanePaint;

// T5.7: files from Explorer and browser items dropped onto the lanes (pq/views/sample_drop.h has the rules). While a
// payload hovers, its audio files are probed (FileProbes) and drawn as ghost clips at their probed lengths where the
// drop would put them (new tracks: under an insertion line); other kinds explain themselves in the status line
// (MIDI, presets) or, for folders, become browser places. The drop commits once every audio file is probed: at once
// when they are, else when the last probe arrives (the status line says so meanwhile).
// T5.7 / TX.lane-drop: THE drop path of files and browser items onto clip lanes — every EditSurface (the arrangement's
// lanes, the project patch view's band lanes) hands its dragOver / dragLeave / drop here with itself; the surface maps the
// pointer to a track and a tick (EditSurface::dropSpotAt, axis, gridPxPerTick) and says where new tracks show
// (dropInsert); the rules, the ghosts, the probing and the commit are this one object's (owned by the ArrangementView: one
// drag session at a time in the tree).
class FileDrop {
public:
  explicit FileDrop(ArrangementView& view);
  ~FileDrop();
  ui::DropFeedback over(EditSurface& s, const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods);
  // `s` lost the drag (ignored when the session has moved to another surface already: the tree asks the new target's
  // dragOver before the old one's dragLeave).
  void leave(const EditSurface& s);
  ui::DropEffect drop(EditSurface& s, const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods);
  // Ghost clips and the insertion line of a drop hovering on `s` (nothing for another surface). `lp`'s columns are s's
  // time axis.
  void paint(LanePaint& lp, const EditSurface& s);
  bool hovering() const noexcept { return hovering_; }
  const SampleDropPlan& plan() const noexcept { return plan_; }
  // The surface a drop hovers on (null: none, or it is gone) and the spot on it.
  const EditSurface* surface() const noexcept;
  const EditSurface::DropSpot& spot() const noexcept { return spot_; }
  // Horizontal auto-scroll near the lanes' left / right edges (the track scroll view does the vertical).
  // AU.6: any drag at `pos` near the left or right edge of `lanes` scrolls the time axis (as ui::ScrollView::autoScrollDrag).
  bool autoScroll(const ui::IRect& lanes, ui::Vec2 pos, double dt, uint8_t ways);
  // The drop spot under `pos` on `s` and its time snapped to the grid (nullopt: no drop there). SP.1: also where the
  // sample picker places.
  struct Spot {
    EditSurface::DropSpot spot;
    Ticks at = 0;
  };
  static std::optional<Spot> spotAt(const ArrangementView& view, const EditSurface& s, ui::Vec2 pos);

private:
  void classify(const ui::DragPayload& p);
  bool retarget(EditSurface& s, ui::Vec2 pos, ui::Mods mods);  // false: no drop at pos on s
  void replan();
  void damageGhosts();
  ui::IRect ghostBounds() const;
  // What was dropped where, its own while its files are read: the session below is the next drag's by then.
  struct Dropped {
    std::vector<std::string> midi;
    SampleDropTarget target;
    doc::TrackId track;
    Ticks at = 0;
    bool oneTrack = false;
  };
  void commit(const Dropped& d, const std::vector<ProbedFile>& files);
  void probesArrived();
  // MF.2: the drop's MIDI files at its spot (pq/views/midi_import.h; `key` ≠ 0: the drop's coalescing run).
  // Adds the clips made to `made`; returns the status text.
  std::string importMidi(const Dropped& d, uint64_t key, std::vector<doc::ClipRef>& made);
  EditSurface* live() const noexcept;  // surf_ while it is still one of the arrangement's surfaces

  ArrangementView& view_;
  EditSurface* surf_ = nullptr;      // the surface hovered (spot_ is its)
  EditSurface::DropSpot spot_;
  std::vector<std::string> paths_;   // the hovering payload's paths (a new session when they change)
  std::vector<std::string> audio_;   // its audio files, in order
  std::vector<std::string> folders_;
  std::vector<std::string> midi_;    // its MIDI files (MF.2), in order
  std::vector<std::string> als_;     // its Ableton Live Sets (AL.1): their tracks after the project's
  uint32_t presets_ = 0, others_ = 0;
  std::vector<ProbedFile> probed_;   // of audio_, refreshed on every move / probe arrival
  SampleDropTarget target_;
  Ticks at_ = 0;
  bool oneTrack_ = false;
  bool hovering_ = false;
  SampleDropPlan plan_;
  ui::IRect painted_{};              // the ghosts' bounds as last damaged
  float autoScrollAcc_ = 0;
  std::shared_ptr<char> alive_ = std::make_shared<char>();  // a drop that waits (FileProbes::whenRead) checks it
};

class LaneCanvas : public ui::Widget {
public:
  explicit LaneCanvas(ArrangementView& view);
  // T5.7: drops (FileDrop).
  ui::DropFeedback dragOver(const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods) override;
  void dragLeave() override;
  ui::DropEffect drop(const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods) override;
  bool autoScrollDrag(ui::Vec2 pos, double dt, uint8_t ways) override;
  uint8_t dragScrolls() const noexcept override { return static_cast<uint8_t>(view_.editor().dragScrolls() | view_.automation().dragScrolls()); }
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  bool holdsMoves() const noexcept override { return view_.editor().holdsMoves(); }
  void onCaptureLost() override;
  void onFrame(double now) override;
  void onHoverChanged(bool hovered) override;
  // T4.16b: the cursor of what a press would do (the automation's parts first, as onPointer asks them first), and
  // the hover highlight of the clip part / breakpoint a press would grab.
  ui::Cursor cursorAt(ui::Vec2 p) const override;
  // The modifiers changed with the pointer still (a key event in the arrangement): Alt turns a breakpoint press into
  // a curve drag, Ctrl / Shift a line press into a selection, so the hover follows.
  void modsChanged(ui::Mods m);
  // Builds missing previews (and, once the zoom has settled, preview tiles: T3.8-fix1) of the visible clips within
  // one frame's budgets; true when none is missing.
  bool buildAhead();

private:
  ArrangementView& view_;
  bool repaintWhenBuilt_ = false;  // a paint drew a clip approximately: repaint once everything is built
  uint64_t latchBuilds_ = 0;       // previews + tiles built when repaintWhenBuilt_ was set
  int32_t repaintTop_ = 0, repaintBottom_ = 0;  // ... and where they are (Model::approxTop, approxBottom)
  uint64_t paintFrame_ = 0;        // PaintContext::frame of the last paint (stats and budgets are per frame)
  ui::Mods mods_ = ui::mod::kNone;     // held at the last pointer / key event
  std::optional<ui::Vec2> pointer_;    // the pointer over the canvas (none: outside)
  void updateHover();
};

// Loop brace, bar numbers, ticks, locators, tempo / signature markers, start marker, playhead. Off the brace and the
// locators it is the scrub area (bug-roll-playhead, Live's): a click plays from there (playing: jumps there), a drag
// that starts sideways scrubs, one that starts up or down zooms (then sideways scrolls); snapped to the grid, Alt not. T4.16b: the loop brace's ends and the brace itself, and the
// locators, drag (snapped relative to the grid, previewed, one undo step on release; Esc cancels).
// TL.1: what a ruler draws on and acts on — the arrangement's lanes, or the project patch view's band lanes (one time
// window: ViewContext::timeWindow). x0() is the device x of origin(); range() the device rect of the lanes it labels
// (the ruler draws and takes presses only over its x span).
class RulerAxis {
public:
  virtual ~RulerAxis() = default;
  virtual ViewContext& context() const = 0;
  virtual const doc::Project& project() const = 0;
  virtual float x0() const = 0;
  virtual double origin() const = 0;
  virtual double devicePxPerTick() const = 0;
  virtual double pxPerTick() const = 0;  // logical (the grids' density)
  virtual ui::IRect range() const = 0;
  virtual void setTimeView(double origin, double pxPerTick) = 0;  // origin at x0(), logical px per tick
  virtual void zoomAt(float deviceX, double factor) = 0;
  virtual void scrollByPx(double devicePx) = 0;
  virtual void locateAt(Ticks tick, bool snapToGrid = true) = 0;
  // BR17.C: a click on the loop brace selects its span (Live). The default (rulers without a time selection): nothing.
  virtual void selectTime(Ticks /*start*/, Ticks /*end*/) {}
  virtual std::optional<Ticks> playhead() const = 0;
  virtual ui::Widget* focusTarget() = 0;
  virtual float numbersEnd() const { return std::numeric_limits<float>::infinity(); }  // device x: a number that would go past it is not drawn (something lies on the ruler there)
};

class Ruler : public ui::Control {
public:
  explicit Ruler(ArrangementView& view);
  explicit Ruler(std::unique_ptr<RulerAxis> axis, std::string name = "ruler");  // TL.1
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override {
    cancelDrag();
  }
  ui::Cursor cursorAt(ui::Vec2 p) const override;
  // Esc: drops a brace / locator drag (true when one ran).
  bool cancelDrag();
  // SX.6: a loop brace / locator drag runs (not a zoom / scrub); the arrangement's ruler tells its clip popup when that
  // starts or ends (it hides meanwhile).
  bool editing() const noexcept { return pressed_ && dragging_ && grab_.grab != Grab::Zoom; }
  // What a press at `p` grabs.
  // LoopNew (T4.17): a drag in the loop row off the brace draws a new loop (both ends on the grid; the loop switches on).
  // GR.8 / GR.14 (the arrangement's own ruler): GrooveChip, the time selection's "Groove" chip (a press opens the
  // groove strip on it with a draft, groove mode on); GrooveBracket, a region's bracket in the marker row (a press opens the strip on it).
  enum class Grab : uint8_t { Zoom, LoopStart, LoopEnd, Loop, Locator, LoopNew, GrooveChip, GrooveBracket };
  struct Hit {
    Grab grab = Grab::Zoom;
    uint32_t locator = 0;  // index into the project's locators (Grab::Locator) when hit
    doc::LocatorId locatorId{};  // SW-A-09: the grabbed locator; its index is re-found at each use (an undo moves it)
    doc::GrooveId grooveTarget{};  // Grab::GrooveBracket: the section's key (its groove, its start)
    Ticks grooveStart = 0;
  };
  // GR.8: device rects of the Groove chip (empty: no non-empty time selection, or not the arrangement's ruler) and of a
  // region's bracket (its x span over the marker row, clipped to the ruler; empty when not drawn there).
  ui::Rect grooveChipRect() const;
  ui::Rect grooveBracketRect(const GrooveMark& m) const;
  Hit hitAt(ui::Vec2 p) const;
  // The loop and a locator's tick as drawn now (a drag's preview applied).
  doc::LoopRegion shownLoop() const noexcept;
  Ticks shownLocator(uint32_t index) const noexcept;

  RulerAxis& axis() const noexcept { return *ax_; }
  // TL.4: COMPACT — the bar-number row alone (ticks, numbers, the start marker, the playhead; no loop brace, no marker
  // row): the thin scrub ruler along the top of every band lane. One compact ruler serves every lane: the canvas paints
  // it into a lane's strip (paintStrip) and hands it a press there and the gesture after it (pointerStrip); a click
  // plays from there, a drag scrubs or zooms / scrolls, the wheel zooms / scrolls, exactly as the full ruler.
  void setCompact(bool on) noexcept { compact_ = on; }
  bool compact() const noexcept { return compact_; }
  void paintStrip(ui::PaintContext& ctx, const ui::IRect& strip);
  bool pointerStrip(const ui::PointerEvent& e, const ui::IRect& strip);
  bool pressed() const noexcept { return pressed_; }
  // TL.1: the columns of rect `r` over the axis's lanes, and whether device x `x` is over them.
  ui::IRect columns(const ui::IRect& r) const {
    const ui::IRect a = ax_->range();
    return ui::intersect(r, {a.x, r.y, a.w, r.h});
  }
  bool inRange(float x) const {
    const ui::IRect a = ax_->range();
    return a.w > 0 && x >= static_cast<float>(a.x) && x < static_cast<float>(a.right());
  }

private:
  float xOf(double tick) const { return static_cast<float>(static_cast<double>(ax_->x0()) + (tick - ax_->origin()) * ax_->devicePxPerTick()); }
  double tickAt(float x) const { return ax_->origin() + (static_cast<double>(x) - static_cast<double>(ax_->x0())) / ax_->devicePxPerTick(); }
  // The rect it draws and hits in: its own, or (TL.4) the strip it is painted into / pressed in now.
  const ui::IRect& area() const noexcept { return strip_.empty() ? rect() : strip_; }
  bool pointerImpl(const ui::PointerEvent& e);
  // SW-A-09: a locator drag's index for the current document; false (and the drag dropped) when the locator is gone.
  bool resolveLocatorGrab();
  std::unique_ptr<RulerAxis> ax_;
  ArrangementView* view_ = nullptr;  // SX.6: the arrangement's own ruler (its clip popup); null for the others
  bool compact_ = false;
  ui::IRect strip_{};
  Hit grab_{};
  Ticks dt_ = 0;  // the dragged part's snapped delta
  Ticks newLo_ = 0, newHi_ = 0;  // T4.17: a drawn loop's snapped range (Grab::LoopNew)
  struct Marker {
    Ticks tick;
    uint8_t kind;  // 0 locator, 1 time signature, 2 tempo
    uint32_t index;
  };
  std::vector<Marker> markers_;  // paint scratch
  bool pressed_ = false;
  bool dragging_ = false;
  ui::Vec2 pressPos_{};
  double pressTick_ = 0;
  double pressZoom_ = 0;
  // bug-roll-playhead: a Zoom press that went sideways first scrubs (ViewContext::playFrom on every new snapped tick).
  bool scrubbing_ = false;
  Ticks scrubTick_ = -1;
  ui::Mods pressMods_ = 0;
  void scrubAt(double tick, ui::Mods mods);
  void paintGroove(ui::PaintContext& ctx);  // GU2.1: the shared grooves' labels, the chip
};

// Minutes:seconds under the tracks (Live's time ruler), from the tempo map.
class TimeRuler : public ui::Control {
public:
  explicit TimeRuler(ArrangementView& view);
  void paint(ui::PaintContext& ctx) override;

private:
  ArrangementView& view_;
};

// Clip blocks of the song overview, px from the strip's origin.
struct OverviewBlock {
  int32_t x0, x1, y0, y1;
  ui::Rgba col;
};
// The runs of one colour in the rows of `cells` (w a row; 0: nothing there) as blocks, into `out`; a run as the one right above
// it continues that one's block. `above` and `runs`: scratch.
void overviewBlocks(std::span<const ui::Rgba> cells, int32_t w, std::vector<OverviewBlock>& out, std::vector<size_t>& above,
                    std::vector<size_t>& runs);

// The whole song in a strip; the visible region framed. Click / drag moves the view.
class Overview : public ui::Control, private ui::ScrollView::Dependent {
public:
  explicit Overview(ArrangementView& view);
  ~Overview() override;
  // Follows the track scroll view's vertical position (the frame), as its second dependent after the scrollbar.
  void attachScroll(ui::ScrollView& sv);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override { dragging_ = false; }
  // The tick range the strip shows.
  TickRange range() const noexcept;
  void invalidateCache() noexcept { cacheValid_ = false; }

private:
  void rebuildCache(const ui::IRect& r);
  void onScrollChanged() noexcept override;
  void onScrollViewGone() noexcept override;
  ArrangementView& view_;
  ui::ScrollView* scroll_ = nullptr;
  bool dragging_ = false;
  double grabOffset_ = 0;  // ticks between the pointer and the view origin at press
  // Cached clip blocks (relative to the strip's origin): rebuilt when the document, rows, width or range change.
  std::vector<OverviewBlock> blocks_;
  std::vector<size_t> above_, runs_;  // overviewBlocks' scratch
  std::vector<ui::Rgba> cells_;  // rasterisation scratch (strip pixels)
  bool cacheValid_ = false;
  const void* cacheDoc_ = nullptr;
  uint64_t cacheRows_ = 0;
  ui::IRect cacheRect_{};
  TickRange cacheRange_{};
};

// ---- Automation (T3.15) ----------------------------------------------------------------------------------------

// The header of an automation lane (ArrangementView::laneRows()[index]): automated-state LED, the parameter chooser,
// TL.5 the pin (filled: a pinned lane, a click unpins it; outlined: the track's follow lane, a click pins its parameter),
// "+" (another lane) and "−" (hide this one) in the name column; the bottom edge resizes the lane.
class LaneHeader : public ui::Control {
public:
  LaneHeader(std::string name, ArrangementView& view);
  void bind(const AutomationLaneRow& lane, uint16_t depth);
  const AutomationLaneRow& lane() const noexcept { return lane_; }
  // Device rects of the parts (tests).
  ui::IRect chooserRect() const noexcept;
  ui::IRect pinRect() const noexcept;
  ui::IRect addRect() const noexcept;
  ui::IRect hideRect() const noexcept;
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override { resizing_ = false; }
  ui::Cursor cursorAt(ui::Vec2 p) const override;  // T4.16b: ↕ at the bottom edge, Pointer over its buttons
  bool onResizeEdge(ui::Vec2 p) const noexcept;

private:
  ArrangementView& view_;
  AutomationLaneRow lane_;
  uint16_t depth_ = 0;
  std::string label_;
  bool automated_ = false;
  bool overridden_ = false;
  bool pinned_ = false;  // TL.5
  bool resizing_ = false;
  float resizeStartY_ = 0.0f;
  float resizeStartH_ = 0.0f;
};

// The track header's parameter chooser in automation mode (Live's control chooser): the parameter drawn over the
// track's clips.
class ParamChooser : public ui::Control {
public:
  explicit ParamChooser(ArrangementView& view);
  void set(doc::TrackId track, std::string label, bool automated, bool overridden);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;

private:
  ArrangementView& view_;
  doc::TrackId track_;
  std::string label_;
  bool automated_ = false;
  bool overridden_ = false;
};

// The header's lanes toggle (▸ hidden / ▾ shown).
class LanesToggle : public ui::Control {
public:
  explicit LanesToggle(ArrangementView& view);
  void set(doc::TrackId track, bool shown);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;

private:
  ArrangementView& view_;
  doc::TrackId track_;
  bool shown_ = false;
};

// "Re-enable Automation" above the track headers: shown while an automated parameter is overridden.
class ReenableButton : public ui::Control {
public:
  explicit ReenableButton(ArrangementView& view);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;

private:
  ArrangementView& view_;
};

// ---- Take lanes and comping (T6.10, takes.cpp) -------------------------------------------------------------------

// The take lanes' gestures and paint: a press in a take lane is its (before the automation and the clip editor); a drag
// is a swipe (the snapped range comped in on release), a click swaps the region under it in. Keeps the comp selection.
class Comper {
public:
  explicit Comper(ArrangementView& view);
  bool pointer(const ui::PointerEvent& e);  // true: a take lane's press, or the gesture after it
  bool dragging() const noexcept { return press_.has_value(); }
  void abortDrag();
  ui::Cursor cursorAt(ui::Vec2 p) const;  // over a take lane (Inherit elsewhere)
  const std::optional<ArrangementView::CompSelection>& selection() const noexcept { return sel_; }
  void clearSelection();
  bool comp(doc::TrackId track, doc::LaneId lane, Ticks t0, Ticks t1);
  bool step(int32_t dir);
  bool audition(doc::TrackId track, doc::LaneId lane);
  bool remove(doc::TrackId track, doc::LaneId lane);
  void removeLater(doc::TrackId track, doc::LaneId lane);  // from a take header's own handler (it may go)
  void runPending();
  void afterDocumentChange();
  // The take lanes' background (under the grid), then (after the rows) their separators, clips, veils, the swipe and
  // the comp selection, for the take lanes meeting the painted part.
  void paintBackgrounds(ui::PaintContext& ctx, const ui::IRect& canvas) const;
  void paint(LanePaint& lp, int32_t localTop, int32_t localBottom);

private:
  struct Press {
    int32_t take = -1;  // takeRows() index
    doc::TrackId track;
    doc::LaneId lane;
    ui::Vec2 at{};
    Ticks tick = 0;
    Ticks a = 0, b = 0;  // the swipe's snapped range (a == b: none yet)
    bool moved = false;
  };
  Ticks snap(Ticks t) const noexcept;
  void damageTake(int32_t take, Ticks a, Ticks b) const;
  void damageSelection() const;
  bool swapAt(const Press& p);
  ArrangementView& view_;
  std::optional<Press> press_;
  std::optional<ArrangementView::CompSelection> sel_;
  std::optional<std::pair<doc::TrackId, doc::LaneId>> pendingRemove_;
  std::vector<TickRange> usedScratch_;  // paint scratch: one lane's comp spans
};

// A take lane's header: its name, audition (a speaker: lit while the take plays instead of the main lane) and delete
// (×). A click elsewhere selects the track.
class TakeHeader : public ui::Control {
public:
  TakeHeader(std::string name, ArrangementView& view);
  void bind(const TakeLaneRow& take, uint16_t depth, bool auditioned);
  const TakeLaneRow& take() const noexcept { return take_; }
  ui::IRect auditionRect() const noexcept;
  ui::IRect deleteRect() const noexcept;
  bool auditioned() const noexcept { return auditioned_; }
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::Cursor cursorAt(ui::Vec2 p) const override;

private:
  ArrangementView& view_;
  TakeLaneRow take_;
  uint16_t depth_ = 0;
  std::string label_;
  bool auditioned_ = false;
};

// A filler (panel background) above the header column.
class Corner : public ui::Widget {
public:
  Corner() = default;
  void paint(ui::PaintContext& ctx) override;
};

// The group fold triangle in a header's title bar.
class FoldButton : public ui::Control {
public:
  FoldButton(ArrangementView& view);
  void setTrack(doc::TrackId id, bool folded);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;

private:
  ArrangementView& view_;
  doc::TrackId id_;
  bool folded_ = false;
};

// Draws the glyphs of `s` (shaped once, cached by the text system) that end at or before `maxRight`: Live cuts clip
// names at the clip edge without an ellipsis. Unlike shapeTruncated this never reshapes when the width changes
// (zooming), and it needs no clip push (which would split draw commands per clip). Returns the advance.
inline int32_t drawTextUpTo(ui::DrawList& dl, ui::TextSystem& ts, ui::FontId font, std::string_view s, float x, float baseline,
                            float maxRight, ui::Rgba col) {
  if (s.empty() || font == ui::kNoFont || maxRight <= x) return 0;
  ui::TextRun run = ts.shape(font, s);
  const float ox = std::floor(x + 0.5f);
  size_t n = 0;
  while (n < run.glyphs.size() && ox + static_cast<float>(run.glyphs[n].x0 + run.glyphs[n].w) <= maxRight) ++n;
  if (n == 0) return 0;
  run.glyphs = run.glyphs.first(n);
  ui::TextSystem::drawRun(dl, run, {x, baseline}, col);
  return run.advance;
}

// Colours.
inline ui::Rgba rgbOf(doc::Colour c) noexcept { return ui::hex(c.rgb); }
// Clip body and note colours derived from the clip colour (Live: notes dark on a lighter body).
inline ui::Rgba clipBodyColour(ui::Rgba clip) noexcept { return ui::lerp(clip, ui::rgba(30, 30, 30), 0.30f); }
inline ui::Rgba clipNoteColour(ui::Rgba clip) noexcept { return ui::lerp(clip, ui::rgba(0, 0, 0), 0.78f); }
inline ui::Rgba inactiveColour() noexcept { return ui::rgba(112, 112, 112); }
// Whether a track's clips are drawn active: deactivated or muted (its activator off, T3.10) tracks draw grey, as in
// Live.
inline bool sounds(const doc::Track& t) noexcept { return t.active && !t.mixer.mute; }

}  // namespace pq::views::arrangement
