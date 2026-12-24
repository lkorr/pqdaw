// T5.7: files and browser items dropped onto clip lanes (internal.h FileDrop; the rules in pq/views/sample_drop.h).
// TX.lane-drop: one drop path for every EditSurface — the arrangement's lanes and the project patch view's band lanes
// hand their drag hooks here with themselves; only the pointer → track / tick mapping and where new tracks show are the
// surface's (EditSurface::dropSpotAt, axis, dropInsert).
// MF.2: MIDI files in the same drop are imported at the drop spot (pq/views/midi_import.h): onto the row's MIDI track,
// else new MIDI tracks after the row (below the tracks: at the end); with audio files, both join one undo step.
// AL.1: Ableton Live Sets (.als) in a drop are imported after the project's tracks (pq/views/als_import.h), each one
// undo step, before the drop's audio / MIDI files.

#include <algorithm>
#include <cmath>
#include <string>

#include "internal.h"
#include "lane_paint.h"
#include "pq/views/als_import.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/file_probes.h"
#include "pq/views/midi_import.h"

namespace pq::views::arrangement {

using namespace pq::ui;
namespace am = arrangement_metrics;

namespace {

bool takesFiles(const DragPayload& p) { return p.kind == ui::DragKind::Files || p.kind == ui::DragKind::BrowserItems; }

// VP.7: devices from the browser (catalog devices — modules, plugins — and device presets): onto the track under the
// pointer, at the end of its chain, as the Device view's drop and the + menu add them.
bool deviceItems(const DragPayload& p) {
  if (p.kind != ui::DragKind::BrowserItems || p.paths.empty()) return false;
  for (const std::string& s : p.paths) {
    const LibraryItem k = libraryItemOf(s);
    if (k != LibraryItem::CatalogDevice && k != LibraryItem::Preset) return false;
  }
  return true;
}

std::string plural(uint32_t n, const char* one, const char* many) {
  return std::to_string(n) + " " + (n == 1 ? one : many);
}

}  // namespace

FileDrop::FileDrop(ArrangementView& view) : view_(view) {}

FileDrop::~FileDrop() {
  if (hovering_ || pendingCommit_) view_.context().fileProbes().setListener(nullptr);
}

void FileDrop::classify(const DragPayload& p) {
  paths_ = p.paths;
  audio_.clear();
  folders_.clear();
  midi_.clear();
  als_.clear();
  presets_ = others_ = 0;
  FileProbes& probes = view_.context().fileProbes();
  probes.clear();  // a new session: files may have changed since the last one
  const std::vector<ProbedFile> all = probes.request(paths_);  // starts probing + preloading the audio files
  for (const ProbedFile& f : all) {
    switch (f.kind) {
      case ProbedFile::Kind::Audio: audio_.push_back(f.path); break;
      case ProbedFile::Kind::Folder: folders_.push_back(f.path); break;
      case ProbedFile::Kind::Midi: midi_.push_back(f.path); break;
      case ProbedFile::Kind::Preset: ++presets_; break;
      default:
        if (isAlsPath(f.path)) als_.push_back(f.path);
        else ++others_;
        break;
    }
  }
  probes.setListener([this] { probesArrived(); });
  // What cannot be dropped here says so in the status line (once per session).
  std::string why;
  if (presets_) why = plural(presets_, "preset or device file", "preset or device files") + " skipped: drop presets onto a device chain";
  else if (others_ && audio_.empty() && midi_.empty() && folders_.empty() && als_.empty())
    why = "Only audio files, MIDI files, Live Sets and folders can be dropped here";
  if (!why.empty()) view_.context().setStatus(why);
}

EditSurface* FileDrop::live() const noexcept {
  if (surf_ == nullptr) return nullptr;
  for (EditSurface* e : view_.surfaces().all())
    if (e == surf_) return surf_;
  return nullptr;
}

const EditSurface* FileDrop::surface() const noexcept { return live(); }

// The drop spot under `pos` on `s` and its time, snapped to the grid as the surface draws it (nullopt: no drop there).
// SP.1: the sample picker opened over a lane places at the same spot a drop there would.
std::optional<FileDrop::Spot> FileDrop::spotAt(const ArrangementView& view, const EditSurface& s, Vec2 pos) {
  const std::optional<EditSurface::DropSpot> spot = s.dropSpotAt(pos);
  if (!spot) return std::nullopt;
  const doc::Project& p = *view.shown();
  const Ticks t = std::max<Ticks>(0, static_cast<Ticks>(std::llround(s.axis(std::max(0, spot->row)).tick(pos.x))));
  const Grid g(view.context().grid(), p.timeline->sigMap, s.gridPxPerTick());
  return Spot{*spot, std::max<Ticks>(0, g.snap(t))};
}

bool FileDrop::retarget(EditSurface& s, Vec2 pos, Mods mods) {
  const std::optional<Spot> spot = spotAt(view_, s, pos);
  if (!spot) return false;
  spot_ = spot->spot;
  target_ = sampleDropTargetFor(*view_.shown(), spot_.track);
  at_ = spot->at;
  oneTrack_ = (mods & mod::kCtrl) != 0;
  return true;
}

void FileDrop::replan() {
  probed_ = view_.context().fileProbes().snapshot(audio_);
  // Files whose probe failed are left out (the status line names them at the drop).
  std::vector<ProbedFile> usable;
  usable.reserve(probed_.size());
  for (const ProbedFile& f : probed_)
    if (f.state != ProbedFile::State::Failed) usable.push_back(f);
  probed_ = std::move(usable);
  plan_ = planSampleDrop(*view_.shown(), target_, probed_, at_, oneTrack_);
}

IRect FileDrop::ghostBounds() const {
  const EditSurface* s = live();
  if (s == nullptr || !hovering_ || plan_.items.empty()) return {};
  const UiScale us = view_.tree() ? view_.tree()->uiScale() : UiScale{};
  Ticks t0 = INT64_MAX, t1 = INT64_MIN;
  for (const SampleDropPlan::Item& it : plan_.items) {
    t0 = std::min(t0, it.start);
    t1 = std::max(t1, it.start + it.length);
  }
  int32_t y0 = INT32_MAX, y1 = INT32_MIN;
  if (plan_.target.kind == SampleDropTarget::Kind::OnTrack && spot_.row >= 0) {
    const IRect rr = s->rowLaneRect(spot_.row);
    y0 = rr.y;
    y1 = rr.bottom();
  }
  if (plan_.newTracks > 0) {
    const EditSurface::DropInsert ins = s->dropInsert(spot_);
    y0 = std::min(y0, ins.y - us.px(2.0f));
    y1 = std::max(y1, ins.y + static_cast<int32_t>(plan_.newTracks) * ins.h);
  }
  if (y1 <= y0) return {};
  const TimeAxis ax = s->axis(std::max(0, spot_.row));
  const float x0 = ax.x(static_cast<double>(t0)) - 2.0f;
  const float x1 = ax.x(static_cast<double>(t1)) + 2.0f;
  const IRect b{static_cast<int32_t>(std::floor(x0)), y0, static_cast<int32_t>(std::ceil(x1 - std::floor(x0))), y1 - y0};
  return intersect(b, s->viewport());
}

void FileDrop::damageGhosts() {
  const EditSurface* s = live();
  UiTree* tree = s != nullptr ? s->widget().tree() : nullptr;
  if (!tree) return;
  const IRect now = ghostBounds();
  if (now == painted_) return;
  // Only what the surface shows (ghostBounds is clipped to its viewport).
  if (!painted_.empty()) tree->damage().add(painted_.toRect());
  if (!now.empty()) tree->damage().add(now.toRect());
  painted_ = now;
}

DropFeedback FileDrop::over(EditSurface& s, const DragPayload& p, Vec2 pos, Mods mods) {
  if (!takesFiles(p) || p.paths.empty() || pendingCommit_) return {};
  if (surf_ != &s) {  // the drag moved to another surface: the old one's ghosts go (the session's files stay classified)
    const bool h = hovering_;
    hovering_ = false;
    damageGhosts();
    hovering_ = h;
    surf_ = &s;
    painted_ = {};
  }
  if (!retarget(s, pos, mods)) {  // no drop here on this surface (the patch canvas outside its lanes)
    if (hovering_) leave(s);
    return {};
  }
  if (deviceItems(p)) {  // VP.7: onto a track's chain (no clip ghosts, no probes)
    hovering_ = false;
    plan_ = {};
    damageGhosts();
    if (!spot_.track.valid() || spot_.row < 0) return {DropEffect::None, Cursor::NotAllowed};
    return {DropEffect::Copy, Cursor::Arrow};
  }
  if (!hovering_ || p.paths != paths_) classify(p);
  hovering_ = true;
  if (audio_.empty()) {
    plan_ = {};
    damageGhosts();
    // MIDI files import here (not onto returns / the master); folders become browser places.
    if (!als_.empty()) return {DropEffect::Copy, Cursor::Arrow};  // AL.1: anywhere on the lanes (after the tracks)
    if (!midi_.empty())
      return target_.kind == SampleDropTarget::Kind::Refused ? DropFeedback{DropEffect::None, Cursor::NotAllowed}
                                                             : DropFeedback{DropEffect::Copy, Cursor::Arrow};
    return folders_.empty() ? DropFeedback{} : DropFeedback{DropEffect::Link, Cursor::Arrow};
  }
  if (target_.kind == SampleDropTarget::Kind::Refused) {
    plan_ = {};
    damageGhosts();
    return {DropEffect::None, Cursor::NotAllowed};
  }
  replan();
  damageGhosts();
  return {DropEffect::Copy, Cursor::Arrow};
}

void FileDrop::leave(const EditSurface& s) {
  if (&s != surf_) return;  // the session is another surface's now
  hovering_ = false;
  damageGhosts();
  plan_ = {};
  if (!pendingCommit_) view_.context().fileProbes().setListener(nullptr);
}

void FileDrop::probesArrived() {
  if (!hovering_) return;
  replan();
  damageGhosts();
}

void FileDrop::placeDropped(uint64_t document) {
  ViewContext& ctx = view_.context();
  FileProbes& probes = ctx.fileProbes();
  probes.setListener(nullptr);
  // With the probes as they are now: while the edit waits another drag may clear them.
  (void)ctx.applyFromBackground([this, alive = std::weak_ptr<char>(alive_), document, files = probes.snapshot(audio_)] {
    if (alive.expired()) return;
    if (view_.context().store().serial() == document) return commit(files);
    pendingCommit_ = false;  // (its tracks and its place were the other project's)
    view_.context().setStatus("The dropped files were not imported: another project was opened meanwhile");
  });
}

DropEffect FileDrop::drop(EditSurface& s, const DragPayload& p, Vec2 pos, Mods mods) {
  const DropFeedback fb = over(s, p, pos, mods);
  hovering_ = false;
  damageGhosts();
  ViewContext& ctx = view_.context();
  if (deviceItems(p)) {  // VP.7: each item at the end of the track's chain; SW-A-26: all of them one undo step
    if (fb.effect == DropEffect::None) return DropEffect::None;
    uint32_t added = 0;
    std::string status;
    doc::DocumentStore& store = ctx.store();
    const bool own = p.paths.size() > 1 && !store.inGesture() && store.beginGesture("Add Devices").ok();
    for (const std::string& item : p.paths) {
      auto r = loadDeviceItem(ctx, item, DeviceSlot{spot_.track, doc::kAppend, {}});
      if (r) ++added;
      else status = "Could not add " + (p.label.empty() ? item : p.label) + ": " + r.error().message;
    }
    if (own) {
      if (added > 0) (void)store.commitGesture();
      else (void)store.cancelGesture();
    }
    if (added > 0) {
      ctx.workOnTrack(spot_.track);  // CV.2: one of several selected tracks: these stay selected
      if (status.empty()) status = (p.paths.size() == 1 && !p.label.empty() ? p.label : plural(added, "device", "devices")) + " added";
    }
    ctx.setStatus(status);
    return added > 0 ? DropEffect::Copy : DropEffect::None;
  }
  if (fb.effect == DropEffect::None) {
    ctx.fileProbes().setListener(nullptr);
    return DropEffect::None;
  }
  if (!als_.empty()) {  // AL.1: each set's tracks after the project's last top-level track
    for (const std::string& f : als_) {
      const doc::Project& pr = *ctx.doc();
      (void)ctx.importAbletonSetFile(f, false, pr.tracks.empty() ? doc::TrackId{} : pr.tracks.back()->id);
    }
    if (audio_.empty() && midi_.empty()) {
      ctx.fileProbes().setListener(nullptr);
      return DropEffect::Copy;
    }
  }
  if (!folders_.empty()) {  // folders offered to the browser as places
    uint32_t added = 0;
    for (const std::string& f : folders_) added += ctx.library().addPlace(f) ? 1u : 0u;
    ctx.setBrowserVisible(true);
    if (audio_.empty() && midi_.empty()) {
      ctx.setStatus(added ? plural(added, "folder", "folders") + " added to the browser's Places"
                          : "Already in the browser's Places");
      ctx.fileProbes().setListener(nullptr);
      return DropEffect::Link;
    }
  }
  if (audio_.empty()) {  // MIDI files only
    ctx.fileProbes().setListener(nullptr);
    std::vector<doc::ClipRef> made;
    const std::string msg = importMidi(0, made);
    if (!made.empty()) view_.selectClips(made, true);
    ctx.setStatus(msg);
    return made.empty() ? DropEffect::None : DropEffect::Copy;
  }
  // The clips go in when every probe is there and no gesture is open (a Transform preview can be): as a rule now.
  FileProbes& probes = ctx.fileProbes();
  const uint64_t document = ctx.store().serial();
  pendingCommit_ = true;
  ctx.setStatus("Importing " + plural(static_cast<uint32_t>(audio_.size()), "file", "files") + "\xE2\x80\xA6");
  if (!probes.ready(audio_)) {
    if (ctx.uiPoster()) {
      probes.setListener([this, document] {
        if (view_.context().fileProbes().ready(audio_)) placeDropped(document);
      });
      return DropEffect::Copy;
    }
    (void)probes.wait(audio_, std::chrono::seconds(30));  // no UI poster (tests, scenes): wait here
  }
  placeDropped(document);
  return DropEffect::Copy;
}

void FileDrop::commit(const std::vector<ProbedFile>& all) {
  pendingCommit_ = false;
  ViewContext& ctx = view_.context();
  std::vector<ProbedFile> ok;
  std::string failed;
  uint32_t nFailed = 0;
  for (const ProbedFile& f : all) {
    if (f.state == ProbedFile::State::Ready) {
      ok.push_back(f);
    } else {
      if (nFailed++ == 0) failed = f.displayName + " (" + (f.error.empty() ? "unreadable" : f.error) + ")";
    }
  }
  if (target_.kind == SampleDropTarget::Kind::Refused || ok.empty()) {
    std::string msg;
    if (nFailed) msg = "Could not read " + failed + (nFailed > 1 ? " and " + plural(nFailed - 1, "more file", "more files") : "");
    if (target_.kind != SampleDropTarget::Kind::Refused && !midi_.empty()) {  // no audio left: the MIDI files still go
      std::vector<doc::ClipRef> made;
      const std::string midiMsg = importMidi(0, made);
      if (!made.empty()) view_.selectClips(made, true);
      msg = midiMsg + (msg.empty() ? "" : "; " + msg);
    }
    if (!msg.empty()) ctx.setStatus(msg);
    return;
  }
  // The target may have gone while the probes ran (an undo in between): fall back to new tracks at the end.
  SampleDropTarget t = target_;
  if (t.kind != SampleDropTarget::Kind::AtEnd && !doc::findTrackPtr(*ctx.doc(), t.track)) t = {SampleDropTarget::Kind::AtEnd, {}};
  // MIDI files of the same drop first, in the samples' undo step (one coalescing run).
  const uint64_t key = newDropKey();
  std::vector<doc::ClipRef> made;
  const std::string midiMsg = midi_.empty() ? std::string() : importMidi(key, made);
  auto r = dropSamples(ctx, t, ok, at_, oneTrack_, key);
  if (!r) {
    ctx.setStatus("Drop failed: " + r.error().message + (midiMsg.empty() ? "" : "; " + midiMsg));
    if (!made.empty()) view_.selectClips(made, true);
    return;
  }
  made.insert(made.end(), r->begin(), r->end());
  view_.selectClips(made, true);
  std::string msg = plural(static_cast<uint32_t>(ok.size()), "sample", "samples") + " added";
  if (nFailed) msg += "; could not read " + failed + (nFailed > 1 ? " and " + plural(nFailed - 1, "more", "more") : "");
  if (!midiMsg.empty()) msg += "; " + midiMsg;
  ctx.setStatus(msg);
}

std::string FileDrop::importMidi(uint64_t key, std::vector<doc::ClipRef>& made) {
  ViewContext& ctx = view_.context();
  doc::TrackId t = spot_.track;  // gone since (an undo while the probes ran): new tracks at the end
  if (t.valid() && !doc::findTrackPtr(*ctx.doc(), t)) t = {};
  auto r = importMidiFiles(ctx, midi_, t, at_, key);
  if (!r) return "MIDI import failed: " + r.error().message;
  made.insert(made.end(), r->clips.begin(), r->clips.end());
  return r->status;
}

bool FileDrop::autoScroll(const IRect& lv, Vec2 pos, double dt, uint8_t ways) {
  if (lv.empty() || pos.y < static_cast<float>(lv.y) || pos.y >= static_cast<float>(lv.bottom())) return false;
  const float s = view_.tree() ? view_.tree()->scale() : 1.0f;
  const float v = ScrollView::dragScrollSpeed(pos.x, lv.x, lv.right(), s, (ways & kDragLeft) && view_.originTick() > 0.0, (ways & kDragRight) != 0);
  if (v == 0) return false;
  if (dt <= 0.0) return true;
  autoScrollAcc_ += static_cast<float>(v * dt);
  const float px = std::trunc(autoScrollAcc_);
  autoScrollAcc_ -= px;
  if (px != 0) view_.scrollByPx(static_cast<double>(px));
  return true;
}

void FileDrop::paint(LanePaint& lp, const EditSurface& s) {
  if (&s != live() || !hovering_ || plan_.items.empty()) return;
  const Theme& th = lp.th;
  DrawList& dl = lp.ctx.dl;
  const Rgba fill = withAlpha(th.accent.primary, 150);
  const Rgba pendingFill = withAlpha(th.accent.primary, 70);
  auto ghost = [&](const SampleDropPlan::Item& it, float top, float bottom) {
    ClipCols cc;
    if (!clipColumns(lp, it.start, it.length, cc)) return;
    const float titleB = paintClipChrome(lp, cc, top, bottom, it.pending ? pendingFill : fill,
                                         probed_[it.file].displayName);
    (void)titleB;
    dl.addRectStroke({cc.cx0, top, cc.cx1, bottom}, th.clip.selectedBorder);
  };
  const EditSurface::DropInsert ins = plan_.newTracks > 0 ? s.dropInsert(spot_) : EditSurface::DropInsert{};
  if (plan_.newTracks > 0) {  // the insertion line, then the new tracks' ghosts under it
    const auto iy = static_cast<float>(ins.y);
    const float lw = static_cast<float>(std::max(2, lp.ctx.scale.px(2.0f)));
    dl.addRectFilled({static_cast<float>(lp.c.x), iy - lw * 0.5f, static_cast<float>(lp.c.right()), iy + lw * 0.5f}, th.accent.primary);
  }
  for (const SampleDropPlan::Item& it : plan_.items) {
    float top = 0, bottom = 0;
    if (it.newTrack < 0) {
      if (spot_.row < 0) continue;
      const IRect rr = s.rowLaneRect(spot_.row);
      top = static_cast<float>(rr.y + 1);
      bottom = static_cast<float>(rr.bottom() - 1);
    } else {
      top = static_cast<float>(ins.y + it.newTrack * ins.h + 1);
      bottom = top + static_cast<float>(ins.h - 2);
    }
    if (bottom <= static_cast<float>(lp.c.y) || top >= static_cast<float>(lp.c.bottom())) continue;
    ghost(it, top, bottom);
  }
}

// --- the arrangement's lanes as a drop surface -----------------------------------------------------------------

std::optional<EditSurface::DropSpot> ArrangementSurface::dropSpotAt(Vec2 pos) const {
  const float local = pos.y - static_cast<float>(view_.lanes().rect().y);
  const auto rows = view_.rows();
  for (size_t i = 0; i < rows.size(); ++i)
    if (local >= static_cast<float>(rows[i].y) && local < static_cast<float>(rows[i].y + rows[i].h + rows[i].lanesH))
      return DropSpot{rows[i].id, static_cast<int32_t>(i), static_cast<int32_t>(i)};
  return DropSpot{};  // below the last track: new tracks at the end
}

// Under the spot's row and its automation lanes (below the last track: after it).
EditSurface::DropInsert ArrangementSurface::dropInsert(const DropSpot& s) const {
  const auto rows = view_.rows();
  const UiScale us = view_.tree() ? view_.tree()->uiScale() : UiScale{};
  int32_t y = 0;
  if (s.spot >= 0 && static_cast<size_t>(s.spot) < rows.size()) {
    const ArrangementRow& r = rows[static_cast<size_t>(s.spot)];
    y = r.y + r.h + r.lanesH;
  } else if (!rows.empty()) {
    y = rows.back().y + rows.back().h + rows.back().lanesH;
  }
  return {view_.lanes().rect().y + y, us.px(am::kTrackHeight)};
}

}  // namespace pq::views::arrangement

namespace pq::views {
const SampleDropPlan& ArrangementView::dropPlan() const noexcept { return fileDrop_->plan(); }
bool ArrangementView::dropHovering() const noexcept { return fileDrop_->hovering(); }
}  // namespace pq::views

namespace pq::views::arrangement {

// --- LaneCanvas hooks ------------------------------------------------------------------------------------------

DropFeedback LaneCanvas::dragOver(const DragPayload& p, Vec2 pos, Mods mods) {
  return view_.fileDrop().over(view_.surfaces().own(), p, pos, mods);
}
void LaneCanvas::dragLeave() { view_.fileDrop().leave(view_.surfaces().own()); }
DropEffect LaneCanvas::drop(const DragPayload& p, Vec2 pos, Mods mods) {
  return view_.fileDrop().drop(view_.surfaces().own(), p, pos, mods);
}
bool LaneCanvas::autoScrollDrag(Vec2 pos, double dt, uint8_t ways) { return view_.fileDrop().autoScroll(view_.lanesViewport(), pos, dt, ways); }
bool BottomLanes::autoScrollDrag(Vec2 pos, double dt, uint8_t ways) { return view_.fileDrop().autoScroll(rect(), pos, dt, ways); }

}  // namespace pq::views::arrangement
