// The clip view's state: clip resolution and caches, view transform, selection, edits, drag commit (T3.11).

#include "roll_state.h"

#include "pq/document/note_devices.h"
#include "pq/views/note_preview.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numeric>

#include "../common/drag.h"
#include "pq/document/automation_curve.h"
#include "pq/document/clip_time.h"
#include "pq/document/commands.h"
#include "pq/document/pitch_resolve.h"
#include "pq/tuning/ji.h"
#include "pq/ui/overlay.h"
#include "pq/ui/theme.h"
#include "roll_widgets.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"

namespace pq::views::roll {

namespace {

int64_t floorDiv(int64_t a, int64_t b) noexcept {
  const int64_t q = a / b;
  return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

// Largest shared denominator the Up/Down memory keeps (Q40); beyond it each note steps on its own denominator.
constexpr int64_t kMaxHarmonicDenominator = doc::kMaxFundamentalDenominator;

constexpr double kMinPxPerTick = 1e-5;  // ≈ 1 px per bar
constexpr double kMaxPxPerTick = 0.5;   // ≈ 870 px per 1/64 note
constexpr int32_t kMinRowPx = 3;
// bug-roll-vzoom: tall enough that a few rows fill the roll (12edo: well under an octave in a usual detail view).
constexpr int32_t kMaxRowPx = 160;
// Drags of more notes than this repaint the whole note area and lane instead of tracking their rects.
constexpr size_t kMaxTrackedDragNotes = 256;

ui::Rgba mix(ui::Rgba a, ui::Rgba b, float t) noexcept { return ui::lerp(a, b, t); }

// VP.2: the keyed roll's display tuning: 12-EDO with degree 0 at key kKeyedRootKey's 12-TET pitch.
const doc::TuningDef& keyedTuningDef() {
  static const doc::TuningDef def = [] {  // lint-static-ok: immutable after its first use (UI thread)
    doc::TuningDef d;
    d.system = tuning::Edo::standard12();
    d.referenceHz = 440.0 * std::exp2((kKeyedRootKey - 69) / 12.0);
    return d;
  }();
  return def;
}

}  // namespace

RollState::RollState(ViewContext& c) : ctx(c), self_(std::make_shared<RollState*>(this)) {}

RollState::~RollState() { *self_ = nullptr; }

// --- clip and caches ------------------------------------------------------------------------------------

bool RollState::refresh() {
  const doc::Snapshot& cur = ctx.doc();
  const doc::ClipRef want = target ? *target : ctx.detailClip();
  bool changed = false;
  // bug-live-shape: while a shape drag's live gesture runs, the roll keeps the press-time clip (its edit builders read
  // it; the preview shows what the gesture dispatched).
  const bool sameClip = want.track == ref_.track && want.clip == ref_.clip;
  if (liveOpen_ && sameClip) return false;
  if (!sameClip) {
    if (liveOpen_) {  // another clip while a live drag runs: the drag goes, the document as at its press
      liveOpen_ = false;
      liveDirty_ = false;
      liveLast_ = {};
      if (ctx.store().inGesture()) (void)ctx.store().cancelGesture();
    }
    if (grooveGesture_) {  // GR.7: likewise a groove gesture (a node or header drag) of the clip that went
      const bool open = grooveGesture_->open;
      grooveGesture_.reset();
      grooveEditor.cancelDrag();
      if (open && ctx.store().inGesture()) (void)ctx.store().cancelGesture();
    }
    ref_ = want;
    clip_.reset();
    sel_.clear();
    insertTick_.reset();
    fitted_ = false;
    focusAt_.reset();
    drag = {};
    curvePreview_.clear();
    warpPreview_ = {};
    touchPreview();
    warpSel_ = {};
    hoverGroup_ = {};
    proportionArmed_ = false;
    lastActiveGroup_ = {};
    changed = true;
  }
  doc::ClipPtr c;
  const doc::TuningDef* def = nullptr;
  doc::TuningId tuningId;
  if (ref_.clip.valid()) {
    if (const std::optional<doc::TrackPath> path = doc::findTrack(*cur, ref_.track)) {
      const doc::Track& t = doc::trackAt(*cur, *path);
      const int32_t i = doc::findClipIndex(t, ref_.clip);
      if (i >= 0) {
        c = t.clips[static_cast<size_t>(i)].clip;
        const doc::EffectiveTuning e = doc::effectiveTuningRef(*cur, *path, c.get());
        def = e.def;
        tuningId = e.main;
      }
    }
  }
  // VP.2: a MIDI clip's rows are its keys (keyed()); its real tuning still names the clip (tuningName_) and maps the
  // keys (keyMap_ below).
  const bool keyed = c && c->mode == doc::NoteClipMode::Midi;
  if (keyed && def) def = &keyedTuningDef();
  const bool modeFlipped = keyed != keyed_;
  if (modeFlipped) {
    keyed_ = keyed;
    tuningValid_ = false;  // the row range and labels differ even when the tunings compare equal
    changed = true;
  }
  const bool snapChanged = cur != snap_;
  snap_ = cur;
  bool rowsDirty = false;
  bool clipCaches = false;
  bool morphed = false;
  if (def && (!tuningValid_ || !(tuningDef_ == *def))) {
    ++tuningGen_;  // T7.14: the cached pitch paths and frames are for the tuning as it was
    if (tuningValid_ && morphInPlace(*def)) {
      // A generator move inside one MosLinearTable interval (T3.12 live morph): the tuning and the rows were
      // retuned in place; the row set, labels, chunk caches and highlight scale stay.
      morphed = true;
    } else if (Result<tuning::Tuning> t = doc::buildTuning(*def)) {
      const int32_t oldN = tuningValid_ ? degreesPerEquave(tuning_) : -1;
      tuning_ = std::move(*t);
      tuningDef_ = *def;
      tuningValid_ = true;
      scaleMask_ = defaultHighlightScale(tuning_);
      rowsDirty = true;
      changed = true;
      ++morphStats_.rebuilt;
      if (degreesPerEquave(tuning_) != oldN) {
        chunkCache_.clear();  // chunk degree spans are absolute degrees: equave · size + degree
        clipCaches = true;
      } else if (fold_ && clip_) {
        rebuildUsed();  // Ratio / Cents notes' nearest rows follow the pitches
      }
    }
  }
  if (def && (snapChanged || changed || morphed)) {
    std::string name;  // TU.3: the named tuning the clip resolves to
    if (const doc::TuningSlot* slot = doc::findTuning(*cur, tuningId)) name = slot->name;
    if (name != tuningName_) {
      tuningName_ = std::move(name);
      changed = true;
    }
  }
  if (c != clip_ || clipCaches) {
    clip_ = std::move(c);
    changed = true;
    anchorIndexValid_ = false;
    anchorIndex_.clear();
    rebuildChunks();
    if (clip_) {
      if (!(clip_->signature == sigsFor_)) {
        const TimeSigChange first{0, clip_->signature};
        if (auto m = TimeSigMap::create(std::span<const TimeSigChange>(&first, 1))) sigs_ = std::move(*m);
        else sigs_ = TimeSigMap{};
        sigsFor_ = clip_->signature;
      }
      rebuildColours();
      const std::vector<int64_t> before = used_;
      rebuildUsed();
      if (used_ != before) rowsDirty = true;
    }
  }
  // VP.1: a MIDI clip's keys resolve through the track's note input map (rebuilt with the document: input or tuning).
  if (clip_ && clip_->mode == doc::NoteClipMode::Midi) {
    if (snapChanged || changed || morphed || !keyMap_) {
      keyMap_.reset();
      if (const doc::Track* track = doc::findTrackPtr(*cur, ref_.track))
        if (auto m = doc::buildInputPitchMap(*cur, ref_.track, track->noteInput, nullptr, clip_.get())) keyMap_ = std::move(m.value());
      if (fold_) {
        const std::vector<int64_t> before = used_;
        rebuildUsed();
        if (used_ != before) rowsDirty = true;
      }
    }
  } else {
    keyMap_.reset();
  }
  // GR.8 / GR.12: the track's groove warp (its sections, the clip's place): only a change of the section list or the
  // first-pass shift redraws (a comparison of the sections per document change; nothing without any).
  if ((snapChanged || changed) && rebuildRegionWarp(*cur)) changed = true;
  if (rowsDirty || rows_.empty()) rebuildRows();
  if (modeFlipped && sameClip && fitted_) centreOnDegree(densestDegree(area().h));  // VP.2: the other rows: back on the notes
  pitchOnlyChange_ = morphed && !changed;
  return changed || morphed;
}

void RollState::rebuildChunks() {
  chunks_.clear();
  if (!clip_) {
    chunkCache_.clear();
    return;
  }
  std::unordered_map<const doc::Note*, ChunkInfo> next;
  next.reserve(clip_->notes.chunks().size());
  for (const doc::NoteSeq::Chunk& ch : clip_->notes.chunks()) {
    const doc::Note* p = ch.notes.get();
    ChunkInfo info;
    if (auto it = chunkCache_.find(p); it != chunkCache_.end() && it->second.count == ch.count) {
      info = it->second;  // chunks are immutable: same pointer and count = same notes
    } else {
      info.notes = p;
      info.count = ch.count;
      info.firstStart = ch.count ? p[0].start : 0;
      // One pass: the time extent, the Degree span (unfolded row range) and the lcm of the reference-anchored
      // ratios' denominators (the virtual fundamental), so an edit rescans only the chunks it rebuilt.
      const int64_t n = std::max(1, degreesPerEquave(tuning_));
      Ticks maxEnd = INT64_MIN;
      int64_t lo = INT64_MAX, hi = INT64_MIN, den = 0;
      for (uint32_t i = 0; i < ch.count; ++i) {
        const doc::Note& note = p[i];
        maxEnd = std::max(maxEnd, note.start + note.length);
        if (note.pitch.kind() != tuning::PitchKind::Degree) ++info.nonDegree;
        if (note.pitch.kind() == tuning::PitchKind::Degree) {
          const int64_t d = static_cast<int64_t>(note.pitch.equave()) * n + note.pitch.degree();
          lo = std::min(lo, d);
          hi = std::max(hi, d);
        } else if (note.pitch.kind() == tuning::PitchKind::Ratio && note.pitch.anchorKind() == tuning::AnchorKind::Reference &&
                   den >= 0) {
          const int64_t d = note.pitch.ratio().den();
          den = den ? doc::lcmCapped(den, d, kMaxHarmonicDenominator) : d;  // −1 when finer (no overflow)
          if (den > kMaxHarmonicDenominator) den = -1;
        }
      }
      info.maxEnd = maxEnd;
      info.minDegree = lo;
      info.maxDegree = hi;
      info.ratioDen = den;
    }
    chunks_.push_back(info);
    next.emplace(p, info);
  }
  chunkCache_ = std::move(next);
}

void RollState::rebuildColours() {
  const uint32_t rgb = clip_ ? clip_->colour.rgb : 0x808080;
  if (colours_.forRgb == rgb) return;
  colours_.forRgb = rgb;
  const ui::Rgba base = ui::hex(rgb);
  // Live colours notes by velocity: soft notes fade towards the editor's grey, loud ones take the full clip colour.
  const ui::Rgba soft = ui::hex(0x5A5A5A);
  const ui::Rgba dark = ui::scaleRgb(base, 0.32f);
  for (int v = 0; v < 128; ++v) {
    const float t = 0.12f + 0.88f * std::pow(static_cast<float>(v) / 127.0f, 1.1f);
    const ui::Rgba f = mix(soft, base, t);
    colours_.fill[v] = f;
    colours_.border[v] = mix(dark, ui::hex(0x101010), 0.35f);
    // Selected: lifted towards white, as Live draws the selection lighter than the clip colour.
    colours_.selFill[v] = mix(f, ui::hex(0xFFFFFF), 0.55f);
  }
  colours_.selBorder = ui::hex(0x161616);
  colours_.disabledFill = ui::hex(0x5C5C5C);
  colours_.disabledBorder = ui::hex(0x2A2A2A);
}

void RollState::rebuildUsed() {
  used_.clear();
  if (!clip_) return;
  if (!fold_) {
    // Unfolded rows only need the Degree span (the range always covers it): from the chunk summaries.
    int64_t lo = INT64_MAX, hi = INT64_MIN;
    for (const ChunkInfo& c : chunks_) {
      lo = std::min(lo, c.minDegree);
      hi = std::max(hi, c.maxDegree);
    }
    if (lo <= hi) used_ = lo == hi ? std::vector<int64_t>{lo} : std::vector<int64_t>{lo, hi};
    return;
  }
  const int32_t n = std::max(1, degreesPerEquave(tuning_));
  for (const doc::Note& note : clip_->notes) {
    if (note.pitch.kind() == tuning::PitchKind::Degree) {
      used_.push_back(static_cast<int64_t>(note.pitch.equave()) * n + note.pitch.degree());
    } else if (const std::optional<int64_t> d = rowDegreeOf(note.pitch)) {
      used_.push_back(*d);
    }
  }
  std::sort(used_.begin(), used_.end());
  used_.erase(std::unique(used_.begin(), used_.end()), used_.end());
}

void RollState::rebuildRows() {
  const float scale = (noteArea && noteArea->tree()) ? noteArea->tree()->scale() : 1.0f;
  const ui::UiScale us(scale);
  // Keep the pitch at the middle of the area where it is.
  const ui::IRect a = area();
  std::optional<double> centreCents;
  if (!rows_.empty() && a.h > 0) {
    // (The middle of the content when it is shorter than the area, e.g. a fold of a few rows.)
    const int32_t cy = scrollY_ + std::min(a.h, rows_.contentHeight()) / 2;
    // Scale layouts keep the exact pitch there (a morph crossing a region does not jump), except when the layout
    // itself changes: then the centred row stays centred (mos-roll.js toggleLayout).
    centreCents = rows_.scaleLayout() && !keepCentredRow_ ? rows_.centsAtY(cy) : rows_.row(rows_.indexAtY(cy)).cents;
  }
  RowOptions o;
  o.layout = scaleLayout_;
  o.pxScale = static_cast<double>(scale);
  o.rowPx = std::max(1, us.px(static_cast<float>(rowPxLogical_)));
  o.fold = fold_ ? (scale_ ? Fold::Scale : Fold::UsedNotes) : Fold::None;
  o.used = used_;
  o.labels = keyed_ ? RowLabels::Name : rowLabels_;  // VP.2: a keyed roll's rows are named keys (C3, …)
  if (keyed_) {  // VP.2: exactly the 128 keys
    o.lowCents = -100.0 * kKeyedRootKey;
    o.highCents = 100.0 * (kKeyCount - 1 - kKeyedRootKey);
  }
  if (scale_ || o.fold == Fold::Scale) o.scale = scaleMask_;
  rows_ = RowModel::build(tuning_, o);
  builtScale_ = scale;
  hoverSnap_ = nullptr;  // the hover readout's row index refers to the old rows
  if (centreCents && !rows_.empty() && a.h > 0) {
    const CentsPlacement p = rows_.placeCents(*centreCents);
    scrollY_ = p.centre - a.h / 2;
  }
  scrollByPx(0, 0);  // clamp
  viewMoved();
}

// --- live morph (T3.12) -----------------------------------------------------------------------------------------

// SPEC §3.3: inside one interval of the generator axis where the chain's sorted order is fixed (a MosLinearTable
// interval: no chain pitch crosses another or the period), every degree is linear in the generator, so a generator
// change is n multiply-adds into the existing tuning and an in-place relayout of the existing rows. Anything else (a
// crossing into another interval or MOS size, a mode / MODMOS / period change, a folded roll whose used rows may
// change) returns false and refresh() rebuilds (buildMOSScale via doc::buildTuning; the mode across a region change
// was carried by whoever changed the generator: the chart, or morphGenerator below, with transferModeRotation).
bool RollState::morphInPlace(const doc::TuningDef& def) {
  const tuning::MosParams* a = tuningDef_.mos();
  const tuning::MosParams* b = def.mos();
  tuning::Mos* mos = tuning_.mos();
  if (!a || !b || !mos || fold_ || rows_.empty() || !rows_.scaleLayout()) return false;
  if (a->n != b->n || a->period != b->period || a->periodsPerEquave != b->periodsPerEquave ||
      a->rotation != b->rotation || a->octaveStretch != b->octaveStretch || def.referenceHz != tuningDef_.referenceHz ||
      tuning::hasModmos(a->modmos) || tuning::hasModmos(b->modmos) || !a->genSequence.empty() || !b->genSequence.empty() ||
      a->modmos.size() != b->modmos.size())
    return false;
  const double P = b->period;
  if (!linear_ || linear_->n() != b->n) {
    linear_ = std::make_unique<tuning::MosLinearTable>(b->n);  // ~0.3·n² intervals, once per chain length
    linearHigh_ = -1.0;
  }
  // Stay clear of the interval ends, where buildMOSScale nudges a degenerate chain (chainSafeGen, 1e-6 ¢).
  constexpr double kEdge = 1e-4;
  auto inside = [&](double g, double lo, double hi) { return g > lo + kEdge && g < hi - kEdge; };
  const tuning::MosLinearSpan span = linear_->lookup(b->generator, P);
  if (!inside(b->generator, span.lowGenerator, span.highGenerator) ||
      !inside(a->generator, span.lowGenerator, span.highGenerator))
    return false;  // the generator crossed an interval boundary (or sits on one): rebuild
  if (span.lowGenerator != linearLow_ || span.highGenerator != linearHigh_ || b->rotation != linearRotation_) {
    linearK_.resize(static_cast<size_t>(b->n));
    linearM_.resize(static_cast<size_t>(b->n));
    tuning::rotateLinearForm(span, b->rotation, linearK_.data(), linearM_.data());
    linearLow_ = span.lowGenerator;
    linearHigh_ = span.highGenerator;
    linearRotation_ = b->rotation;
  }
  mos->retuneLinear(b->generator, linearK_, linearM_, b->region);
  tuningDef_ = def;
  rows_.retune(tuning_);
  ++morphStats_.linear;
  scrollByPx(0.0f, 0.0f);  // the content height may change; keep the scroll in range
  return true;
}

bool RollState::canMorphGenerator() const noexcept {
  return clip_ != nullptr && tuningValid_ && tuningDef_.mos() != nullptr && tuningDef_.mos()->genSequence.empty() &&
         tuningDef_.mos()->n >= 2;
}

void RollState::beginGeneratorMorph() {
  if (morphBase_ || !canMorphGenerator()) return;
  // The document's tuning when the drag began: what end(true) compares with.
  morphBase_ = tuningDef_;
  morphDef_ = tuningDef_;
  morphEdit_ = std::make_unique<TuningEdit>(ctx, TuningTarget::forClip(ref_));
  const tuning::MosParams& m = *morphDef_.mos();
  const int32_t maxSize = std::max(18, m.n);  // the chart's default size range, or more for a larger MOS
  if (morphRegionsPeriod_ != m.period || morphRegionsReps_ != m.periodsPerEquave || morphRegionsMax_ != maxSize) {
    morphRegions_ = tuning::buildMosRegions(maxSize, maxSize, m.period, m.periodsPerEquave);
    morphRegionsPeriod_ = m.period;
    morphRegionsReps_ = m.periodsPerEquave;
    morphRegionsMax_ = maxSize;
  }
}

void RollState::morphGenerator(double g) {
  if (!morphBase_) beginGeneratorMorph();
  if (!morphBase_ || !std::isfinite(g)) return;
  tuning::MosParams& m = std::get<tuning::MosParams>(morphDef_.system);
  const double P = m.period;
  const std::span<const tuning::MosRegion> regions = morphRegions_.regions;
  // The current region: the one the hint names, else the one of this size containing the generator.
  auto contains = [&](const tuning::MosRegion& r, double x) { return x >= r.lowCents && x <= r.highCents; };
  const tuning::MosRegion* sel = nullptr;
  for (const tuning::MosRegion& r : regions) {
    if (r.perPeriodSize != m.n) continue;
    if (m.region && r.lowCents == m.region->lowCents && r.highCents == m.region->highCents) {
      sel = &r;
      break;
    }
    if (!sel && contains(r, m.generator)) sel = &r;
  }
  double gen = g;
  if (sel && !contains(*sel, g)) {
    // mos_chart.cpp dragGenerator (setGenFromScreenX): into the adjacent region, carrying the mode.
    const double clamped = std::clamp(g, 0.0, P);
    const int32_t adj = tuning::findAdjacentRegion(regions, *sel, clamped, 2, morphRegionsMax_);
    if (adj >= 0) {
      const tuning::MosRegion& r = regions[static_cast<size_t>(adj)];
      gen = std::clamp(clamped, r.lowCents, r.highCents);
      if (!(r.key == sel->key)) {
        const tuning::RegionHint hint = r.hint();
        if (r.perPeriodSize == sel->perPeriodSize && m.n == sel->perPeriodSize) {
          // Same chain length: the rule the tuning node's table follows when automation moves the generator
          // (MosLinearTable::carryRotation = transferModeRotation for an unchanged size; T2.6-fix2), so the roll's
          // morph and the audio cannot disagree on the mode.
          if (!linear_ || linear_->n() != m.n) {
            linear_ = std::make_unique<tuning::MosLinearTable>(m.n);
            linearHigh_ = -1.0;
          }
          m.rotation = linear_->carryRotation(m.generator, m.rotation, gen, P, &hint);
        } else {
          m.rotation = tuning::transferModeRotation(m.generator, sel->perPeriodSize, m.rotation, gen, r.perPeriodSize, P, &hint);
        }
      }
      if (r.perPeriodSize != m.n) m.modmos.clear();  // alterations are per degree of the old size
      m.n = r.perPeriodSize;
      m.region = r.hint();
    } else {
      gen = std::clamp(g, sel->lowCents, sel->highCents);
    }
  } else if (sel) {
    m.region = sel->hint();
  }
  if (gen == m.generator && morphDef_ == tuningDef_) return;
  m.generator = gen;
  // TU.1: applied at once (the document event → refresh(): the rows follow; the link retunes sounding notes).
  if (morphEdit_) (void)morphEdit_->apply(morphDef_, MosGesture::Live, "Change Generator");
}

void RollState::endGeneratorMorph(bool commit) {
  if (!morphBase_) return;
  morphBase_.reset();
  std::unique_ptr<TuningEdit> edit = std::move(morphEdit_);
  if (edit && commit) edit->finish();  // one undo step (none when nothing moved)
  else if (edit) edit->cancel();
  (void)refresh();
  markAllDirty();
}

void RollState::setScaleLayout(RowLayout layout) {
  if (layout == RowLayout::Uniform) layout = RowLayout::Equidistant;
  if (layout == scaleLayout_) return;
  scaleLayout_ = layout;
  keepCentredRow_ = true;
  rebuildRows();
  keepCentredRow_ = false;
  markAllDirty();
}

void RollState::setOverlayEdo(uint32_t n) {
  if (n == overlayEdo()) return;
  overlay_.reset();
  if (n > 0)
    if (Result<tuning::Edo> e = tuning::Edo::make(n)) overlay_ = *e;
  markAllDirty();
}

double RollState::nearestOverlayCents(double cents) const noexcept {
  if (!overlay_) return cents;
  const double step = overlay_->equaveCents() / overlay_->n();
  return overlay_->centsOfStep(static_cast<int64_t>(std::llround(cents / step)));
}

tuning::PitchId RollState::drawnPitch(const DrawnNote& d) const noexcept {
  if (keyed_) return degreePitch(d.degree);  // VP.2: a keyed roll draws keys (no ratios or EDO-grid cents)
  switch (d.mode) {
    case DrawPitch::Overlay: return tuning::PitchId::fromCents(d.cents);
    case DrawPitch::Ratio:
      // T7.13 / T7.16a: a note that joins a JI group is a member: an exact ratio to the group's anchor note.
      if (d.anchor.valid()) return tuning::PitchId::fromRatio(d.ratio, tuning::AnchorKind::Note, d.anchor.value);
      return tuning::PitchId::fromRatio(d.ratio);
    case DrawPitch::Row: break;
  }
  return degreePitch(d.degree);
}

// --- identities, row labels, hover readout (T3.19) ----------------------------------------------------------------

bool RollState::refuseKeyed(const char* what) {
  if (!keyed_) return false;
  ctx.setStatus(std::string(what) + ": " + kKeyedRefusal);
  return true;
}

bool RollState::setClipMode(doc::NoteClipMode mode) {
  if (!clip_ || clip_->mode == mode) return false;
  uint32_t clamped = 0;
  const char* what = mode == doc::NoteClipMode::Midi ? "Convert to MIDI Clip" : "Convert to Hz Clip";
  std::vector<uint32_t> keep = sel_;  // (note ids do not change: the selection stays what it was)
  if (!apply(doc::ops::convertClipMode(*ctx.doc(), ref_, mode, &clamped), what)) return false;
  select(std::move(keep));
  std::string msg = mode == doc::NoteClipMode::Midi ? "MIDI clip: every note is on its nearest key (the rest is its detune)"
                                                    : "Hz clip: the notes are pitches again (unedited ones exactly as before)";
  if (clamped) msg += "; " + std::to_string(clamped) + (clamped == 1 ? " note was" : " notes were") + " outside the keys, put on an edge key";
  ctx.setStatus(msg);
  return true;
}

void RollState::setRowLabels(RowLabels mode) {
  if (mode == rowLabels_) return;
  rowLabels_ = mode;
  rebuildRows();
  if (keysView) keysView->markDirty();
  if (boxPanel) boxPanel->refresh();
  hoverSnap_ = nullptr;  // the readout's title carries the row label
}

bool RollState::convertSelection(tuning::PitchKind to) {
  if (!clip_) return false;
  const std::vector<doc::NoteKey> keys = selectionKeys();
  if (keys.empty()) return false;
  const char* what = to == tuning::PitchKind::Ratio ? "Convert to Ratio" : to == tuning::PitchKind::Cents ? "Convert to Cents" : "Convert to Degree";
  return apply(doc::ops::convertNotes(*ctx.doc(), ref_, keys, to), what);
}

bool RollState::setSelectionPitch(const tuning::PitchId& p) {
  if (!clip_) return false;
  const std::vector<doc::NoteKey> keys = selectionKeys();
  if (keys.empty()) return false;
  if (!apply(doc::ops::setNotesPitch(*ctx.doc(), ref_, keys, p), "Set Pitch")) return false;
  if (const doc::Note* n = findNote(keys.front().id)) audition(n->pitch, n->velocity, n->start, n->length);
  return true;
}

std::optional<tuning::PitchId> RollState::parsePitch(std::string_view t) const {
  while (!t.empty() && t.front() == ' ') t.remove_prefix(1);
  while (!t.empty() && t.back() == ' ') t.remove_suffix(1);
  if (t.empty()) return std::nullopt;
  auto integer = [](std::string_view s, int64_t& v) {
    const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size();
  };
  if (keyed_) {  // VP.2: a key "61", "key 61" or with a detune "61 +12.5c"
    std::string_view k = t;
    if (k.starts_with("key")) k.remove_prefix(3);
    while (!k.empty() && k.front() == ' ') k.remove_prefix(1);
    int64_t key = -1;
    const auto r = std::from_chars(k.data(), k.data() + k.size(), key);
    if (r.ec != std::errc{} || key < 0 || key >= kKeyCount) return std::nullopt;
    std::string_view rest(r.ptr, static_cast<size_t>(k.data() + k.size() - r.ptr));
    while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
    double off = 0.0;
    if (!rest.empty()) {
      if (rest.ends_with("\xC2\xA2")) rest.remove_suffix(2);
      else if (rest.ends_with('c') || rest.ends_with('C')) rest.remove_suffix(1);
      while (!rest.empty() && rest.back() == ' ') rest.remove_suffix(1);
      if (rest.starts_with("+-")) return std::nullopt;  // (one sign)
      if (!rest.empty() && rest.front() == '+') rest.remove_prefix(1);
      const auto o = std::from_chars(rest.data(), rest.data() + rest.size(), off);
      if (o.ec != std::errc{} || o.ptr != rest.data() + rest.size() || !std::isfinite(off) ||
          std::fabs(off) > static_cast<double>(doc::kMaxKeyOffsetCents))
        return std::nullopt;
    }
    return tuning::PitchId::fromKey(static_cast<int32_t>(key), static_cast<float>(off));
  }
  // Degree "k\n" or "k\n+e" / "k\n-e" (an equave offset).
  if (const size_t bs = t.find('\\'); bs != std::string_view::npos) {
    std::string_view rest = t.substr(bs + 1);
    int64_t k = 0, n = 0, e = 0;
    const size_t sign = rest.find_first_of("+-");
    if (sign != std::string_view::npos) {
      std::string_view es = rest.substr(sign);
      if (es.starts_with("+-")) return std::nullopt;
      if (es.front() == '+') es.remove_prefix(1);
      if (!integer(es, e)) return std::nullopt;
      rest = rest.substr(0, sign);
    }
    if (!integer(t.substr(0, bs), k) || !integer(rest, n) || n != degreesPerEquave(tuning_) || k < 0 || k >= n) return std::nullopt;
    if (e < INT32_MIN || e > INT32_MAX) return std::nullopt;
    return tuning::PitchId::fromDegree(static_cast<int32_t>(k), static_cast<int32_t>(e));
  }
  // Ratio "n/d" or "n:d".
  size_t slash = t.find('/');
  if (slash == std::string_view::npos) slash = t.find(':');
  if (slash != std::string_view::npos) {
    int64_t n = 0, d = 0;
    if (!integer(t.substr(0, slash), n) || !integer(t.substr(slash + 1), d) || n <= 0 || d <= 0) return std::nullopt;
    const std::optional<tuning::Rational> r = tuning::Rational::tryMake(n, d);
    if (!r) return std::nullopt;
    return tuning::PitchId::fromRatio(*r);
  }
  // Cents "386.3c" / "386.3¢" (a bare number is cents too).
  std::string_view num = t;
  if (num.ends_with("\xC2\xA2")) num.remove_suffix(2);
  else if (num.ends_with('c') || num.ends_with('C')) num.remove_suffix(1);
  while (!num.empty() && num.back() == ' ') num.remove_suffix(1);
  double c = 0.0;
  const auto r = std::from_chars(num.data(), num.data() + num.size(), c);
  if (r.ec != std::errc{} || r.ptr != num.data() + num.size() || !std::isfinite(c)) return std::nullopt;
  return tuning::PitchId::fromCents(c);
}

ui::TextEdit* RollState::openPitchEntry() {
  if (!clip_ || sel_.empty() || !noteArea) return nullptr;
  ui::OverlayLayer* layer = ui::OverlayLayer::of(*noteArea);
  if (!layer) return nullptr;
  // Anchored under the earliest selected note (on screen), else the note area's corner.
  const doc::Note* first = nullptr;
  for (const doc::Note& n : clip_->notes)
    if (selected(n.id)) {
      first = &n;
      break;
    }
  ui::IRect anchor{area().x + 8, area().y + 8, 1, 1};
  if (first) {
    const ui::IRect r = intersect(screenRectOf(first->start, first->length, first->pitch), area());
    if (!r.empty()) anchor = r;
  }
  auto pop = std::make_unique<ui::Popover>(layer->uniqueName("pitch-entry"));
  ui::Popover* popPtr = pop.get();
  pop->setSize(ui::Length::fixed(236), ui::Length::fixed(58));
  pop->setInfo("Set Pitch", "Type a pitch for the selected notes and press Enter: a ratio such as 7/4 (stays at that just "
                            "pitch), cents such as 386.3c (never moves) or a degree such as 4\\22 (moves with the tuning; "
                            "+1 for the next equave). Esc closes.");
  if (keyed_)  // VP.2
    pop->setInfo("Set Key", "Type a MIDI key for the selected notes and press Enter: 61, or with a detune in cents, 61 +12c. "
                            "Esc closes.");
  pop->add<ui::Label>("title", keyed_ ? "Key: 61 \xC2\xB7 61 +12c" : "Pitch: 7/4 \xC2\xB7 386.3c \xC2\xB7 4\\n", ui::FontRoleId::Small,
                      ui::TextTone::Secondary)
      .setHeight(ui::Length::fixed(16));
  auto& edit = pop->add<ui::TextEdit>("pitch");
  edit.setHeight(ui::Length::fixed(20));
  if (first) {
    char buf[64] = {};
    const tuning::PitchId& p = first->pitch;
    switch (p.kind()) {
      case tuning::PitchKind::Ratio:
        std::snprintf(buf, sizeof buf, "%lld/%lld", static_cast<long long>(p.ratio().num()), static_cast<long long>(p.ratio().den()));
        break;
      case tuning::PitchKind::Key: std::snprintf(buf, sizeof buf, "key %d %+.1fc", p.key(), p.keyOffsetCents()); break;  // VP.1
      case tuning::PitchKind::Cents: std::snprintf(buf, sizeof buf, "%.3fc", p.cents()); break;
      case tuning::PitchKind::Degree:
        std::snprintf(buf, sizeof buf, p.equave() ? "%d\\%d%+d" : "%d\\%d", p.degree(), degreesPerEquave(tuning_), p.equave());
        break;
    }
    edit.setText(buf);
  }
  std::shared_ptr<RollState*> alive = self_;
  edit.onCommit = [alive, layer, popPtr](const std::string& text) {
    RollState* s = *alive;
    if (!s) return;
    const std::optional<tuning::PitchId> p = s->parsePitch(text);
    if (!p) {
      s->ctx.setStatus(s->keyed() ? "Pitch: type a key (61) with an optional detune (61 +12c)"
                                  : "Pitch: type a ratio (7/4), cents (386.3c) or a degree (4\\22)");
      return;
    }
    if (layer->isOpen(*popPtr)) layer->close(*popPtr);
    (void)s->setSelectionPitch(*p);
  };
  edit.onCancel = [layer, popPtr] {
    if (layer->isOpen(*popPtr)) layer->close(*popPtr);
  };
  ui::OverlayOptions o;
  o.anchor = anchor;
  o.placement = ui::Placement::Below;
  layer->open(std::move(pop), std::move(o));
  if (ui::UiTree* t = layer->tree()) {
    t->layoutNow();
    t->setFocus(&edit);
    edit.buffer().selectAll();
  }
  return &edit;
}

tuning::Rational RollState::ratioFor(int64_t degree, double cents, const std::optional<Harmonics>& H) const {
  if (H) {
    // The harmonic k·F nearest the pointer in pitch (log distance), k ≥ 1; the ratio is to the fundamental's base
    // (the reference, or the active JI group's anchor note).
    const tuning::Rational& F = H->ratio;
    const double f = F.toDouble();
    const double x = std::exp2((cents - H->baseCents) / 1200.0) / f;
    if (x < 1e9) {
      const double lo = std::max(1.0, std::floor(x));
      const double k = (x <= 1.0 || std::fabs(std::log2(x / lo)) <= std::fabs(std::log2((lo + 1.0) / x))) ? lo : lo + 1.0;
      if (const auto r = tuning::Rational::tryMake(F.num() * static_cast<int64_t>(k), F.den()); r && r->isPositive()) return *r;
    }
    if (H->anchor.valid()) return tuning::Rational{1};  // out of range: the anchor's own pitch
  }
  // No fundamental yet: the row's pitch snapped to the simplest ratio near it (as Convert to Ratio does).
  const double rc = degreeCents(tuning_, degree);
  if (const std::optional<tuning::Rational> r = doc::ops::simplestRatioNear(rc, doc::ops::ratioSnapTolerance(tuning_, rc))) return *r;
  return tuning::Rational{1};
}

std::string RollState::pitchReadout(double cents, bool nearestRatio) const {
  char buf[160];
  const double hz = tuning_.referenceHz() * std::exp2(cents / 1200.0);
  int len = std::snprintf(buf, sizeof buf, "%.2f \xC2\xA2 \xC2\xB7 %.2f Hz", cents, hz);
  std::string s(buf, static_cast<size_t>(std::max(0, len)));
  if (const std::optional<tuning::Rational> r =
          nearestRatio ? doc::ops::simplestRatioNear(cents, doc::ops::ratioSnapTolerance(tuning_, cents)) : std::nullopt) {
    const double dev = cents - tuning::cents(*r);
    len = std::snprintf(buf, sizeof buf, " \xC2\xB7 \xE2\x89\x88 %lld/%lld (%+.2f \xC2\xA2)", static_cast<long long>(r->num()),
                        static_cast<long long>(r->den()), dev);
    s.append(buf, static_cast<size_t>(std::max(0, len)));
  }
  if (overlay_) {
    const int64_t n = overlay_->n();
    const double step = overlay_->equaveCents() / static_cast<double>(n);
    const int64_t k = static_cast<int64_t>(std::llround(cents / step));
    const int64_t e = floorDiv(k, n);
    len = std::snprintf(buf, sizeof buf, " \xC2\xB7 %lld-EDO %lld\\%lld (%+.2f \xC2\xA2)", static_cast<long long>(n),
                        static_cast<long long>(k - e * n), static_cast<long long>(n), cents - overlay_->centsOfStep(k));
    s.append(buf, static_cast<size_t>(std::max(0, len)));
  }
  return s;
}

void RollState::hoverAt(ui::Vec2 p, bool keys) {
  if (!clip_ || rows_.empty()) {
    clearHover();
    return;
  }
  const int64_t idx = static_cast<int64_t>(rows_.indexAtY(contentY(p.y)));
  const doc::Note* n = keys ? nullptr : noteAt(p);
  const uint32_t nid = n ? n->id.value : 0;
  // bug-bend-shape: over a bend's shape node the readout says what dragging it does.
  const BendNodeHit node = keys ? BendNodeHit{} : bendNodeOver(p, pointerMods_);
  if (idx == hoverRow_ && nid == hoverNote_ && keys == hoverKeys_ && snap_.get() == hoverSnap_ && node.edge == hoverBend_) return;
  hoverRow_ = idx;
  hoverNote_ = nid;
  hoverKeys_ = keys;
  hoverSnap_ = snap_.get();
  hoverBend_ = node.edge;
  const PitchRow& row = rows_.row(static_cast<size_t>(idx));
  const std::string& label = rows_.label(static_cast<size_t>(idx));
  char buf[96];
  if (node.valid()) {
    const bool in = node.edge < 0;
    hoverTitle_ = in ? "Bend In: its shape" : "Bend Out: its shape";
    hoverBody_ = std::string("Drag down for a steeper glide (shorter), up for a gentler one (longer); sideways moves where it turns. "
                             "Snaps to the grid (Shift: free). Double-click: back to the S-curve. With several notes selected, "
                             "their ") + (in ? "bends in" : "bends out") + " change together.";
  } else if (n) {
    // The note: its identity, then its pitch.
    const tuning::PitchId& id = n->pitch;
    int len = 0;
    switch (id.kind()) {
      case tuning::PitchKind::Degree:
        len = std::snprintf(buf, sizeof buf, "Degree Note %d\\%d%s", id.degree(), degreesPerEquave(tuning_), "");
        if (id.equave()) len += std::snprintf(buf + len, sizeof buf - static_cast<size_t>(len), " (equave %+d)", id.equave());
        break;
      case tuning::PitchKind::Ratio:
        len = std::snprintf(buf, sizeof buf, "Ratio Note %lld/%lld", static_cast<long long>(id.ratio().num()), static_cast<long long>(id.ratio().den()));
        break;
      case tuning::PitchKind::Key:  // VP.1
        len = std::snprintf(buf, sizeof buf, "Key Note %d", id.key());
        if (id.keyOffsetCents() != 0.0f)
          len += std::snprintf(buf + len, sizeof buf - static_cast<size_t>(len), " %+.1f \xC2\xA2", id.keyOffsetCents());
        break;
      case tuning::PitchKind::Cents: len = std::snprintf(buf, sizeof buf, "Cents Note %.3f \xC2\xA2", id.cents()); break;
    }
    hoverTitle_.assign(buf, static_cast<size_t>(std::clamp(len, 0, static_cast<int>(sizeof buf) - 1)));
    const std::optional<double> c = centsOf(id);
    if (id.kind() == tuning::PitchKind::Key) {  // VP.2: what the key sounds at through the track's note input
      hoverBody_ = keyReadout(id.key(), id.keyOffsetCents());
      hoverBody_ += ". Drag moves it by keys (Shift: detunes it); right-click: set its pitch. The clip box's Hz switch "
                    "turns the clip back into pitches.";
      ctx.infoChanged();
      return;
    }
    hoverBody_ = c ? pitchReadout(*c, id.kind() != tuning::PitchKind::Ratio) : std::string("Its pitch cannot be resolved (the note it is anchored to is missing).");
    if (const std::optional<uint64_t> k = harmonicOf(*n)) {
      const std::optional<tuning::Rational> F = doc::jiGroupOfNote(*clip_, *n) ? std::nullopt : virtualFundamental();
      if (F) len = std::snprintf(buf, sizeof buf, " \xC2\xB7 harmonic %llu of F = %lld/%lld", static_cast<unsigned long long>(*k),
                                 static_cast<long long>(F->num()), static_cast<long long>(F->den()));
      else len = std::snprintf(buf, sizeof buf, " \xC2\xB7 harmonic %llu", static_cast<unsigned long long>(*k));
      hoverBody_.append(buf, static_cast<size_t>(std::max(0, len)));
    }
    hoverBody_ += ". Right-click: convert to Degree / Ratio / Cents, set its pitch, declare it a harmonic.";
  } else {
    hoverTitle_ = label.empty() ? std::string("Row") : "Row " + label;
    if (const std::string& eq = rows_.equaveLabel(static_cast<size_t>(idx)); !eq.empty()) hoverTitle_ += " \xC2\xB7 equave " + eq;
    if (keyed_) {  // VP.2
      hoverTitle_ = "Key " + std::to_string(row.degree + kKeyedRootKey) + (label.empty() ? std::string() : " \xC2\xB7 " + label);
      hoverBody_ = keyReadout(static_cast<int32_t>(row.degree + kKeyedRootKey), 0.0);
      hoverBody_ += keys ? ". Click to hear it and select its notes." : ". Draw (B) or double-click adds a note on this key.";
      ctx.infoChanged();
      return;
    }
    hoverBody_ = pitchReadout(row.cents);
    hoverBody_ += keys ? ". Click to hear it and select its notes; right-click for the row labels."
                       : ". Draw (B) or double-click adds a note; Shift draws ratios on the harmonics, Alt cents on the EDO grid.";
  }
  ctx.infoChanged();
}

std::string RollState::keyReadout(int32_t key, double offsetCents) const {
  static constexpr const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  char buf[96];
  const int32_t k = std::clamp(key, 0, kKeyCount - 1);
  int len = std::snprintf(buf, sizeof buf, "MIDI key %d %s%d", k, kNames[k % 12], k / 12 - 2);  // (60 = C3, as the rows)
  if (offsetCents != 0.0) len += std::snprintf(buf + len, sizeof buf - static_cast<size_t>(len), " %+.1f \xC2\xA2", offsetCents);
  std::string s(buf, static_cast<size_t>(std::clamp(len, 0, static_cast<int>(sizeof buf) - 1)));
  if (const std::optional<double> hz = keyHz(key, offsetCents)) {
    len = std::snprintf(buf, sizeof buf, " \xC2\xB7 %.2f Hz", *hz);
    s.append(buf, static_cast<size_t>(std::max(0, len)));
  } else {
    s += " \xC2\xB7 not mapped by the track's note input";
  }
  return s;
}

void RollState::clearHover() {
  if (hoverRow_ < 0) return;
  hoverRow_ = -1;
  hoverNote_ = 0;
  hoverSnap_ = nullptr;
  hoverTitle_.clear();
  hoverBody_.clear();
  ctx.infoChanged();
}

// T4.16b: only the two notes' boxes repaint (the highlight is drawn inside the note's rect).
void RollState::setHoverPart(HoverPart h) {
  if (h == hoverPart_) return;
  ui::UiTree* tree = noteArea ? noteArea->tree() : nullptr;
  if (tree)
    for (const uint32_t id : {hoverPart_.note, h.note})
      if (id != 0)
        if (const doc::Note* n = findNote(doc::NoteId{id})) {
          // T7.14: the note and its vibrato grips (the ~ above its end, the envelope's corners under it).
          ui::IRect r = onPath(*n, n->pitch) ? pathBox(*n, n->start, n->length, n->pitch) : screenRectOf(n->start, n->length, n->pitch);
          if (r.empty()) continue;
          const int32_t m = static_cast<int32_t>(std::ceil((kVibratoGripRise + kVibratoGrip) * tree->scale())) + 2;
          int32_t depth = 0;
          if (const doc::NoteVibrato v = vibratoOf(n->id); v.set())
            if (const std::optional<double> c = startCents(*n)) depth = static_cast<int32_t>(std::ceil(std::fabs(yOfCents(*c + v.depthCents) - yOfCents(*c))));
          r = {r.x - m, r.y - m - depth, r.w + 2 * m, r.h + 2 * (m + depth)};
          if (const ui::IRect a = intersect(r, area()); !a.empty()) tree->damage().add(a.toRect());
        }
  hoverPart_ = h;
  // T7.6: in Draw Mode the note under the pointer shows its curve's breakpoints (anywhere along its path).
  if (ctx.drawMode() && clip_ && clip_->curves) markNotesDirty();
}

void RollState::hoverPartAt(ui::Vec2 p) {
  hoverPartPos_ = p;
  setHoverGroup(groupFrameAt(p));
  // T7.16a (H3): the guides are those of the group a note drawn here would join.
  {
    const doc::JiGroup* g = drag.kind == DragKind::None ? captureGroupAt(static_cast<Ticks>(std::llround(tickAtX(p.x))), p.y) : nullptr;
    const doc::JiGroupId id = g ? g->id : doc::JiGroupId{};
    const bool finer = g != nullptr && (pointerMods_ & ui::mod::kAlt) != 0;
    if (id != hoverGuide_ && (g != nullptr || drag.kind == DragKind::None)) {
      hoverGuide_ = id;
      if (noteArea) noteArea->markDirty();
    }
    setFinerGuides(finer);
  }
  // T7.14: over a vibrato grip of the hovered note the note stays hovered (the grips lie outside its band).
  if (const VibratoHit vh = vibratoPartAt(p); vh.valid() && vh.note.value == hoverPart_.note) return;
  int zone = 0;
  const doc::Note* n = noteAt(p, &zone);
  HoverPart h;
  if (n) {
    h.note = n->id.value;
    h.zone = static_cast<int8_t>(ctx.drawMode() ? 0 : zone);  // Draw Mode: a press deletes the note (no edges)
    // bug-bend-shape: on a bend's node (it may lie by the edge) a press shapes the bend, not the edge.
    if (h.zone != 0 && bendNodeOver(p, pointerMods_).valid()) h.zone = 0;
  }
  setHoverPart(h);
}

void RollState::clearHoverPart() {
  hoverPartPos_.reset();
  setHoverGroup({});
  setHoverPart({});
  if (hoverGuide_.valid()) {
    hoverGuide_ = {};
    if (noteArea) noteArea->markDirty();
  }
  setFinerGuides(false);
}

void RollState::refreshHoverPart() {
  if (hoverPartPos_ && drag.kind == DragKind::None) hoverPartAt(*hoverPartPos_);
}

void RollState::buildAnchorIndex() const {
  anchorIndex_.clear();
  if (clip_)
    for (const doc::Note& n : clip_->notes) anchorIndex_.emplace(n.id.value, &n);
  anchorIndexValid_ = true;
}

namespace {
// The loop brace with a ruler brace drag's offset applied (the preview and the commit).
doc::ClipLoop shownLoopOf(doc::ClipLoop l, const DragState& d) noexcept {
  if (d.kind != DragKind::LoopBrace) return l;
  if (d.brace != BraceEdge::End) l.start += d.dt;
  if (d.brace != BraceEdge::Start) l.end += d.dt;
  if (l.end <= l.start) l.end = l.start + 1;
  return l;
}
}  // namespace

doc::ClipLoop RollState::shownLoop() const noexcept {
  if (!clip_) return {};
  return shownLoopOf(clip_->loop, drag);
}

Ticks RollState::shownContentStart() const noexcept {
  if (!clip_) return 0;
  if (drag.kind == DragKind::LoopBrace) return doc::contentStartAfterLoop(clip_->contentStart, clip_->loop, shownLoop());
  return clip_->contentStart + (drag.kind == DragKind::StartMarker ? drag.dt : 0);
}

Ticks RollState::shownLength() const noexcept {
  if (!clip_) return kTicksPerWhole;
  return std::max<Ticks>(1, clip_->length + (drag.kind == DragKind::EndMarker ? drag.dt : 0));
}

Ticks RollState::regionStart() const noexcept {
  if (!clip_) return 0;
  const doc::ClipLoop l = shownLoop();
  if (!l.enabled) return shownContentStart();
  // bug-loop-offset: the first pass plays from the start marker (folded into the loop when at or past its end), so a
  // start marker before the loop start lights the content from there.
  return std::min(l.start, pq::clipContentAt(shownContentStart(), {l.enabled, l.start, l.end}, 0));
}

Ticks RollState::regionEnd() const noexcept {
  if (!clip_) return kTicksPerWhole;
  const doc::ClipLoop l = shownLoop();
  return l.enabled ? l.end : shownContentStart() + shownLength();
}

// --- transform ------------------------------------------------------------------------------------------

ui::IRect RollState::area() const noexcept { return noteArea ? noteArea->rect() : ui::IRect{}; }

float RollState::xOfPlayed(double t) const noexcept {
  return static_cast<float>(area().x + (t - scrollTick_) * pxPerTick_);
}

double RollState::playedAtX(float x) const noexcept {
  return pxPerTick_ > 0.0 ? scrollTick_ + (static_cast<double>(x) - area().x) / pxPerTick_ : scrollTick_;
}

double RollState::displayFwd(double t) const noexcept {
  const TimeWarp& r = regionWarp_.warp();
  if (r.identity()) return t;
  const double shift = static_cast<double>(regionShift_);
  return groove::warpFwdReal(r, t + shift, regionCursor_) - shift;
}

double RollState::displayInv(double t) const noexcept {
  const TimeWarp& r = regionWarp_.warp();
  if (r.identity()) return t;
  const double shift = static_cast<double>(regionShift_);
  return groove::warpInvReal(r, t + shift, regionCursor_) - shift;
}

float RollState::xOfTick(double t) const noexcept { return xOfPlayed(displayFwd(t)); }

double RollState::tickAtX(float x) const noexcept { return displayInv(playedAtX(x)); }

bool RollState::rebuildRegionWarp(const doc::Project& p) {
  bool changed = false;
  if (!clip_) {
    changed = !regionWarp_.identity();
    regionWarp_.clear();
  } else {
    changed = regionWarp_.update(p, ref_.track);
    const Ticks shift = clip_->start - doc::clipContentAt(*clip_, 0);  // the first pass: song = content + shift
    if (shift != regionShift_) {
      regionShift_ = shift;
      changed = changed || !regionWarp_.identity();
    }
  }
  if (changed) regionCursor_.reset();
  // GM.2: the grid the track's sections declare (a straight section changes the grid without changing the warp).
  gridScratch_.clear();
  if (clip_) trackGridSections(p, ref_.track, regionShift_, gridScratch_);
  if (gridScratch_ != gridSections_) {
    gridSections_.swap(gridScratch_);
    changed = true;
  }
  reportResolvedGrid();  // (the chip also names the section's MOS; a no-op when nothing moved)
  return changed;
}

int32_t RollState::screenY(int32_t cy) const noexcept { return area().y + cy - scrollY_; }

int32_t RollState::contentY(float sy) const noexcept {
  return static_cast<int32_t>(std::floor(sy)) - area().y + scrollY_;
}

void RollState::setZoom(double ppt, double anchorTick, float anchorX) {
  ppt = std::clamp(ppt, kMinPxPerTick, kMaxPxPerTick);
  pxPerTick_ = ppt;
  scrollTick_ = anchorTick - (static_cast<double>(anchorX) - area().x) / ppt;
  scrollToTick(scrollTick_);
  reportResolvedGrid();
}

void RollState::keyZoom(double factor) {
  if (!clip_ || area().w <= 0) return;
  const double left = scrollTick_, right = playedAtX(static_cast<float>(area().right()));
  Ticks lo = INT64_MAX, hi = INT64_MIN;
  for (const doc::Note& n : clip_->notes)
    if (selected(n.id)) lo = std::min(lo, n.start), hi = std::max(hi, n.start + n.length);
  double at = lo < hi ? 0.5 * (displayFwd(static_cast<double>(lo)) + displayFwd(static_cast<double>(hi)))
                      : static_cast<double>(ctx.startMarker() - regionShift_);  // (song time: the played axis less the shift)
  if (!(at >= left && at <= right)) {
    const double a = std::max(left, displayFwd(static_cast<double>(regionStart())));
    const double b = std::min(right, displayFwd(static_cast<double>(regionEnd())));
    at = a < b ? 0.5 * (a + b) : 0.5 * (left + right);
  }
  setZoom(pxPerTick_ * factor, at, xOfPlayed(at));
}

void RollState::revealSelectedRows(bool up) {
  const int32_t h = area().h;
  if (!clip_ || h <= 0 || rows_.empty()) return;
  double lo = std::numeric_limits<double>::infinity(), hi = -lo;
  for (const doc::Note& n : clip_->notes)
    if (selected(n.id))
      if (const std::optional<double> c = centsOf(n.pitch)) lo = std::min(lo, *c), hi = std::max(hi, *c);
  if (lo > hi) return;
  // (A row and a half round the outer notes: they are not cut at the edge.)
  const auto pad = static_cast<int32_t>(std::lround(1.5 * rows_.laneHeight()));
  const int32_t top = static_cast<int32_t>(std::lround(rows_.yOfCents(hi))) - pad, bottom = static_cast<int32_t>(std::lround(rows_.yOfCents(lo))) + pad;
  int32_t y = scrollY_;
  if (bottom - top > h) y = up ? top : bottom - h;
  else if (top < y) y = top;
  else if (bottom > y + h) y = bottom - h;
  if (y != scrollY_) scrollByPx(0.0f, static_cast<float>(y - scrollY_));
}

double RollState::firstTick() const noexcept { return static_cast<double>(std::min<Ticks>(0, regionStart()) - kTicksPerWhole); }

void RollState::viewMoved() const noexcept {
  if (noteArea != nullptr && noteArea->tree() != nullptr) noteArea->tree()->contentMoved();
}

HeldPoint RollState::heldPoint(ui::Vec2 p) const noexcept {
  return {playedAtX(p.x), static_cast<double>(p.y) - area().y + scrollY_, rows_.contentHeight()};
}

ui::Vec2 RollState::screenPoint(const HeldPoint& h) const noexcept {
  const double k = h.height > 0 ? static_cast<double>(rows_.contentHeight()) / h.height : 1.0;  // (the rows' height zoomed)
  return {xOfPlayed(h.tick), static_cast<float>(h.y * k - scrollY_ + area().y)};
}

void RollState::scrollToTick(double t) {
  scrollTick_ = std::max(t, firstTick());
  viewMoved();
  if (rulerView) rulerView->markDirty();
  markNotesDirty();
}

void RollState::scrollByPx(float dx, float dy) {
  if (dx != 0.0f && pxPerTick_ > 0.0) scrollToTick(scrollTick_ + dx / pxPerTick_);
  const int32_t y = std::clamp(scrollY_ + static_cast<int32_t>(std::lround(dy)), 0, maxScrollY());
  if (y != scrollY_) {
    scrollY_ = y;
    viewMoved();
    if (keysView) keysView->markDirty();
    if (noteArea) noteArea->markDirty();
  }
}

void RollState::setRowHeight(int32_t logicalPx) {
  logicalPx = std::clamp(logicalPx, kMinRowPx, kMaxRowPx);
  if (logicalPx == rowPxLogical_) return;
  rowPxLogical_ = logicalPx;
  rebuildRows();
  if (keysView) keysView->markDirty();
  markNotesDirty();
}

void RollState::setRowHeight(int32_t logicalPx, double anchorCents, float anchorScreenY) {
  logicalPx = std::clamp(logicalPx, kMinRowPx, kMaxRowPx);
  if (logicalPx == rowPxLogical_) return;
  rowPxLogical_ = logicalPx;
  rebuildRows();
  if (!rows_.empty()) {
    // Exactly: the anchor pitch back under the anchor y (rebuildRows kept the centre's row, a pixel off at most).
    const int32_t at = static_cast<int32_t>(std::lround(rows_.yOfCents(anchorCents)));
    scrollY_ = at - (static_cast<int32_t>(std::floor(anchorScreenY)) - area().y);
    scrollByPx(0, 0);  // clamp
    viewMoved();
  }
  if (keysView) keysView->markDirty();
  markNotesDirty();
}

void RollState::zoomRows(double notches, float screenY) {
  if (rows_.empty() || !std::isfinite(notches) || notches == 0.0) return;
  if (!(rowZoom_ > 0.0) || std::lround(rowZoom_) != rowPxLogical_) rowZoom_ = static_cast<double>(rowPxLogical_);
  // The anchor pitch: kept while the run goes on at the same y with nothing else moving the rows in between.
  if (screenY != rowZoomY_ || rowPxLogical_ != rowZoomPx_ || scrollY_ != rowZoomScroll_) {
    rowZoomCents_ = centsAtScreenY(screenY);
    rowZoomY_ = screenY;
  }
  rowZoom_ = std::clamp(rowZoom_ * std::pow(kRowZoomStep, notches), static_cast<double>(kMinRowPx), static_cast<double>(kMaxRowPx));
  setRowHeight(static_cast<int32_t>(std::lround(rowZoom_)), rowZoomCents_, screenY);
  rowZoomPx_ = rowPxLogical_;
  rowZoomScroll_ = scrollY_;
}

void RollState::fitRows() {
  const ui::IRect a = area();
  if (!clip_ || a.h <= 0 || rows_.empty()) return;
  // The pitch span of every note (Degree, ratio and cents notes alike; a double-click, so one pass is fine).
  double lo = std::numeric_limits<double>::infinity(), hi = -lo;
  for (const doc::Note& note : clip_->notes)
    if (const std::optional<double> c = centsOf(note.pitch)) {
      lo = std::min(lo, *c);
      hi = std::max(hi, *c);
    }
  if (lo > hi) {
    const int32_t n = std::max(1, degreesPerEquave(tuning_));
    setRowHeight(std::clamp(static_cast<int32_t>(std::lround(240.0 / n)), kMinRowPx + 2, tuning_.edo() ? 14 : kMaxRowPx));
    centreOnDegree(densestDegree(a.h));
    return;
  }
  // Content px scale with the row height (the rows' centres, every layout): measure the notes' span at the current
  // rows, a row of margin above and below, and scale the rows so that fills the area.
  const double span = std::abs(rows_.yOfCents(hi) - rows_.yOfCents(lo)) + 3.0 * rows_.laneHeight();
  const double k = static_cast<double>(a.h) / std::max(1.0, span);
  setRowHeight(std::clamp(static_cast<int32_t>(std::floor(rowPxLogical_ * k)), kMinRowPx + 2, kMaxRowPx));
  scrollY_ = static_cast<int32_t>(std::lround(rows_.yOfCents(0.5 * (lo + hi)))) - a.h / 2;
  scrollByPx(0, 0);
  viewMoved();
  if (keysView) keysView->markDirty();
  markNotesDirty();
}

void RollState::centreOnDegree(int64_t degree) {
  if (rows_.empty()) return;
  int32_t cy;
  if (const PitchRow* r = rows_.rowOfDegree(degree)) cy = r->centre;
  else cy = rows_.placeCents(degreeCents(tuning_, degree)).centre;
  scrollY_ = 0;
  scrollByPx(0, static_cast<float>(cy - area().h / 2));
  if (keysView) keysView->markDirty();
  markNotesDirty();
}

void RollState::fitToClip() {
  const ui::IRect a = area();
  if (!clip_ || a.w <= 0 || a.h <= 0) return;
  fitted_ = true;
  // Rows: an equave of about 240 logical px (12edo: 14 px rows, Live's default key height; 31edo: 8 px).
  const int32_t n = std::max(1, degreesPerEquave(tuning_));
  // (EDO rows stop at Live's 14 px; a scale's fewer degrees get the whole equave height: 5L 2s → 34 px lanes.)
  const int32_t maxRow = tuning_.edo() ? 14 : kMaxRowPx;
  const int32_t rowPx = std::clamp(static_cast<int32_t>(std::lround(240.0 / n)), kMinRowPx + 2, maxRow);
  if (rowPx != rowPxLogical_) {
    rowPxLogical_ = rowPx;
    rebuildRows();
  }
  const Ticks start = regionStart();
  const Ticks span = std::max<Ticks>(regionEnd() - start, kPpq);
  pxPerTick_ = std::clamp(static_cast<double>(a.w) / static_cast<double>(span), kMinPxPerTick, kMaxPxPerTick);
  scrollTick_ = displayFwd(static_cast<double>(start));
  centreOnDegree(densestDegree(a.h));
  if (focusAt_) {
    // A long clip opened by a press on it: a readable stretch around the press, not the whole clip.
    pxPerTick_ = std::clamp(std::max(pxPerTick_, static_cast<double>(a.w) / static_cast<double>(kFocusSpan)), kMinPxPerTick, kMaxPxPerTick);
    centreOnOffset(*std::exchange(focusAt_, std::nullopt));
  }
  reportResolvedGrid();
}

void RollState::takeFocus() {
  const ViewContext::DetailFocus& f = ctx.detailFocus();
  if (f.serial == focusSerial_ || !clip_ || !(f.clip.track == ref_.track && f.clip.clip == ref_.clip)) return;
  focusSerial_ = f.serial;
  if (fitted_) centreOnOffset(f.at);
  else focusAt_ = f.at;
}

void RollState::centreOnOffset(Ticks at) {
  const ui::IRect a = area();
  if (!clip_ || a.w <= 0 || a.h <= 0 || !(pxPerTick_ > 0.0)) return;
  const doc::ClipLoop l = shownLoop();
  const Ticks c = pq::clipContentAt(shownContentStart(), {l.enabled, l.start, l.end}, at);
  const double view = static_cast<double>(a.w) / pxPerTick_;
  const double lo = displayFwd(static_cast<double>(regionStart())), hi = displayFwd(static_cast<double>(regionEnd()));
  scrollToTick(std::max(lo, std::min(static_cast<double>(c) - 0.5 * view, hi - view)));
  // The notes at the press, else those in the time shown; none: the rows stay.
  constexpr Ticks kNear = kTicksPerWhole / 2;
  std::optional<int64_t> d = densestDegree(a.h, c - kNear, c + kNear);
  if (!d) d = densestDegree(a.h, static_cast<Ticks>(scrollTick_), static_cast<Ticks>(scrollTick_ + view));
  if (d) centreOnDegree(*d);
}

// The degree to centre a fresh view on (T3.x-fix-edit, M3 review M14): the middle of the band one view tall that holds
// the most notes. The middle of the whole pitch extent (Q77.5 before) showed empty equaves, and no note at all, as soon
// as one note sat far away (12 equaves up, −9000 ¢). Notes count once each; ties go to the band nearest the median.
int64_t RollState::densestDegree(int32_t viewHeightPx) const {
  if (!clip_ || clip_->notes.empty()) return 0;
  const int32_t n = std::max(1, degreesPerEquave(tuning_));
  std::vector<int64_t> pos;
  pos.reserve(clip_->notes.size());
  for (const doc::Note& note : clip_->notes) {
    if (note.pitch.kind() == tuning::PitchKind::Degree) pos.push_back(static_cast<int64_t>(note.pitch.equave()) * n + note.pitch.degree());
    else if (const std::optional<double> c = centsOf(note.pitch)) pos.push_back(nearestDegree(*c));
  }
  if (pos.empty()) return 0;
  return densestOf(pos, used_.empty() ? std::nullopt : std::optional<int64_t>((used_.front() + used_.back()) / 2), viewHeightPx);
}

std::optional<int64_t> RollState::densestDegree(int32_t viewHeightPx, Ticks from, Ticks to) const {
  if (!clip_) return std::nullopt;
  const int32_t n = std::max(1, degreesPerEquave(tuning_));
  std::vector<int64_t> pos;
  for (const doc::Note& note : clip_->notes) {
    if (note.start >= to) break;  // (sorted by start)
    if (note.start + note.length <= from) continue;
    if (note.pitch.kind() == tuning::PitchKind::Degree) pos.push_back(static_cast<int64_t>(note.pitch.equave()) * n + note.pitch.degree());
    else if (const std::optional<double> c = centsOf(note.pitch)) pos.push_back(nearestDegree(*c));
  }
  if (pos.empty()) return std::nullopt;
  return densestOf(pos, std::nullopt, viewHeightPx);
}

// `degrees` (not empty; sorted here): see densestDegree. `middle`: the middle of the extent to prefer (none: theirs).
int64_t RollState::densestOf(std::vector<int64_t>& pos, std::optional<int64_t> middle, int32_t viewHeightPx) const {
  const int32_t n = std::max(1, degreesPerEquave(tuning_));
  std::sort(pos.begin(), pos.end());
  // Degrees one view spans: an equave is about 240 logical px in the default fit (rows and lanes alike).
  const float scale = (noteArea && noteArea->tree()) ? noteArea->tree()->scale() : 1.0f;
  const double equavePx = 240.0 * static_cast<double>(scale);
  const auto span = std::max<int64_t>(1, static_cast<int64_t>(static_cast<double>(n) * static_cast<double>(viewHeightPx) / equavePx) - 1);
  // The middle of the Degree notes' extent (Q77.5) while it shows at least a quarter of the notes: the usual clip,
  // unchanged.
  const int64_t whole = middle ? *middle : (pos.front() + pos.back()) / 2;
  const auto lo = std::lower_bound(pos.begin(), pos.end(), whole - span / 2);
  const auto hi = std::upper_bound(pos.begin(), pos.end(), whole + span / 2);
  if (static_cast<size_t>(hi - lo) * 4 >= pos.size()) return whole;
  const int64_t median = pos[pos.size() / 2];
  size_t best = 0, bestEnd = 0, j = 0;
  int64_t bestDist = INT64_MAX;
  for (size_t i = 0; i < pos.size(); ++i) {
    if (i > 0 && pos[i] == pos[i - 1]) continue;  // windows start at a note
    while (j < pos.size() && pos[j] - pos[i] <= span) ++j;
    const size_t count = j - i;
    const int64_t mid = (pos[i] + pos[j - 1]) / 2;
    const int64_t dist = mid > median ? mid - median : median - mid;
    if (count > bestEnd - best || (count == bestEnd - best && dist < bestDist)) {
      best = i;
      bestEnd = j;
      bestDist = dist;
    }
  }
  return (pos[best] + pos[bestEnd - 1]) / 2;
}

void RollState::afterLayout() {
  const float scale = (noteArea && noteArea->tree()) ? noteArea->tree()->scale() : 1.0f;
  if (scale != builtScale_) rebuildRows();
  else scrollByPx(0.0f, 0.0f);
  if (!fitted_ && clip_) fitToClip();
}

Grid RollState::grid() const noexcept {
  const float scale = (noteArea && noteArea->tree()) ? noteArea->tree()->scale() : 1.0f;
  // GM.2: inside a groove section of the clip's track the section's divisions, the global grid elsewhere.
  return Grid(ctx.grid(), sigs_, pxPerTick_ / static_cast<double>(scale)).withSections(gridSections_);
}

void RollState::reportResolvedGrid() {
  // GL.4: also while the roll was the last editor to report (its chip stays on the control bar while the circuit or
  // nothing has focus): a document change (a groove edit anywhere) recomputes it.
  if (!(noteArea && noteArea->focused()) && ctx.gridReporter() != this) return;
  const doc::GrooveSlot* gs = grooveSlot();
  const doc::GrooveSection* sec = gs != nullptr && gs->enabled ? grooveSection() : nullptr;  // GL.5: a disabled groove: the global grid
  ctx.setResolvedGrid(grid().divisionAt(static_cast<Ticks>(std::llround(scrollTick_))), sec ? trackGridLabel(sec->groove) : std::string(),
                      this);
}

// --- display options ------------------------------------------------------------------------------------

void RollState::setFold(bool on) {
  if (on == fold_) return;
  fold_ = on;
  rebuildUsed();
  rebuildRows();
  markAllDirty();
}

void RollState::setScaleHighlight(bool on) {
  if (on == scale_) return;
  scale_ = on;
  rebuildRows();
  markAllDirty();
}

void RollState::setShowHarmonics(bool on) {
  if (on == harmonics_) return;
  harmonics_ = on;
  markAllDirty();
}

void RollState::setLaneMode(LaneMode m) {
  if (m == laneMode_) return;
  const bool relayout = (m == LaneMode::Groove) != (laneMode_ == LaneMode::Groove);
  if (grooveGesture_) endGrooveGesture(false);
  laneMode_ = m;
  if (laneView) laneView->markDirty();
  if (laneHeaderView) laneHeaderView->refresh();
  if (relayout && noteArea) noteArea->invalidateLayout();  // the clip view re-arranges: the Groove lane is taller
  markNotesDirty();  // (the note area's groove drop lines)
}

// --- AP.7: the roll preview ------------------------------------------------------------------------------

bool RollState::hasNoteDevices() const noexcept {
  if (!clip_ || !snap_) return false;
  const doc::Track* t = doc::findTrackPtr(*snap_, ref_.track);
  if (t == nullptr || t->kind != doc::TrackKind::Midi) return false;
  for (const doc::DevicePtr& d : t->devices)
    if (d->active && doc::isNoteDevice(*d)) return true;
  return false;
}

bool RollState::previewShown() const noexcept { return ctx.notePreview() && hasNoteDevices(); }

void RollState::requestPreview(Ticks visibleEndContent) {
  if (!previewShown() || !ctx.notePreviews().hasSource()) return;
  // How far: the visible end + one bar (4/4 at the clip's signature is close enough: the worker renders from 0).
  const Ticks until = clip_->start + std::max<Ticks>(0, visibleEndContent - clip_->contentStart) + kTicksPerWhole;
  std::vector<const void*> key = {snap_->timeline.get(), snap_->tunings.get(), snap_->wires.get()};
  if (const std::optional<doc::TrackPath> path = doc::findTrack(*snap_, ref_.track))
    for (doc::TrackPath at = *path;; at = at.parent()) {
      key.push_back(&doc::trackAt(*snap_, at));
      if (at.depth <= 1) break;
    }
  const NoteRenderConfig config = ctx.notePreviews().config();
  if (key == pvKey_ && config == pvConfig_ && until <= pvUntil_) return;
  pvKey_ = std::move(key);
  pvConfig_ = config;
  pvUntil_ = std::max(until, clip_->start + clip_->length);  // (a clip's whole length at least: one compute per edit)
  ctx.notePreviews().request(snap_, ref_.track, pvUntil_);
}

void RollState::requestPreviewVisible() {
  if (!clip_) return;
  const double end = tickAtX(static_cast<float>(area().right()));
  requestPreview(static_cast<Ticks>(std::ceil(std::max(end, 0.0))));
}

const doc::ClipGenerated* RollState::preview() const {
  if (!clip_ || !previewShown()) return nullptr;
  const std::shared_ptr<const NotePreview> p = ctx.notePreviews().latest(ref_.track);
  if (!p || !p->any) return nullptr;
  for (const doc::ClipGenerated& c : p->clips)
    if (c.clip == ref_.clip) return &c;
  return nullptr;
}

bool RollState::flattenNoteDevices() {
  if (!clip_) return false;
  return flattenTrackNoteDevices(ctx, ref_.track);
}

// --- notes ----------------------------------------------------------------------------------------------

std::optional<double> RollState::centsOf(const tuning::PitchId& p) const { return centsOfImpl(p, true); }

std::optional<double> RollState::keyHz(int32_t key, double offsetCents) const {
  if (!keyMap_ || key < 0 || key >= kKeyCount) return std::nullopt;
  const doc::InputPitch& k = keyMap_->at(static_cast<uint8_t>(key));
  if (!k.mapped || !(k.hz > 0.0)) return std::nullopt;
  return k.hz * std::exp2(offsetCents / 1200.0);
}

bool RollState::keyUnmapped(int32_t key) const noexcept {
  return keyed_ && keyMap_ && key >= 0 && key < kKeyCount && !keyMap_->at(static_cast<uint8_t>(key)).mapped;
}

std::optional<tuning::PitchId> RollState::detuned(const tuning::PitchId& p, double cents) const {
  if (p.kind() == tuning::PitchKind::Key)  // VP.2: the key stays, its detune grows (clamped to the document's range)
    return tuning::PitchId::fromKey(p.key(), std::clamp(static_cast<float>(static_cast<double>(p.keyOffsetCents()) + cents),
                                                        -doc::kMaxKeyOffsetCents, doc::kMaxKeyOffsetCents));
  const std::optional<double> c = centsOf(p);
  if (!c) return std::nullopt;
  return tuning::PitchId::fromCents(*c + cents);
}

std::optional<double> RollState::centsOfImpl(const tuning::PitchId& p, bool shown) const {
  switch (p.kind()) {
    case tuning::PitchKind::Degree: return degreeCents(tuning_, absoluteDegree(tuning_, p.degree(), p.equave()));
    case tuning::PitchKind::Cents: return p.cents();
    case tuning::PitchKind::Key:  // VP.2: the keyed roll's nominal pitch: 100 ¢ per key from kKeyedRootKey + its detune
      return 100.0 * (p.key() - kKeyedRootKey) + static_cast<double>(p.keyOffsetCents());
    case tuning::PitchKind::Ratio: {
      const double rc = tuning::cents(p.ratio());
      if (p.anchorKind() == tuning::AnchorKind::Reference) return rc;
      if (!anchorIndexValid_) buildAnchorIndex();
      // Follow the anchor chain (bounded: a cycle or a missing anchor leaves the note unplaced). T7.16a (M7 review
      // M14): while a Move drag steps an anchor, what hangs on it is shown on the anchor's preview pitch.
      const bool follow = shown && drag.movesAnchors && drag.kind == DragKind::Move;
      double total = rc;
      uint32_t id = p.anchorId();
      for (int depth = 0; depth < 16; ++depth) {
        auto it = anchorIndex_.find(id);
        if (it == anchorIndex_.end()) return std::nullopt;
        // (bug-ji-input: only an anchor dragged with its whole group; one dragged alone leaves its members where they are.)
        std::optional<Preview> pv = follow && std::binary_search(drag.followAnchors.begin(), drag.followAnchors.end(), id)
                                        ? previewOf(drag, *it->second)
                                        : std::nullopt;
        const tuning::PitchId& a = pv ? pv->pitch : it->second->pitch;
        if (a.kind() != tuning::PitchKind::Ratio) {
          const std::optional<double> base = centsOfImpl(a, shown);
          if (!base) return std::nullopt;
          return total + *base;
        }
        total += tuning::cents(a.ratio());
        if (a.anchorKind() == tuning::AnchorKind::Reference) return total;
        id = a.anchorId();
      }
      return std::nullopt;
    }
  }
  return std::nullopt;
}

int64_t RollState::nearestDegree(double cents) const noexcept {
  const int32_t n = std::max(1, degreesPerEquave(tuning_));
  const double eq = degreeCents(tuning_, n) - degreeCents(tuning_, 0);
  const double step = eq > 0.0 ? eq / n : 100.0;
  int64_t d = static_cast<int64_t>(std::llround(cents / step));
  // Degrees ascend in pitch: walk to the closest one (a step or two for uneven scales).
  for (int i = 0; i < 4 * n + 4; ++i) {
    const double here = std::fabs(degreeCents(tuning_, d) - cents);
    if (std::fabs(degreeCents(tuning_, d + 1) - cents) < here) ++d;
    else if (std::fabs(degreeCents(tuning_, d - 1) - cents) < here) --d;
    else break;
  }
  return d;
}

std::optional<int64_t> RollState::rowDegreeOf(const tuning::PitchId& p) const {
  if (p.kind() == tuning::PitchKind::Degree) return absoluteDegree(tuning_, p.degree(), p.equave());
  if (p.kind() == tuning::PitchKind::Key) return int64_t{p.key()} - kKeyedRootKey;  // VP.2: its key's row, whatever its detune
  const std::optional<double> c = centsOf(p);
  if (!c) return std::nullopt;
  return nearestDegree(*c);
}

NotePlace RollState::place(const tuning::PitchId& p) const {
  NotePlace r;
  if (rows_.empty()) return r;
  double cents;
  if (p.kind() == tuning::PitchKind::Key && keyed_) {
    // VP.2: on its key's row (as a Degree note on its row); the detune is marked by a tick (roll_paint.cpp).
    if (const PitchRow* row = rows_.rowOfDegree(int64_t{p.key()} - kKeyedRootKey)) {
      r.top = row->top;
      r.bottom = row->bottom;
      r.centre = row->centre;
      r.ok = true;
      const float off = p.keyOffsetCents();
      r.offsetCents = off;
      if (std::fabs(off) > kOnGridToleranceCents) r.offGrid = off > 0.0f ? 1 : -1;
      return r;
    }
    // (folded away: between its visible neighbours, below)
  }
  if (p.kind() == tuning::PitchKind::Degree) {
    const int64_t d = absoluteDegree(tuning_, p.degree(), p.equave());
    if (const PitchRow* row = rows_.rowOfDegree(d)) {
      r.top = row->top;
      r.bottom = row->bottom;
      r.centre = row->centre;
      r.z = row->z;
      r.ok = true;
      return r;
    }
    cents = degreeCents(tuning_, d);  // a folded-away row: between its visible neighbours
  } else {
    const std::optional<double> c = centsOf(p);
    if (!c) return r;
    cents = *c;
  }
  const CentsPlacement cp = rows_.placeCents(cents);
  r.top = cp.top;
  r.bottom = cp.bottom;
  r.centre = cp.centre;
  r.z = cp.z;
  r.ok = true;
  if (p.kind() != tuning::PitchKind::Degree && std::fabs(cp.offsetCents) > kOnGridToleranceCents)
    r.offGrid = cp.offsetCents > 0 ? 1 : -1;
  return r;
}

// By id: NoteSeq::findById is a linear scan, and the grips, handles and hover of a paint ask for the same few notes
// every frame: the answers are kept per clip snapshot (the notes do not move while the clip pointer stands).
const doc::Note* RollState::findNote(doc::NoteId id) const {
  if (!clip_) return nullptr;
  if (noteCacheFor_ != clip_ || noteCache_.size() > 4096) {
    noteCache_.clear();
    noteCacheFor_ = clip_;
  }
  if (const auto it = noteCache_.find(id.value); it != noteCache_.end()) return it->second;
  const doc::Note* n = nullptr;
  if (anchorIndexValid_) {
    const auto it = anchorIndex_.find(id.value);
    n = it != anchorIndex_.end() ? it->second : nullptr;
  } else {
    n = clip_->notes.findById(id);
  }
  noteCache_.emplace(id.value, n);
  return n;
}

void RollState::cacheSelectedNotes() const {
  if (!clip_ || sel_.empty() || sel_.size() > 64) return;
  if (noteCacheFor_ != clip_) {
    noteCache_.clear();
    noteCacheFor_ = clip_;
  }
  bool missing = false;
  for (const uint32_t id : sel_) missing = missing || noteCache_.find(id) == noteCache_.end();
  if (!missing) return;
  for (const uint32_t id : sel_) noteCache_.emplace(id, nullptr);  // (an id that is gone stays null)
  for (const doc::Note& n : clip_->notes)  // one pass for all of them
    if (selected(n.id)) noteCache_[n.id.value] = &n;
}

const doc::Note* RollState::noteAt(ui::Vec2 p, int* zone, bool alt) const {
  if (!clip_ || pxPerTick_ <= 0.0) return nullptr;
  const float scale = (noteArea && noteArea->tree()) ? noteArea->tree()->scale() : 1.0f;
  const float grab = kEdgeGrab * scale;
  const double t0 = tickAtX(p.x - 3.0f * grab), t1 = tickAtX(p.x + 3.0f * grab);
  const int32_t cy = contentY(p.y);
  const doc::Note* hit = nullptr;
  int hitZone = 0;
  int hitKey = -1;
  const bool zOrder = rows_.layout() == RowLayout::Proportional;
  syncPaths();
  const bool anyPath = clip_->curves != nullptr || paths_.anyWarp || hasCurvePreview();
  const float half = pathHalfThickness() + 1.0f;
  forNotesIn(static_cast<Ticks>(std::floor(t0)), static_cast<Ticks>(std::ceil(t1)) + 1, [&](const doc::Note& n) {
    const float x0 = std::round(xOfTick(static_cast<double>(n.start)));
    const float x1 = std::max(x0 + 3.0f, std::round(xOfTick(static_cast<double>(n.start + n.length))));
    if (p.x < x0 || p.x >= x1) return;
    int key = 0;
    if (anyPath && onPath(n, n.pitch)) {
      // A note drawn along a path (a pitch curve) is hit where it is drawn: its pitch at the pointer's tick.
      const double off = std::clamp(tickAtX(p.x) - static_cast<double>(n.start), 0.0, static_cast<double>(n.length));
      const std::optional<double> c = pathCents(n, n.start, n.pitch, off);
      if (!c || std::fabs(yOfCents(*c) - p.y) > half) return;
      key = 1024;  // path notes are painted over the others
    } else {
      const NotePlace pl = place(n.pitch);
      if (!pl.ok || cy < pl.top || cy >= pl.bottom) return;
      // The note drawn on top: later notes, and in the Proportional layout higher z (selected notes highest).
      key = zOrder ? pl.z + (selected(n.id) ? 256 : 0) : 0;
    }
    if (key < hitKey) return;
    hitKey = key;
    hit = &n;
    const float w = x1 - x0;
    hitZone = 0;
    if (alt) {
      // M13 (T7.16a): with Alt an edge bends: its zone is the outer quarter of the note (at least kAltEdgeGrab px),
      // for a note of any width; the middle copies.
      const float z = std::max(kAltEdgeGrab * scale, 0.25f * w);
      if (p.x >= x1 - z && x1 - p.x <= p.x - x0) hitZone = 1;
      else if (p.x < x0 + z) hitZone = -1;
    } else if (p.x >= x1 - grab && w >= 2.0f * grab) {
      hitZone = 1;
    } else if (p.x < x0 + grab && w >= 3.0f * grab) {
      hitZone = -1;
    }
  });
  if (zone) *zone = hitZone;
  return hit;
}

// --- selection ------------------------------------------------------------------------------------------

bool RollState::selected(doc::NoteId id) const noexcept {
  if (sel_.empty()) return false;
  if (!selBits_.empty()) {  // O(1): the paint loop asks once per visible note
    const uint64_t off = static_cast<uint64_t>(id.value) - selMin_;
    return off < static_cast<uint64_t>(selBits_.size()) * 64 && ((selBits_[off >> 6] >> (off & 63)) & 1u) != 0;
  }
  return std::binary_search(sel_.begin(), sel_.end(), id.value);
}

void RollState::setTimeRange(std::optional<TickRange> r) {
  if (r && r->end <= r->start) r.reset();
  if (r.has_value() == timeRange_.has_value() && (!r || (r->start == timeRange_->start && r->end == timeRange_->end))) return;
  timeRange_ = r;
  markNotesDirty();
}

Ticks RollState::duplicateSpan() const {
  if (timeRange_) return timeRange_->end - timeRange_->start;
  if (!clip_ || sel_.empty()) return 0;
  Ticks lo = INT64_MAX, hi = INT64_MIN;
  for (const doc::Note& n : clip_->notes)
    if (selected(n.id)) lo = std::min(lo, n.start), hi = std::max(hi, n.start + n.length);
  if (lo > hi) return 0;
  const Grid g = grid();
  if (g.enabled()) {
    lo = g.lineAtOrBefore(lo);
    hi = std::max(g.lineAtOrAfter(hi), lo + 1);
  }
  return hi - lo;
}

void RollState::loopSelection() {
  if (!clip_) return;
  TickRange r{0, 0};
  if (timeRange_) {
    r = *timeRange_;
  } else {
    Ticks lo = INT64_MAX, hi = INT64_MIN;
    for (const doc::Note& n : clip_->notes)
      if (selected(n.id)) lo = std::min(lo, n.start), hi = std::max(hi, n.start + n.length);
    if (lo > hi) {
      ctx.setStatus("Loop Selection: select notes or drag a time range first");
      return;
    }
    const Grid g = grid();
    if (g.enabled()) {
      lo = g.lineAtOrBefore(lo);
      hi = std::max(g.lineAtOrAfter(hi), lo + 1);
    }
    r = TickRange{lo, hi};
  }
  const doc::ClipLoop& l = clip_->loop;
  const std::vector<uint32_t> keep = sel_;
  const std::optional<TickRange> range = timeRange_;
  keepTimeRange_ = true;
  const bool same = l.enabled && l.start == r.start && l.end == r.end;
  const bool done = same ? apply(doc::ops::setClipLoop(*ctx.doc(), ref_, doc::ClipLoop{false, l.start, l.end}), "Loop Off")
                         : apply(doc::ops::loopClipToSelection(*ctx.doc(), ref_, r.start, r.end), "Loop Selection");
  if (done) select(keep);  // (an edit's result selects its notes: this one has none)
  keepTimeRange_ = false;
  if (done && range) setTimeRange(range);
}

void RollState::select(std::vector<uint32_t> ids) {
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  if (!keepTimeRange_) setTimeRange(std::nullopt);  // BR17.B: the range belongs to the rubber band's selection
  if (ids == sel_) return;
  sel_ = std::move(ids);
  activeGroupValid_ = false;  // T7.13: the active JI group follows the selection
  if (!sel_.empty()) warpSel_ = {};  // T7.14: a note selection takes the keys back from a selected warp marker
  // A bitmap over [min id, max id] when it is compact (ids of one clip mostly are): ≤ 64 bits per selected note
  // plus 64 KiB; otherwise selected() binary-searches.
  selBits_.clear();
  if (!sel_.empty()) {
    selMin_ = sel_.front();
    const uint64_t span = static_cast<uint64_t>(sel_.back()) - selMin_ + 1;
    if (span <= 64 * static_cast<uint64_t>(sel_.size()) + (uint64_t{1} << 19)) {
      selBits_.assign(static_cast<size_t>((span + 63) / 64), 0);
      for (uint32_t id : sel_) {
        const uint64_t off = id - selMin_;
        selBits_[off >> 6] |= uint64_t{1} << (off & 63);
      }
    }
  }
  markNotesDirty();
  if (boxPanel) boxPanel->markDirty();  // its "Selected" count
}

void RollState::selectOnly(doc::NoteId id) { select({id.value}); }

void RollState::toggleSelected(doc::NoteId id) {
  std::vector<uint32_t> s = sel_;
  auto it = std::lower_bound(s.begin(), s.end(), id.value);
  if (it != s.end() && *it == id.value) s.erase(it);
  else s.insert(it, id.value);
  select(std::move(s));
}

void RollState::clearSelection() { select({}); }

void RollState::selectAll() {
  if (!clip_) return;
  std::vector<uint32_t> all;
  all.reserve(clip_->notes.size());
  for (const doc::Note& n : clip_->notes) all.push_back(n.id.value);
  select(std::move(all));
}

void RollState::selectRow(int64_t degree, bool add) {
  if (!clip_) return;
  std::vector<uint32_t> s = add ? sel_ : std::vector<uint32_t>{};
  for (const doc::Note& n : clip_->notes)
    if (const std::optional<int64_t> d = rowDegreeOf(n.pitch); d && *d == degree) s.push_back(n.id.value);
  select(std::move(s));
}

std::vector<doc::NoteKey> RollState::selectionKeys() const {
  std::vector<doc::NoteKey> keys;
  if (!clip_ || sel_.empty()) return keys;
  keys.reserve(sel_.size());
  for (const doc::Note& n : clip_->notes)
    if (selected(n.id)) keys.push_back(doc::keyOf(n));
  return keys;
}

// --- edits ----------------------------------------------------------------------------------------------

bool RollState::apply(const doc::ops::EditResult& e, std::string_view what, uint64_t coalesceKey) {
  if (!e) {
    ctx.setStatus(std::string(what) + ": " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  if (Status s = coalesceKey ? ctx.store().dispatchCoalescing(e->command, coalesceKey) : ctx.store().dispatch(e->command); !s) {
    ctx.setStatus(std::string(what) + ": " + s.error().message);
    return false;
  }
  (void)refresh();  // the ClipView's store listener did this already when it is subscribed; cheap when nothing moved
  std::vector<uint32_t> ids;
  ids.reserve(e->notes.size());
  for (const doc::NoteKey& k : e->notes) ids.push_back(k.id.value);
  select(std::move(ids));
  return true;
}

void RollState::deleteSelection() {
  if (!clip_) return;
  if (warpSel_.valid()) {  // T7.14: Delete on a selected warp marker (it was selected after the notes: it is the one meant)
    (void)removeSelectedWarp();
    return;
  }
  const std::vector<doc::NoteKey> keys = selectionKeys();
  if (keys.empty()) return;
  if (apply(doc::ops::deleteNotes(*ctx.doc(), ref_, keys), "Delete Notes")) select({});  // the group stays active (an edit, not a deselect)
}

void RollState::duplicateSelection() {
  if (!clip_) return;
  const std::vector<doc::NoteKey> keys = selectionKeys();
  if (keys.empty()) return;
  // BR17.B (ticket 2026-12-17_18-13-52, Live's rule): the copies go one TIME SELECTION later — the range a rubber band
  // left (duplicateSpan), else the notes' span on the grid — and the selection and the range move to the copies, so
  // repeated presses tile whole cells (a bar's worth of notes lands a bar later, whatever the last note's length).
  // BR17.A: nothing under the copies is removed.
  const Ticks offset = duplicateSpan();
  if (offset <= 0) return;
  const std::optional<TickRange> range = timeRange_;
  keepTimeRange_ = true;
  const bool done = apply(doc::ops::duplicateNotes(*ctx.doc(), ctx.store().ids(), ref_, keys, offset), "Duplicate Notes");
  keepTimeRange_ = false;
  if (done && range) setTimeRange(TickRange{range->start + offset, range->end + offset});
}

void RollState::quantizeSelection() {
  if (!clip_) return;
  const std::vector<doc::NoteKey> keys = selectionKeys();  // empty: the whole clip (Live quantizes all)
  const Grid g = grid();
  if (!g.enabled()) {
    ctx.setStatus("Quantize: the grid is off");
    return;
  }
  const std::vector<uint32_t> keep = sel_;
  if (apply(doc::ops::quantizeNotes(*ctx.doc(), ref_, keys, g), "Quantize") && keys.empty()) select(keep);
}

void RollState::legatoSelection() {
  if (!clip_) return;
  const std::vector<doc::NoteKey> keys = selectionKeys();  // empty: the whole clip
  const std::vector<uint32_t> keep = sel_;
  if (apply(doc::ops::legatoNotes(*ctx.doc(), ref_, keys), "Legato") && keys.empty()) select(keep);
}

void RollState::scaleSelectionTime(int32_t num, int32_t den) {
  if (!clip_) return;
  const std::vector<doc::NoteKey> keys = selectionKeys();
  const std::vector<uint32_t> keep = sel_;
  if (apply(doc::ops::scaleNotesTime(*ctx.doc(), ref_, keys, num, den), num > den ? "Stretch Notes" : "Compress Notes") &&
      keys.empty())
    select(keep);
}

void RollState::arpeggiateSelection() {
  if (!clip_) return;
  const std::vector<doc::NoteKey> keys = selectionKeys();
  const Grid g = grid();
  doc::ops::ArpStep step;
  if (arpDivision_ > 0) {
    step.ticks = kPpq / arpDivision_;  // exact for every kArpDivisions entry (kPpq = 2^6 · 3^2 · 5 · 7 · 11)
  } else if (!g.enabled()) {
    ctx.setStatus("Arpeggiate: the grid is off");
    return;
  } else {
    step.grid = &g;
  }
  (void)apply(doc::ops::arpeggiateNotes(*ctx.doc(), ctx.store().ids(), ref_, keys, step), "Arpeggiate");
}

void RollState::toggleSelectionActive() {
  if (!clip_) return;
  const std::vector<doc::NoteKey> keys = selectionKeys();
  if (keys.empty()) return;
  bool anyEnabled = false;
  for (const doc::NoteKey& k : keys)
    if (const doc::Note* n = clip_->notes.find(k); n && n->enabled()) anyEnabled = true;
  (void)apply(doc::ops::setNotesProperty(*ctx.doc(), ref_, keys, doc::NoteProperty::Enabled, anyEnabled ? 0.0f : 1.0f),
              "Activate Notes");
}

// Q40 / T3.6-fix1: the rule lives in the document (doc::virtualFundamental: 1/lcm of the reference-anchored Ratio
// notes' effective denominators, the steps it remembers kept in the clip). The view only feeds it the lcm of the
// notes' own denominators from its per-chunk summaries, so an edit rescans just the rebuilt chunks (plus one pass
// over the notes while the clip has remembered steps). T7.13: the same per-snapshot cache holds the JI groups'
// harmonic numbers (doc::groupHarmonics, O(groups · notes) once per clip snapshot that has groups).
std::optional<tuning::Rational> RollState::virtualFundamental() const {
  if (!clip_) return std::nullopt;
  if (vfClip_ == clip_) return vf_;
  int64_t D = 0;
  for (const ChunkInfo& c : chunks_) {
    if (D < 0 || c.ratioDen == 0) continue;
    D = c.ratioDen < 0 ? -1 : (D ? doc::lcmCapped(D, c.ratioDen, kMaxHarmonicDenominator) : c.ratioDen);
    if (D > kMaxHarmonicDenominator) D = -1;
  }
  vfClip_ = clip_;
  vf_ = doc::virtualFundamental(*clip_, D);
  groupNumbers_.clear();
  groupAnchors_.clear();
  untunedAnchors_.clear();
  activeGroupValid_ = false;
  for (const doc::JiGroup& g : doc::jiGroupsOf(*clip_)) {
    if (!g.tuned) {  // T7.16a: Back to Tuning: its notes play (and read) as written, no numbers
      if (clip_->notes.findById(g.anchor)) {
        groupAnchors_.push_back(g.anchor.value);
        untunedAnchors_.push_back(g.anchor.value);
      }
      continue;
    }
    const std::optional<doc::GroupHarmonics> gh = doc::groupHarmonics(*clip_, g);
    if (!gh) continue;
    groupAnchors_.push_back(g.anchor.value);
    groupNumbers_.emplace_back(g.anchor.value, gh->anchor);
    for (const doc::GroupMember& m : gh->members)
      if (m.harmonic > 0) groupNumbers_.emplace_back(m.note.value, m.harmonic);
  }
  std::sort(groupNumbers_.begin(), groupNumbers_.end());
  std::sort(groupAnchors_.begin(), groupAnchors_.end());
  std::sort(untunedAnchors_.begin(), untunedAnchors_.end());
  return vf_;
}

bool RollState::untunedMember(const doc::Note& n) const {
  if (!clip_ || !clip_->groups) return false;
  (void)virtualFundamental();  // fills the per-snapshot cache
  if (untunedAnchors_.empty()) return false;
  const doc::NoteId a = doc::noteAnchorOf(n.pitch);
  return std::binary_search(untunedAnchors_.begin(), untunedAnchors_.end(), n.id.value) ||
         (a.valid() && std::binary_search(untunedAnchors_.begin(), untunedAnchors_.end(), a.value));
}

const doc::JiGroup* RollState::activeJiGroup() const {
  if (!clip_ || !clip_->groups) return nullptr;
  (void)virtualFundamental();  // a new clip snapshot drops the cache
  if (activeGroupValid_) return activeGroup_;
  activeGroupValid_ = true;
  activeGroup_ = nullptr;
  activeAnchor_ = nullptr;
  // The first selected note (clip order) that is in a group; one pass, and only when something is selected.
  bool anySelected = false;
  if (!sel_.empty())
    for (const doc::Note& n : clip_->notes) {
      if (!selected(n.id)) continue;
      anySelected = true;
      if ((activeGroup_ = doc::jiGroupOfNote(*clip_, n)) != nullptr) break;
    }
  if (anySelected && !activeGroup_) {
    lastActiveGroup_ = {};  // T7.14: notes of no group are selected: no group is active (the roll is on its rows)
  } else if (!activeGroup_ && lastActiveGroup_.valid()) {
    // Nothing selected (a click on empty space, a deleted note): the group that was active stays, so the next note
    // still lands on its guides. Esc puts it away (forgetActiveGroup).
    activeGroup_ = doc::findJiGroup(*clip_, lastActiveGroup_);
  }
  if (activeGroup_ && !std::binary_search(groupAnchors_.begin(), groupAnchors_.end(), activeGroup_->anchor.value)) activeGroup_ = nullptr;
  if (activeGroup_) {
    const std::optional<doc::GroupFundamental> f = doc::groupFundamental(*clip_, *activeGroup_);
    activeAnchor_ = findNote(activeGroup_->anchor);
    if (!f || !activeAnchor_) activeGroup_ = nullptr;
    else activeFundamental_ = f->fundamental;
  }
  if (activeGroup_) lastActiveGroup_ = activeGroup_->id;
  return activeGroup_;
}

std::optional<RollState::Harmonics> RollState::groupHarmonicsOf(const doc::JiGroup& g, bool finer) const {
  if (!clip_) return std::nullopt;
  const doc::Note* anchor = findNote(g.anchor);
  const std::optional<doc::GroupFundamental> f = anchor ? doc::groupFundamental(*clip_, g) : std::nullopt;
  if (!f) return std::nullopt;
  // Where the anchor note sounds now (the tuning may have moved under it).
  const std::optional<double> c = pathCents(*anchor, anchor->start, anchor->pitch, 0.0);
  if (!c) return std::nullopt;
  Harmonics h{g.anchor, *c, f->fundamental, 0, 0};
  if (finer)
    if (const std::optional<tuning::Rational> half = tuning::Rational::tryMake(f->fundamental.num(), 2 * f->fundamental.den())) h.ratio = *half;
  if (const GroupInfo* info = groupInfo(g.id)) {
    h.from = info->start - kGroupCaptureTicks;
    h.to = info->end;
  }
  return h;
}

std::optional<RollState::Harmonics> RollState::referenceHarmonics() const {
  const std::optional<tuning::Rational> f = clip_ ? virtualFundamental() : std::nullopt;
  if (!f) return std::nullopt;
  return Harmonics{{}, 0.0, *f, 0, 0};
}

std::optional<RollState::Harmonics> RollState::harmonics() const {
  if (!clip_) return std::nullopt;
  if (const doc::JiGroup* g = guideGroup()) return groupHarmonicsOf(*g, finer_);
  return referenceHarmonics();
}

const doc::JiGroup* RollState::captureGroupAt(Ticks t, float y) const {
  if (!clip_ || !clip_->groups || !harmonics_) return nullptr;
  const doc::JiGroup* active = activeJiGroup();
  const doc::JiGroup* framed = nullptr;
  const doc::JiGroup* newest = nullptr;
  for (const GroupInfo& g : groupInfos()) {
    if (!g.inJi || t < g.start - kGroupCaptureTicks || t >= g.end) continue;  // (Back to Tuning: on the rows)
    if (g.group == active) return active;
    const GroupFrame f = groupFrame(g);
    if (y >= f.box.y0 && y <= f.box.y1) framed = g.group;
    newest = g.group;  // sorted by id: the last one in time span is the newest
  }
  return framed ? framed : newest;
}

const doc::JiGroup* RollState::guideGroup() const {
  if (!clip_ || !clip_->groups || !harmonics_) return nullptr;
  if (hoverGuide_.valid())
    if (const doc::JiGroup* g = doc::findJiGroup(*clip_, hoverGuide_)) return g;
  const doc::JiGroup* a = activeJiGroup();
  return a && a->tuned ? a : nullptr;  // a group Back to Tuning has no guides (its notes are on the rows)
}

void RollState::setFinerGuides(bool on) {
  if (on == finer_) return;
  finer_ = on;
  if (noteArea) noteArea->markDirty();
}

void RollState::setPointerMods(ui::Mods m) {
  pointerMods_ = m;
  if (hoverPartPos_) {
    const doc::JiGroup* g = captureGroupAt(static_cast<Ticks>(std::llround(tickAtX(hoverPartPos_->x))), hoverPartPos_->y);
    setFinerGuides((m & ui::mod::kAlt) != 0 && g != nullptr);
  } else {
    setFinerGuides(false);
  }
}

void RollState::focusNotes() {
  if (ui::UiTree* t = noteArea ? noteArea->tree() : nullptr; t && t->focus() != noteArea) t->setFocus(noteArea);
}

int RollState::groupRole(const doc::Note& n) const {
  if (!clip_ || !clip_->groups) return 0;
  (void)virtualFundamental();  // fills the per-snapshot cache
  if (std::binary_search(groupAnchors_.begin(), groupAnchors_.end(), n.id.value)) return 2;
  const doc::NoteId anchor = doc::noteAnchorOf(n.pitch);
  return anchor.valid() && std::binary_search(groupAnchors_.begin(), groupAnchors_.end(), anchor.value) ? 1 : 0;
}

std::optional<uint64_t> RollState::harmonicOf(const doc::Note& n) const {
  if (!clip_) return std::nullopt;
  const std::optional<tuning::Rational> f = virtualFundamental();  // fills the per-snapshot cache
  if (!groupNumbers_.empty()) {
    const auto it = std::lower_bound(groupNumbers_.begin(), groupNumbers_.end(), std::pair<uint32_t, int64_t>{n.id.value, 0});
    if (it != groupNumbers_.end() && it->first == n.id.value) return static_cast<uint64_t>(it->second);
  }
  if (n.pitch.kind() != tuning::PitchKind::Ratio || n.pitch.anchorKind() != tuning::AnchorKind::Reference || !f) return std::nullopt;
  return tuning::harmonicNumber(n.pitch.ratio(), *f);
}

void RollState::stepSelection(int32_t steps, doc::ops::StepUnit unit) {
  if (!clip_) return;
  const std::vector<doc::NoteKey> keys = selectionKeys();
  if (keys.empty()) return;
  // Ratio notes step on the clip's virtual fundamental; the document remembers it with the step (T3.6-fix1).
  const doc::ops::EditResult e = doc::ops::transposeNotes(*ctx.doc(), ref_, keys, steps, unit, overlay());
  if (apply(e, unit == doc::ops::StepUnit::Grid ? "Transpose" : "Transpose by Equave")) revealSelectedRows(steps > 0);  // BR22.L
}

void RollState::nudgeSelection(int32_t cells) {
  if (!clip_ || cells == 0) return;
  const std::vector<doc::NoteKey> keys = selectionKeys();
  if (keys.empty()) return;
  Ticks first = INT64_MAX;
  for (const doc::Note& n : clip_->notes)
    if (selected(n.id)) first = std::min(first, n.start);
  // One grid cell from the earliest note's start (on the grid: the next line; off it: to the line), or a sixteenth
  // with the grid off.
  const Ticks to = drag::stepByCells(grid(), first, cells);
  const Ticks dt = std::max<Ticks>(to, 0) - first;
  if (dt == 0) return;
  (void)apply(doc::ops::moveNotes(*ctx.doc(), ref_, keys, dt, 0, overlay()), "Move Notes");
}

void RollState::nudgeSelectionFine(int32_t dir) {
  if (!clip_ || dir == 0) return;
  const std::vector<doc::NoteKey> keys = selectionKeys();
  if (keys.empty()) return;
  Ticks first = INT64_MAX;
  for (const doc::Note& n : clip_->notes)
    if (selected(n.id)) first = std::min(first, n.start);
  const Ticks dt = std::max<Ticks>(dir * drag::kFineNudge, -first);  // the earliest note stops at the clip's start
  if (dt == 0) return;
  (void)apply(doc::ops::moveNotes(*ctx.doc(), ref_, keys, dt, 0, overlay()), "Move Notes");
}

void RollState::lengthenSelection(int32_t cells) {
  if (!clip_ || cells == 0) return;
  const std::vector<doc::NoteKey> keys = selectionKeys();
  if (keys.empty()) return;
  // The step is measured at the earliest note's end (as nudgeSelection measures at its start).
  Ticks first = INT64_MAX, pivot = 0, minLen = INT64_MAX;
  for (const doc::Note& n : clip_->notes)
    if (selected(n.id)) {
      if (n.start < first) {
        first = n.start;
        pivot = n.start + n.length;
      }
      minLen = std::min(minLen, n.length);
    }
  Ticks dt = drag::stepByCells(grid(), pivot, cells) - pivot;
  if (dt < 0) {
    // Shortening stops at one step: the shortest note keeps at least the length of the step (Live stops at the grid).
    const Ticks step = -dt;
    const Ticks room = minLen - step;
    if (room <= 0) return;
    dt = -std::min(step, room);
  }
  if (dt == 0) return;
  (void)apply(resizeEdit(doc::ops::NoteEdge::End, dt), dt > 0 ? "Lengthen Notes" : "Shorten Notes");  // T7.6: curves retimed
}

void RollState::copySelection() {
  if (!clip_) return;
  NoteClipboard c;
  Ticks first = INT64_MAX;
  for (const doc::Note& n : clip_->notes)
    if (selected(n.id)) {
      c.notes.push_back(n);
      first = std::min(first, n.start);
      // T7.13: a member copied with its anchor stays a member (the paste makes them a group of their own); one
      // copied without it is copied as the pitch it has (Cents), so a paste never depends on a note the target
      // clip may not have.
      if (const doc::NoteId a = doc::noteAnchorOf(n.pitch); a.valid()) {
        if (selected(a)) {
          if (const doc::NoteWritten* w = doc::findNoteWritten(*clip_, n.id)) c.written.push_back(*w);
        } else if (const std::optional<double> cents = centsOf(n.pitch)) {
          c.notes.back().pitch = tuning::PitchId::fromCents(*cents);
        } else {
          c.notes.pop_back();
          continue;
        }
      }
      if (const doc::NoteCurves* nc = doc::findNoteCurves(*clip_, n.id)) c.curves.push_back(*nc);
    }
  for (const doc::JiGroup& g : doc::jiGroupsOf(*clip_))
    if (selected(g.anchor)) c.groups.push_back(g);
  if (c.notes.empty()) return;  // what was copied before stays
  for (doc::Note& n : c.notes) n.start -= first;
  // BR.D: the insert marker goes to the copied notes' start (Live): a paste lands on the originals (BR17.A: on top of
  // them, selected; nothing is removed) unless the user clicks elsewhere first. (Ctrl+D duplicates after the selection.)
  insertTick_ = first;
  ctx.setStatus(std::to_string(c.notes.size()) + (c.notes.size() == 1 ? " note copied" : " notes copied"));
  ctx.clipboards().notes = std::move(c);  // TB.10: one for all open projects
}

void RollState::cutSelection() {
  copySelection();
  deleteSelection();
}

void RollState::paste() {
  const NoteClipboard& c = ctx.clipboards().notes;
  if (!clip_ || c.notes.empty()) return;
  const Ticks at = insertTick_.value_or(0);
  std::vector<doc::Note> notes = c.notes;
  Ticks span = 0;
  for (doc::Note& n : notes) {
    span = std::max(span, n.start + n.length);
    n.start += at;
  }
  // BR17.A (the user, ticket 2026-12-17_18-17-11; it replaces BR.D's overwrite): the pasted notes go ON TOP of what is
  // there and are selected; nothing under them is trimmed or removed, so they can be dragged off leaving the originals.
  const doc::ops::EditResult e = doc::ops::addNotes(*ctx.doc(), ctx.store().ids(), ref_, notes, c.curves,
                                                    doc::ops::JiSource{c.groups, c.written});
  if (apply(e, "Paste Notes")) insertTick_ = at + span;
}

tuning::PitchId RollState::degreePitch(int64_t degree) const noexcept {
  if (keyed_)  // VP.2: the row's key
    return tuning::PitchId::fromKey(static_cast<int32_t>(std::clamp<int64_t>(degree + kKeyedRootKey, 0, kKeyCount - 1)));
  const int32_t n = std::max(1, degreesPerEquave(tuning_));
  const int64_t e = floorDiv(degree, n);
  return tuning::PitchId::fromDegree(static_cast<int32_t>(degree - e * n), static_cast<int32_t>(e));
}

bool RollState::addNotes(const std::vector<DrawnNote>& drawn, uint64_t coalesceKey) {
  if (!clip_ || drawn.empty()) return false;
  std::vector<doc::Note> notes;
  notes.reserve(drawn.size());
  for (const DrawnNote& d : drawn) {
    if (d.length < 1) continue;
    doc::Note n;
    n.start = d.start;
    n.length = d.length;
    n.pitch = drawnPitch(d);
    notes.push_back(n);
  }
  if (notes.empty()) return false;
  return apply(doc::ops::addNotes(*ctx.doc(), ctx.store().ids(), ref_, notes), "Add Notes", coalesceKey);
}

// --- drag ------------------------------------------------------------------------------------------------

void RollState::updatePreviewPitches() {
  // Recomputed only when the step count changes, and only over chunks that hold non-Degree notes (Degree notes
  // preview by row arithmetic in previewOf).
  if (drag.steps == drag.previewSteps) return;
  drag.previewSteps = drag.steps;
  drag.previewPitch.clear();
  if (!clip_ || drag.steps == 0) return;
  doc::ops::PitchStepContext pc;
  pc.tuning = &tuning_;
  pc.displayGrid = overlay();  // Cents notes move on the background EDO (T3.12)
  pc.fundamental = virtualFundamental();
  // T7.13: a member of a JI group steps on its group's harmonics (as the edit will).
  const std::vector<doc::ops::GroupStepFundamental> groups =
      clip_->groups ? doc::ops::groupStepFundamentals(*clip_) : std::vector<doc::ops::GroupStepFundamental>{};
  pc.groups = groups;
  for (const ChunkInfo& c : chunks_) {
    if (c.nonDegree == 0) continue;
    for (uint32_t i = 0; i < c.count; ++i) {
      const doc::Note& n = c.notes[i];
      if (n.pitch.kind() == tuning::PitchKind::Degree || !selected(n.id)) continue;
      if (aloneTuned(drag, n.id.value)) continue;  // below
      // T7.16a (H2), as ops::moveNotes: a member whose anchor moves too follows it (centsOf shows it there); one of a
      // group Back to Tuning moves as the tempered note it sounds as (its written identity, stepped). bug-ji-input:
      // a Move follows only an anchor dragged with its whole group (else the member steps on the harmonics); a Copy
      // copies the group with any of its members.
      const doc::NoteId anchor = doc::noteAnchorOf(n.pitch);
      const bool follows = drag.kind == DragKind::Copy
                               ? selected(anchor)
                               : std::binary_search(drag.followAnchors.begin(), drag.followAnchors.end(), anchor.value);
      if (anchor.valid() && follows && clip_->groups && doc::findJiGroupByAnchor(*clip_, anchor)) continue;
      if (const doc::JiGroup* g = anchor.valid() && clip_->groups ? doc::findJiGroupByAnchor(*clip_, anchor) : nullptr; g && !g->tuned)
        if (const doc::NoteWritten* w = doc::findNoteWritten(*clip_, n.id)) {
          const std::optional<tuning::PitchId> p = doc::ops::stepPitch(w->written, drag.steps, doc::ops::StepUnit::Grid, pc);
          drag.previewPitch.emplace_back(n.id.value, p ? *p : w->written);
          continue;
        }
      const std::optional<tuning::PitchId> p = doc::ops::stepPitch(n.pitch, drag.steps, doc::ops::StepUnit::Grid, pc);
      drag.previewPitch.emplace_back(n.id.value, p ? *p : n.pitch);
    }
  }
  // bug-ji-input: an anchor dragged alone in a tuned group is its group's harmonic n + steps (the fundamental stays),
  // as ops::moveNotes makes it by re-anchoring the group onto a staying member and stepping it as a member.
  for (const uint32_t id : drag.aloneAnchors) {
    if (!aloneTuned(drag, id)) continue;
    const doc::Note* n = findNote(doc::NoteId{id});
    const std::optional<uint64_t> own = n ? harmonicOf(*n) : std::nullopt;
    const std::optional<double> c = n ? centsOf(n->pitch) : std::nullopt;
    if (!own || *own == 0 || !c || static_cast<int64_t>(*own) + drag.steps < 1) continue;  // it cannot go there: it stays
    const double ratio = static_cast<double>(static_cast<int64_t>(*own) + drag.steps) / static_cast<double>(*own);
    drag.previewPitch.emplace_back(id, tuning::PitchId::fromCents(*c + 1200.0 * std::log2(ratio)));
  }
  std::sort(drag.previewPitch.begin(), drag.previewPitch.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });  // previewOf binary-searches by id
}

bool RollState::aloneTuned(const DragState& d, uint32_t id) const {
  if (d.kind != DragKind::Move || !std::binary_search(d.aloneAnchors.begin(), d.aloneAnchors.end(), id)) return false;
  const doc::JiGroup* g = clip_ && clip_->groups ? doc::findJiGroupByAnchor(*clip_, doc::NoteId{id}) : nullptr;
  return g && g->tuned;
}

bool RollState::groupSelectedWhole(doc::NoteId anchor) const {
  const doc::JiGroup* g = clip_ && clip_->groups ? doc::findJiGroupByAnchor(*clip_, anchor) : nullptr;
  const GroupInfo* info = g ? groupInfo(g->id) : nullptr;
  if (!info) return selected(anchor);
  for (const doc::Note* n : info->notes)
    if (!selected(n->id)) return false;
  return true;
}

std::optional<RollState::Preview> RollState::previewOf(const DragState& d, const doc::Note& n) const {
  switch (d.kind) {
    case DragKind::Move:
    case DragKind::Copy:
    case DragKind::ResizeEnd:
    case DragKind::ResizeStart: break;
    case DragKind::PenDraw:  // bug-bend-shape: a stroke past the note's end lengthens it (selected or not)
      if (n.id == d.curve.note && d.penLength > n.length) return Preview{n.start, d.penLength, n.pitch};
      return std::nullopt;
    default: return std::nullopt;
  }
  if (!selected(n.id)) return std::nullopt;
  Preview p{n.start, n.length, n.pitch};
  switch (d.kind) {
    case DragKind::Move:
    case DragKind::Copy:
      p.start = n.start + d.dt;
      if (d.cents != 0.0) {  // T7.6: Shift = free detune
        if (const std::optional<tuning::PitchId> q = detuned(n.pitch, d.cents)) p.pitch = *q;
      } else if (d.steps != 0) {
        // (Listed: a non-Degree note, or bug-ji-input's anchor dragged alone on the harmonics; else a Degree note on
        // the rows. An anchor dragged alone that cannot go to its harmonic stays, as the edit leaves it.)
        auto it = std::lower_bound(d.previewPitch.begin(), d.previewPitch.end(), n.id.value,
                                   [](const auto& e, uint32_t id) { return e.first < id; });
        if (it != d.previewPitch.end() && it->first == n.id.value) p.pitch = it->second;
        else if (n.pitch.kind() == tuning::PitchKind::Degree && !aloneTuned(d, n.id.value))
          p.pitch = degreePitch(absoluteDegree(tuning_, n.pitch.degree(), n.pitch.equave()) + d.steps);
      }
      break;
    case DragKind::ResizeEnd:
      if (!d.bend) p.length = std::max<Ticks>(1, n.length + d.dt);  // T7.6: a bend leaves the edge where it is
      break;
    case DragKind::ResizeStart: {
      if (d.bend) break;
      const Ticks end = n.start + n.length;
      p.start = std::min(n.start + d.dt, end - 1);
      p.length = end - p.start;
      break;
    }
    default: break;
  }
  return p;
}

float RollState::previewValue(const doc::Note& n) const noexcept {
  const bool chance = showChance();
  const float v = chance ? n.chance : n.velocity;
  if (drag.kind != DragKind::Velocity || !selected(n.id)) return v;
  return chance ? std::clamp(v + drag.dValue, 0.0f, 1.0f) : std::clamp(v + drag.dValue, 1.0f, 127.0f);
}

void RollState::beginDragTracking() {
  drag.tracked.clear();
  drag.damage = {};
  drag.trackDamage = clip_ && sel_.size() <= kMaxTrackedDragNotes;
  if (!drag.trackDamage) return;
  for (const doc::Note& n : clip_->notes)
    if (selected(n.id)) {
      if (onPath(n, n.pitch)) {  // T7.5: a path note has no row rect: the whole area repaints
        drag.trackDamage = false;
        drag.tracked.clear();
        return;
      }
      drag.tracked.push_back(n);
    }
}

ui::IRect RollState::screenRectOf(Ticks start, Ticks length, const tuning::PitchId& pitch) const {
  const NotePlace pl = place(pitch);
  if (!pl.ok) return {};
  const float x0 = std::round(xOfTick(static_cast<double>(start)));
  const float x1 = std::max(x0 + 3.0f, std::round(xOfTick(static_cast<double>(start + length))));
  return {static_cast<int32_t>(x0) - 1, screenY(pl.top) - 1, static_cast<int32_t>(x1 - x0) + 2, pl.bottom - pl.top + 2};
}

ui::IRect RollState::paintRectOf(Ticks start, Ticks length, const tuning::PitchId& pitch) const {
  ui::IRect r = screenRectOf(start, length, pitch);
  if (r.empty()) return r;
  const float scale = (noteArea && noteArea->tree()) ? noteArea->tree()->scale() : 1.0f;
  const int32_t rise = static_cast<int32_t>(kNoteLabelRise * scale);
  r.y -= rise;
  r.h += rise;
  return r;
}

void RollState::damageDrag() {
  ui::UiTree* tree = noteArea ? noteArea->tree() : nullptr;
  if (!tree || !drag.trackDamage) {
    markNotesDirty();
    return;
  }
  // The dragged notes where they are and where the preview draws them (a Copy shows both), plus last frame's box:
  // that covers everything the preview changed. Their stems' columns in the velocity lane likewise.
  auto unite = [](ui::IRect a, const ui::IRect& b) {
    if (b.empty()) return a;
    if (a.empty()) return b;
    const int32_t x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    const int32_t x1 = std::max(a.right(), b.right()), y1 = std::max(a.bottom(), b.bottom());
    return ui::IRect{x0, y0, x1 - x0, y1 - y0};
  };
  ui::IRect box{};
  for (const doc::Note& n : drag.tracked) {
    box = unite(box, paintRectOf(n.start, n.length, n.pitch));
    if (const std::optional<Preview> p = preview(n)) box = unite(box, paintRectOf(p->start, p->length, p->pitch));
  }
  for (const DrawnNote& d : drag.drawn) box = unite(box, paintRectOf(d.start, d.length, drawnPitch(d)));
  const ui::IRect all = unite(box, drag.damage);
  drag.damage = box;
  if (all.empty()) return;
  const float head = 6.0f * tree->scale();
  if (const ui::IRect a = intersect(all, area()); !a.empty()) tree->damage().add(a.toRect());
  if (laneView && laneView->visible()) {
    const ui::IRect l = laneView->rect();
    const ui::IRect col{all.x - static_cast<int32_t>(head), l.y, all.w + 2 * static_cast<int32_t>(head), l.h};
    if (const ui::IRect c = intersect(col, l); !c.empty()) tree->damage().add(c.toRect());
  }
}

void RollState::commitDrag() {
  if (liveKind(drag)) {  // bug-live-shape: the shape drags (roll_live.cpp)
    commitLive();
    return;
  }
  if (liveOpen_) cancelLive();  // the drag left its live mode (Alt let go of a start bend): the document as at the press
  DragState d = std::move(drag);
  drag = {};
  if (!clip_) return;
  const doc::Project& p = *ctx.doc();
  switch (d.kind) {
    case DragKind::Move:
      if (d.cents != 0.0) {  // T7.6: Shift = free detune
        if (apply(detuneEdit(d.dt, d.cents), "Detune Notes")) {
          char buf[96];
          if (keyed_)  // VP.2: keys keep their key; the detune is their offset
            std::snprintf(buf, sizeof buf, "Detuned %+.0f \xC2\xA2: %zu key%s keep%s the key", d.cents, sel_.size(), sel_.size() == 1 ? "" : "s", sel_.size() == 1 ? "s" : "");
          else
            std::snprintf(buf, sizeof buf, "Detuned %+.0f \xC2\xA2: %zu note%s now a fixed pitch (cents)", d.cents, sel_.size(), sel_.size() == 1 ? " is" : "s are");
          ctx.setStatus(buf);
        }
      } else if (d.dt != 0 || d.steps != 0) {
        // Ratio notes moved by rows step by harmonics of their fundamental, exactly as Up/Down does.
        const std::vector<doc::NoteKey> keys = selectionKeys();
        if (apply(doc::ops::moveNotes(p, ref_, keys, d.dt, d.steps, overlay()), "Move Notes") && !d.aloneAnchors.empty() && d.steps != 0)
          ctx.setStatus("Moved the frozen note alone: the chord's other notes stayed where they sound (click the frame's header to move the whole chord)");
      }
      break;
    case DragKind::Copy: {
      // A copy dropped back where it started (past the click slop, snapped to offset 0) would stack exact duplicates
      // on the originals: invisible and double-triggered. Nothing to do, as in the arrangement (M3 review M10).
      if (d.dt == 0 && d.steps == 0) break;
      std::vector<doc::Note> copies;
      std::vector<doc::NoteCurves> curves;  // T7.4: a copy has its source's pitch curve
      for (const doc::Note& n : clip_->notes) {
        if (!selected(n.id)) continue;
        if (const doc::NoteCurves* nc = doc::findNoteCurves(*clip_, n.id)) curves.push_back(*nc);
        const std::optional<Preview> pv = previewOf(d, n);
        doc::Note c = n;
        if (pv) {
          c.start = pv->start;
          c.pitch = pv->pitch;
        }
        copies.push_back(c);
      }
      // T7.13: copied members follow the copied anchor as a group of their own.
      (void)apply(doc::ops::addNotes(p, ctx.store().ids(), ref_, copies, curves,
                                     doc::ops::JiSource{doc::jiGroupsOf(*clip_), doc::notesWrittenOf(*clip_)}),
                  "Copy Notes");
      break;
    }
    // (The shape drags — Alt bends, the vibrato grips, pen strokes, breakpoints, warps, bend nodes, ResizeEnd — commit
    // their live gesture above.) A start moved, or the end of a double-click's held add (joining its undo step).
    case DragKind::ResizeEnd:
    case DragKind::ResizeStart:
      curvePreview_.clear();
      if (d.dt != 0) {
        // T7.6: the notes' free curves are retimed in the same step (bends and vibratos are properties).
        (void)apply(resizeEdit(d.kind == DragKind::ResizeEnd ? doc::ops::NoteEdge::End : doc::ops::NoteEdge::Start, d.dt), "Resize Notes",
                    d.joinKey);
      }
      break;
    case DragKind::Velocity:
      if (d.dValue != 0.0f) {
        const std::vector<uint32_t> keep = sel_;
        (void)apply(doc::ops::offsetNotesProperty(p, ref_, selectionKeys(),
                                                  showChance() ? doc::NoteProperty::Chance : doc::NoteProperty::Velocity, d.dValue),
                    showChance() ? "Change Chance" : "Change Velocity");
        if (sel_.empty()) select(keep);
      }
      break;
    case DragKind::Draw: addNotes(d.drawn); break;
    case DragKind::LoopBrace:
      if (d.dt != 0) {
        // bug-loop-offset: a start marker on the loop start moves with it (doc::ops::setClipLoop), one undo step.
        const doc::ClipLoop l = shownLoopOf(clip_->loop, d);
        const std::vector<uint32_t> keep = sel_;
        (void)apply(doc::ops::setClipLoop(p, ref_, l), "Loop");
        select(keep);
      }
      break;
    case DragKind::StartMarker:
      if (d.dt != 0)
        if (Status s = ctx.store().dispatch(doc::SetClipBounds{ref_, clip_->start, clip_->length, clip_->contentStart + d.dt}); !s)
          ctx.setStatus("Start: " + s.error().message);
      break;
    case DragKind::EndMarker:
      if (d.dt != 0) {
        const std::vector<uint32_t> keep = sel_;
        const doc::ClipRef refs[] = {ref_};
        (void)apply(doc::ops::resizeClips(p, ctx.store().ids(), refs, doc::ops::ClipEdge::End, d.dt), "Resize Clip");
        select(keep);
      }
      break;
    default: break;
  }
  markAllDirty();
}

void RollState::abortDrag() {
  if (drag.kind == DragKind::Rubber) {
    std::vector<uint32_t> keep = std::move(drag.pressSelection);
    cancelDrag();
    select(std::move(keep));
    return;
  }
  cancelDrag();
}

void RollState::cancelDrag() {
  if (drag.kind == DragKind::None) return;
  drag = {};
  clearCurvePreview();  // T7.6 / T7.14: a curve record's or a warp's preview
  cancelLive();         // bug-live-shape: the document as at the press
  markAllDirty();
}

// --- audition --------------------------------------------------------------------------------------------

void RollState::audition(const tuning::PitchId& p, float velocity, Ticks contentStart, Ticks length) {
  if (!clip_) return;
  tuning::ResolveContext rc;
  if (p.kind() == tuning::PitchKind::Ratio && p.anchorKind() == tuning::AnchorKind::Note) {
    const std::optional<double> c = centsOf(p);
    if (!c) return;
    const double hz = tuning_.referenceHz() * std::exp2(*c / 1200.0);
    ctx.audition(static_cast<float>(hz), velocity, 300.0f, ref_, auditionDegree(p));
    return;
  }
  // VP.2: a key sounds through the track's note input (tuning_ is then only the keyed roll's display tuning).
  const std::optional<double> hz = p.kind() == tuning::PitchKind::Key ? keyHz(p.key(), p.keyOffsetCents()) : tuning::resolveHzDouble(p, tuning_, rc);
  if (!hz) return;
  // The note's own duration at the project tempo (where the clip plays it), 50 ms … 2 s.
  double ms = 300.0;
  if (snap_ && snap_->timeline) {
    const Ticks at = clip_->start - clip_->contentStart + contentStart;
    const TempoMap& tm = snap_->timeline->tempoMap;
    ms = 1000.0 * (tm.ticksToSeconds(at + length) - tm.ticksToSeconds(at));
  }
  ctx.audition(static_cast<float>(*hz), velocity, static_cast<float>(std::clamp(ms, 50.0, 2000.0)), ref_, auditionDegree(p));
}

// TU.2: the auditioned pitch's absolute degree in the clip's tuning (the MOS circle lights it): a Degree identity's own,
// else the nearest degree of what it resolves to (doc::resolvePitch's keyDegree); nullopt when it does not resolve.
std::optional<int64_t> RollState::auditionDegree(const tuning::PitchId& p) const {
  if (p.kind() == tuning::PitchKind::Degree) return int64_t{p.equave()} * doc::degreesPerEquave(tuning_) + p.degree();
  if (p.kind() == tuning::PitchKind::Key) {  // VP.2: the degree the track's note input maps the key to (if any)
    if (!keyMap_ || p.key() < 0 || p.key() >= kKeyCount) return std::nullopt;
    const float d = keyMap_->at(static_cast<uint8_t>(p.key())).noteDegree;
    if (!std::isfinite(d)) return std::nullopt;
    return static_cast<int64_t>(std::lround(d));
  }
  const doc::NotePitch np = doc::resolvePitch(p, tuning_, doc::TuningId{});
  if (!np.keyDegree) return std::nullopt;
  return static_cast<int64_t>(std::llround(*np.keyDegree));
}

void RollState::releaseAudition() {
  if (!auditionHeld) return;
  auditionHeld = false;
  ctx.releaseAuditions();
}

// --- repaint ---------------------------------------------------------------------------------------------

void RollState::markNotesDirty() {
  if (noteArea) noteArea->markDirty();
  if (laneView) laneView->markDirty();
  if (grooveView) grooveView->markDirty();
}

void RollState::markAllDirty() {
  markNotesDirty();
  if (rulerView) rulerView->markDirty();
  if (keysView) keysView->markDirty();
  if (zoomStrip) zoomStrip->markDirty();
  if (boxPanel) boxPanel->refresh();
  if (cornerPanel) cornerPanel->refresh();
  if (laneHeaderView) laneHeaderView->refresh();
}

}  // namespace pq::views::roll
