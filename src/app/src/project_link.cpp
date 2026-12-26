// The playback link (T3.17): pq/app/project_link.h describes it.
#include "pq/app/project_link.h"
#include "pq/core/file_io.h"

#include "pq/app/source_watch.h"

#include "pq/document/wire_depth.h"
#include "pq/document/plugin_devices.h"
#include "pq/plugins/hosted_plugin.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <immintrin.h>

#include <algorithm>
#include <optional>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

#include "pq/compile/compile.h"
#include "pq/document/audibility.h"
#include "pq/document/clip_time.h"
#include "pq/document/meta.h"
#include "pq/document/paint_eq.h"
#include "pq/document/lanes.h"
#include "pq/document/group_response.h"
#include "pq/document/lower.h"
#include "pq/dsp/frame_table_build.h"
#include "pq/dsp/sampler_stretch.h"
#include "pq/meta/registry.h"
#include "pq/document/pitch_resolve.h"
#include "pq/app/note_stage_render.h"
#include "pq/core/file_io.h"
#include "pq/engine/arp.h"
#include "pq/engine/note_stage.h"
#include "pq/engine/tuning_signal.h"
#include "pq/tuning/mos_regions.h"
#include "pq/tuning/tuning.h"
#include "pq/ui/theme.h"
#include "pq/views/panel/group_responses.h"
#include "project_link_ji.h"
#include "pq/document/racks.h"

#ifdef PQ_SOURCE_DIR
#define PQ_STDLIB_FALLBACK PQ_SOURCE_DIR
#endif

namespace pq::app {

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;
// M4 review M4: the engine's project param block starts at this many slots and doubles whenever they are all in use
// (ProjectProgram::reserveProjectParams, Engine::growParamRing), up to kMaxProjectParams (64 MB of floats).
constexpr uint32_t kInitialParams = 16384;
constexpr uint32_t kMaxProjectParams = 1u << 24;
constexpr uint32_t kEventSlots = ProjectLink::kEventSlots;
constexpr uint32_t kTimelineEventsPerTrack = 256;  // T7.3 (makeEngine)
constexpr double kMeterTickSeconds = 0.004;  // OPT A8 (readLevels): shorter than any tick of the views, longer than all reads of one

double nowSeconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// How long a publish waits for room in the program: at most 5 s (TMM.13-fix1 L19, by the clock, as a 1-ms sleep lasts
// ≈ 15.6 ms at Windows' default timer resolution); while blocks run, room comes within a few of them. Without a compile
// thread (`ownThread`: offline links, tests) the thread that waits is usually the one that would run the blocks: once
// none has run for kNoBlocksSeconds, nothing will make room. The result stays queued, as after the 5 s.
constexpr double kNoBlocksSeconds = 0.5;  // (blocksRun moves every 16 blocks)
class RoomWait {
public:
  RoomWait(const engine::ProjectProgram* p, bool ownThread)
      : ownThread_(ownThread), blocks_(p != nullptr ? p->blocksRun() : 0), moved_(nowSeconds()), deadline_(moved_ + 5.0) {}
  bool over(const engine::ProjectProgram* p) {
    const double now = nowSeconds();
    if (const uint64_t n = p != nullptr ? p->blocksRun() : 0; n != blocks_) blocks_ = n, moved_ = now;
    return now >= deadline_ || (ownThread_ && now - moved_ >= kNoBlocksSeconds);
  }

private:
  bool ownThread_;
  uint64_t blocks_;
  double moved_, deadline_;
};

// SW.J5: the debounce of a structural edit after a quiet spell (LinkConfig::debounceMs: the compile worker).
constexpr double kQuietDebounceMs = 20.0;

Error linkError(ErrorCode c, const std::string& m) { return Error{c, "playback: " + m, {}}; }

// ---- Sequence lowering (doc → engine plain data, T3.16's descriptions) -------------------------------------------

bool sameNote(const engine::NoteDesc& a, const engine::NoteDesc& b) {
  return a.start == b.start && a.length == b.length && a.id == b.id && a.hz == b.hz && a.velocity == b.velocity &&
         a.releaseVelocity == b.releaseVelocity && a.chance == b.chance && a.velocityRange == b.velocityRange &&
         a.ratio == b.ratio && a.harmonic == b.harmonic && a.pitch == b.pitch && a.enabled == b.enabled &&
         std::bit_cast<uint32_t>(a.keyDegree) == std::bit_cast<uint32_t>(b.keyDegree) &&  // NaN: unknown
         a.key == b.key &&  // SM.1
         a.unisonCount == b.unisonCount && a.unisonIndex == b.unisonIndex && a.pitchCurve == b.pitchCurve &&
         a.gainCurve == b.gainCurve &&  // T7.3
         a.pressureCurve == b.pressureCurve && a.timbreCurve == b.timbreCurve;  // VP.10b
}

bool sameClipDesc(const engine::ClipDesc& x, const engine::ClipDesc& y) {
  if (x.id != y.id || x.start != y.start || x.length != y.length || x.contentStart != y.contentStart ||
      x.loopEnabled != y.loopEnabled || x.loopStart != y.loopStart || x.loopEnd != y.loopEnd || x.active != y.active ||
      x.notes.size() != y.notes.size())
    return false;
  for (size_t j = 0; j < x.notes.size(); ++j)
    if (!sameNote(x.notes[j], y.notes[j])) return false;
  return true;
}

// The tuning-signal part of a sequenceKey (before its first null: the separator).
std::span<const void* const> signalPart(const std::vector<const void*>& key) noexcept {
  return {key.data(), static_cast<size_t>(std::find(key.begin(), key.end(), nullptr) - key.begin())};
}

// Every active MIDI track with its path (main tree; deactivated groups hide their members).
template <class F>
void forEachMidi(const doc::Project& p, F&& f) {
  struct Walk {
    F& f;
    void operator()(const std::vector<doc::TrackPtr>& list, doc::TrackPath path) {
      for (uint32_t i = 0; i < list.size(); ++i) {
        const doc::Track& t = *list[i];
        if (!t.active || path.depth >= doc::kMaxTrackDepth) continue;
        doc::TrackPath here = path;
        here.index[here.depth++] = i;
        if (t.kind == doc::TrackKind::Midi) f(here, t);
        if (t.kind == doc::TrackKind::Group) (*this)(t.children, here);
      }
    }
  } walk{f};
  walk(p.tracks, doc::TrackPath{});
}

float dbFromLinear(float x, bool power) {
  if (!(x > 0.0f)) return -200.0f;
  return (power ? 10.0f : 20.0f) * std::log10(x);
}

}  // namespace

// The node table a main tuning needs (T2.6-fix2): its shape and the discrete part of its definition (periods per
// equave; the root's chain position, i.e. the mode, which the node carries across intervals like the explorer; the
// region hint, which decides exact boundary generators). nullopt: no signal.
std::optional<ProjectLink::TableKey> ProjectLink::tableKey(const doc::TuningDef& d) {
  if (!doc::hasTuningSignal(d)) return std::nullopt;
  TableKey k;
  if (const tuning::Edo* e = d.edo()) {
    k.kind = dsp::TuningTableKind::Edo;
    k.n = static_cast<int32_t>(e->n());
    return k;
  }
  const tuning::MosParams& m = *d.mos();
  k.kind = dsp::TuningTableKind::Mos;
  k.n = m.n;
  k.periodsPerEquave = m.periodsPerEquave;
  const tuning::RegionHint* hint = m.region ? &*m.region : nullptr;
  if (m.n > 1 && m.rotation >= 0 && m.rotation < m.n)
    k.rootChain = tuning::generatorChain(m.generator, m.n, m.period, hint)[static_cast<size_t>(m.rotation)];
  if (hint) {  // the table's hint: the region and its sister (tuning::linearTuningForm), the same on both sides of it
    tuning::RegionHint h = *hint;
    if (const std::optional<tuning::MosSisterSpan> s = tuning::mosSisterSpan(h, m.period)) h = s->hint();
    k.hasHint = true;
    k.hint = dsp::TuningHint{h.perPeriodSize, h.lowCents, h.highCents};
  }
  return k;
}

// ---- Sequence lowering (doc -> engine plain data, T3.16's descriptions) -------------------------------------------

// Pitches from doc::resolveTrackPitches (T2.7: Ratio anchors within the clip, memoised). A note following one of the
// track's tuning signals (doc::trackTuningSignals: one node each, T2.6-fix3) carries how (PitchSource: the node,
// Degree with its (root's) degree, or Reference) and its static Hz in that tuning's TABLE definition (see the file
// comment of project_link.h); every other note plays its static Hz.
// T7.3 / T7.13 (project_link_ji.h): a note's effective curve — its free curve, its bends and its JI group's warps —
// becomes its per-note pitch curve; the notes of a JI group carry their harmonic numbers. Notes keep their ids, so a
// re-lowering after an edit keeps the sounding voices (the timeline's swap retunes them and re-synchronises their
// curves).
// T7.16b (review M17): `desc` holds the track's previous description (`hadOld`) and receives the new one. A played
// clip whose key (its clip node, the definition it resolves in, and — when its lowering reads it — the timeline node)
// is in `oldKeys` keeps its previous ClipDesc (moved, not lowered again); only the others are resolved and lowered: a
// note edit lowers the one clip it is in. Returns whether the description changed.
bool ProjectLink::lowerTrack(const doc::Project& p, const doc::TrackPath& path, const doc::Track& track,
                             std::span<const SeqClipKey> keys, std::span<const SeqClipKey> oldKeys,
                             engine::TrackSequenceDesc& desc, bool hadOld) {
  ++stats_.trackLowerings;
  const double lowerFrom = nowSeconds();
  engine::TrackSequenceDesc d;
  d.id = track.id.value;
  const std::vector<doc::TuningId> signals = doc::trackTuningSignals(p, path);
  doc::ResolveOptions ro;
  ro.signalTuning = [this](doc::TuningId id, const doc::TuningDef& def) -> const tuning::Tuning* {
    std::lock_guard lock(mutex_);
    const EntryPtr* e = tuningEntry(id, def);  // held: alive while this (UI) thread lowers
    return e != nullptr && (*e)->built ? &*(*e)->built : nullptr;
  };
  const std::vector<doc::ClipSlot>& clips = doc::playedClips(track);  // T6.1: the audition take's, else the main lane
  // Which clips keep their description (index into desc.clips), which are lowered again.
  std::vector<int32_t> kept(clips.size(), -1);
  size_t fresh = 0;
  for (size_t ci = 0; ci < clips.size(); ++ci) {
    if (ci < keys.size() && hadOld) {
      const size_t n = std::min(oldKeys.size(), desc.clips.size());
      if (ci < n && oldKeys[ci] == keys[ci]) {
        kept[ci] = static_cast<int32_t>(ci);
      } else {
        for (size_t j = 0; j < n; ++j)
          if (oldKeys[j] == keys[ci]) {
            kept[ci] = static_cast<int32_t>(j);
            break;
          }
      }
    }
    fresh += kept[ci] < 0 ? 1u : 0u;
  }
  // Every clip new: the track's pitches at once (one tuning build per definition); else only the new clips'.
  std::optional<doc::TrackPitches> all;
  if (fresh == clips.size() && fresh != 0)
    if (auto r = doc::resolveTrackPitches(p, track.id, ro); r.ok()) all = std::move(r.value());
  bool changed = !hadOld || desc.clips.size() != clips.size();
  const bool tempoMoves = p.timeline->tempo.size() > 1;
  for (size_t ci = 0; ci < clips.size(); ++ci) {
    if (kept[ci] >= 0) {
      changed |= kept[ci] != static_cast<int32_t>(ci);
      d.clips.push_back(std::move(desc.clips[static_cast<size_t>(kept[ci])]));
      continue;
    }
    ++stats_.clipLowerings;
    const doc::NoteClip& c = *clips[ci].clip;
    std::optional<doc::ClipPitches> one;
    const doc::ClipPitches* cpp = nullptr;
    if (all) {
      cpp = &all->clips[ci];
    } else {
      one = doc::resolveClipPitches(p, path, c, ro);
      cpp = &*one;
    }
    engine::ClipDesc cd = lowerClipDesc(p, c, *cpp, signals, tempoMoves);  // AP.7: shared with the offline renders
    if (!changed) {  // the clip's previous description (same id; a kept one was moved out and has another id)
      const auto old = std::find_if(desc.clips.begin(), desc.clips.end(), [&](const engine::ClipDesc& o) { return o.id == cd.id; });
      changed = old == desc.clips.end() || !sameClipDesc(*old, cd);
    }
    d.clips.push_back(std::move(cd));
  }
  desc = std::move(d);
  stats_.lowerMs += (nowSeconds() - lowerFrom) * 1000.0;
  return changed;
}

// What a track's lowered sequence depends on besides the track node itself (T2.6-fix3, M3 review H5): per clip the
// definition its notes resolve in — the node table's (an entry; its owner goes to `tables`, so the address stays
// unique while the cache keys on it) for a clip following a tuning signal, else the effective TuningDef — and the
// track's tuning signals (node numbers). A tuning param change replaces the tuning slot but not its table, so tracks
// whose notes follow the node are not re-lowered.
// T7.16b (review H5): and, per clip whose lowering reads the tempo map (ClipCurveLowering::readsTempo: a Hz vibrato's
// period in ticks, the 1 ms thinning, the cuts inside tempo ramps), the timeline node: a tempo or signature change lowers
// exactly those clips again (other clips play ticks the engine converts itself). VP.1: and, per MIDI clip, the track's
// note input (SeqClipKey::keys; the track node changes with it): a SetNoteInput lowers exactly its MIDI clips again.
std::vector<const void*> ProjectLink::sequenceKey(const doc::Project& p, const doc::TrackPath& path,
                                                  const doc::Track& t, std::vector<EntryPtr>* tables,
                                                  std::vector<SeqClipKey>* clipKeys) const {
  std::vector<const void*> key;
  for (const doc::TuningId id : doc::trackTuningSignals(p, path))
    key.push_back(reinterpret_cast<const void*>(static_cast<uintptr_t>(id.value)));
  key.push_back(nullptr);  // separator
  std::lock_guard lock(mutex_);
  for (const doc::ClipSlot& c : doc::playedClips(t)) {  // T6.1
    const doc::EffectiveTuning e = doc::effectiveTuningRef(p, path, c.clip.get());
    const void* k = e.def;
    if (e.main.valid() && e.def != nullptr && doc::hasTuningSignal(*e.def))
      if (const EntryPtr* entry = tuningEntry(e.main, *e.def)) {
        k = entry->get();
        if (tables) tables->push_back(*entry);
      }
    key.push_back(k);
    const void* tempo = c.clip && ClipCurveLowering::readsTempo(*c.clip) ? static_cast<const void*>(p.timeline.get()) : nullptr;
    key.push_back(tempo);
    const doc::NoteInput keys = c.clip && c.clip->mode == doc::NoteClipMode::Midi ? t.noteInput : doc::NoteInput{};
    if (clipKeys) clipKeys->push_back(SeqClipKey{c.clip.get(), k, tempo, keys});
  }
  return key;
}

// ---- Tuning tables (UI thread builds, the compile path reads) ----------------------------------------------------

const ProjectLink::EntryPtr* ProjectLink::tuningEntry(doc::TuningId id, const doc::TuningDef& def) const {
  if (!doc::hasTuningSignal(def)) return nullptr;
  const dsp::TuningTableKind kind = def.edo() != nullptr ? dsp::TuningTableKind::Edo : dsp::TuningTableKind::Mos;
  for (const EntryPtr& e : held_)
    if (e->id == id && e->key.kind == kind) return &e;
  return nullptr;
}

uint32_t ProjectLink::tuningTable(doc::TuningId id, const doc::TuningDef& def) {  // compile path
  std::lock_guard lock(mutex_);
  const EntryPtr* e = tuningEntry(id, def);
  if (e == nullptr) return kTuningTables;
  const uint32_t slot = (*e)->slot;
  const SlotToken use = slots_[slot].use.lock();  // (held_: the document holds it)
  compileHeld_[slot] = use;  // this compile's images will hold it (ProjectCompileOptions::keepAlive)
  jobHeld_[slot] = use;
  return slot;
}

uint32_t ProjectLink::tuningTablesBuilt() const {
  std::lock_guard lock(mutex_);
  uint32_t n = 0;
  for (const TuningSlotState& s : slots_) n += !s.use.expired();
  return n;
}

void ProjectLink::pruneTuningSlots() {
  for (TuningSlotState& s : slots_)
    if (s.entry && s.use.expired()) s.entry.reset();
}

uint32_t ProjectLink::tuningShapesAlive() const {
  std::lock_guard lock(mutex_);
  uint32_t n = 0;
  for (const auto& [k, w] : shapes_) n += !w.expired();
  return n;
}

const dsp::TuningTableView* ProjectLink::tuningView(doc::TuningId id, const doc::TuningDef& def) const {
  std::lock_guard lock(mutex_);
  const EntryPtr* e = tuningEntry(id, def);
  return e != nullptr ? &(*e)->table.view() : nullptr;
}

bool ProjectLink::updateTuningTables(const doc::Project& p, bool fresh) {
  std::vector<EntryPtr> next;
  std::vector<SlotToken> nextUse;
  uint32_t exhausted = 0;
  {
    std::lock_guard lock(mutex_);
    pruneTuningSlots();
    if (fresh)
      for (TuningSlotState& s : slots_) s.id = {};  // ids restart per project
  }
  for (const doc::TuningSlotPtr& slot : *p.tunings) {
    const std::optional<TableKey> key = tableKey(slot->def);
    if (!key) continue;
    SlotToken use;  // its slot, if it has one
    {
      std::lock_guard lock(mutex_);
      const EntryPtr* held = fresh ? nullptr : tuningEntry(slot->id, slot->def);
      if (held != nullptr) use = slots_[(*held)->slot].use.lock();
      if (!use)  // else one an image still holds (an undo that brings the tuning, or its kind, back)
        for (const TuningSlotState& s : slots_)
          if (s.id == slot->id && s.entry && s.entry->key.kind == key->kind && !use) use = s.use.lock();
      if (use) {  // the table stays while its key does (`held`: its definition may lag the document's params)
        const EntryPtr& e = slots_[*use].entry;
        if (e->key == *key && (held != nullptr || e->def == slot->def)) {
          next.push_back(e);
          nextUse.push_back(std::move(use));
          continue;
        }
      }
    }
    auto t = doc::buildTuning(slot->def);
    if (!t.ok()) continue;
    auto form = engine::tuningShapeKey(t.value());
    if (!form.ok()) continue;
    const uint64_t shapeKey = (static_cast<uint64_t>(form.value().kind) << 32) | static_cast<uint32_t>(form.value().n);
    std::unique_lock lock(mutex_);
    const bool moved = use != nullptr;
    uint32_t index = moved ? *use : kTuningTables;
    // L18: not a slot whose live inputs the last published automation drives (an older image's taps are cleared by
    // the timeline when it takes a newer one, before any unit of that block runs); nor one a sequence image may still
    // write its last table to.
    for (uint32_t i = 0; i < kTuningTables && index == kTuningTables; ++i)
      if (slots_[i].use.expired() && !slots_[i].entry && slots_[i].last.expired() && tapped_[i] == 0) index = i;
    if (index == kTuningTables) {  // every slot in use: this tuning plays static pitches
      ++exhausted;
      continue;
    }
    std::shared_ptr<const dsp::TuningShape> shape;
    for (auto& [k, w] : shapes_)
      if (k == shapeKey) shape = w.lock();
    lock.unlock();  // building a shape is O(n³) for a MOS: not under the mutex
    if (!shape) {
      auto made = engine::makeTuningShape(form.value());
      if (!made.ok()) continue;
      shape = std::move(made.value());
    }
    auto table = engine::makeTuningTable(t.value(), shape, &live_[index]);
    if (!table.ok()) continue;
    auto e = std::make_shared<TuningTableEntry>();
    e->id = slot->id;
    e->key = *key;
    e->def = slot->def;
    e->built = std::move(t.value());
    e->slot = index;
    e->table = std::move(table.value());
    lock.lock();
    bool stored = false;
    for (auto& [k, w] : shapes_)
      if (k == shapeKey) {
        if (w.expired()) w = shape;
        stored = true;
      }
    if (!stored) {
      std::erase_if(shapes_, [](const auto& s) { return s.second.expired(); });
      shapes_.emplace_back(shapeKey, shape);
    }
    TuningSlotState& s = slots_[index];
    if (moved) {
      tablesMoved_ = true;
      ++stats_.tableSwaps;
    } else {
      use = std::make_shared<const uint32_t>(index);
      s.use = use;
      std::atomic_thread_fence(std::memory_order_acquire);  // the last image that wrote here is freed (`last`)
      slotViews_[index] = e->table.view();  // nothing names the slot yet: an image bound to it finds a table
    }
    s.id = slot->id;
    s.entry = e;
    s.last = e;
    next.push_back(std::move(e));
    nextUse.push_back(std::move(use));
  }
  bool slotsChanged = false;
  {
    std::lock_guard lock(mutex_);
    slotsChanged = !std::ranges::equal(held_, next, [](const EntryPtr& a, const EntryPtr& b) { return a->id == b->id && a->slot == b->slot; });
    held_ = std::move(next);
    heldUse_ = std::move(nextUse);  // a slot no longer held is free with its last image
  }
  if (exhausted > 0) {
    stats_.tablesExhausted += exhausted;
    const std::string m = "Tuning: " + std::to_string(exhausted) + " tuning(s) play static pitches (all " +
                          std::to_string(kTuningTables) + " tuning node tables are in use)";
    setError(m);
    if (ctx_ != nullptr) ctx_->setStatus(m);
  }
  return slotsChanged;
}

// ---- Instruments ------------------------------------------------------------------------------------------------

std::string stdlibDir() {
  if (const char* env = std::getenv("PQ_STDLIB_DIR"); env && *env) return env;
  std::error_code ec;
  {
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n > 0 && n < std::size(buf)) {
      const fs::path p = fs::path(buf).parent_path() / "stdlib";
      if (fs::is_directory(p, ec)) return p.string();
    }
  }
#ifdef PQ_STDLIB_FALLBACK
  return std::string(PQ_STDLIB_FALLBACK) + "/stdlib";
#else
  return "stdlib";
#endif
}

Result<std::unique_ptr<doc::DeviceLibrary>> loadDeviceLibrary(const std::string& stdlib) {
  return doc::loadDeviceLibrary(stdlib);
}

// ---- Construction -----------------------------------------------------------------------------------------------

ProjectLink::ProjectLink(const LinkConfig& config) : cfg_(config) {}

Result<std::unique_ptr<ProjectLink>> ProjectLink::create(const LinkConfig& config, const doc::Snapshot& initial) {
  std::unique_ptr<ProjectLink> link(new ProjectLink(config));
  if (Status s = link->init(initial); !s.ok()) return s.error();
  return link;
}

Status ProjectLink::init(const doc::Snapshot& initial) {
  if (!initial) return linkError(ErrorCode::InvalidArgument, "no project");
  devices_ = cfg_.devices;
  if (devices_ == nullptr) {
    auto lib = loadDeviceLibrary(cfg_.stdlib.empty() ? stdlibDir() : cfg_.stdlib);
    if (!lib.ok()) return lib.error();
    devices_ = std::move(lib.value());
  }
  {  // T5.4: the sample pool (its disk thread blocks while nothing streams) and the loader thread
    media::PoolConfig pc = cfg_.pool;
    pc.reclaimer = &sampleReclaimer_;
    pool_ = std::make_unique<media::SamplePool>(pc);
    pool_->startDiskThread();
    loader_ = std::thread([this] { loaderMain(); });
    if (cfg_.compileThread) convThread_ = std::thread([this] { convMain(); });  // BR.X: the IR prep thread
  }
  paramCapacity_ = kInitialParams;
  if (Status s = makeEngine(); !s.ok()) return s;
  written_.assign(kInitialParams, std::numeric_limits<float>::quiet_NaN());
  automated_.assign(kInitialParams, 0);
  if (cfg_.jit) {  // T1b.5: before the first compile, which already wants JIT images
    engine::BackgroundCompilerConfig bc;
    bc.backend = cfg_.jitBackend.fn != nullptr ? cfg_.jitBackend : compile::jitUnitBackend(true);
    bc.deliver = &ProjectLink::deliverJit;
    bc.beforeBuild = cfg_.jitBeforeCompile != nullptr ? &ProjectLink::beforeJit : nullptr;
    bc.user = this;
    bc.lowPriority = true;
    bc.threads = cfg_.jitThreads;
    jit_ = std::make_unique<engine::BackgroundCompiler>(bc);
    jitWorker_ = jit_.get();
  }
  current_ = initial;
  syncSourceSlots(*current_, true);  // VS.1
  {
    std::lock_guard lock(mutex_);
    metaDoc_ = initial;
  }
  // TMM.5: the meta modules' table builder (before the first compile, which already asks for tables).
  tables_ = std::make_unique<meta::TableBuilder>(
      [this](uint32_t id, uint64_t key, std::shared_ptr<const dsp::FrameTable> t) { deliverMetaTable(id, key, std::move(t)); });
  conditionalSends_ = doc::conditionalSendsKey(*current_);
  reportDelayedSends(*current_);
  reportWires(*current_);
  updateTuningTables(*current_);  // T2.6-fix1: before the first lowering names their indices
  applyParams(*current_, true);
  syncRecording(*current_);  // T6.6: before the first plan (Track Delay)
  plugins_->setProjectDir(pluginDir());
  // VP.4: the instances before the first lowering names their slots (PB.8: or their placeholders: deferPluginCreate).
  (void)plugins_->sync(*current_, true);
  if (Status s = compileNow(current_, 0, asks_); !s.ok()) return s;
  publishTempo(*current_);
  publishSequences(*current_);
  publishLiveRoutes(*current_, true);  // T6.4
  publishMtsTables(*current_, true);   // VP.11
  (void)freshUnsavedDir();  // M6 review C1: the first untitled document's folder
  if (cfg_.freeze) {  // FZ.2: the frozen tracks' renders (cache hits are published below; misses render)
    FreezeService::Options fo;
    fo.rate = cfg_.sampleRate;
    fo.jit = cfg_.jit;
    fo.chanceSeed = cfg_.chanceSeed;
    fo.sleepUsers = cfg_.sleepUsers;  // TB.5
    fo.unused.unsavedRoot = pathFromUtf8(unsavedRoot());
    fo.unused.otherInstance = cfg_.otherInstance;
    fo.notify = [this] {  // the render thread: the results go to the UI thread (or collectIdle / waitForFreeze)
      std::function<void(std::function<void()>)> post;
      {
        std::lock_guard lock(loadMutex_);
        post = post_;
      }
      if (post) post([alive = std::weak_ptr<int>(alive_), this] {
        if (alive.lock()) takeFreezeResults();
      });
    };
    if (plugins_) {  // VP.5 (Q332): a frozen track's plugins render from their live state, created on the main thread
      fo.pluginMainThread = &pluginMain_;
      fo.capturePlugins = [this](const std::vector<doc::DeviceId>& d) { return plugins_->captureStates(&d); };
    }
    freeze_ = std::make_unique<FreezeService>(std::move(fo));
    (void)syncFreeze(true);
  }
  recording_ = std::make_unique<RecordingService>();  // T6.7 (its own writer thread: M6 review M9)
  recording_->bind(engine_.get());
  applySourceOffsets(sourceOffsets_);  // RT.2: the first compile's (it ran before the service existed)
  syncRecordInputs(*current_, true);
  publishAudio(*current_);
  publishAutomation(*current_);
  publishNoteStages(*current_);  // AP.2
  if (cfg_.compileThread) worker_ = std::thread([this] { workerMain(); });
  return Ok{};
}

Status ProjectLink::makeEngine() {
  engine::EngineConfig ec;
  ec.sampleRate = cfg_.sampleRate;
  ec.blockFrames = cfg_.blockFrames;
  ec.numOut = 2;
  {
    std::lock_guard lock(mutex_);
    ec.numProjectParams = paramCapacity_;  // M4: the current capacity (it grows; a new engine starts there)
  }
  // T4.1: every device param is a project param now (BasicSynth alone adds 6 per MIDI track), so writing the whole
  // param set at once (a Reset, applyParams(forceAll)) can exceed the default 4096-write ring; a dropped first write
  // would leave a param at 0 until its next change. The ring holds every slot (16384 × 8 B), and grows with them (M4).
  ec.paramRing = ec.numProjectParams;
  ec.maxSlots = kEventSlots;
  ec.timeline.maxAutomationLanes = cfg_.maxAutomationLanes;
  // T3.17-fix3: 512 slots at 128 sounding notes per track instead of 128 slots at 512 events / 256 notes: more than
  // enough for a 64-frame block, and room for 512 MIDI tracks. T7.3: 256 events per block (≈ 32 KB per slot) — a
  // 64-note chord whose notes each start with a pitch ramp at one tick is 128 events (and a note-on keeps room for
  // every pending note-off).
  ec.timeline.maxEventsPerTrack = kTimelineEventsPerTrack;
  ec.timeline.maxSoundingPerTrack = 128;
  ec.sleepAfterMs = cfg_.sleepAfterMs;
  ec.idleUnits = cfg_.idleUnits;
  ec.offlineWorkers = cfg_.offlineWorkers;  // MT.1
  ec.parallelMinMicros = cfg_.parallelMinMicros;
  ec.clipTasks = cfg_.clipTasks;  // MT.6
  ec.slotEvents = cfg_.slotEvents;
  ec.timeline.reportEveryFrames = cfg_.blockFrames;  // the playhead within one engine block
  ec.timeline.reportCapacity = 1024;               // > 1 s of reports between two UI polls
  // T5.4: the clip player streams through the pool; its demotions retire through the link's sample reclaimer.
  ec.timeline.streams = pool_ != nullptr ? &pool_->streams() : nullptr;
  ec.timeline.sampleReclaimer = &sampleReclaimer_;
  ec.timeline.clipLookaheadSeconds = cfg_.clipLookaheadSeconds;
  ec.views = tapActivity_;    // BR22.F
  ec.livePorts = livePorts_;  // T6.4: the MIDI service's rings outlive engines (a rate change makes a new one)
  ec.mts = mtsOut_;           // VP.11: so does the MTS-ESP output the master pushes
  auto eng = engine::Engine::create(ec);
  if (!eng.ok()) return eng.error();
  tapActivity_->setHook(nullptr, nullptr);  // BR22.F: not into the engine that goes
  engine_ = std::move(eng.value());
  tapActivity_->setHook([](void* e) { static_cast<engine::Engine*>(e)->wake(); }, engine_.get());
  engine_->setWakeListener(&ProjectLink::onEngineWake, this);  // KB.3: the signal displays re-arm on any activity
  engine::ProjectCompileOptions co;
  co.sampleRate = cfg_.sampleRate;
  co.maxBlockFrames = cfg_.blockFrames;
  co.maxLoopSubBlock = cfg_.maxLoopSubBlock;
  co.runtimeLoopBounds = cfg_.runtimeLoopBounds;
  co.voiceCones = cfg_.voiceCones;
  co.voice.maxVoices = std::max(cfg_.maxVoices, 1u);
  co.voice.maxEventsPerBlock = 2 * kTimelineEventsPerTrack;  // OPT E2: as many as a unit's event buffer holds (Engine::projectConfig)
  co.visualMode = true;
  {
    // The slots' addresses never change. No audio thread runs here: the slots get the tables that are current, since
    // what they point at may belong to a sequence image of the engine that goes.
    std::lock_guard lock(mutex_);
    for (uint32_t i = 0; i < kTuningTables; ++i) {
      if (slots_[i].entry) slotViews_[i] = slots_[i].entry->table.view();
      tuningViews_[i] = &slotViews_[i];
    }
  }
  resources_.tunings = tuningViews_;
  resources_.frameTables = frameTableViews_;  // TMM.2: likewise (meta-module slots)
  resources_.voiceTaps = voiceTapViews_;
  resources_.signalTaps = signalTapViews_;  // TX.spectrum
  resources_.curves = curveViews_;          // GU.1: the control curves' slots
  resources_.samples = sampleViews_;        // SM.2: the Samplers' sample slots
  if (!plugins_) {  // VP.4: made once per link (the instances outlive engines: a rate change restarts them)
    PluginPool::Config pc;
    pc.sampleRate = cfg_.sampleRate;
    pc.maxBlockFrames = cfg_.blockFrames;
    pc.offline = cfg_.offlinePlugins;
    pc.mainThread = cfg_.pluginMainThread;  // VP.4b
    pc.clock = cfg_.pluginClock;            // SW.1
    pc.deferCreate = cfg_.deferPluginCreate && !cfg_.offlinePlugins;  // BR.S
    pc.announce = pc.deferCreate && cfg_.announcePlugins;             // BIGSET-1
    plugins_ = std::make_unique<PluginPool>(pc);
    plugins_->setWaker(pluginWaker_, pluginWakerUser_);
    if (cfg_.pluginStates) plugins_->seedStates(*cfg_.pluginStates);  // VP.4b: the live states (Q330)
  }
  resources_.plugins = plugins_->slots();
  co.resources = &resources_;
  // T2.6-fix4: every image holds the tuning table slots it reads (the ones its compile named: compileHeld_). TMM.2: and the
  // meta-module slots it reads.
  co.keepAlive = [this](dsp::Resource kind, uint32_t index) -> std::shared_ptr<const void> {
    if (kind == dsp::Resource::FrameTable || kind == dsp::Resource::VoiceTap || kind == dsp::Resource::SignalTap ||
        kind == dsp::Resource::Sample) {
      std::lock_guard lock(mutex_);
      if (kind == dsp::Resource::SignalTap && index >= kRingSlotBase)  // AQ.8: a knob's ring
        return index - kRingSlotBase < kCurveSlots ? curveSlots_[index - kRingSlotBase].ring : nullptr;
      if (index >= kMetaSlots) return nullptr;
      const MetaSlot& m = metaSlots_[index];
      if (kind == dsp::Resource::FrameTable) return m.table;
      if (kind == dsp::Resource::Sample) return m.sample;  // SM.2
      if (kind == dsp::Resource::SignalTap) return m.ring;
      return m.tap;
    }
    if (kind == dsp::Resource::Curve) {  // GU.1
      std::lock_guard lock(mutex_);
      return index < kCurveSlots ? curveSlots_[index].slot : nullptr;
    }
    if (kind == dsp::Resource::Plugin) return plugins_->holdOf(index);  // SW.1 (review SW-B-01)
    if (kind != dsp::Resource::Tuning) return nullptr;
    std::lock_guard lock(mutex_);
    const auto it = compileHeld_.find(index);
    return it != compileHeld_.end() ? it->second : nullptr;
  };
  // T4.13: every unit's images get its schedule's cost meter (the project patch view's per-device labels).
  // M4 review H2: the meter an image writes is kept alive by that image (UnitImage::keepAlive).
  co.onBind = [this](uint32_t, const engine::CompiledUnit& cu, engine::ProgramImage& image) -> std::shared_ptr<const void> {
    return bindCost(image, cu.schedule);
  };
  compiler_ = std::make_unique<engine::ProjectCompiler>(co);
  return Ok{};
}

Status ProjectLink::setSampleRate(double rate) { return setEngine(rate, cfg_.blockFrames); }

Status ProjectLink::setBlockFrames(uint32_t blockFrames) { return setEngine(cfg_.sampleRate, blockFrames); }

Status ProjectLink::setEngine(double rate, uint32_t blockFrames) {
  if (!(rate >= 8000.0 && rate <= 768000.0)) return linkError(ErrorCode::InvalidArgument, "sample rate out of range");
  if (blockFrames == 0 || blockFrames > engine::BlockAdapter::kMaxBlockFrames)
    return linkError(ErrorCode::InvalidArgument, "engine block out of range");
  if (rate == cfg_.sampleRate && blockFrames == cfg_.blockFrames) return Ok{};
  stopSettle();  // TB.4: nothing runs the old engine
  flush();  // no structural compile pending or running (and none can start: only this thread queues them)
  clearSleepers();  // AF.2: their understudies are the old engine's
  const views::PlayheadSnapshot ph = playhead();
  if (recording_ && recording_->active()) finishRecording();  // T6.7: the session ends with the old engine
  const double oldRate = cfg_.sampleRate;
  const uint32_t oldBlock = cfg_.blockFrames;
  std::unique_ptr<engine::Engine> oldEngine;
  std::unique_ptr<engine::ProjectCompiler> oldCompiler;
  {
    // T1b.5: a JIT delivery uses engine_ / compiler_ under compileMutex_; one for the old engine finds no unit in the
    // new compiler (stale) and is dropped.
    std::lock_guard compileLock(compileMutex_);
    oldEngine = std::move(engine_);
    oldCompiler = std::move(compiler_);
    cfg_.sampleRate = rate;
    cfg_.blockFrames = blockFrames;
    if (Status s = makeEngine(); !s.ok()) {  // keep the old engine (still valid at its rate)
      cfg_.sampleRate = oldRate;
      cfg_.blockFrames = oldBlock;
      engine_ = std::move(oldEngine);
      compiler_ = std::move(oldCompiler);
      return s;
    }
    if (plugins_) (void)plugins_->restart(rate, cfg_.blockFrames);  // VP.4: deactivate → activate at the new rate / block
    jitDone_.clear();
    jitFirst_.clear();
    jitLive_.clear();
    jitHeld_.clear();
    deferred_.clear();  // results for the old program (the new one is compiled from scratch below)
    parked_.clear();
    anyDeferred_.store(false, std::memory_order_release);
  }
  {
    std::lock_guard lock(mutex_);
    meterBus_.clear();  // the new program's layout is published by compileNow
    levelBus_.clear();
    ++layoutSerial_;
    frozenReady_.clear();  // FZ.2: every render is at the old rate (re-keyed below: live until re-rendered)
    frozenReadyGen_.fetch_add(1, std::memory_order_acq_rel);
    // TMM.2: a frame table's levels depend on the rate: every slot gets the default at the new one (TMM.5's builder
    // rebuilds the instances' own tables).
    for (MetaSlot& m : metaSlots_) {
      if (m.table) m.table->publish(metaDefaultTable(), sampleReclaimer_);
      m.wanted = 0;  // TMM.5: rebuilt at the new rate by the compile below
      m.recent.clear();
    }
  }
  if (freeze_) {
    freeze_->setRate(rate);
    (void)syncFreeze(false);
  }
  meters_.clear();
  clearOldSlots();  // VS.49
  written_.assign(written_.size(), std::numeric_limits<float>::quiet_NaN());
  tempoTimeline_ = nullptr;
  report_ = engine::TransportReport{};
  shownClock_ = {};  // VS.26: the new engine counts its frames from 0
  commandsPosted_ = 0;
  applyParams(*current_, true);
  const Status compiled = compileNow(current_, ctx_ != nullptr && ctx_->doc() == current_ ? ctx_->docSerial() : 0, asks_);
  publishTempo(*current_);
  publishSequences(*current_);
  publishLiveRoutes(*current_, true);  // T6.4: the new engine has no routes yet
  publishMtsTables(*current_, true);   // VP.11: nor MTS-ESP tables
  syncRecording(*current_);            // T6.6: nor a metronome setting
  recording_->bind(engine_.get());     // T6.7: the new engine's recorder (capture rings, monitors, punch)
  setRecordOffsetMs(recordOffsetMs_);  // T6.7b: in frames at the new rate
  syncRecordInputs(*current_, true);
  lastAudio_ = nullptr;
  publishAudio(*current_, true);  // T5.4: the new engine's timeline has no audio image yet
  publishAutomation(*current_);
  noteChains_.clear();  // AP.2: the new engine has no note stages yet
  publishNoteStages(*current_);
  if (loopSent_) postTransport({engine::TransportCommandKind::SetLoop, loop_.enabled, 0, loop_.start, loop_.end});
  postTransport({ph.playing ? engine::TransportCommandKind::Play : engine::TransportCommandKind::Locate, false, ph.tick, 0, 0});
  optimistic_ = {ph.playing, ph.tick, 0};
  oldCompiler.reset();
  oldEngine.reset();  // the audio output no longer calls it (precondition)
  if (sourceWatch_ != nullptr) sourceWatch_->onEngine();  // VS.1
  return compiled;
}

ProjectLink::~ProjectLink() {
  tapActivity_->setHook(nullptr, nullptr);  // BR22.F (a display may hold a tap past the link)
  detach();
  dropSleepers();   // AF.2: their samples go before the pool
  freeze_.reset();  // FZ.2: renders cancelled, its thread joined (it posts to the UI thread only)
  settleStop_.store(true, std::memory_order_release);  // TB.4
  {
    std::lock_guard lock(mutex_);
    quit_ = true;
  }
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();  // no compile path (and so no wantJit) after this
  tables_.reset();  // TMM.5: no table delivery after this (a running build finishes first)
  jit_.reset();  // then no JIT delivery (a running JIT compile finishes first; a waiting delivery gives up)
  {  // T5.4: no sample load after this
    std::lock_guard lock(loadMutex_);
    loaderQuit_ = true;
  }
  loadCv_.notify_all();
  if (loader_.joinable()) loader_.join();
  {  // BR.X: no IR prep after this (a running one finishes first)
    std::lock_guard lock(convMutex_);
    convQuit_ = true;
  }
  convCv_.notify_all();
  if (convThread_.joinable()) convThread_.join();
  convJobs_.clear();
  convWaiting_.clear();
  deferred_.clear();  // BR22.G: images never published hold their sample slots, whose entries pin the pool's samples
  parked_.clear();
  engageDisk(false);
  recording_.reset();  // T6.7: a running session is committed; no disk-thread pump after this
  // The engine before the tuning tables: its images point into them, and its timeline clears the automation taps
  // that point at their live inputs (T2.6-fix2). T5.4: and before the sample pool (its images hold samples).
  compiler_.reset();
  engine_.reset();
  audioCache_.clear();
  loaded_.clear();
  frozenPub_.clear();  // FZ.2: their samples, before the pool
  frozenQuiet_.clear();
  retiring_.clear();
  unswept_.clear();
  for (MetaSlot& m : metaSlots_) m.sample.reset();  // SM.2: their entries' pins, before the pool
  metaGone_.clear();                                // (likewise)
  sampleReclaimer_.collect();
  pool_.reset();
}

void ProjectLink::attach(views::ViewContext& ctx) {
  detach();
  ctx_ = &ctx;
  // VP.4: a save writes the plugins' states first (pq/app/plugin_pool.h).
  ctx.setPluginStateSaver([this](const std::string& dir) { return savePluginStates(dir); });
  ctx.setPluginStatePruner([this](const std::string& dir, const doc::Project& saved) {
    if (plugins_) plugins_->setProjectDir(dir);  // only now that project.pqd is written: a save that failed leaves the pool with the folder it had
    prunePluginStates(dir, saved);
  });
  ctx.setPluginStateCapture([this] { return capturePluginStates(); });  // VP.4b: autosave (Q330)
  // VP.7: device presets — one instance's state now, and a preset's state handed to a (new or hot-swapped) device's
  // instance: the live one when the edit already made it (onDocumentChange syncs the pool), else the pool's cache.
  ctx.setPluginStateHooks(
      [this](doc::DeviceId d) -> std::vector<uint8_t> {
        if (!plugins_) return {};
        const std::vector<doc::DeviceId> one{d};
        PluginStates s = plugins_->captureStates(&one);  // (TB.1: one that is still loading or missing: what it is made from)
        return s.empty() ? std::vector<uint8_t>{} : std::move(s.front().second);
      },
      [this](doc::DeviceId d, std::vector<uint8_t> blob) {
        if (!plugins_) return;
        // VP.13a: the blob names its plugin (review H1: another plugin's is refused before that plugin sees it); it
        // loads with the slot suspended (review L2: not beside a process call).
        if (plugins::HostedPlugin* h = plugins_->find(d); h != nullptr && h->instance() != nullptr) {
          if (Status s = plugins_->loadState(d, std::move(blob)); !s && ctx_ != nullptr) ctx_->setStatus("Plugin state: " + s.error().message);
          plugins_->followState(d);  // BR22.Q
          return;
        }
        plugins_->seedStates(PluginStates{{d, std::move(blob)}});
      });
  // VP.4b: a missing plugin's frame says so (the Device view's red title).
  ctx.setPluginProblem([this](doc::DeviceId d) -> views::ViewContext::PluginTrouble {
    const PluginPool* pool = plugins_.get();
    if (pool == nullptr) return {};
    for (const doc::DeviceId m : pool->missing())
      if (m == d) {
        plugins::HostedPlugin* h = plugins_->find(d);
        const std::string path = h != nullptr ? h->descriptor().path : std::string();
        // SW.U4: with what to do next
        return "Not installed or did not load" + (path.empty() ? std::string() : " (" + path + ")") +
               ": bypassed. Install it, then Rescan in Preferences > Plugins";
      }
    bool wrong = false;
    std::string line = mtsProblem(d, &wrong);  // VP.11: an MtsEsp plugin's line (master off, its channel table, notes off the table)
    using Kind = views::ViewContext::PluginTrouble::Kind;
    return {std::move(line), wrong ? Kind::Warning : Kind::Note};
  });
  // EQ.4b: the response displays read this link's lowerings (ViewContext::setLowering) instead of lowering themselves.
  ctx.setLoweringProvided(true);
  ctx.setBackgroundEdits(cfg_.compileThread);  // VS.27
  ctx.groupResponses().setAskTrack([this](const doc::Snapshot& of, doc::TrackId track) {  // VS.53
    {
      std::lock_guard lock(mutex_);
      aloneJobs_.push_back({of, track});
    }
    cv_.notify_all();  // (without a worker: at the next flush())
  });
  // T6.7 / M6 review C1: the untitled document's recordings folder (moved into the project on its first save), a fresh
  // one per New, and the delete when an untitled document is discarded.
  ctx.setUnsavedRecordings({unsavedRoot(), unsavedDir_, [this] { return freshUnsavedDir(); },
                            [this](const std::string& dir) { (void)discardUnsavedRecordings(dir); },
                            [this] { return staleRecordings(); },  // M6 review L13
                            [this](const std::string& dir) { return discardStaleRecordings(dir); },
                            [this](const std::string& file) {
                              const std::filesystem::path f = pathFromUtf8(file).lexically_normal();
                              for (const PendingTake& t : pendingTakes_)
                                for (const RecordingTrack& rt : t.result.tracks)
                                  if (rt.audio && rt.path.lexically_normal() == f) return true;
                              return false;
                            },
                            [this](const std::string& dir) { return recycleStaleRecordings(dir); }});
  sub_ = ctx.subscribe([this](const doc::StoreEvent& e) { onDocumentChange(e); });
  sayUnplayed();  // (of the document the link was made with)
  // FZ.3: the frozen tracks' render statuses for the views (polled by the generation: one atomic read when idle).
  ctx.setFreezeSource({[this] { return freezeGeneration(); },
                       [this](doc::TrackId t) {
                         const FreezeStatus s = freezeStatus(t);
                         views::FreezeView v;
                         v.state = s.state == FreezeState::Rendering ? views::FreezeView::State::Rendering
                                   : s.state == FreezeState::Ready   ? views::FreezeView::State::Ready
                                   : s.state == FreezeState::Failed  ? views::FreezeView::State::Failed
                                                                     : views::FreezeView::State::None;
                         v.progress = s.progress;
                         v.error = s.error;
                         v.waiting = s.waiting;
                         return v;
                       },
                       [this](doc::TrackId t) { return frozenSlot(t); }});
  ctx.renders()->setRefresh([this] {  // AF.5: how far a render is; what goes on does so without it (pollSleep)
    if (!parked()) tellRenders();
  });
  tellRenders(true);
  // "Re-enable Automation" and hand-made overrides (T3.15) change which lanes play (T3.17-fix3, M3 review M4).
  observer_ = ctx.observe([this](uint32_t what) {
    if (const std::vector<doc::TrackId>* to = listening(); (what & views::view_change::kKeyboard) != 0 && (to != nullptr ? heard_ != *to : heard_.has_value())) {
      heard_ = to != nullptr ? std::optional(*to) : std::nullopt;
      if (current_ != nullptr && ctx_->doc() == current_) {  // VS.19: as a solo in the mixer (else the edit that ended it does it)
        sleepOnChange();
        if (sourceWatch_ != nullptr) sourceWatch_->onListen();
        applyParams(*current_, false);
      }
    }
    if ((what & views::view_change::kAutomation) != 0 && current_) publishAutomation(*current_);
    if ((what & views::view_change::kSamples) != 0 && current_) {  // T5.4: which samples can play changed
      ++resolution_;
      if (std::exchange(checkSamples_, false))  // BR25: what this link had loaded for the song before
        for (const doc::SampleResolution& r : ctx_->sampleResolutions())
          if (sampleLoadFinished(r.path)) requestLoad(r.path, true);
      publishAudio(*current_);
    }
    // KB.2: the clip view's clip (shown / hidden / another) or the start marker may move a track's live clip.
    if ((what & (views::view_change::kDetailClip | views::view_change::kLayout | views::view_change::kTransport)) != 0)
      followLiveClips();
  });
  if (ctx.doc() != current_) {  // follow the context's document
    const doc::ChangeSet none;
    const doc::StoreEvent e{doc::StoreEventKind::Reset, current_, ctx.doc(), none};
    onDocumentChange(e);
  } else {
    std::shared_ptr<const doc::LoweredProject> low;
    {
      std::lock_guard compileLock(compileMutex_);
      low = lowered_;
    }
    if (low) ctx.setLowering(ctx.docSerial(), current_, std::move(low));  // (the context's document, compiled already)
  }
  std::vector<std::pair<doc::WireId, std::string>> errors;  // WI.2: the wires the last compile cut
  {
    std::lock_guard lock(cutMutex_);
    for (const auto& [w, c] : cut_) errors.emplace_back(doc::WireId{w}, c.message);
    cutPosted_ = cut_;
  }
  ctx.setWireErrors(std::move(errors));
}

void ProjectLink::detach() {
  observer_ = views::ViewContext::Subscription();
  sub_ = views::ViewContext::Subscription();
  if (ctx_ != nullptr) ctx_->setLoweringProvided(false);
  if (ctx_ != nullptr) ctx_->setBackgroundEdits(false);
  if (ctx_ != nullptr) ctx_->groupResponses().setAskTrack({});  // VS.53
  if (ctx_ != nullptr) ctx_->setFreezeSource({});  // FZ.3
  if (ctx_ != nullptr) {  // AF.5
    ctx_->renders()->setRefresh({});
    ctx_->renders()->set({});
  }
  if (ctx_ != nullptr) ctx_->setUnsavedRecordings({});  // T6.7b
  if (ctx_ != nullptr) ctx_->setPluginStateSaver({});    // VP.4
  if (ctx_ != nullptr) ctx_->setPluginStatePruner({});   // AU.2
  if (ctx_ != nullptr) ctx_->setPluginStateCapture({});  // VP.4b
  if (ctx_ != nullptr) ctx_->setPluginStateHooks({}, {});  // VP.7
  if (ctx_ != nullptr) ctx_->setPluginProblem({});       // VP.4b
  pluginLate_.clear();  // BR25: who was to take them in is that context
  pluginLateAt_.clear();
  pluginProgress_.clear();  // BIGSET-1
  statusBefore_ = {};
  ctx_ = nullptr;
}

// ---- VP.4: plugins ------------------------------------------------------------------------------------------------

bool ProjectLink::pumpPlugins() {  // UI thread
  (void)pluginMain_.drain();  // VP.4b: an offline render's plugin calls
  if (!plugins_) return false;
  // BIGSET-1: a parked project's plugins wait: the load would hold the window for something nobody sees named.
  const bool create = current_ != nullptr && !(cfg_.announcePlugins && parked());
  PluginPool::PumpResult r = plugins_->pump(create ? current_.get() : nullptr);
  showPluginProgress(r.loading);
  if (r.wake && engine_ != nullptr) engine_->wake();  // BR22.M
  bool changed = false;
  if (r.relower) {  // a latency changed: a new lowering (the atom's const) and PDC plan
    requestCompile();
    changed = true;
  } else if (r.arrived) {  // BR.S: a deferred device's instance: a lowering that names its slot
    requestPluginCompile();
    changed = true;
  }
  tellRefusedStates();
  if (freeze_ && !r.stateMoved.empty()) freeze_->pluginsChanged(r.stateMoved);  // AF.0: their frozen tracks' keys
  if (sourceWatch_ != nullptr && !r.stateMoved.empty()) sourceWatch_->onPlugins(r.stateMoved);  // VS.1
  if (sourceWatch_ != nullptr && r.made.valid()) sourceWatch_->onPluginMade(r.made);  // VS.54: (its compile is asked for)
  if (r.stateDirty && ctx_ != nullptr) ctx_->pluginStateChanged();  // AU.2: a save / autosave has something to keep
  doc::DocumentStore* store = ctx_ != nullptr ? &ctx_->store() : recordStore_;
  if (store == nullptr) return changed;
  // VP.13a (review M4): values that changed inside the plugin (its own preset browser, a state it loaded) are read
  // again for the exposed params and written into the document without an undo step (amendPluginValues), so the panel
  // shows them and a reload does not put the old values over the plugin's restored state.
  for (const doc::DeviceId id : r.paramsChanged) {
    const doc::Device* d = doc::findDevice(*store->current(), id).device;
    plugins::HostedPlugin* h = plugins_->find(id);
    if (d == nullptr || !d->plugin || h == nullptr || h->instance() == nullptr) continue;
    std::vector<doc::DeviceValue> now;
    for (const doc::DeviceValue& v : d->params)
      if (const auto pid = doc::pluginParamId(v.name)) {
        const double x = std::clamp(h->instance()->getParam(*pid), 0.0, 1.0);
        // BR25: not the param that is being dragged: the plugin may not have heard its last value yet, and what is written
        // here Esc and Undo do not take back.
        if (x != v.value && !store->gestureChanged(doc::ParamRef::device(id, v.name))) now.push_back(doc::DeviceValue{v.name, x});
      }
    if (now.empty()) continue;
    store->amendPluginValues(id, d->patch, now);
    changed = true;
  }
  for (const PluginPool::Edit& r1 : r.edits) {
    if (r1.kind == plugins::ParamEdit::Kind::Output) continue;  // the processor's own value (the pool told the controller)
    PluginEdit e{r1.device, r1.param, r1.value, r1.kind, {}};
    const bool late = ctx_ != nullptr && (store->inGesture() || !pluginLate_.empty()) && !store->gestureChanged(e.device);
    if (late) keepPluginEdit(std::move(e));
    else changed |= takePluginEdit(*store, e);
  }
  return changed;
}

bool ProjectLink::takePluginEdit(doc::DocumentStore& store, const PluginEdit& e) {
  switch (e.kind) {
    case plugins::ParamEdit::Kind::Begin:  // one undo step per gesture (Q?-VP-e)
      ++pluginGesture_;
      // PB.7: the last touched param (the track's automation follows it); with Configure on, it joins the strip.
      pluginOpenGesture_ = {e.device.value, e.param};
      if (ctx_ != nullptr) ctx_->pluginParamTouched(e.device, e.param);
      return false;
    case plugins::ParamEdit::Kind::End:
      ++pluginGesture_;
      pluginOpenGesture_ = {0, 0};
      return false;
    case plugins::ParamEdit::Kind::Output: return false;
    case plugins::ParamEdit::Kind::Value: break;
  }
  const doc::Device* d = doc::findDevice(*store.current(), e.device).device;
  if (d == nullptr || !d->plugin || d->plugin->param(e.param) == nullptr) return false;
  // PB.7: a value outside a gesture on it (a plugin that sends none) touches the param too.
  if (ctx_ != nullptr && pluginOpenGesture_ != std::pair<uint32_t, uint32_t>{e.device.value, e.param})
    ctx_->pluginParamTouched(e.device, e.param);
  pluginEditsIn_ = true;  // BIGSET-1: the plugin's own edit, no user's (also one kept until a gesture's end)
  const bool ok = store
      .dispatchCoalescing(doc::SetDeviceParam{e.device, doc::pluginParamName(e.param), std::clamp(e.value, 0.0, 1.0)},
                          0x5650340000000000ull | (pluginGesture_ & 0xFFFFFFFFFFull))
      .ok();
  pluginEditsIn_ = false;
  return ok;
}

namespace {
std::optional<double> songValue(const doc::Project& p, doc::DeviceId device, uint32_t param) {
  const doc::Device* d = doc::findDevice(p, device).device;
  const doc::DeviceValue* v = d != nullptr ? d->param(doc::pluginParamName(param)) : nullptr;
  return v != nullptr ? std::optional<double>(v->value) : std::nullopt;
}
}  // namespace

void ProjectLink::keepPluginEdit(PluginEdit e) {
  if (e.kind == plugins::ParamEdit::Kind::Value) e.was = songValue(*ctx_->doc(), e.device, e.param);
  size_t& at = pluginLateAt_[uint64_t{e.device.value} << 32 | e.param].at(static_cast<size_t>(e.kind));
  if (at != 0) {
    pluginLate_[at - 1] = std::move(e);
    return;
  }
  const bool first = pluginLate_.empty();
  pluginLate_.push_back(std::move(e));
  at = pluginLate_.size();
  if (first)
    (void)ctx_->applyFromBackground([alive = std::weak_ptr<int>(alive_), this] {
      if (!alive.expired()) takeLatePluginEdits();
    });
}

void ProjectLink::takeLatePluginEdits() {
  std::vector<PluginEdit> late = std::exchange(pluginLate_, {});
  pluginLateAt_.clear();
  if (ctx_ == nullptr) return;
  // What the gesture made of a param after the plugin had said its value is newer, and the plugin has been told.
  std::erase_if(late, [&](const PluginEdit& e) {
    return e.kind == plugins::ParamEdit::Kind::Value && songValue(*ctx_->doc(), e.device, e.param) != e.was;
  });
  for (const PluginEdit& e : late) (void)takePluginEdit(ctx_->store(), e);
}

void ProjectLink::tellRefusedStates() {
  if (ctx_ == nullptr || plugins_->pendingCount() != 0) return;  // (all of a load in one message)
  std::vector<std::string> names = plugins_->takeRefused();
  if (names.empty()) return;
  const size_t n = names.size();
  std::sort(names.begin(), names.end());
  names.erase(std::unique(names.begin(), names.end()), names.end());
  std::string text = std::to_string(n) + (n == 1 ? " plugin" : " plugins") + " did not accept the saved settings and " +
                     (n == 1 ? "plays" : "play") + " with defaults (the saved ones are kept): ";
  constexpr size_t kNamed = 6;  // (the F12 report lists every device)
  for (size_t i = 0; i < std::min(names.size(), kNamed); ++i) text += (i == 0 ? "" : ", ") + names[i];
  if (names.size() > kNamed) text += " and " + std::to_string(names.size() - kNamed) + " more";
  ctx_->setStatus(std::move(text));
}

void ProjectLink::showPluginProgress(const std::string& text) {
  if (ctx_ == nullptr) return;
  if (!text.empty()) {
    if (pluginProgress_.empty() || ctx_->status() != pluginProgress_) statusBefore_ = {ctx_->status(), ctx_->statusAction()};
    pluginProgress_ = text;
    ctx_->setStatus(text);
  } else if (!pluginProgress_.empty() && plugins_->pendingCount() == 0) {  // the last one is there: what stood there before
    if (ctx_->status() == pluginProgress_) ctx_->setStatus(statusBefore_.first, statusBefore_.second);
    pluginProgress_.clear();
    statusBefore_ = {};
  }
}

Result<std::vector<std::pair<doc::DeviceId, std::string>>> ProjectLink::savePluginStates(const std::string& dir) {
  if (!plugins_) return std::vector<std::pair<doc::DeviceId, std::string>>{};
  // PB.8: a pending device's state is the blob it will be created from, read from the folder the project had (a Save
  // As: the pool looks in the new one once the save is complete, attach's pruner).
  return writePluginStates(dir, plugins_->captureStates());
}

// ---- Slots ------------------------------------------------------------------------------------------------------

std::string ProjectLink::paramSlotKey(const doc::Project& p, const std::string& key) const {
  if (!key.starts_with("tuning:")) return key;
  const doc::TuningSlot* ts = doc::findTuning(p, doc::TuningId{static_cast<uint32_t>(std::strtoul(key.c_str() + 7, nullptr, 10))});
  if (ts == nullptr) return key;
  std::lock_guard lock(mutex_);
  const EntryPtr* e = tuningEntry(ts->id, ts->def);
  return e != nullptr ? key + "#t" + std::to_string((*e)->slot) : key;  // no table: static pitches, one slot
}

uint32_t ProjectLink::paramSlotIfAny(const std::string& key) const {
  std::lock_guard lock(mutex_);
  const auto it = paramSlots_.find(key);
  return it != paramSlots_.end() ? it->second : kNone;
}

uint32_t ProjectLink::slotForParam(const std::string& key) {
  std::lock_guard lock(mutex_);
  return slotForParamLocked(key);
}

uint32_t ProjectLink::slotForParamLocked(const std::string& key) {
  if (auto it = paramSlots_.find(key); it != paramSlots_.end()) return it->second;
  const uint32_t s = newParamSlotLocked();
  if (s != kNone) {
    paramSlots_.emplace(key, s);
  } else if (!paramsExhausted_) {
    paramsExhausted_ = true;  // reported by the UI thread (applyParams)
    setError("Playback: more than " + std::to_string(kMaxProjectParams) + " params; the rest play their defaults");
  }
  stats_.paramSlots = static_cast<uint32_t>(paramSlots_.size());
  stats_.paramCapacity = paramCapacity_;
  return s;
}

uint32_t ProjectLink::newParamSlotLocked() {
  if (nextParam_ < paramCapacity_) return nextParam_++;
  for (std::vector<uint32_t>* v : {&freeParams_, &spareParams_})  // a removed key's slot (the least recently freed)
    if (!v->empty()) {
      const uint32_t s = v->front();
      v->erase(v->begin());
      return s;
    }
  if (paramCapacity_ >= kMaxProjectParams) return kNone;
  // M4 review M4: every slot in use: double the engine's param block (the audio thread adopts it, values copied;
  // a unit linking the new slots is published after this, so it never reads past the block).
  paramCapacity_ = std::min(paramCapacity_ * 2, kMaxProjectParams);
  if (engine::ProjectProgram* program = engine_ ? engine_->program() : nullptr) program->reserveProjectParams(paramCapacity_);
  return nextParam_++;
}

// ---- VS.49: slots of a graph's own (project_link.h) ----

namespace {
bool sameLane(const doc::AutomationLane& a, const doc::AutomationLane& b) { return &a == &b || (a.param == b.param && a.points == b.points); }
constexpr size_t kMostOldSlots = 8192;  // beyond them an edit writes in place
constexpr double kSwapSeconds = 0.1;    // longer than any crossfade (engine::kMaxFadeMs): what fades out reads its slots until its end

// An edit that asks for a compile and changed nothing but the curves of knobs: the circuit is mostly the same one, and nothing is compiled. With a
// slot of its own for the value it would be, at every step of a curve that is dragged. The value is told as a turned knob's, and glides.
bool curvesOnly(const doc::StoreEvent& e) {
  const doc::ChangeSet& c = e.changes;
  if (e.before == nullptr || c.devices.empty() || !c.wires.empty() || !c.params.empty() || !c.lanes.empty() || (c.flags & ~doc::kChangeMeta) != doc::kChangeStructural) return false;
  return std::all_of(c.devices.begin(), c.devices.end(), [&](doc::DeviceId id) {
    const doc::Device *a = doc::findDevice(*e.before, id).device, *b = doc::findDevice(*e.after, id).device;
    if (a == nullptr || b == nullptr || a->curves == b->curves) return false;
    doc::Device with = *a;
    with.curves = b->curves;
    return with == *b;
  });
}
}  // namespace

uint32_t ProjectLink::splitSlot(const std::string& key, uint32_t s, const ToldLane* was, const doc::AutomationLane* lane, float value) {
  uint32_t to = s;  // (in place)
  {
    std::lock_guard lock(mutex_);
    size_t at = oldSlots_.size();  // what the param had before s — or s itself, where the last document read no such param
    for (size_t i = 0; i < oldSlots_.size(); ++i)
      if (oldSlots_[i].now == s && (at == oldSlots_.size() || oldSlots_[i].until > oldSlots_[at].until)) at = i;
    OldSlot* before = at < oldSlots_.size() ? &oldSlots_[at] : nullptr;
    const auto same = [&](const OldSlot& o) {
      return lane != nullptr ? o.lane.lane != nullptr && sameLane(*o.lane.lane, *lane) : o.lane.lane == nullptr && written_[o.slot] == value;
    };
    const auto pass = [&](uint32_t n) {  // the param has slot n from here on
      for (OldSlot& o : oldSlots_)
        if (o.now == s) o.now = n;
      paramSlots_[key] = to = n;
    };
    const auto other = [&] {
      if (oldSlots_.size() >= kMostOldSlots) return kNone;
      if (spareParams_.empty()) return newParamSlotLocked();
      const uint32_t n = spareParams_.back();
      spareParams_.pop_back();
      return n;
    };
    if (before != nullptr && before->slot == s) {
      if (same(*before)) oldSlots_.erase(oldSlots_.begin() + static_cast<std::ptrdiff_t>(at));  // it is back
      else if (const uint32_t n = other(); n != kNone) pass(n);
    } else if (before != nullptr && before->until > taken_) {  // no graph was made for s, and none will be
      if (same(*before)) {
        const uint32_t n = before->slot;
        oldSlots_.erase(oldSlots_.begin() + static_cast<std::ptrdiff_t>(at));
        pass(n);
        spareParams_.push_back(s);
      }
    } else if (was != nullptr || !std::isnan(written_[s])) {  // (else it was told nothing: nothing to keep)
      if (const uint32_t n = other(); n != kNone) {
        const uint64_t since = before != nullptr ? before->until : 0;
        pass(n);
        oldSlots_.push_back({s, n, since, asks_ + 1, was != nullptr ? *was : ToldLane{}, 0.0});
      }
    }
    if (to != s) {
      if (to >= paramShift_.size() && s < paramShift_.size()) paramShift_.resize(to + 1, 0);
      if (to < paramShift_.size()) paramShift_[to] = s < paramShift_.size() ? paramShift_[s] : 0;  // (until the compile says what it is)
    }
  }
  coverSlot(to);
  if (to != s) {
    if (automated_[s]) written_[s] = std::numeric_limits<float>::quiet_NaN();  // (what stands in the engine is the lane's)
    automated_[s] = 0;
    paramRead_.resize(automated_.size(), 0);
    paramRead_[to] = std::exchange(paramRead_[s], uint8_t{0});
    if (s < laneRuns_.size() && laneRuns_[s] != 0) {  // (its lane plays: the new one has a place before those that never did)
      if (to >= laneRuns_.size()) laneRuns_.resize(to + 1, 0);
      laneRuns_[to] = 1;
    }
  } else if (automated_[s] && lane == nullptr) {
    written_[s] = std::numeric_limits<float>::quiet_NaN();
  }
  automated_[to] = lane != nullptr ? 1 : 0;
  return to;
}

void ProjectLink::splitLanes(const doc::Project& p) {
  splitting_ = true;
  {
    std::lock_guard lock(mutex_);
    editing_ = true;
  }
  std::unordered_map<uint32_t, const ToldLane*> told;
  told.reserve(told_.size());
  for (const ToldLane& t : told_)
    if (t.splits) told.emplace(t.slot, &t);
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    for (const doc::LanePtr& lane : t.lanes) {
      const std::string key = playedLane(p, *lane);
      const uint32_t s = splitsSlots(key) ? paramSlotIfAny(key) : kNone;
      if (s == kNone) continue;  // (no graph reads it yet)
      const auto it = told.find(s);
      const ToldLane* was = it != told.end() ? it->second : nullptr;
      if (was != nullptr) told.erase(it);
      if (was != nullptr && sameLane(*was->lane, *lane)) continue;
      coverSlot(s);
      (void)splitSlot(key, s, was, lane.get(), 0.0f);
    }
  });
  if (told.empty()) return;
  std::lock_guard lock(mutex_);
  for (const auto& [s, was] : told) {  // the lanes that went: they play on in their slots
    uint64_t since = 0;
    for (const OldSlot& o : oldSlots_)
      if (o.now == s) since = std::max(since, o.until);
    if (since <= taken_ && oldSlots_.size() < kMostOldSlots) oldSlots_.push_back({s, s, since, asks_ + 1, *was, 0.0});
    automated_[s] = 0;
    written_[s] = std::numeric_limits<float>::quiet_NaN();
  }
}

std::vector<engine::Engine::ParamWrite> ProjectLink::olderWrites(uint32_t s, float value, bool* any) {
  std::vector<engine::Engine::ParamWrite> out;
  if (oldSlots_.empty()) return out;
  std::lock_guard lock(mutex_);
  for (OldSlot& o : oldSlots_) {
    if (o.now != s || o.slot == s) continue;
    if (any != nullptr) *any = true;
    if (o.lane.lane != nullptr) {  // its lane plays on, unless the graph it waits for does not come
      if (pending_ || busy_ || !compileBroken_.load(std::memory_order_acquire)) continue;
      o.lane = {};
      laneMissing_ = true;  // (trimLanes takes it out; publishAutomation writes the value then)
      written_[o.slot] = std::numeric_limits<float>::quiet_NaN();
    } else if (written_[o.slot] != value) {
      out.push_back({o.slot, value});
    }
  }
  return out;
}

bool ProjectLink::followSlot(uint32_t s, float value) {
  bool any = false;
  for (const engine::Engine::ParamWrite& w : olderWrites(s, value, &any))
    written_[w.index] = engine_->setParam(w.index, w.value) ? w.value : std::numeric_limits<float>::quiet_NaN();
  return any;
}

bool ProjectLink::dropOldSlots(uint64_t landed) {
  if (oldSlots_.empty()) return false;
  const double now = nowSeconds();
  bool lanes = false;
  std::lock_guard lock(mutex_);
  const uint64_t worked = compiled_.load(std::memory_order_acquire), heard = std::max(worked, refused_.load(std::memory_order_acquire));
  std::erase_if(oldSlots_, [&](OldSlot& o) {
    // What plays is of `landed` or later; or none was ever made for it: the compiles it is for failed before a unit got its image, or did
    // not begin. (One that was refused in the middle did give some units theirs: they play it until a later compile has landed.)
    const bool over = o.until <= landed || (o.since > heard && o.until <= taken_ + 1 && !busy_);
    if (!over) return false;
    if (o.over == 0.0) o.over = now;
    if (now - o.over < kSwapSeconds) return false;
    lanes = lanes || o.lane.lane != nullptr;
    if (o.slot == o.now) return true;  // (still its param's)
    written_[o.slot] = std::numeric_limits<float>::quiet_NaN();  // whoever has it next writes his value
    spareParams_.push_back(o.slot);
    return true;
  });
  return lanes;
}

void ProjectLink::clearOldSlots() {
  std::lock_guard lock(mutex_);
  for (const OldSlot& o : oldSlots_)
    if (o.slot != o.now) {
      written_[o.slot] = std::numeric_limits<float>::quiet_NaN();
      freeParams_.push_back(o.slot);
    }
  oldSlots_.clear();
}

std::vector<uint32_t> ProjectLink::slotsForParams(std::span<const std::string> keys, uint64_t ask) {
  std::vector<uint32_t> out;
  out.reserve(keys.size());
  std::unordered_map<uint32_t, const OldSlot*> older;  // a param's slot now → the one it had for `ask`
  std::lock_guard lock(mutex_);
  for (const OldSlot& o : oldSlots_) {
    if (o.until <= ask || o.slot == o.now || o.now == kNone) continue;
    const OldSlot*& at = older[o.now];
    if (at == nullptr || o.until < at->until) at = &o;
  }
  for (const std::string& key : keys) {
    const uint32_t s = slotForParamLocked(key);
    const auto it = older.find(s);
    out.push_back(it != older.end() ? it->second->slot : s);
  }
  return out;
}

// BR22.M: the event and param slots nothing uses any more: those of tracks, tunings, devices and wires that are neither
// in `compiled` (the project a compile has just published) nor in the newest document. Only then: an undo that comes
// before the deletion's compile finds its slots, and a unit that still runs never shares one with a new track.
void ProjectLink::freeDeadSlotsLocked(const doc::Project* compiled) {  // mutex_ held
  if (!metaDoc_) return;
  std::vector<uint32_t> tracks, tunings, devices, wires;
  auto add = [&](const doc::Project& p) {
    doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) { tracks.push_back(t.id.value); });
    for (const doc::TuningSlotPtr& t : *p.tunings) tunings.push_back(t->id.value);  // "tuning:<id>:<name>"
    doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track&) { devices.push_back(d.id.value); });  // T4.1: "dev<id>:<name>"
    for (const doc::Wire& w : doc::wiresOf(p)) wires.push_back(w.id.value);  // T4.7: "wire<id>:amount"
  };
  add(*metaDoc_);
  if (compiled != nullptr && compiled != metaDoc_.get()) add(*compiled);
  for (std::vector<uint32_t>* v : {&tracks, &tunings, &devices, &wires}) std::sort(v->begin(), v->end());
  auto in = [](const std::vector<uint32_t>& v, uint32_t id) { return std::binary_search(v.begin(), v.end(), id); };
  for (auto it = trackSlots_.begin(); it != trackSlots_.end();)
    if ((it->first & kFrozenSlotKey) == 0 && !in(tracks, it->first)) {  // FZ.2: render slots are freed by their own path
      freeSlots_.push_back(it->second);
      it = trackSlots_.erase(it);
    } else {
      ++it;
    }
  for (auto it = paramSlots_.begin(); it != paramSlots_.end();) {
    const bool tuningKey = it->first.starts_with("tuning:");
    const bool deviceKey = it->first.starts_with("dev");
    const bool wireKey = it->first.starts_with("wire");
    const uint32_t id =
        static_cast<uint32_t>(std::strtoul(it->first.c_str() + (tuningKey ? 7 : deviceKey ? 3 : wireKey ? 4 : 0), nullptr, 10));
    if (in(tuningKey ? tunings : deviceKey ? devices : wireKey ? wires : tracks, id)) {
      ++it;
      continue;
    }
    bool old = false;  // VS.49: a graph may still read it (dropOldSlots gives it back)
    for (OldSlot& o : oldSlots_)
      if (o.now == it->second) old = old || o.slot == o.now, o.now = kNone;
    if (!old) freeParams_.push_back(it->second);  // (written_ keeps the value: it is what the engine's param holds)
    it = paramSlots_.erase(it);
  }
}

std::optional<uint32_t> ProjectLink::eventSlotOf(doc::TrackId id) const {  // AP.7
  std::lock_guard lock(mutex_);
  if (auto it = trackSlots_.find(id.value); it != trackSlots_.end()) return it->second;
  return std::nullopt;
}

uint32_t ProjectLink::slotForTrack(doc::TrackId id) {
  std::lock_guard lock(mutex_);
  if (auto it = trackSlots_.find(id.value); it != trackSlots_.end()) return it->second;
  uint32_t s = kNone;
  if (nextSlot_ >= kEventSlots && freeSlots_.empty()) freeDeadSlotsLocked(nullptr);  // (before a compile lets them go)
  if (nextSlot_ < kEventSlots) {
    s = nextSlot_++;
  } else if (!freeSlots_.empty()) {
    s = freeSlots_.front();  // the least recently freed: a removed track's unit has long stopped
    freeSlots_.erase(freeSlots_.begin());
  }
  if (s != kNone) trackSlots_.emplace(id.value, s);
  return s;
}

uint32_t ProjectLink::paramSlot(const std::string& key) const {
  const std::string k = current_ ? paramSlotKey(*current_, key) : key;  // L4: a tuning param's slot of the current table
  std::lock_guard lock(mutex_);
  auto it = paramSlots_.find(k);
  return it == paramSlots_.end() ? kNone : it->second;
}

uint32_t ProjectLink::eventSlot(doc::TrackId track) const {
  std::lock_guard lock(mutex_);
  auto it = trackSlots_.find(track.value);
  return it == trackSlots_.end() ? kNone : it->second;
}

// ---- Document changes (UI thread) -------------------------------------------------------------------------------

void ProjectLink::coverSlot(uint32_t s) {  // UI thread
  if (s < written_.size()) return;
  uint32_t capacity = 0;
  {
    std::lock_guard lock(mutex_);
    capacity = std::max(paramCapacity_, s + 1);
  }
  written_.resize(capacity, std::numeric_limits<float>::quiet_NaN());
  automated_.resize(capacity, 0);
  // M4: a burst of every slot's value (applyParams(forceAll)) must fit the ring, as at 16384.
  if (engine_->paramRingCapacity() < capacity) engine_->growParamRing(capacity);
}

bool ProjectLink::writeParam(uint32_t s, float value) {  // UI thread
  coverSlot(s);
  if (automated_[s] || written_[s] == value) return true;
  if (engine_->setParam(s, value)) {
    written_[s] = value;
    ++stats_.paramWrites;
    followSlot(s, value);  // VS.49
    return true;
  }
  written_[s] = std::numeric_limits<float>::quiet_NaN();  // ring full: retried at the next change
  return false;
}

void ProjectLink::applyParams(const doc::Project& p, bool forceAll) {
  if (paramsExhausted_ && !paramsReported_ && ctx_ != nullptr) {  // M4: the hard limit (2^24 params)
    paramsReported_ = true;
    ctx_->setStatus(lastError());
  }
  // FD.5: the params of the project AS COMPILED — without the cut wires (WI.2). A cut cable into a control leaves that
  // control undriven in the patch (its runtime param is the curve's value, not the knob position a driven one reads):
  // a Spread's cable refused at a Delay Tap's Time must leave the Tap at its own time.
  doc::Project compiled;
  const doc::Project* q = &p;
  {
    std::lock_guard lock(cutMutex_);
    if (!cut_.empty()) {
      doc::WireList rest = doc::wiresOf(p).without([&](const doc::Wire& w) { return cut_.count(w.id.value) != 0; });
      if (rest.size() != doc::wiresOf(p).size()) {
        compiled = p;
        compiled.wires = rest.empty() ? nullptr : std::make_shared<const doc::WireList>(std::move(rest));
        q = &compiled;
      }
    }
  }
  // VS.27: while the plan stays the same one only numbers of the mixers and tunings have changed (doc::CablePlan::serves) since every
  // param was written: theirs are all there is to write.
  // OPT H1: a note, a name, a knob or a depth makes no new plan here either: the last one still has the nodes, and the engine what their
  // blocks and cables say (paramsTold_). It may have gone with who kept it: then the newest one, which says the same.
  std::shared_ptr<const doc::CablePlan> plan = !forceAll && paramsTold_ ? paramsPlan_.lock() : nullptr;
  if (plan == nullptr) plan = cablePlan(*q);
  const bool liveOnly = !forceAll && paramsTold_;
  const std::vector<doc::LoweredParam> params = liveOnly ? plan->liveParams(*q, listening()) : plan->params(*q, listening());
  bool all = true;  // every one of them reached the engine
  if (!liveOnly) {
    ++stats_.fullParamPasses;
    wirePolarity_.clear();  // MD.5: every cable's scale and offset are written below (a source's range may have changed)
    drivenKeys_.clear();  // GU.1: the controls whose knob position the patches read (applyDeviceParams)
    for (const doc::LoweredParam& lp : params)
      if (lp.position) drivenKeys_.insert(lp.key.substr(0, lp.key.size() - doc::kPositionKeySuffix.size()));
  }
  // M4: a burst of every value (a Reset, a new engine) must fit the ring before the audio thread drains it (at init it
  // does not run at all), duplicate keys included: room for this whole pass and some.
  if (forceAll && engine_->paramRingCapacity() < params.size() + 1024)
    engine_->growParamRing(static_cast<uint32_t>(params.size() + 1024));
  if (!liveOnly) paramRead_.assign(automated_.size(), 0);  // CP.8 (else the blocks' params are read as before)
  for (const doc::LoweredParam& lp : params) {
    uint32_t s = slotForParam(paramSlotKey(p, lp.key));  // L4: a tuning param per table slot
    if (s == kNone) continue;
    coverSlot(s);
    if (splitting_ && !automated_[s] && written_[s] != lp.value && splitsSlots(lp.key)) s = splitSlot(lp.key, s, nullptr, nullptr, lp.value);  // VS.49
    paramRead_.resize(automated_.size(), 0);
    paramRead_[s] = 1;
    laneMissing_ |= automated_[s] && (s >= laneRuns_.size() || laneRuns_[s] == 0);
    if (automated_[s]) continue;  // automation owns an automated param
    if (!forceAll && written_[s] == lp.value) continue;
    if (tablesMoved_ && lp.key.starts_with("tuning:")) {  // with its new table (publishSequences)
      written_[s] = lp.value;  // (once, however many tracks follow the tuning)
      movedParams_.push_back({s, lp.value});
      continue;
    }
    const bool told = written_[s] != lp.value;
    if (engine_->setParam(s, lp.value)) {
      written_[s] = lp.value;
      ++stats_.paramWrites;
      if (told && !splitting_) followSlot(s, lp.value);  // VS.49
    } else {
      written_[s] = std::numeric_limits<float>::quiet_NaN();  // ring full: retried at the next change
      all = false;
    }
  }
  paramsPlan_ = plan;
  paramsTold_ = all;  // (else the next change goes through all of them)
}

std::shared_ptr<const doc::CablePlan> ProjectLink::cablePlan(const doc::Project& p) {
  if (ctx_ != nullptr && ctx_->doc().get() == &p && ctx_->deviceLibrary() == devices_.get()) return ctx_->cablePlan();
  return cablePlans_.of(p, *devices_);  // (without views, or without the cables that were cut)
}

std::shared_ptr<const doc::TrackEqs> ProjectLink::trackEqs(const doc::Project& p, doc::TrackId track) const {
  return ctx_ != nullptr ? ctx_->trackEqs(p, track) : std::make_shared<const doc::TrackEqs>(doc::trackEqs(p, track));
}

void ProjectLink::applyDeviceParams(const doc::Project& p, std::span<const doc::ParamRef> params) {
  // OPT H1: whether what is written here is all that a full pass would write (doc::paramsStayBut has looked at the edit). In doubt it is
  // not: the next change of a mixer then goes through all params, as it does after a ring that was full.
  bool exact = true;
  for (const doc::ParamRef& ref : params) {
    if (ref.kind == doc::ParamKind::WireAmount) {  // T4.7; MD.1: a depth or a polarity (the normalisation follows)
      const doc::Wire* w = doc::findWire(p, doc::WireId{ref.owner});
      if (w == nullptr) {
        exact = false;
        continue;
      }
      // MD.5: the slots this compile's params took (applyParams) — none for a cable that has no depth params (a Raw
      // one, one into an input): nothing is allocated for it here.
      const std::string key = "wire" + std::to_string(ref.owner);
      if (const uint32_t s = paramSlotIfAny(key + ":amount"); s != kNone) exact &= writeParam(s, static_cast<float>(w->amount));
      // A depth drag changes the amount only: the normalisation (the source's declared range: a walk of the document)
      // is worked out again when the polarity changed — and its scale and offset then reach the engine TOGETHER (one
      // audio block: one at a time they could straddle a block, a jump of up to the depth).
      const auto seen = wirePolarity_.find(ref.owner);
      if (seen != wirePolarity_.end() && seen->second == w->bipolar) continue;
      wirePolarity_[ref.owner] = w->bipolar;
      const uint32_t ks = paramSlotIfAny(key + ":scale"), cs = paramSlotIfAny(key + ":offset");
      if (ks == kNone || cs == kNone) continue;
      const doc::DepthMap m = doc::depthMap(doc::declaredRange(p, *w), w->bipolar);
      coverSlot(ks);
      coverSlot(cs);
      const float kv = static_cast<float>(m.scale), cv = static_cast<float>(m.offset);
      if (automated_[ks] || automated_[cs] || (written_[ks] == kv && written_[cs] == cv)) continue;
      exact = false;  // (another normalisation than the last full pass wrote)
      std::vector<engine::Engine::ParamWrite> pair = {{ks, kv}, {cs, cv}};
      for (const engine::Engine::ParamWrite& k : {pair[0], pair[1]})  // VS.49: an older graph may have one of the two or both in slots of its own
        for (const engine::Engine::ParamWrite& o : olderWrites(k.index, k.value)) pair.push_back(o);
      if (engine_->setParams(pair)) {
        for (const engine::Engine::ParamWrite& k : pair) written_[k.index] = k.value;
        stats_.paramWrites += 2;
      } else {  // ring full: retried at the next change
        for (const engine::Engine::ParamWrite& k : pair) written_[k.index] = std::numeric_limits<float>::quiet_NaN();
        wirePolarity_.erase(ref.owner);
      }
      continue;
    }
    // TMM.3: a param of a nested meta module ("dev<id>:<path>.<name>"): one write.
    if (ref.kind == doc::ParamKind::MetaParam) {
      exact = false;
      const doc::DeviceLoc d = doc::findDevice(p, doc::DeviceId{ref.owner});
      if (d.device == nullptr || !d.device->meta) continue;
      for (const doc::MetaEntry& e : *d.device->meta) {
        const meta::Type* t = meta::findType(e.instance.type);
        if (t == nullptr || e.path.empty()) continue;
        for (size_t i = 0; i < t->params.size(); ++i)
          if (doc::ParamRef::metaParam(d.device->id, e.path, t->params[i].name).target == ref.target)
            writeLinked(doc::metaParamKey(d.device->id, e.path, t->params[i].name),
                        static_cast<float>(doc::metaParamValue(*d.device, e.path, *t, i)));
      }
      continue;
    }
    bool wrote = false;
    const doc::DeviceLoc d = doc::findDevice(p, doc::DeviceId{ref.owner});
    const graph::Patch* callee = d.device != nullptr ? devices_->patchOf(*d.device) : nullptr;
    if (callee == nullptr) {  // bypassed (missing): nothing reads it
      exact = false;
      continue;
    }
    for (graph::NodeIndex v = 0; v < callee->nodeCount(); ++v) {
      if (callee->node(v).kind != graph::NodeKind::Param) continue;
      std::string name = callee->nodeName(v);
      if (doc::deviceParamHash(name) != ref.target) {
        // FD.10 / FD.11 (lanes.h "Lane tabs"): a lane offset of the param ("value__l3"): its own runtime param (a position).
        // FD.12: so is each end of its spread ("value__sp_lo" / "value__sp_hi").
        if (name != doc::kValueParam) continue;
        bool lane = false;
        for (uint32_t i = 0; i < doc::kMaxLaneTabs && !lane; ++i)
          if (std::string ln = doc::laneParamName(name, i); doc::deviceParamHash(ln) == ref.target) {
            name = std::move(ln);
            lane = true;
          }
        for (const doc::LaneSpreadPart part : {doc::LaneSpreadPart::Lo, doc::LaneSpreadPart::Hi})
          if (std::string ln = doc::laneSpreadParamName(name, part); !lane && doc::deviceParamHash(ln) == ref.target) {
            name = std::move(ln);
            lane = true;
          }
        if (!lane) continue;
        exact = false;
      }
      // GU.1: a driven control's knob position (its curve atom maps it; a curve edit of the same class publishes the
      // new curve into its slot: no compile), else its value — the curve at the position, evaluated here.
      const graph::ParamDecl& decl = callee->paramDecl(v);
      const std::string key = "dev" + std::to_string(ref.owner) + ":" + name;
      if (drivenKeys_.count(key) != 0) {
        const uint32_t s = slotForParam(key + std::string(doc::kPositionKeySuffix));
        wrote = s != kNone && writeParam(s, static_cast<float>(doc::paramPosition(*d.device, name, decl)));
        publishCurve(d.device->id, callee->nodeName(v), doc::controlCurve(*d.device, name, decl));  // (a lane: its control's)
      } else {
        const uint32_t s = slotForParam(key);
        wrote = s != kNone && writeParam(s, static_cast<float>(doc::paramValue(*d.device, name, decl)));
      }
      break;
    }
    exact &= wrote;
  }
  paramsTold_ = paramsTold_ && exact;
}

void ProjectLink::writeLinked(const std::string& key, float value) {
  const uint32_t s = paramSlot(key);  // never allocates: a param the lowered patches do not declare has no slot
  if (s != kNone) (void)writeParam(s, value);
}

void ProjectLink::publishSequences(const doc::Project& p, bool onlyIfChanged) {
  const double publishFrom = nowSeconds();
  struct Timed {
    LinkStats& s;
    double from;
    ~Timed() { s.sequenceMs += (nowSeconds() - from) * 1000.0; }
  } timed{stats_, publishFrom};
  seqTimeline_ = p.timeline.get();
  std::unordered_map<uint32_t, SeqCacheEntry> next;
  next.reserve(seqCache_.size());
  bool changed = false;
  uint32_t withoutSlot = 0;
  std::string firstWithout;
  // T7.16b (review M17): the descriptions live in seqDescs_ by slot (a cached track's is not copied per publish).
  std::vector<uint8_t> used(seqDescs_.size(), 0);
  size_t slots = 0;
  forEachMidi(p, [&](const doc::TrackPath& path, const doc::Track& t) {
    const uint32_t slot = slotForTrack(t.id);
    if (slot == kNone) {
      if (withoutSlot++ == 0) firstWithout = t.name;
      return;
    }
    std::vector<EntryPtr> tables;
    std::vector<SeqClipKey> clipKeys;
    std::vector<const void*> key = sequenceKey(p, path, t, &tables, &clipKeys);
    if (seqDescs_.size() <= slot) seqDescs_.resize(slot + 1);
    if (used.size() <= slot) used.resize(slot + 1, 0);
    used[slot] = 1;
    slots = std::max<size_t>(slots, slot + 1);
    SeqCacheEntry e;
    auto it = seqCache_.find(t.id.value);
    SeqCacheEntry* old = it != seqCache_.end() && it->second.slot == slot ? &it->second : nullptr;  // seqDescs_[slot] is its
    if (old != nullptr && old->track == &t && old->key == key) {
      e = std::move(*old);
    } else {
      e.track = &t;
      e.key = std::move(key);
      e.from = current_;
      e.tables = std::move(tables);
      e.slot = slot;
      e.clips = std::move(clipKeys);
      // A clip keeps its description only under the same tuning signals (their node numbers are in every note).
      const bool reuse = old != nullptr && std::ranges::equal(signalPart(old->key), signalPart(e.key));
      changed |= lowerTrack(p, path, t, e.clips, reuse ? std::span<const SeqClipKey>(old->clips) : std::span<const SeqClipKey>(),
                            seqDescs_[slot], old != nullptr);
    }
    next.emplace(t.id.value, std::move(e));
  });
  for (size_t s = 0; s < seqDescs_.size(); ++s)  // slots no track plays now
    if ((s >= used.size() || used[s] == 0) && (seqDescs_[s].id != 0 || !seqDescs_[s].clips.empty())) {
      seqDescs_[s] = {};
      changed = true;
    }
  changed |= next.size() != seqCache_.size();
  seqCache_ = std::move(next);
  stats_.tracksWithoutSlot = withoutSlot;  // M3 review M5: a visible limit, not a silent track
  tellUnplayed(kUnplayedTracks, withoutSlot == 0 ? std::string()
                                                 : tracksNotPlayed(withoutSlot, "MIDI", firstWithout));
  // GR.6: the track grooves' warps (compiled once per section-list change; every slot's ranges set again,
  // cached descriptions included: the ranges name the current pool).
  (void)refreshRegionWarps(p);
  const bool warpsChanged = regionGen_ != seqRegionGen_;  // GR.9: publishAudio may have refreshed them first
  seqRegionGen_ = regionGen_;
  changed |= warpsChanged;
  if (onlyIfChanged && !changed && !tablesMoved_) return;  // e.g. a tuning param that only the tuning nodes follow
  engine::SequenceBuildOptions so;
  so.seed = cfg_.chanceSeed;
  for (size_t s = 0; s < slots; ++s) {
    engine::TrackSequenceDesc& d = seqDescs_[s];
    const bool live = s < used.size() && used[s] != 0;
    d.noteWarp = live ? regionWarps_.notes(doc::TrackId{d.id}) : WarpRange{};
    d.automationWarp = live ? regionWarps_.automation(doc::TrackId{d.id}) : WarpRange{};
    d.barWarp = live ? regionWarps_.notes(doc::TrackId{d.id}, WarpFollow::Bar) : WarpRange{};  // GL.1
    d.beatWarp = live ? regionWarps_.notes(doc::TrackId{d.id}, WarpFollow::Beat) : WarpRange{};
  }
  if (!regionWarps_.empty()) {
    so.warps = regionWarps_.pool();
    so.laneWarps.reserve(regionWarps_.tracks().size());
    for (const doc::RegionWarps::TrackWarps& w : regionWarps_.tracks())  // lanes of tracks the image does not play
      if (w.automation.count != 0) so.laneWarps.push_back({w.track, w.automation});
  }
  {
    // The table of every slot something may read: the document's, and those only an image that still runs reads.
    std::lock_guard lock(mutex_);
    pruneTuningSlots();
    for (uint32_t i = 0; i < kTuningTables; ++i)
      if (const EntryPtr& e = slots_[i].entry) so.tunings.push_back({&slotViews_[i], &e->table.view(), e});
  }
  auto img = engine::SequenceImage::build(std::span<const engine::TrackSequenceDesc>(seqDescs_.data(), slots), so);
  if (!img.ok()) {
    tellRefused(kUnplayedNotes, img.error());
    for (const engine::Engine::ParamWrite& w : movedParams_) written_[w.index] = std::numeric_limits<float>::quiet_NaN();
    if (!movedParams_.empty()) paramsTold_ = false;
    movedParams_.clear();  // (tablesMoved_ stays: the next publish brings the tables, with what applyParams writes again)
    return;
  }
  // The new tables' params right before the tables: one block drains the one and takes the other.
  const bool sent = engine_->setParams(movedParams_);
  for (const engine::Engine::ParamWrite& w : movedParams_)
    written_[w.index] = sent ? w.value : std::numeric_limits<float>::quiet_NaN();  // ring full: retried at the next change
  if (sent) stats_.paramWrites += movedParams_.size();
  else paramsTold_ = false;
  movedParams_.clear();
  tablesMoved_ = false;
  const Status published = engine_->timeline().publishSequence(std::move(img.value()));
  if (published.ok()) ++stats_.sequencePublishes;
  tellRefused(kUnplayedNotes, published);
  engine_->wake();
}

bool ProjectLink::refreshRegionWarps(const doc::Project& p) {
  doc::RegionWarps::Key key = doc::RegionWarps::keyOf(p);  // (one tree walk; nothing without a groove that plays)
  if (key.users.empty()) {
    const bool had = !regionKey_.users.empty();
    if (had) {
      regionWarps_ = {};
      regionKey_ = {};
      ++regionGen_;
    }
    return had;
  }
  if (key == regionKey_) return false;
  regionWarps_ = doc::RegionWarps(key);
  regionKey_ = std::move(key);
  ++stats_.regionCompiles;
  ++regionGen_;
  return true;
}

doc::DeviceLoc ProjectLink::deviceAt(const doc::Project& p, doc::DeviceId id) const {
  return ctx_ != nullptr && ctx_->doc().get() == &p ? ctx_->findDevice(id) : doc::findDevice(p, id);
}

std::string ProjectLink::playedLane(const doc::Project& p, const doc::AutomationLane& lane, const doc::Device** device) const {
  // Overridden by hand (T3.15's "Re-enable Automation"): the document value plays until re-enabled (M4).
  if (lane.points.empty() || (ctx_ != nullptr && ctx_->automationOverridden(lane.param))) return {};
  const doc::Device* d = lane.param.kind == doc::ParamKind::DeviceParam ? deviceAt(p, doc::DeviceId{lane.param.owner}).device : nullptr;
  if (device != nullptr) *device = d;
  return doc::paramKey(d, lane);  // T4.18: a device param's key carries its name (GU.1: "@pos"); "": not lowered (solo is derived into the gates)
}

// CP.8: `landed`: every edit has (trimLanes): what the document does not read, nothing reads.
void ProjectLink::publishAutomation(const doc::Project& p, bool landed) {
  std::vector<engine::AutomationLaneDesc> lanes;
  const std::vector<ToldLane> last = std::exchange(told_, {});  // VS.49
  told_.reserve(last.size());
  // Every consumer but a tuning's node reads the param (one value per block). T4.18: device params, macros, chain volumes / pans and wire
  // amounts are read at block rate like the mixer's (their consumers smooth what moves: `gain` stages, the patches' own smoothing). Values
  // are clamped to the param's range (a device's from its patch: the document does not know it).
  const auto add = [&](const ToldLane& t, const float** tap) {
    engine::AutomationLaneDesc d;
    d.target = t.slot;
    d.tap = tap;
    d.perSample = false;
    d.shiftFrames = t.shift;
    d.warpTrack = t.warpTrack;
    d.points.reserve(t.lane->points.size());
    for (const doc::Breakpoint& b : t.lane->points)
      d.points.push_back({b.tick, static_cast<float>(std::clamp(static_cast<double>(b.value), t.range.min, t.range.max)), b.curve});
    lanes.push_back(std::move(d));
  };
  std::vector<uint32_t> shift;  // T6.2: per param slot, its unit's compensation
  {
    std::lock_guard lock(mutex_);
    shift = paramShift_;
  }
  shiftsChanged_.store(false, std::memory_order_release);
  std::vector<uint32_t> automatedSlots;
  std::vector<uint8_t> runs(automated_.size(), 0);  // CP.8
  laneExtra_ = laneMissing_ = false;
  std::array<uint8_t, kTuningTables> tapped{};  // L18
  std::string inert;  // lanes on a tuning without a signal: nothing follows them (T3.17-fix3, M3 review M3)
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    for (const doc::LanePtr& lane : t.lanes) {
      const doc::Device* device = nullptr;
      const std::string key = playedLane(p, *lane, &device);
      if (key.empty()) continue;
      if (doc::isTuningParamKind(lane->param.kind))
        if (const doc::TuningSlot* ts = doc::findTuning(p, doc::TuningId{lane->param.owner});
            ts != nullptr && !doc::hasTuningSignal(ts->def) && inert.empty())
          inert = ts->name;
      const uint32_t s = slotForParam(paramSlotKey(p, key));  // L4: a tuning param per table
      if (s == kNone) continue;
      automatedSlots.push_back(s);  // (rendered or not: the document's value is not the param's)
      // GR.6: the owner whose groove-region automation warp the lane follows (resolved by the sequence image).
      const doc::TrackId owner = doc::laneWarpOwner(t, *lane);
      told_.push_back({s, lane, device != nullptr ? doc::ParamRange{0.0, 1.0} /* GU.1: knob positions */ : doc::paramRange(lane->param), owner.valid() ? owner.value : engine::kNoWarpTrack,
                       s < shift.size() ? shift[s] : 0u /* T6.2 */, splitsSlots(key)});
      uint32_t table = kTuningTables;
      const float** tap = liveTap(p, lane->param, &table);  // T2.6-fix2: a tuning param drives its node per sample
      if (tap != nullptr && table < kTuningTables) tapped[table] = 1;
      // CP.8: nothing reads it (its track or device is switched off): not rendered, and its motion splits no block.
      const bool read = tap != nullptr || (s < paramRead_.size() && paramRead_[s] != 0);
      if (!read && (landed || s >= laneRuns_.size() || laneRuns_[s] == 0)) continue;
      laneExtra_ |= !read;
      if (s >= runs.size()) runs.resize(s + 1, 0);
      runs[s] = 1;
      add(told_.back(), tap);
    }
  });
  const size_t wanted = lanes.size(), most = cfg_.maxAutomationLanes;
  if (wanted > most) {  // the lanes that play keep playing (and the tunings', which `tapped` names); what has no place plays the document's value
    std::ranges::stable_partition(lanes, [&](const engine::AutomationLaneDesc& d) {
      return d.tap != nullptr || (d.target < laneRuns_.size() && laneRuns_[d.target] != 0);
    });
    std::vector<uint8_t> without(runs.size(), 0);
    for (size_t i = most; i < wanted; ++i) without[lanes[i].target] = 1;
    for (size_t s = 0; s < runs.size(); ++s)
      if (without[s] != 0) runs[s] = 0;
    std::erase_if(automatedSlots, [&](uint32_t s) { return s < without.size() && without[s] != 0; });
    lanes.resize(most);
  }
  stats_.lanesWithoutPlace = static_cast<uint32_t>(wanted - lanes.size());
  tellUnplayed(kUnplayedLanes, wanted == lanes.size() ? std::string()
                                                      : "Automation: " + std::to_string(wanted - most) + " of " + std::to_string(wanted) +
                                                            (wanted - most == 1 ? " lanes is" : " lanes are") + " not played (" + std::to_string(most) +
                                                            " at most)");
  if (!oldSlots_.empty()) {  // VS.49: what older graphs play on with
    std::lock_guard lock(mutex_);
    const bool failed = !splitting_ && !pending_ && !busy_ && compileBroken_.load(std::memory_order_acquire);
    std::vector<const OldSlot*> go;
    for (OldSlot& o : oldSlots_) {
      if (failed && o.slot != o.now) {  // the graph they wait for does not come: a lane drawn since is heard in what plays
        const auto is = [&](const ToldLane& t) { return t.slot == o.now; };
        const auto t = std::find_if(told_.cbegin(), told_.cend(), is), before = std::find_if(last.cbegin(), last.cend(), is);
        if (t != told_.cend() && (before == last.cend() || before->lane != t->lane)) o.lane = *t, o.lane.slot = o.slot;
      }
      if (o.lane.lane != nullptr && (o.slot >= runs.size() || runs[o.slot] == 0)) go.push_back(&o);
    }
    // The engine refuses an image of more lanes than its limit, whole: the document's own have their places by now, then come those of what
    // plays, then of what waits to be played, last of what is over and fades out. One without a place rests where it is until the next image.
    if (lanes.size() + go.size() > most)
      std::stable_sort(go.begin(), go.end(), [](const OldSlot* a, const OldSlot* b) { return std::pair(a->over != 0.0, a->until) < std::pair(b->over != 0.0, b->until); });
    for (const OldSlot* o : go) {
      if (lanes.size() >= most) break;
      if (o->slot >= runs.size()) runs.resize(o->slot + 1, 0);
      runs[o->slot] = 1;
      add(o->lane, nullptr);
    }
  }
  laneRuns_ = std::move(runs);
  for (uint32_t s : automatedSlots) coverSlot(s);
  std::vector<uint8_t> automated(automated_.size(), 0);
  for (uint32_t s : automatedSlots) automated[s] = 1;
  if (!inert.empty() && inert != inertReported_ && ctx_ != nullptr)
    ctx_->setStatus("Automation of tuning '" + inert + "' has no effect: it is not an EDO or MOS tuning (no signal)");
  inertReported_ = inert;
  bool released = false;  // a param that lost its lane gets its document value again
  for (size_t s = 0; s < automated_.size(); ++s) {
    if (!automated_[s] || automated[s]) continue;
    released = true;
    written_[s] = std::numeric_limits<float>::quiet_NaN();  // CP.8: the engine holds the lane's last: one that is not lowered now is written when it is
  }
  automated_ = std::move(automated);
  auto img = engine::AutomationImage::build(lanes);
  const Status published = img.ok() ? engine_->timeline().publishAutomation(std::move(img.value())) : Status(img.error());
  tellRefused(kUnplayedAutomation, published);
  if (published.ok()) {
    ++stats_.automationPublishes;
    std::lock_guard lock(mutex_);
    tapped_ = tapped;  // L18: the slots the image now published drives
  }
  if (released) applyParams(p, true);
  if (!splitting_ && !oldSlots_.empty()) {  // VS.49: an older graph's param that lost its lane, or that the ring had no room for
    std::lock_guard lock(mutex_);
    for (const OldSlot& o : oldSlots_)
      if (o.lane.lane == nullptr && o.now != o.slot && o.now < written_.size() && std::isnan(written_[o.slot]) && !automated_[o.now] &&
          !std::isnan(written_[o.now]) && engine_->setParam(o.slot, written_[o.now]))
        written_[o.slot] = written_[o.now];
  }
  engine_->wake();
}

void ProjectLink::trimLanes() {
  if (!current_ || (!laneExtra_ && !laneMissing_ && oldSlots_.empty())) return;
  const uint64_t upTo = landedUpTo();
  const bool landed = upTo == asks_, dropped = dropOldSlots(upTo);
  if ((landed && laneExtra_) || laneMissing_ || dropped) publishAutomation(*current_, landed);
}

uint32_t ProjectLink::busValueIndex(doc::WireId w) {  // AP.2b: stable per wire while the wire exists
  std::lock_guard lock(busValueMutex_);
  if (const auto it = busValueOf_.find(w.value); it != busValueOf_.end()) return it->second;
  uint32_t i;
  if (!busValueFree_.empty()) {  // AP.8a (review L8): an index a deleted wire left
    i = busValueFree_.back();
    busValueFree_.pop_back();
  } else {
    if (busValueNext_ >= engine::kMaxBusValues) return engine::kNoBusValue;
    i = busValueNext_++;
  }
  busValueOf_.emplace(w.value, i);
  return i;
}

void ProjectLink::pruneBusValues(const doc::Project& p, bool reset) {  // AP.8a (review L8)
  std::lock_guard lock(busValueMutex_);
  if (reset) {  // (wire ids restart per project)
    busValueOf_.clear();
    busValueFree_.clear();
    busValueNext_ = 0;
    return;
  }
  for (auto it = busValueOf_.begin(); it != busValueOf_.end();)
    if (doc::findWire(p, doc::WireId{it->first}) == nullptr) {
      busValueFree_.push_back(it->second);
      it = busValueOf_.erase(it);
    } else {
      ++it;
    }
}

void ProjectLink::publishNoteStages(const doc::Project& p, bool reset) {  // AP.2
  if (!engine_) return;
  if (reset) {  // AP.8a (review M9): another project: nothing of the last one's arps carries over
    noteChains_.clear();
    noteStatus_.clear();
    ++noteEpoch_;  // the new stages' keys never match the running ones (no adoption)
  }
  pruneBusValues(p, reset);
  std::vector<doc::LoweredNoteChain> chains = doc::lowerNoteChains(p);
  std::vector<PublishedNotes> next;
  next.reserve(chains.size());
  auto find = [](std::vector<PublishedNotes>& v, doc::TrackId t) {
    return std::find_if(v.begin(), v.end(), [&](const PublishedNotes& x) { return x.chain.track == t; });
  };
  for (PublishedNotes& old : noteChains_)  // gone: back to no stage (zero cost)
    if (std::none_of(chains.begin(), chains.end(), [&](const doc::LoweredNoteChain& c) { return c.track == old.chain.track; })) {
      (void)engine_->setNoteStages(old.slot, nullptr);
      ++stats_.noteStagePublishes;
    }
  for (doc::LoweredNoteChain& c : chains) {
    const uint32_t slot = slotForTrack(c.track);
    if (slot == kNone) continue;
    // AP.2b: the degree tables of the definitions the track's tuning nodes play STATICALLY (their table entries: a
    // continuous drag moves the nodes' live inputs, the static pitches of the notes stay those of the entries), so a
    // step's Hz = the source's static Hz times the static interval, and the node moves both alike. AP.8a (H4): one per
    // node, so a clip's own tuning steps in its own degrees.
    auto entryTable = [&](doc::TuningId id, doc::NoteDegreeTable& t) {
      if (const doc::TuningSlot* ts = id.valid() ? doc::findTuning(p, id) : nullptr) {
        std::lock_guard lock(mutex_);
        if (const EntryPtr* e = tuningEntry(ts->id, ts->def); e != nullptr) {
          doc::NoteDegreeTable r;
          if (doc::noteDegreeTable((*e)->def, r)) t = std::move(r);
        }
      }
    };
    entryTable(c.tuning, c.trackTable);
    for (size_t i = 0; i < c.signals.size() && i < c.nodes.size(); ++i) entryTable(c.signals[i], c.nodes[i]);
    if (const auto it = find(noteChains_, c.track); it != noteChains_.end() && it->slot == slot && it->chain.sameStructure(c)) {
      if (!it->chain.sameTable(c)) {  // AP.2b: a tuning edit: the running stages take the new tables, nothing restarts
        const engine::ArpTables tables = arpTablesOf(c);
        for (const NoteStageBoxes& box : it->boxes)
          if (box.arp) box.arp->post(tables);
        ++stats_.noteTablePosts;
      }
      // DR.3: a Drum Sequencer's figures / kit changed (a groove section, a pad's role, key or sample): the running
      // stage plays the new image from its next bar.
      for (size_t i = 0; i < c.stages.size() && i < it->boxes.size(); ++i)
        if (c.stages[i].drum && it->boxes[i].drum && !it->chain.sameDrum(c, i)) {
          it->boxes[i].drum->post(std::make_unique<engine::DrumSeqImage>(*c.stages[i].drum));
          ++stats_.noteTablePosts;
        }
      next.push_back({std::move(c), slot, std::move(it->boxes)});
      continue;
    }
    if (const auto it = find(noteChains_, c.track); it != noteChains_.end() && it->slot != slot)
      (void)engine_->setNoteStages(it->slot, nullptr);  // (its slot changed: the old one plays nothing)
    auto chain = std::make_unique<engine::NoteStageChain>();
    std::vector<NoteStageBoxes> boxes;
    for (const doc::LoweredNoteStage& st : c.stages) {
      NoteStageBoxes box;
      if (st.kind == doc::NoteStageKind::Arpeggiator) box.arp = std::make_shared<engine::ArpTableMailbox>();
      if (st.kind == doc::NoteStageKind::DrumSequencer) box.drum = std::make_shared<engine::DrumSeqMailbox>();  // DR.3
      std::shared_ptr<NoteStageStatus>& status = noteStatus_[st.device.value];  // AP.6: the panel's, kept per device
      if (!status) status = std::make_shared<NoteStageStatus>();
      // AP.7: the one builder (the offline renders use it too).
      std::unique_ptr<engine::NoteStage> stage = makeNoteStage(
          st, arpTablesOf(c),
          [this](const std::string& key) {
            stageParams_.insert(key);  // VS.49: from now on it is written in place
            const uint32_t ps = slotForParam(key);
            return ps == kNone ? kNoSlot : ps;
          },
          [this](doc::WireId w) { return busValueIndex(w); }, box, status).stage;
      if (stage) stage->key |= static_cast<uint64_t>(noteEpoch_) << 32;  // AP.8a (M9): this project's stages only
      // (a stage the chain did not take keeps its place in `boxes`: sameStructure pairs them by index)
      if (!stage || !chain->add(std::move(stage))) box = {};
      boxes.push_back(std::move(box));
    }
    (void)engine_->setNoteStages(slot, std::move(chain));
    ++stats_.noteStagePublishes;
    next.push_back({std::move(c), slot, std::move(boxes)});
  }
  noteChains_ = std::move(next);
  // AP.6: gone with its device. AQ.13: not when no chain plays it for now (switched off, its cable pulled): its panel
  // holds this one, and showed no step again once the device was back on with a new one.
  for (auto it = noteStatus_.begin(); it != noteStatus_.end();)
    it = doc::findDevice(p, doc::DeviceId{it->first}).device != nullptr ? std::next(it) : noteStatus_.erase(it);
  engine_->wake();
}

// DR.3: whether change `c` may move what a published Drum Sequencer plays from (lower.h LoweredNoteStage::drum: its
// track's groove sections, the kit's roles, keys and samples) without being structural. Cheap for everything else: no
// Drum Sequencer published → false at once; a knob drag is a Param change of a block that is no Pad Key.
bool ProjectLink::drumStagesTouched(const doc::Project& p, const doc::ChangeSet& c) const {
  std::vector<uint32_t> tracks;
  for (const PublishedNotes& n : noteChains_)
    if (std::any_of(n.chain.stages.begin(), n.chain.stages.end(), [](const doc::LoweredNoteStage& s) { return s.drum != nullptr; }))
      tracks.push_back(n.chain.track.value);
  if (tracks.empty()) return false;
  // a pad's role tag (Meta), its sample (MetaData), the time signatures / groove sections of the timeline
  if (c.has(doc::kChangeMeta) || c.has(doc::kChangeMetaData) || c.has(doc::kChangeTimeline)) return true;
  if (c.has(doc::kChangeSequence) || c.has(doc::kChangeAutomation))  // its groove (SetGroove / SetTrackGroove: its users)
    for (const doc::TrackId t : c.tracks)
      if (std::find(tracks.begin(), tracks.end(), t.value) != tracks.end()) return true;
  if (c.has(doc::kChangeParam))  // a pad's key (its Pad Key constant)
    for (const doc::ParamRef& r : c.params)
      if (r.kind == doc::ParamKind::DeviceParam)
        if (const doc::Device* d = doc::findDevice(p, doc::DeviceId{r.owner}).device;
            d != nullptr && doc::isValueDevice(*d) && doc::rackRole(*d) == doc::RackRole::PadKey)
          return true;
  return false;
}

std::shared_ptr<const NoteStageStatus> ProjectLink::noteStageStatus(doc::DeviceId device) const {  // AP.6
  const auto it = noteStatus_.find(device.value);
  return it == noteStatus_.end() ? nullptr : it->second;
}

// The tuning node input an automation lane on `ref` drives per sample (T2.6-fix2): the live input of the current
// table of its tuning, or null (not a tuning param, or the tuning has no table).
const float** ProjectLink::liveTap(const doc::Project& p, const doc::ParamRef& ref, uint32_t* slotOut) {
  if (!doc::isTuningParamKind(ref.kind)) return nullptr;  // (GL.7: a groove lane has no tap either)
  const doc::TuningSlot* slot = doc::findTuning(p, doc::TuningId{ref.owner});
  if (slot == nullptr) return nullptr;
  std::lock_guard lock(mutex_);
  const EntryPtr* found = tuningEntry(slot->id, slot->def);
  if (found == nullptr) return nullptr;
  dsp::TuningLiveInputs& live = live_[(*found)->slot];  // the slot's, stable for the link's life (T2.6-fix4)
  if (slotOut != nullptr) *slotOut = (*found)->slot;
  switch (ref.kind) {
    case doc::ParamKind::MosGenerator: return &live.generator;
    case doc::ParamKind::MosPeriod:
    case doc::ParamKind::TuningEquave: return &live.period;
    case doc::ParamKind::MosStretch: return &live.stretch;
    case doc::ParamKind::TuningReference: return &live.reference;
    default: return nullptr;
  }
}

void ProjectLink::publishTempo(const doc::Project& p) {
  if (p.timeline.get() == tempoTimeline_) return;
  tempoTimeline_ = p.timeline.get();
  auto img = engine::TempoImage::create(p.timeline->tempo, p.timeline->signatures);
  if (!img.ok()) return;
  nextTempo_ = std::move(img.value());
  tempoSerial_ = nextTempo_->serial();
}

void ProjectLink::handOverTempo() {
  if (nextTempo_ == nullptr) return;
  if (engine_->timeline().publishTempo(std::move(nextTempo_)).ok()) ++stats_.tempoPublishes;
  engine_->wake();
}

void ProjectLink::onDocumentChange(const doc::StoreEvent& e) {
  if (e.kind == doc::StoreEventKind::GestureCommit) return;  // already applied live
  const doc::Snapshot& next = e.after;
  if (!next || next == current_) return;
  const doc::ChangeSet& c = e.changes;
  const bool reset = e.kind == doc::StoreEventKind::Reset;
  const bool relocated = e.kind == doc::StoreEventKind::SamplesRelocated;  // T5.4: sample paths changed
  const bool structural = reset || c.structural();
  if (reset) {
    checkSamples_ = true;
    pluginLate_.clear();  // BR25: the old document's (ids restart per project)
    pluginLateAt_.clear();
    pendingTakes_.clear();  // BR22.M: the old document's (their files stay)
    if (plugins_) plugins_->setTakes({});  // BR22.Q (ids restart per project)
    std::lock_guard lock(mutex_);
    resampleTakes_.clear();
  }
  const doc::Snapshot was = std::exchange(current_, next);
  const doc::Project& p = *current_;
  // OPT H1: what the engine was told of the document before says nothing of this one until the edit has been looked at (below).
  const bool told = std::exchange(paramsTold_, false) && !structural && was != nullptr && e.before == was && doc::paramsStayBut(*was, p, c);
  if (reset) clearSleepers();  // AF.2
  else sleepOnChange();        // ... a sleeping track wakes before it hears the edit
  // BIGSET-1: the user's edit of a plugin's param: its state counts from now on, not the one it refused.
  if (plugins_ && e.kind == doc::StoreEventKind::Dispatch && !pluginEditsIn_ && !c.params.empty() && plugins_->keepsRefused())
    for (const doc::ParamRef& r : c.params) {
      if (r.kind != doc::ParamKind::DeviceParam) continue;
      const doc::Device* d = doc::findDevice(p, doc::DeviceId{r.owner}).device;
      if (d == nullptr || !doc::isPluginDevice(*d)) continue;
      for (const doc::DeviceValue& v : d->params)
        if (doc::pluginParamId(v.name) && doc::deviceParamHash(v.name) == r.target) plugins_->userEdited(d->id);
    }
  if (structural) syncSourceSlots(p, reset);  // VS.1
  if (sourceWatch_ != nullptr) sourceWatch_->onEdit(e);
  // SW-B-15: a Meta edit of a plugin device (its pitch out, apply.cpp SetDeviceSetting) syncs the pool too.
  const bool pluginMeta = !structural && c.has(doc::kChangeMeta) &&
                          std::any_of(c.devices.begin(), c.devices.end(), [&](doc::DeviceId id) {
                            const doc::Device* d = deviceAt(p, id).device;
                            return d != nullptr && doc::isPluginDevice(*d);
                          });
  if (plugins_ && (reset || structural || pluginMeta)) {  // VP.4: instances for new plugin devices before the compile names them
    if (reset) plugins_->reset();
    plugins_->setProjectDir(pluginDir());
    plugins_->setFallbackDir(ctx_ != nullptr ? ctx_->pluginStateFallbackDir() : std::string());  // VP.4b
    // BR.S / PB.8: a command's new plugin device and a loaded project's devices may get their instances at later
    // pumps (LinkConfig::deferPluginCreate); an undo's are created here.
    // BIGSET-1: one that is switched off gets none until it is switched on.
    (void)plugins_->sync(p, e.kind == doc::StoreEventKind::Dispatch || reset);
    if (plugins_->size() > 0 && pluginWaker_ != nullptr) pluginWaker_(pluginWakerUser_);  // the app starts its poll
  }
  {
    std::lock_guard lock(mutex_);
    metaDoc_ = next;
    // TMM.13-fix1 H2: a Reset (New / Open) drops every meta slot at the next compile. Device ids restart per project,
    // so a slot keyed by the old project's (device, path, index) would otherwise be the new instance's.
    if (reset) metaReset_ = true;
  }
  // TMM.5: a MetaData edit, or a param (a baked knob), may change a meta module's table: rebuilt off-thread, no compile.
  // A structural change rebuilds after its compile (compileNow).
  // TMM.13-fix1 M11: a DeviceParam only of a device with meta modules (a stock device's knob builds no table).
  if (!structural && (!c.metaData.empty() || std::any_of(c.params.begin(), c.params.end(), [&](const doc::ParamRef& r) {
        if (r.kind == doc::ParamKind::MetaParam) return true;
        if (r.kind != doc::ParamKind::DeviceParam) return false;
        const doc::Device* d = deviceAt(p, doc::DeviceId{r.owner}).device;
        return d != nullptr && (doc::isMetaDevice(*d) || d->meta != nullptr);
      })))
    refreshMetaTables(true);
  // SM.2: a Sampler's data edit (a new sample, its slices) or a relink publishes into its slot, no compile (a new
  // instance's slot is made by its compile, which schedules the refresh itself).
  // OPT I10: a binding is made of the instance's data and the sample list, nothing else (a knob, a fader or a note moves none).
  if (!structural && (!c.metaData.empty() || was == nullptr || was->samples != p.samples || sampleRefreshDue_.load(std::memory_order_acquire)))
    refreshMetaSamples();
  else if (!structural)
    sweepMetaSamples();
  // FZ.2: the frozen tracks' render keys (a frozen track appears only through a structural change; while one is frozen
  // any change may move its key: tempo, tunings, what feeds it). A Reset drops every render slot at once.
  bool frozenChanged = false;
  if (freeze_ && (reset || structural || !freeze_->empty())) {
    if (reset) {
      std::lock_guard lock(mutex_);
      for (const auto& [id, pub] : frozenPub_) releaseFrozenSlot(id);
      for (const FrozenPub& r : retiring_) releaseFrozenSlot(r.render.track.value);
      frozenReady_.clear();
      frozenReadyGen_.fetch_add(1, std::memory_order_acq_rel);
    }
    if (reset) {
      frozenPub_.clear();
      frozenQuiet_.clear();
      retiring_.clear();
    }
    frozenChanged = syncFreeze(reset) || reset;
  }
  // Tables before the sequences resolve in their definitions. A param change can need a new table too (a region
  // hint moved with the generator: T2.6-fix2). Only another slot is a compile.
  bool newSlots = false;
  if (reset || structural || (c.has(doc::kChangeParam) && !c.tunings.empty()))
    newSlots = updateTuningTables(p, reset);  // a Reset (New / Open) never keeps an earlier project's tables
  // A send level can change the graph (T3.17-fix3): a return's send to another return, or a send that closes a loop,
  // is lowered only while it is stored (lower.h).
  // T4.1: device params only (a device knob drag): write just those; nothing else depends on them. T4.7: a wire's
  // amount (a badge drag) the same way.
  // SW-B-09: a spread's shape or seed moves its fractions (lower.h "Lane tabs"): the full param pass writes them.
  static const uint32_t kShape = doc::deviceParamHash(doc::laneSpreadParamName(doc::kValueParam, doc::LaneSpreadPart::Shape));
  static const uint32_t kSeed = doc::deviceParamHash(doc::laneSpreadParamName(doc::kValueParam, doc::LaneSpreadPart::Seed));
  const bool deviceParamsOnly =
      !reset && !structural && c.paramOnly() && !c.params.empty() &&
      std::all_of(c.params.begin(), c.params.end(), [](const doc::ParamRef& r) {
        if (r.kind == doc::ParamKind::DeviceParam) return r.target != kShape && r.target != kSeed;
        return r.kind == doc::ParamKind::WireAmount || r.kind == doc::ParamKind::MetaParam;  // TMM.3
      });
  // OPT H1: a device's or a cable's param among others is written by the full pass, one of a mixer or a tuning by the short one.
  paramsTold_ = paramsTold_ || (told && (deviceParamsOnly || std::none_of(c.params.begin(), c.params.end(), [](const doc::ParamRef& r) {
                                           return r.kind == doc::ParamKind::DeviceParam || r.kind == doc::ParamKind::WireAmount;
                                         })));
  if (deviceParamsOnly) {
    applyDeviceParams(p, c.params);
    if (!controls_.empty()) syncControlPositions(p);  // VP.9: a mapped knob moved by the mouse re-arms its takeover
    if (frozenChanged) publishAudio(p);  // FZ.2: an upstream knob made a render stale
    return;
  }
  bool sendsChanged = false;
  // OPT H10: of the params only a send's level, a monitor switch and an arm are in the key; a volume, a pan or a tuning plans no graph.
  const bool sendsRead = c.has(doc::kChangeParam) && (c.params.empty() || std::any_of(c.params.begin(), c.params.end(), [](const doc::ParamRef& r) {
                           return r.kind == doc::ParamKind::TrackSend || r.kind == doc::ParamKind::TrackMonitor || r.kind == doc::ParamKind::TrackArm;
                         }));
  if (reset || structural || sendsRead) {
    ++stats_.sendKeys;
    std::vector<uint64_t> key = doc::conditionalSendsKey(p);
    sendsChanged = key != conditionalSends_;
    conditionalSends_ = std::move(key);
    if (sendsChanged) paramsTold_ = false;  // (another graph: other nodes)
    if (sendsChanged || structural) reportDelayedSends(p);
    // BR22.Q: a track on Resampling armed or disarmed: the second instances of the plugins on its way to the master.
    if (sendsChanged && !structural && plugins_) (void)plugins_->sync(p, e.kind == doc::StoreEventKind::Dispatch);
  }
  if (structural) {
    reportMissingDevices(p);
    reportWires(p);
  }
  if (structural) {  // WI.2: a cut wire is tried again once it is gone or an edit touched the track of either end
    std::lock_guard lock(cutMutex_);
    if (reset) {
      cut_.clear();  // (ids restart per project)
      cutReset_ = true;
    } else {
      auto in = [](const auto& v, uint32_t id) {
        return std::find_if(v.begin(), v.end(), [&](const auto& x) { return x.value == id; }) != v.end();
      };
      // BR.Z (bug 2026-12-07_07-32-17): a CABLE edit touches the tracks of its ends too (a ChangeSet lists a wire
      // change's wire, not its tracks): a cable added or removed changes what reaches the blocks around it, so the
      // cuts on those tracks are tried again. Before, a cut inside a module outlived the cable that had caused it —
      // delete the refused cable and the module's own input stayed cut; draw it again and it "worked", playing nothing.
      std::vector<doc::TrackId> touched = c.tracks;
      auto touch = [&](doc::TrackId t) {
        if (t.valid() && !in(touched, t.value)) touched.push_back(t);
      };
      auto ends = [&](const doc::Project& q) {
        std::vector<uint32_t> blocks;  // VS.27: looked up in one walk (a band of an EQ comes and goes with some fifteen cables)
        for (const doc::WireId w : c.wires) {
          const doc::Wire* x = doc::findWire(q, w);
          if (x == nullptr) continue;
          if (x->fromNoteSource() || x->fromMixerOut()) touch(x->fromNoteSource() ? x->noteSource : x->mixerOut);
          else blocks.push_back(x->from.value);
          if (x->toMixer() || x->toRecordInput()) touch(x->toMixer() ? x->mixer : x->recordInput);
          else blocks.push_back(x->to.value);
        }
        if (blocks.empty()) return;
        std::sort(blocks.begin(), blocks.end());
        doc::forEachDevice(q, [&](const doc::Device& d, const doc::Track& t) {
          if (std::binary_search(blocks.begin(), blocks.end(), d.id.value)) touch(t.id);
        });
      };
      if (e.before != nullptr) ends(*e.before);
      ends(p);
      for (auto it = cut_.begin(); it != cut_.end();)
        if (in(c.wires, it->first) || in(touched, it->second.from.value) || in(touched, it->second.to.value) ||
            doc::findWire(p, doc::WireId{it->first}) == nullptr)
          it = cut_.erase(it);
        else
          ++it;
      for (const doc::TrackId t : touched) cutTouched_.push_back(t.value);
      for (const doc::WireId w : c.wires) cutTouched_.push_back(w.value);
    }
  }
  const bool compile = structural || newSlots || sendsChanged;
  if (reset) clearOldSlots(), told_.clear(), stageParams_.clear();
  else if (compile && !curvesOnly(e)) splitLanes(p);  // VS.49 (until the end: splitting_, editing_)
  if (reset || structural || c.has(doc::kChangeParam)) applyParams(p, reset);
  // AP.2: the note chains after their params have slots and values; a tuning edit moves a chain's degree table.
  if (reset || structural || (c.has(doc::kChangeParam) && !c.tunings.empty()) || drumStagesTouched(p, c)) publishNoteStages(p, reset);
  if (reset || c.has(doc::kChangeTimeline)) publishTempo(p);
  if (reset || compile || tablesMoved_ || c.has(doc::kChangeSequence)) publishSequences(p);
  else if (c.has(doc::kChangeParam) && !c.tunings.empty()) publishSequences(p, true);  // static pitches only
  // T7.16b (review H5): a new tempo map / signatures lowers the clips whose lowering reads it (sequenceKey) again.
  else if (c.has(doc::kChangeTimeline) && p.timeline.get() != seqTimeline_) publishSequences(p, true);
  // T6.4: arm / monitor (Param), MIDI input and note input (Meta), tunings, slots: the live routes (published only when
  // one changed).
  if (reset) capture_.clear();  // T6.9: another project's notes are not this one's
  // KB.2: Sequence: a clip moved, added or removed under the playhead / start marker (tables cached: no rebuild when
  // the live clip's tuning stays).
  if (reset || compile || c.has(doc::kChangeParam) || c.has(doc::kChangeMeta) || c.has(doc::kChangeSequence))
    publishLiveRoutes(p, reset);
  // VP.11: the MTS-ESP tables (source, plugins' modes, tunings, note input; maps cached: a knob drag rebuilds nothing).
  if (reset || compile || c.has(doc::kChangeParam) || c.has(doc::kChangeMeta)) publishMtsTables(p, reset);
  if (reset || structural || c.has(doc::kChangeMeta)) syncRecording(p);  // T6.6: metronome, Track Delay
  // T6.7: monitor gates, capture channels, punch (arm / monitor are params, inputs structural, punch Meta).
  if (reset || structural || c.has(doc::kChangeParam) || c.has(doc::kChangeMeta) || c.has(doc::kChangeTimeline))
    syncRecordInputs(p, reset);
  // T5.4: audio clips (edits are runtime data, never a compile); a tuning param can move a Steps transpose, a tempo
  // edit the clips' samples. Published only when something an audio track plays changed.
  if (reset || compile || relocated || frozenChanged || c.has(doc::kChangeSequence) || c.has(doc::kChangeTimeline) ||
      (c.has(doc::kChangeParam) && !c.tunings.empty())) {
    if (reset || relocated) ++resolution_;
    publishAudio(p);
  }
  // GL.7: a groove's automation lanes are compiled into the warps (not runtime params): a lane edit that changes the
  // warps republishes what plays through them (the sequences; the audio clips' warps).
  if (c.has(doc::kChangeAutomation) && !reset) {
    const bool audioToo = refreshRegionWarps(p);
    if (regionGen_ != seqRegionGen_) publishSequences(p, true);
    if (audioToo) publishAudio(p);
  }
  if (reset) laneRuns_.clear();  // (another document's lanes: they keep no places in this one)
  if (reset || compile || c.has(doc::kChangeAutomation)) publishAutomation(p);  // taps follow the tables
  if (reset) toUi([this] { sayUnplayed(); });  // after this event: "Opened ..." would stand over it
  if (compile) {
    {
      std::lock_guard lock(mutex_);
      pendingSince_ = nowSeconds();
      if (!pending_) pendingFirst_ = pendingSince_;
      pending_ = true;
      forPlugins_ = false;  // BIGSET-1: an edit does not wait for the plugins still to come
      pendingSnap_ = current_;
      pendingSerial_ = ctx_ != nullptr ? ctx_->docSerial() : 0;
      pendingAsk_ = ++asks_;
      editing_ = false;
    }
    splitting_ = false;
    cv_.notify_all();
  }
}

void ProjectLink::reportMissingDevices(const doc::Project& p) {
  std::vector<doc::DeviceId> missing;
  std::string first;
  doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track&) {
    if (!d.active) return;
    if (devices_->patchOf(d) == nullptr) {
      // TMM.17: patchOf, not the library by name: a chain meta device ("meta:<type>") plays its type's expansion, which
      // the library holds under another name (it was reported as missing while it played).
      if (missing.empty()) first = "Device '" + d.patch + "' is not available: it is bypassed";
      missing.push_back(d.id);
    }
  });
  if (missing == missingReported_) return;
  missingReported_ = std::move(missing);
  if (!missingReported_.empty() && ctx_ != nullptr)
    ctx_->setStatus(first +
                    (missingReported_.size() > 1 ? " (and " + std::to_string(missingReported_.size() - 1) + " more)" : "") +
                    ". Its patch is not in the device library: put it back there, or replace the device");  // SW.U4
}

void ProjectLink::reportWires(const doc::Project& p) {
  {  // FZ.2: the frozen tracks that play their render (their own cables and their unlowered blocks' are Inactive)
    std::unordered_map<uint32_t, uint32_t> frozen;
    {
      std::lock_guard lock(mutex_);
      frozen = frozenReady_;
    }
    if (frozen.empty())
      wireStates_ = cablePlan(p)->wireStates();
    else
      wireStates_ = doc::wireStates(p, *devices_, [&](doc::TrackId t) {
        const auto it = frozen.find(t.value);
        return it != frozen.end() ? it->second & ~kFrozenMonoBit : graph::kNone;
      });
  }
  std::vector<doc::WireId> flagged;
  const doc::WireState* first = nullptr;
  uint32_t delayed = 0, refused = 0, invalid = 0;
  for (const doc::WireState& s : wireStates_) {
    if (s.status == doc::WireStatus::Delayed) ++delayed;
    if (s.status == doc::WireStatus::Refused) ++refused;
    if (s.status == doc::WireStatus::Invalid) ++invalid;
    // BR20.A: and a cable from an instrument's In that carries no note signal (Inactive / Notes)
    if (s.status != doc::WireStatus::Delayed && s.status != doc::WireStatus::Refused &&
        s.status != doc::WireStatus::Invalid && s.reason != doc::WireRefusal::Notes)
      continue;
    flagged.push_back(s.id);
    const bool fresh = std::find(wiresReported_.begin(), wiresReported_.end(), s.id) == wiresReported_.end();
    if (first == nullptr && fresh) first = &s;
  }
  stats_.delayedWires = delayed;
  stats_.refusedWires = refused;
  stats_.invalidWires = invalid;
  wiresReported_ = std::move(flagged);
  if (first == nullptr || ctx_ == nullptr) return;
  // SPEC §15 2026-10-24: a wire that closes a delay-free loop gets an automatic 1-sample delay, shown in the UI.
  const doc::Wire* w = doc::findWire(p, first->id);
  auto name = [&](doc::DeviceId d) {
    const doc::DeviceLoc l = doc::findDevice(p, d);
    const doc::DeviceInfo* info = l.device != nullptr ? devices_->infoOf(*l.device) : nullptr;
    const std::string own = l.device != nullptr ? l.device->name : std::string();
    return (!own.empty() ? own : info != nullptr ? info->name : std::string("device")) +
           (l.track != nullptr ? " (" + l.track->name + ")" : "");
  };
  // TMM.10-fix2: a note source is named by its track.
  auto source = [&](const doc::Wire& x) {
    if (!x.fromNoteSource()) return name(x.from);
    const doc::Track* t = doc::findTrackPtr(p, x.noteSource);
    return (t != nullptr ? t->name : std::string("track")) + " notes";
  };
  const std::string what = w != nullptr ? source(*w) + " " + w->port + " \xE2\x86\x92 " + name(w->to) + " " + w->param : "a wire";
  switch (first->status) {
    case doc::WireStatus::Delayed:
      ctx_->setStatus("Feedback: the wire " + what + " closes a loop and is delayed by 1 sample (z-1)");
      break;
    case doc::WireStatus::Invalid:  // T4.4-fix1: an edit removed (or renamed) a port the wire connects
      ctx_->setStatus("The wire " + what + " is not played: that port is not on the device any more (it plays again if "
                      "the port comes back; Delete removes the wire)");
      break;
    case doc::WireStatus::Inactive:  // BR20.A: WireRefusal::Notes (the only Inactive one flagged)
      ctx_->setStatus("The wire " + what + " is not played. " + std::string(doc::kNotesRefusal));
      break;
    default:
      if (first->reason == doc::WireRefusal::VoiceLoop)  // TMM.13-fix1 H3
        ctx_->setStatus("The wire " + what + " is not played: it would close a feedback loop across a voice sum (a "
                        "single-signal path back into per-note blocks, or through two instrument tracks: not run per sample yet); the "
                        "rest of the track plays");
      else
        ctx_->setStatus("The wire " + what + " is not played: it would close a loop through two instrument tracks");
      break;
  }
}

void ProjectLink::reportDelayedSends(const doc::Project& p) {
  std::vector<doc::DelayedSend> d = doc::delayedSends(p);
  stats_.delayedSends = static_cast<uint32_t>(d.size());
  const bool same = d.size() == delayed_.size() &&
                    std::equal(d.begin(), d.end(), delayed_.begin(), [](const doc::DelayedSend& a, const doc::DelayedSend& b) {
                      return a.from == b.from && a.to == b.to;
                    });
  delayed_ = std::move(d);
  if (same || delayed_.empty() || ctx_ == nullptr) return;
  // SPEC §15 2026-10-24: a send that closes a delay-free loop gets an automatic 1-sample delay, shown in the UI.
  auto name = [&](doc::TrackId id) {
    const doc::Track* t = doc::findTrackPtr(p, id);
    return t != nullptr ? t->name : std::to_string(id.value);
  };
  std::string m = "Feedback: the send " + name(delayed_.front().from) + " \xE2\x86\x92 " + name(delayed_.front().to) +
                  " closes a loop and is delayed by 1 sample";
  if (delayed_.size() > 1) m += " (and " + std::to_string(delayed_.size() - 1) + " more)";
  ctx_->setStatus(m);
}

// ---- Compiling --------------------------------------------------------------------------------------------------

void ProjectLink::workerMain() {
  std::unique_lock lock(mutex_);
  // After a compile the worker keeps collecting the program's retired images for a while (the audio thread retires
  // them a fade later: T3.17-fix1, M3 review L13), and retries deferred publishes while there are any.
  uint32_t collects = 0;
  const auto drain = [&] {  // deferred publishes, retired images; lock held before and after
    lock.unlock();
    {
      std::lock_guard compileLock(compileMutex_);
      bool drained = true;
      if (deferredDue()) (void)drainDeferred(drained);
      replanLatency();  // T6.6: a Track Delay edit
      if (engine::ProjectProgram* program = engine_->program()) program->collect();
    }
    freeGoneSlots();  // (also while no UI polls: the collects last longer than kFreedSlotSeconds)
    lock.lock();
  };
  for (;;) {
    workerWakeups_.fetch_add(1, std::memory_order_relaxed);
    if (settleAsked_ && !quit_) {  // TB.4: before a compile (its results need the engine of a stopped output)
      settleAsked_ = false;
      settling_ = true;
      std::function<void()> released = std::exchange(engineReleased_, {});
      lock.unlock();
      settleParked(std::move(released));
      lock.lock();
      settling_ = false;
      cv_.notify_all();
      continue;
    }
    if (!pending_ && !quit_ && !sleepJobs_.empty()) {  // AF.2
      const std::vector<SleepJob> jobs = std::exchange(sleepJobs_, {});
      lock.unlock();
      for (const SleepJob& j : jobs) runSleepJob(j);
      lock.lock();
      continue;
    }
    if (!pending_ && !quit_ && !aloneJobs_.empty()) {  // VS.53
      runAloneJobs(lock);
      continue;
    }
    const bool deferred = deferredDue();
    if (!pending_ && !quit_ && (deferred || collects > 0)) {
      cv_.wait_for(lock, std::chrono::milliseconds(deferred ? 20 : 100));
      if (quit_) return;
      if (!pending_) {
        drain();
        if (collects > 0) --collects;
        continue;
      }
    }
    // M4 review M1: a parked JIT image (or a held topology whose image arrived) wakes the worker too.
    cv_.wait(lock, [&] { return quit_ || pending_ || settleAsked_ || deferredDue() || !sleepJobs_.empty() || !aloneJobs_.empty(); });
    if (quit_) return;
    if (!pending_) continue;  // deferred work only: the branch above publishes it
    // Debounce: compile once nothing structural happened for debounceMs (flush() skips the wait). SW.J5: an edit after
    // a quiet spell (its batch began debounceMs or more after the last compile: a click, not a drag's stream of edits)
    // waits kQuietDebounceMs, enough for the edits one gesture dispatches together; the edits that follow it while it
    // compiles wait debounceMs again. BIGSET-1: a compile for a plugin that arrived while others are on their way waits for
    // them up to kPluginCompileSeconds; what else this thread does goes on meanwhile.
    bool settleFirst = false;
    while (!quit_ && !flushNow_) {
      const bool quiet = pendingFirst_ - lastCompileEnd_ >= cfg_.debounceMs * 1e-3;
      double due = pendingSince_ + (quiet ? std::min(cfg_.debounceMs, kQuietDebounceMs) : cfg_.debounceMs) * 1e-3;
      const bool held = forPlugins_ && lastCompileEnd_ + kPluginCompileSeconds > due;
      if (held) due = lastCompileEnd_ + kPluginCompileSeconds;
      const double now = nowSeconds();
      if (now >= due && !editing_) break;  // VS.49: (not with a snapshot that is being replaced)
      if (held && settleAsked_) {
        settleFirst = true;
        break;
      }
      double wait = std::max(due - now, 1e-3);
      if (held && deferredDue()) {
        drain();
        wait = std::min(wait, 0.02);
      }
      cv_.wait_for(lock, std::chrono::duration<double>(wait));
    }
    if (quit_) return;
    if (settleFirst) continue;
    doc::Snapshot s = std::move(pendingSnap_);
    const uint64_t serial = pendingSerial_, ask = taken_ = pendingAsk_;
    pending_ = false;
    flushNow_ = false;
    busy_ = true;
    lock.unlock();
    (void)compileNow(s, serial, ask);
    lock.lock();
    busy_ = false;
    lastCompileEnd_ = nowSeconds();
    collects = parked() ? 1 : 20;  // about 2 s of collects (TB.4: parked: nothing holds the retired images any more)
    cv_.notify_all();
  }
}

// ---- TB.4: a project in the background -----------------------------------------------------------------------------

void ProjectLink::park(std::function<void()> released) {
  if (parked()) return;
  if (playhead().playing) postTransport({engine::TransportCommandKind::Stop, false, 0, 0, 0});  // (the tail run takes it)
  settleStop_.store(false, std::memory_order_release);
  {
    std::lock_guard lock(convMutex_);
    convParked_ = true;
  }
  {
    std::lock_guard lock(mutex_);
    background_.store(true, std::memory_order_release);
    if (cfg_.compileThread) {
      engineReleased_ = std::move(released);
      settleAsked_ = true;
    }
  }
  pool_->setBehind(true);  // TB.8: its samples give way to the shown project's
  if (freeze_) freeze_->setBehind(true);  // a held sleep render: nothing asks for the end of the hold while no playhead is read
  if (cfg_.compileThread) cv_.notify_all();
  else settleParked(std::move(released));
}

void ProjectLink::settleParked(std::function<void()> released) {  // the compile worker (the UI thread without one)
  if (released) released();
  if (settleStop_.load(std::memory_order_acquire)) return;
  (void)engine_->settle(kSettleSeconds, &settleStop_);
  (void)sampleReclaimer_.collect();  // TB.8: samples demoted while the tail ran
}

void ProjectLink::stopSettle() {
  settleStop_.store(true, std::memory_order_release);
  std::unique_lock lock(mutex_);
  settleAsked_ = false;
  engineReleased_ = {};
  cv_.wait(lock, [&] { return !settling_; });
}

void ProjectLink::unpark() {
  if (!parked()) return;
  stopSettle();
  pool_->setBehind(false);  // TB.8
  if (lastAudio_ != nullptr) {  // what the shown project took from it comes back while there is room
    const media::SamplePool::Reading reading(*pool_);
    requestCopies(*lastAudio_, false);
  }
  if (freeze_) freeze_->setBehind(false);
  {
    std::lock_guard lock(mutex_);
    background_.store(false, std::memory_order_release);
  }
  cv_.notify_all();
  {
    std::lock_guard lock(convMutex_);
    convParked_ = false;
  }
  convCv_.notify_all();
  armSleepPoll();  // AF.5
}

bool ProjectLink::waitSettled(double timeoutSeconds) {
  std::unique_lock lock(mutex_);
  return cv_.wait_for(lock, std::chrono::duration<double>(timeoutSeconds), [&] { return !settleAsked_ && !settling_; });
}

void ProjectLink::flush() {
  if (!cfg_.compileThread) {
    doc::Snapshot s;
    uint64_t serial = 0, ask = 0;
    {
      std::lock_guard lock(mutex_);
      if (pending_) {
        s = std::move(pendingSnap_);
        serial = pendingSerial_;
        ask = taken_ = pendingAsk_;
        pending_ = false;
      }
    }
    if (s) {
      (void)compileNow(s, serial, ask);
    } else if (anyDeferred_.load(std::memory_order_acquire)) {
      std::lock_guard compileLock(compileMutex_);
      bool drained = true;
      (void)drainDeferred(drained);
      replanLatency();  // T6.6: a Track Delay edit
    }
    takeLatencyShifts();  // T6.2 (compiled on the calling thread: the UI thread)
    std::unique_lock lock(mutex_);
    runAloneJobs(lock);  // VS.53
    return;
  }
  std::unique_lock lock(mutex_);
  flushNow_ = true;
  cv_.notify_all();
  cv_.wait(lock, [&] { return quit_ || (!pending_ && !busy_); });
  flushNow_ = false;
  if (latencyReplan_) {  // T6.6: a Track Delay edit is planned before flush() returns
    lock.unlock();
    std::lock_guard compileLock(compileMutex_);
    replanLatency();
  }
}

void ProjectLink::handLowering(const doc::Snapshot& s, uint64_t serial, const std::shared_ptr<const doc::LoweredProject>& lowered) {
  if (!cfg_.compileThread) {  // compiled on the UI thread (flush, init, a rate change)
    if (ctx_ != nullptr) ctx_->setLowering(serial, s, lowered);
    return;
  }
  std::function<void(std::function<void()>)> post;
  {
    std::lock_guard lock(loadMutex_);
    post = post_;
  }
  if (post) post([alive = std::weak_ptr<int>(alive_), this, s, serial, lowered] {
    if (alive.lock() && ctx_ != nullptr) ctx_->setLowering(serial, s, lowered);
  });
}

void ProjectLink::setError(std::string message) {
  std::lock_guard lock(errorMutex_);
  lastError_ = std::move(message);
}

void ProjectLink::tellUnplayed(Unplayed what, std::string sentence) {
  std::string& said = unplayed_[what];
  if (sentence == said) return;
  if (!sentence.empty() || lastError() == said) setError(sentence);
  if (ctx_ != nullptr && (said.empty() || ctx_->status() == said)) ctx_->setStatus(sentence);
  said = std::move(sentence);
}

std::string ProjectLink::tracksNotPlayed(uint32_t count, const char* kind, const std::string& first) {
  return "Tracks: " + std::to_string(count) + " " + kind + (count == 1 ? " track, '" + first + "', is" : " tracks, from '" + first + "' on, are") +
         " not played (" + std::to_string(kEventSlots) + " tracks at most)";
}

void ProjectLink::sayUnplayed() {
  if (ctx_ == nullptr) return;
  for (const std::string& s : unplayed_)
    if (!s.empty()) ctx_->setStatus(s);
}

void ProjectLink::tellRefused(Unplayed what, const Status& s) {
  tellUnplayed(what, s.ok() ? std::string()
                            : "The last change is not played: " + s.error().message + ". The song plays as it was before it");
}

std::string ProjectLink::lastError() const {
  std::lock_guard lock(errorMutex_);
  return lastError_;
}

void ProjectLink::collect() {
  engine_->collect();
  trimTables();
  freeGoneSlots();
  sampleReclaimer_.collect();  // T5.4: residencies a demotion replaced
  for (const PublishedNotes& n : noteChains_)  // AP.8a (review M1): the degree tables / DR.3 drum images the stages retired
    for (const NoteStageBoxes& box : n.boxes) {
      if (box.arp) box.arp->collect();
      if (box.drum) box.drum->collect();
    }
}

void ProjectLink::collectIdle() {
  const double now = nowSeconds();
  if (now - lastCollect_ < 0.2) return;
  lastCollect_ = now;
  collect();
  takeLoadedSamples();  // T5.4: loads finished without a UI poster
  takeFreezeResults();  // FZ.2: likewise renders; and retiring renders whose compile has published
  if (current_ && (!retiring_.empty() || !frozenQuiet_.empty())) {
    const uint64_t published = compiledFrom_.load(std::memory_order_acquire);
    if (std::any_of(retiring_.begin(), retiring_.end(), [&](const FrozenPub& r) { return published > r.retireAfter; }) ||
        std::any_of(frozenQuiet_.begin(), frozenQuiet_.end(),
                    [&](const auto& q) { return !q.second.quiet && published > q.second.after; }))  // AF.0
      publishAudio(*current_);
  }
  trimLanes();
  reportDisk();
  (void)reportNonFinite();  // SW.B4
}

Status ProjectLink::drainDeferred(bool& drained) {
  drained = false;
  engine::ProjectProgram* program = engine_->program();
  if (program == nullptr) {
    deferred_.clear();
    anyDeferred_.store(false, std::memory_order_release);
    drained = true;
    return Ok{};
  }
  // Waits (bounded) while the audio thread runs. When the output is stopped (Engine::audioStopped) it wakes the
  // engine once (a suspended stream restarts on a wake, AudioOutput, within a few milliseconds) and gives up after
  // 30 ms: the result stays queued for the next drain.
  // RoomWait: at most 5 s, and without a compile thread only while blocks run.
  auto waitFor = [&](auto&& ready) -> bool {
    double stoppedSince = -1.0;
    for (RoomWait wait(program, !cfg_.compileThread); !wait.over(program);) {
      if (ready()) return true;
      if (background_.load(std::memory_order_acquire)) return false;  // TB.4: no audio thread comes before unpark
      if (engine_->audioStopped()) {
        const double now = nowSeconds();
        if (stoppedSince < 0.0) stoppedSince = now;
        else if (now - stoppedSince > 0.03) return false;
      } else {
        stoppedSince = -1.0;
      }
      engine_->wake();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  };
  auto fail = [&](const Error& e) {
    continueNone_ = true;  // BR22.M: the compiler has moved on, the program has not
    refused_.store(taken_, std::memory_order_release);  // VS.49: (the units before the one that failed have, too)
    compiled_.store(played_, std::memory_order_release);  // VS.54: (compiles before this one may be among what is dropped)
    compileBroken_.store(true, std::memory_order_release);
    deferred_.clear();
    anyDeferred_.store(false, std::memory_order_release);
    return compileFailed(e);
  };
  const auto refuse = [&] { return failNextPublish_.load(std::memory_order_relaxed) >= 0 && failNextPublish_.fetch_sub(1, std::memory_order_relaxed) == 0; };
  while (!deferred_.empty()) {
    Deferred& d = deferred_.front();
    if (d.topology && refuse())  // BR22.M (tests)
      return fail(linkError(ErrorCode::Unknown, "failNextPublish (a test)"));
    if (d.topology) {
      if (!d.waiting.empty()) {  // M4 review M3: a continued heavy unit's JIT image is on its way (deliverJit)
        anyDeferred_.store(true, std::memory_order_release);
        return Ok{};
      }
      if (!waitFor([&] { return !program->topologyPending(); })) {
        anyDeferred_.store(true, std::memory_order_release);
        return Ok{};
      }
      // The meter map and the published layout change together (read() indexes the published layout).
      std::lock_guard lock(mutex_);
      auto info = program->publishTopology(d.topo.layout, std::move(d.topo.units));
      if (!info.ok()) return fail(info.error());
      meterBus_ = std::move(d.meterMap);
      levelBus_ = std::move(d.levelMap);
      pendingLatency_.reset();  // T6.2: made for the layout this one replaces (d.latency follows)
      planStale_ = true;        // M6 review L6: sent even when it equals the last one by indices (those were the old layout's)
      ++layoutSerial_;
      ++stats_.topologyChanges;
    } else {
      while (!d.units.empty()) {
        engine::UnitUpdate& u = d.units.front();
        if (!waitFor([&] { return program->canPublish(u.unit); })) {
          anyDeferred_.store(true, std::memory_order_release);
          return Ok{};
        }
        if (refuse()) return fail(linkError(ErrorCode::Unknown, "failNextPublish (a test)"));
        if (auto r = program->publish(u.unit, std::move(u.image)); !r.ok()) return fail(r.error());
        ++stats_.unitPublishes;
        d.units.erase(d.units.begin());
      }
    }
    if (d.latency) {  // T6.2: the plan of this result, for the layout just published
      if (Status st = applyLatency(*d.latency); !st.ok()) return fail(st.error());
      d.latency.reset();
    }
    deferred_.pop_front();
  }
  // M4 review M1: parked JIT images, now that the program's units are the compiler's again (never waits: one that still
  // has no room stays parked for the next drain).
  for (size_t i = 0; i < parked_.size();) {
    ParkedJit& pj = parked_[i];
    const JitPublish r = publishJit(pj.schedule, pj.first, pj.refine, pj.image);
    if (r == JitPublish::NoRoom) {
      ++i;
      continue;
    }
    if (r == JitPublish::Stale) {
      std::lock_guard lock(jitStatsMutex_);
      ++(pj.refine ? jitStats_.refineStale : jitStats_.stale);
    }
    parked_.erase(parked_.begin() + static_cast<std::ptrdiff_t>(i));
  }
  if (pendingLatency_) {  // T6.2: a plan that found no room earlier
    const LatencyJob job = std::move(*pendingLatency_);
    pendingLatency_.reset();
    (void)applyLatency(job);
  }
  const bool resetsLeft = !drainResets();  // MX.19: now that the program's units are the compiler's again
  anyDeferred_.store(!parked_.empty() || pendingLatency_.has_value() || resetsLeft, std::memory_order_release);
  drained = true;  // every compile result is in (parked JIT images are optional: the interpreted ones play)
  engine_->wake();
  return Ok{};
}

// ---- Meta-module resources (TMM.2) -------------------------------------------------------------------------------

VoiceTapConfig ProjectLink::metaTapConfig() const {
  VoiceTapConfig c;
  c.groups = engine::voiceGroupsFor(std::max(cfg_.maxVoices, 1u));
  c.depth = 64;
  c.stride = 64 / kVoiceTapSamples;  // a record per 64 frames (PX.8: whatever the engine block; the faces' glow density)
  return c;
}

std::shared_ptr<const dsp::FrameTable> ProjectLink::metaDefaultTable() {  // mutex_ held
  if (metaDefault_ && metaDefaultRate_ == cfg_.sampleRate) return metaDefault_;
  const AlignedBuffer<float> cycle = dsp::basicCycle(dsp::BasicCycle::Sine);
  const dsp::Keyframe key{0.0f, cycle.span()};
  dsp::FrameTableSpec spec;
  spec.keyframes = std::span<const dsp::Keyframe>(&key, 1);
  spec.denseFrames = 1;
  spec.sampleRate = cfg_.sampleRate;
  dsp::FrameTableBuilder b;
  auto t = b.build(spec);
  if (!t.ok()) return metaDefault_;  // cannot happen at a valid rate
  metaDefault_ = std::make_shared<const dsp::FrameTable>(std::move(t.value()));
  metaDefaultRate_ = cfg_.sampleRate;
  return metaDefault_;
}

void ProjectLink::resetMetaSlotsLocked() {
  for (const auto& [key, id] : curveIds_) {  // GU.1: the curve slots too (device ids restart per project)
    curveSlots_[id].live = curveSlots_[id].modulated = false;
    curveFree_.push_back(id);
  }
  curveIds_.clear();
  ++ringSerial_;
  for (const auto& [key, id] : metaIds_) {
    metaSlots_[id].live = false;  // the next syncMetaSlots makes a new object for the id (images hold the old one)
    metaFree_.push_back(id);
    metaDead_.push_back(id);
    if (tables_) tables_->forget(id);  // and drops its queued job (L18): nothing built for A reaches B's instance
  }
  metaIds_.clear();
  metaGen_.fetch_add(1, std::memory_order_release);
}

void ProjectLink::syncMetaStretchers(const doc::LoweredProject& lp) {
  std::vector<std::pair<std::shared_ptr<dsp::SampleSlot>, uint32_t>> want;
  std::vector<std::pair<std::shared_ptr<dsp::SampleSlot>, std::shared_ptr<GrainTap>>> taps;  // SM.6
  {
    std::lock_guard lock(mutex_);
    for (const doc::LoweredProject::MetaResource& r : lp.metaResources) {
      if (r.slot == 0 || r.slot >= kMetaSlots || r.request.kind != meta::ResourceKind::Sample) continue;
      MetaSlot& m = metaSlots_[r.slot];
      if (!m.live || !m.sample) continue;
      std::shared_ptr<GrainTap> tap;  // SM.6: the instance's GrainTap request (Granular), if any
      for (const doc::LoweredProject::MetaResource& g : lp.metaResources)
        if (g.request.kind == meta::ResourceKind::GrainTap && g.device == r.device && g.path == r.path && g.slot != 0 &&
            g.slot < kMetaSlots && metaSlots_[g.slot].live)
          tap = metaSlots_[g.slot].grainTap;
      if (m.sample->grainTap() != tap.get()) taps.emplace_back(m.sample, std::move(tap));
      uint32_t voices = cfg_.maxVoices;
      for (size_t i = 0; i < lp.trackIds.size() && i < lp.graph.tracks.size(); ++i)
        if (lp.trackIds[i] == r.track && lp.graph.tracks[i].maxVoices > 0) voices = lp.graph.tracks[i].maxVoices;
      m.stretchLanes = r.request.stretch ? engine::voiceGroupsFor(std::max(voices, 1u)) * 8u : 0u;
      want.emplace_back(m.sample, m.stretchLanes);
    }
  }
  for (const auto& [slot, lanes] : want) ensureStretch(*slot, lanes);  // (built outside the lock: ≈ 0.1 ms each)
  for (auto& [slot, tap] : taps) slot->setGrainTap(std::move(tap), sampleReclaimer_);  // SM.6
}

void ProjectLink::ensureStretch(dsp::SampleSlot& slot, uint32_t lanes) {
  std::lock_guard lock(stretchMutex_);
  const dsp::SamplerStretch* cur = slot.stretchView();
  if (lanes == 0) {
    if (cur != nullptr) slot.setStretch(nullptr, sampleReclaimer_);
    return;
  }
  const dsp::SampleSlot::Entry* e = slot.acquire();
  if (e->level[0].length <= 0) return;  // no sample yet: built when one is published (refreshMetaSamples)
  const uint32_t ch = std::min<uint32_t>(std::max<uint32_t>(e->channels, 1), 2);
  if (cur != nullptr && cur->lanes() == lanes && cur->channels() == ch && cur->sampleRate() == cfg_.sampleRate) return;
  slot.setStretch(dsp::SamplerStretch::build(lanes, ch, cfg_.sampleRate), sampleReclaimer_);
}

uint32_t ProjectLink::metaSlotFor(doc::DeviceId device, std::string_view path, uint32_t index) {
  std::lock_guard lock(mutex_);
  MetaKey key{device.value, std::string(path), index};
  auto it = metaIds_.find(key);
  if (it == metaIds_.end()) {
    uint32_t id = 0;
    if (!metaFree_.empty()) {
      id = metaFree_.front();
      metaFree_.pop_front();
    } else if (metaNext_ < kMetaSlots) {
      id = metaNext_++;
    }
    if (id == 0) return 0;  // every slot in use: the expansion reads the engine's default (and writes no tap)
    it = metaIds_.emplace(std::move(key), id).first;
  }
  metaTouched_.push_back(it->second);
  return it->second;
}

void ProjectLink::syncMetaSlots(const std::vector<doc::LoweredProject::MetaResource>& resources) {
  std::lock_guard lock(mutex_);
  for (const doc::LoweredProject::MetaResource& r : resources) {
    if (r.slot == 0 || r.slot >= kMetaSlots) continue;
    MetaSlot& m = metaSlots_[r.slot];
    // MX.7a: a SignalTap request's ring has its channel count (a trace_tap's inputs; 0: signal_tap's four).
    const uint32_t tapChannels = r.request.channels != 0 ? r.request.channels : dsp::kSignalTapChannels;
    if (!m.live || m.kind != r.request.kind ||  // a new id, or a reused one: a new object (the old one lives on in the
        (m.kind == meta::ResourceKind::SignalTap && m.ring && m.ring->channels() != tapChannels)) {  // images that hold it)
      retireMetaSlotLocked(m);
      m.kind = r.request.kind;
      if (m.kind == meta::ResourceKind::FrameTable) {
        metaFresh_.push_back(r.slot);  // TMM.8-fix: its table is built before the image that reads it is published
        m.table = std::make_shared<dsp::FrameTableSlot>(metaDefaultTable(), metaTapConfig(), tapActivity_);
        m.tap = m.table->sharedTap();
      } else if (m.kind == meta::ResourceKind::Sample) {  // SM.2: silent until refreshMetaSamples publishes
        m.sample = std::make_shared<dsp::SampleSlot>();
      } else if (m.kind == meta::ResourceKind::GrainTap) {  // SM.6: hung on the instance's sample slot (syncMetaStretchers)
        m.grainTap = std::make_shared<GrainTap>(GrainTapConfig{engine::voiceGroupsFor(std::max(cfg_.maxVoices, 1u)), 8});
      } else if (m.kind == meta::ResourceKind::SignalTap) {  // TX.spectrum: written per engine block
        m.ring = std::make_shared<TapRing>(tapChannels, kAnalysisTapFrames,
                                           // PX.8: the largest engine block (setBlockFrames keeps the slots)
                                           std::max<uint32_t>(cfg_.blockFrames, engine::kEngineMaxBlockFrames), tapActivity_);
        tapsFresh_ = true;
      } else {
        m.tap = std::make_shared<VoiceTap>(metaTapConfig(), tapActivity_);
      }
      m.live = true;
    }
    m.type = meta::findType(r.type);  // TMM.5: what its table is built from
    m.device = r.device;
    m.path = r.path;
    m.index = r.request.index;
    m.instance = r.instance;  // SL.5
    m.lanes = r.lanes;
    m.modulated = r.modulated;
    if (m.kind == meta::ResourceKind::Sample &&
        (m.convolve != r.request.convolve || m.imager != r.request.imager)) {  // CV.1 / SI.1: (re)built on publish
      m.convolve = r.request.convolve;
      m.imager = r.request.imager;
      m.samplePublished = false;
    }
    frameTableViews_[r.slot] = m.table.get();
    voiceTapViews_[r.slot] = m.kind == meta::ResourceKind::VoiceTap ? m.tap.get() : nullptr;
    signalTapViews_[r.slot] = m.kind == meta::ResourceKind::SignalTap ? m.ring.get() : nullptr;
    sampleViews_[r.slot] = m.kind == meta::ResourceKind::Sample ? m.sample.get() : nullptr;
    if (m.kind == meta::ResourceKind::Sample) sampleRefreshDue_.store(true, std::memory_order_release);
  }
  // Ids this lowering did not name are free again once it is published (freeMetaSlots; BR22.M: a compile that fails
  // frees none, so an undo finds the numbers its running images read), their objects and view entries with them.
  metaGen_.fetch_add(1, std::memory_order_release);  // TMM.13-fix1 M12: after every change above
}

void ProjectLink::retireMetaSlotLocked(MetaSlot& m) {
  if (m.table || m.tap || m.ring || m.sample || m.grainTap) metaGone_.emplace_back(nowSeconds(), std::move(m));
  m = MetaSlot{};
}

void ProjectLink::freeGoneSlots() {
  const double due = nowSeconds() - kFreedSlotSeconds;
  {
    std::lock_guard lock(mutex_);
    if (metaGone_.empty() || metaGone_.front().first > due) return;
  }
  if (jit_ != nullptr && !jit_->pending().running.empty()) return;  // the next collect asks again
  std::vector<MetaSlot> gone;  // destroyed after the lock
  std::lock_guard lock(mutex_);
  while (gone.size() < kFreedSlotsPerCollect && !metaGone_.empty() && metaGone_.front().first <= due) {
    gone.push_back(std::move(metaGone_.front().second));
    metaGone_.pop_front();
  }
}

void ProjectLink::freeMetaSlots() {  // compile path, once the lowering that names them is published
  std::lock_guard lock(mutex_);
  std::sort(metaTouched_.begin(), metaTouched_.end());
  for (auto it = metaIds_.begin(); it != metaIds_.end();) {
    if (std::binary_search(metaTouched_.begin(), metaTouched_.end(), it->second) ||
        std::binary_search(frozenDevices_.begin(), frozenDevices_.end(), std::get<0>(it->first))) {  // FZ.2: kept
      ++it;
      continue;
    }
    metaSlots_[it->second].live = false;
    // BR.X: its IR summary goes with it (SL.3: with the engine's own slot — a lane instance's, index | k << 8, goes
    // when the lanes do, the engine and its summary stay).
    // BR22.Q: nor when only the Resampling shadow's slot of it goes.
    if (metaSlots_[it->second].convolve && (std::get<2>(it->first) & 0xFF00u) == 0 && !doc::isShadowMetaPath(std::get<1>(it->first))) {
      std::lock_guard l2(convIrMutex_);
      convIr_.erase(std::get<0>(it->first));
    }
    metaFree_.push_back(it->second);
    metaDead_.push_back(it->second);
    if (tables_) tables_->forget(it->second);  // TMM.16: a later instance on this id never previews over its table
    it = metaIds_.erase(it);
  }
  // The link's hold on what they had (a Wavetable's tables: 7 MiB each) ends kFreedSlotSeconds after this (metaGone_),
  // not when the id is given out again; images that still run hold their own (keepAlive), and nothing published names
  // these ids any more.
  for (const uint32_t id : metaDead_) {
    if (metaSlots_[id].live) continue;  // given out again meanwhile
    retireMetaSlotLocked(metaSlots_[id]);
    frameTableViews_[id] = nullptr;
    voiceTapViews_[id] = nullptr;
    signalTapViews_[id] = nullptr;
    sampleViews_[id] = nullptr;
  }
  metaDead_.clear();
  std::sort(curveTouched_.begin(), curveTouched_.end());
  for (auto it = curveIds_.begin(); it != curveIds_.end();) {
    if (std::binary_search(curveTouched_.begin(), curveTouched_.end(), it->second) ||
        std::binary_search(frozenDevices_.begin(), frozenDevices_.end(), it->first.first)) {  // FZ.2: kept while frozen
      ++it;
      continue;
    }
    curveSlots_[it->second].live = curveSlots_[it->second].modulated = false;
    curveFree_.push_back(it->second);
    it = curveIds_.erase(it);
  }
  ++ringSerial_;
  metaGen_.fetch_add(1, std::memory_order_release);  // TMM.13-fix1 M12: after every change above
}

// TMM.8-fix: an instance's slot whatever its table variant (the index's upper bits): the one the newest lowering named.
uint32_t ProjectLink::metaIdLocked(doc::DeviceId device, std::string_view path, uint32_t index) const {
  for (const auto& [key, id] : metaIds_)
    if (std::get<0>(key) == device.value && std::get<1>(key) == path && (std::get<2>(key) & 0xFFFFu) == index &&
        metaSlots_[id].live)
      return id;
  return 0;
}

uint32_t ProjectLink::curveSlotFor(doc::DeviceId device, std::string_view param) {  // GU.1
  std::lock_guard lock(mutex_);
  auto key = std::pair<uint32_t, std::string>{device.value, std::string(param)};
  auto it = curveIds_.find(key);
  if (it == curveIds_.end()) {
    uint32_t id = 0;
    if (!curveFree_.empty()) {
      id = curveFree_.front();
      curveFree_.pop_front();
    } else if (curveNext_ < kCurveSlots) {
      id = curveNext_++;
    }
    if (id == 0) return 0;  // every slot in use: the atom is the identity on the position (and the status says so)
    it = curveIds_.emplace(std::move(key), id).first;
  }
  curveTouched_.push_back(it->second);
  return it->second;
}

uint32_t ProjectLink::ringFrames() const {  // (2048 at 48 kHz: 1/27 s and a block; the readout polls 30 times a second)
  return std::bit_ceil(std::max(static_cast<uint32_t>(cfg_.sampleRate / 24.0), 2 * engine::kEngineMaxBlockFrames));
}

void ProjectLink::syncCurveSlots(const doc::LoweredProject& lp) {  // GU.1
  std::lock_guard lock(mutex_);
  for (const doc::CurveSite& c : lp.curves) {
    if (c.slot == 0 || c.slot >= kCurveSlots) {
      if (c.slot == 0) setError("Playback: more driven controls than curve slots (" + std::to_string(kCurveSlots) + ")");
      continue;
    }
    CurveEntry& e = curveSlots_[c.slot];
    const dsp::CurveData data = dsp::compileCurve(c.curve);
    if (!e.live) {  // a new id, or a reused one: a new object (the old one lives on in the images that hold it)
      e = CurveEntry{};
      e.slot = std::make_shared<dsp::CurveSlot>(data);
      e.live = true;
    } else {
      e.slot->publish(data, sampleReclaimer_);
    }
    curveViews_[c.slot] = e.slot.get();
  }
  // AQ.8: the rings of the controls cables drive now.
  for (const auto& [key, id] : curveIds_) curveSlots_[id].modulated = false;
  for (const doc::ModulationTap& t : lp.taps) {
    if (t.slot <= kRingSlotBase || t.slot - kRingSlotBase >= kCurveSlots) continue;
    CurveEntry& e = curveSlots_[t.slot - kRingSlotBase];
    if (e.ring == nullptr) e.ring = std::make_shared<TapRing>(1, ringFrames(), engine::kEngineMaxBlockFrames);
    e.modulated = true;
    signalTapViews_[t.slot] = e.ring.get();
  }
  ++ringSerial_;
}

void ProjectLink::publishCurve(doc::DeviceId device, std::string_view param, const dsp::Curve& curve) {  // GU.1
  std::lock_guard lock(mutex_);
  const auto it = curveIds_.find(std::pair<uint32_t, std::string>{device.value, std::string(param)});
  if (it == curveIds_.end() || !curveSlots_[it->second].live) return;
  if (curveSlots_[it->second].slot->publish(dsp::compileCurve(curve), sampleReclaimer_)) sampleReclaimer_.collect();
}

uint32_t ProjectLink::curveSlot(doc::DeviceId device, std::string_view param) const {
  std::lock_guard lock(mutex_);
  const auto it = curveIds_.find(std::pair<uint32_t, std::string>{device.value, std::string(param)});
  return it != curveIds_.end() && curveSlots_[it->second].live ? it->second : 0;
}

uint32_t ProjectLink::metaSlot(doc::DeviceId device, std::string_view path, uint32_t index) const {
  std::lock_guard lock(mutex_);
  return metaIdLocked(device, path, index);
}

std::shared_ptr<dsp::FrameTableSlot> ProjectLink::metaFrameTable(doc::DeviceId device, std::string_view path,
                                                                uint32_t index) const {
  std::lock_guard lock(mutex_);
  const uint32_t id = metaIdLocked(device, path, index);
  return id != 0 ? metaSlots_[id].table : nullptr;
}

std::shared_ptr<dsp::FrameTableSlot> ProjectLink::metaFrameTable(doc::DeviceId device, std::string_view path,
                                                                uint32_t index, std::vector<uint8_t>& modulated) const {
  std::lock_guard lock(mutex_);
  const uint32_t id = metaIdLocked(device, path, index);
  modulated = id != 0 ? metaSlots_[id].modulated : std::vector<uint8_t>{};
  return id != 0 ? metaSlots_[id].table : nullptr;
}

std::shared_ptr<VoiceTap> ProjectLink::metaVoiceTap(doc::DeviceId device, std::string_view path, uint32_t index) const {
  std::lock_guard lock(mutex_);
  const uint32_t id = metaIdLocked(device, path, index);
  return id != 0 ? metaSlots_[id].tap : nullptr;
}

std::shared_ptr<TapRing> ProjectLink::metaSignalTap(doc::DeviceId device, std::string_view path, uint32_t index) const {
  std::lock_guard lock(mutex_);
  // A tap has no variants: its key is exact (one map lookup; the displays ask every frame).
  const auto it = metaIds_.find(MetaKey{device.value, std::string(path), index});
  if (it == metaIds_.end() || !metaSlots_[it->second].live) return nullptr;
  return metaSlots_[it->second].ring;
}

std::shared_ptr<TapRing> ProjectLink::deviceAnalysisTap(doc::DeviceId device) const {
  return metaSignalTap(device, "", 0);  // a Spectrum native engine: its own request 0
}

Status ProjectLink::publishFrameTable(doc::DeviceId device, std::string_view path, uint32_t index,
                                      std::shared_ptr<const dsp::FrameTable> table) {
  if (table == nullptr) return linkError(ErrorCode::InvalidArgument, "publishFrameTable: no table");
  const std::shared_ptr<dsp::FrameTableSlot> slot = metaFrameTable(device, path, index);
  if (slot == nullptr) return linkError(ErrorCode::NotFound, "publishFrameTable: no frame-table slot for that instance");
  if (table->layout().sampleRate != cfg_.sampleRate)
    return linkError(ErrorCode::InvalidArgument, "publishFrameTable: the table was built for another sample rate");
  publishTable(slot, std::move(table));
  return Ok{};
}

void ProjectLink::publishTable(const std::shared_ptr<dsp::FrameTableSlot>& slot, std::shared_ptr<const dsp::FrameTable> table) {
  slot->publish(std::move(table), sampleReclaimer_);
  sampleReclaimer_.collect();
  std::lock_guard lock(tableTrimMutex_);
  if (std::none_of(tableTrim_.begin(), tableTrim_.end(), [&](const auto& w) { return w.lock() == slot; }))
    tableTrim_.push_back(slot);
}

void ProjectLink::trimTables() {
  std::lock_guard lock(tableTrimMutex_);  // (empty but for the seconds after a table edit)
  std::erase_if(tableTrim_, [&](const std::weak_ptr<dsp::FrameTableSlot>& w) {
    const std::shared_ptr<dsp::FrameTableSlot> slot = w.lock();
    return slot == nullptr || slot->trim(sampleReclaimer_);
  });
}

void ProjectLink::refreshMetaTables(bool onUi) {
  if (!tables_) return;
  struct Pending {
    uint32_t id;
    meta::TableJob job;
  };
  std::vector<Pending> jobs;
  // TMM.13-fix1 M11: data values are hashed WITHOUT mutex_ (≈ 2 ms per 256-keyframe table; the UI thread takes mutex_
  // every frame for its taps): the first pass collects the values not hashed yet, the second builds the jobs.
  // OPT I10: on the UI thread by the context's index, not by a search through the song per slot (a compile's thread must not touch it).
  auto deviceOf = [this, onUi](const doc::Project& p, doc::DeviceId id) { return (onUi ? deviceAt(p, id) : doc::findDevice(p, id)).device; };
  auto dataOf = [&deviceOf](const MetaSlot& m, const doc::Project& p) -> meta::DataPtr {
    const doc::Device* d = deviceOf(p, m.device);
    if (d == nullptr) return nullptr;
    return doc::metaLaneData(*m.type, d->metaAt(m.path), m.instance, m.lanes);  // SL.5: its lane's record
  };
  auto tableSlot = [](const MetaSlot& m) {
    return m.live && m.kind == meta::ResourceKind::FrameTable && m.table && m.type != nullptr && m.type->frameTable != nullptr;
  };
  std::vector<std::pair<meta::DataPtr, uint64_t>> hashed;
  metaRefreshes_.fetch_add(1, std::memory_order_relaxed);
  {
    std::lock_guard lock(mutex_);
    if (!metaDoc_) return;
    for (const auto& [key, id] : metaIds_) {
      const MetaSlot& m = metaSlots_[id];
      if (!tableSlot(m)) continue;
      meta::DataPtr data = dataOf(m, *metaDoc_);
      if (data != nullptr && data != m.data &&
          std::none_of(hashed.begin(), hashed.end(), [&](const auto& h) { return h.first == data; }))
        hashed.emplace_back(std::move(data), 0);
    }
  }
  for (auto& [data, hash] : hashed) hash = meta::dataHash(*data);
  metaHashes_.fetch_add(hashed.size(), std::memory_order_relaxed);
  {
    std::lock_guard lock(mutex_);
    if (!metaDoc_) return;
    const doc::Project& p = *metaDoc_;
    std::vector<double> params;
    for (const auto& [key, id] : metaIds_) {
      MetaSlot& m = metaSlots_[id];
      if (!tableSlot(m)) continue;
      const doc::Device* d = deviceOf(p, m.device);
      if (d == nullptr) continue;  // gone in the newest snapshot; the next compile frees the slot
      meta::DataPtr data = dataOf(m, p);
      if (data != m.data) {  // immutable values: hash each one once
        const auto h = std::find_if(hashed.begin(), hashed.end(), [&](const auto& x) { return x.first == data; });
        // (A value the first pass did not see: a newer snapshot arrived between the passes; hashed here, rarely.)
        if (data != nullptr && h == hashed.end()) metaHashesLocked_.fetch_add(1, std::memory_order_relaxed);
        m.dataHash = data == nullptr ? 0 : h != hashed.end() ? h->second : meta::dataHash(*data);
        m.data = data;
      }
      params.resize(m.type->params.size());
      for (size_t i = 0; i < params.size(); ++i) params[i] = doc::metaParamValue(*d, m.path, *m.type, i);
      const std::vector<double> settings = doc::metaSettings(*d, m.path, *m.type);
      meta::TableSource src;
      src.data = std::move(data);
      src.dataHash = m.dataHash;
      src.params = params;
      src.settings = settings;
      src.sampleRate = cfg_.sampleRate;
      src.modulated = m.modulated;
      meta::TableJob job;
      if (!m.type->frameTable(src, m.index, job).ok() || job.key == m.wanted) continue;
      m.wanted = job.key;
      if (m.recent.size() < MetaSlot::kRecentKeys) m.recent.push_back(job.key);
      else m.recent[m.recentHead++ % MetaSlot::kRecentKeys] = job.key;
      jobs.push_back({id, std::move(job)});
    }
  }
  for (Pending& j : jobs) tables_->submit(j.id, std::move(j.job));
}

void ProjectLink::deliverMetaTable(uint32_t id, uint64_t key, std::shared_ptr<const dsp::FrameTable> table) {
  std::shared_ptr<dsp::FrameTableSlot> slot;
  {
    std::lock_guard lock(mutex_);
    if (id == 0 || id >= kMetaSlots) return;
    const MetaSlot& m = metaSlots_[id];
    // A table built for another instance (a reused id) or another rate is dropped; one for an earlier state of this
    // slot is published (TMM.16, MetaSlot::recent: tables arrive in submission order, so it is the newest built).
    // (The rate is compared with the defaults' rate, which setSampleRate updates under mutex_; cfg_ is the UI's.)
    if (!m.live || !m.table || table->layout().sampleRate != metaDefaultRate_) return;
    if (key != m.wanted && std::find(m.recent.begin(), m.recent.end(), key) == m.recent.end()) return;
    slot = m.table;
  }
  publishTable(slot, std::move(table));
}

bool ProjectLink::waitForMetaTables(double timeoutSeconds) { return tables_ == nullptr || tables_->waitIdle(timeoutSeconds); }

meta::TableBuilder::Stats ProjectLink::metaTableStats() const {
  return tables_ != nullptr ? tables_->stats() : meta::TableBuilder::Stats{};
}

std::shared_ptr<dsp::SampleSlot> ProjectLink::metaSampleSlot(doc::DeviceId device, std::string_view path,
                                                             uint32_t index) const {
  std::lock_guard lock(mutex_);
  const uint32_t id = metaIdLocked(device, path, index);
  return id != 0 ? metaSlots_[id].sample : nullptr;
}

std::shared_ptr<GrainTap> ProjectLink::metaGrainTap(doc::DeviceId device, std::string_view path, uint32_t index) const {
  std::lock_guard lock(mutex_);
  const uint32_t id = metaIdLocked(device, path, index);
  return id != 0 ? metaSlots_[id].grainTap : nullptr;
}

uint32_t ProjectLink::metaSlotsInUse() const {
  std::lock_guard lock(mutex_);
  return static_cast<uint32_t>(metaIds_.size());
}

// WI.2 (ARCHITECTURE "Cut wires"): the wires the last compile's blamed edges (ProjectCompiler::lastTypeFailures: a
// consumer and a source node of a track patch) stand for, by lp.wireEnds — every wire whose connection is exactly that
// edge (several wires summed into one input are blamed as a whole) — else a blamed node of a wire's own (NodeRole::Wire,
// lower.h nodeEntity): that wire, or for a node of a modulated param's site every wire into that param. New ones go into
// `cut` (and `added`); true when there was one. Not RT; error path only.
bool ProjectLink::cutBlamed(const doc::Project& p, const doc::LoweredProject& lp, CutSet& cut,
                            std::vector<uint32_t>& added) const {
  const std::vector<engine::UnitTypeFailure>& fails = compiler_->lastTypeFailures();
  const std::vector<engine::UnitLoopFailure>& loops = compiler_->lastLoopFailures();
  if (fails.empty() && loops.empty()) return false;
  auto trackOf = [&](doc::DeviceId d) {
    const doc::DeviceLoc l = doc::findDevice(p, d);
    return l.track != nullptr ? l.track->id : doc::TrackId{};
  };
  auto cleaned = [](std::string m) {  // the diagnostic's own words: no "patch 'pqUnit': " prefix, no call path inside
    if (m.starts_with("patch '"))
      if (const size_t k = m.find("': "); k != std::string::npos) m.erase(0, k + 3);
    if (const size_t k = m.find(" inside '"); k != std::string::npos) m.erase(k);
    return m;
  };
  bool any = false;
  // BR.A: a refused feedback loop (across an oversample region's boundary, or the voice/global one) is cut at ONE
  // document wire of it: the delayed one that closes it (its z⁻¹ is in the loop), else the newest wire on it.
  for (const engine::UnitLoopFailure& f : loops) {
    uint32_t pick = 0;
    bool delayed = false;
    for (const uint32_t node : f.nodes) {
      uint32_t entity = 0, slot = 0;
      if (!doc::nodeEntity(node, entity, slot) || doc::findWire(p, doc::WireId{entity}) == nullptr) continue;
      if (cut.count(entity) != 0) continue;
      bool d = false;
      for (const doc::WireState& st : lp.wires)
        if (st.id.value == entity) d = st.status == doc::WireStatus::Delayed;
      if (pick == 0 || (d && !delayed) || (d == delayed && entity > pick)) pick = entity, delayed = d;
    }
    if (pick == 0) continue;
    const doc::Wire* x = doc::findWire(p, doc::WireId{pick});
    CutWire c;
    // (the scheduler's words name a flattened node — "mul#209" — that no view shows: said in the document's terms)
    c.message = f.message.find("oversample region") != std::string::npos
                    ? "feedback loop through an oversampled part (an oversampled group, a Wavetable's oversampling): it would run "
                      "at two rates; keep the whole loop inside the oversampled part or outside it"
                : f.message.find("voice/global") != std::string::npos
                    ? "feedback loop across the voices' sum (out of the voices and back into them); reduce outside the loop"
                    : cleaned(f.message);
    c.from = x->fromNoteSource() ? x->noteSource : trackOf(x->from);
    c.to = x->toMixer() ? x->mixer : trackOf(x->to);
    cut.emplace(pick, std::move(c));
    added.push_back(pick);
    any = true;
  }
  std::vector<doc::WireId> ws;
  // FD.5 (lanes.h laneBlameOuter): the document's lane estimate, made at the first width refusal.
  std::optional<doc::LaneWidths> widths;
  // FD.2: the failures that name a wire's own edge first (pass 0), then those found by a blamed node's entity (pass 1):
  // a lane cable refused at a mixer's bound keeps that reason, whatever its lanes also upset further on (the sum).
  for (const int pass : {0, 1})
  for (size_t i = 0; i < fails.size(); ++i) {
    const engine::UnitTypeFailure& f = fails[i];
    bool repeat = false;  // a cascade names one edge many times
    for (size_t j = 0; j < i && !repeat; ++j)
      repeat = fails[j].track == f.track && fails[j].consumer == f.consumer && fails[j].source == f.source;
    if (repeat) continue;
    ws.clear();
    for (const doc::WireEnd& e : lp.wireEnds)
      if (e.track == f.track && e.from == f.source && e.to == f.consumer) ws.push_back(e.wire);
    if (ws.empty() != (pass == 1)) continue;
    for (const uint32_t node : {f.source, f.consumer}) {
      uint32_t entity = 0, slot = 0;
      if (!ws.empty() || !doc::nodeEntity(node, entity, slot)) continue;
      if (slot >= doc::kEntityNodeSlots)  // a modulated param's site (kWTarget slots, keyed by its first wire)
        for (const doc::WireEnd& e : lp.wireEnds)
          if (e.entity == entity && std::find(ws.begin(), ws.end(), e.wire) == ws.end()) ws.push_back(e.wire);
      if (ws.empty() && doc::findWire(p, doc::WireId{entity}) != nullptr) ws.push_back(doc::WireId{entity});
    }
    // FD.2: a lane cable's width error in the document's words ("8 lanes into a stereo input: merge the lanes first").
    // (SL.1: counted by the cable's kind, and told which module it enters: lanes.h laneRefusalCable — per wire below.)
    const std::string laneWords = doc::laneRefusal(f.message);
    // FD.5: two lane counts meeting on a cable INSIDE a module are shown on the cable that brought one of them into it
    // (a 4-lane Spread's cable into a Delay Tap on 8 lanes), where the user sees it with the module closed.
    std::vector<std::pair<doc::WireId, std::string>> targets;
    for (const doc::WireId w : ws) {
      std::vector<doc::WireId> outer;
      if (!laneWords.empty()) {
        if (!widths) widths = doc::laneWidths(p);
        outer = doc::laneBlameOuter(p, *widths, w);
      }
      if (outer.empty()) {
        targets.emplace_back(w, laneWords.empty() ? laneWords : doc::laneRefusal(f.message, doc::laneRefusalCable(p, *widths, w)));
        continue;
      }
      for (const doc::WireId o : outer) {
        const doc::LaneRefusalCable kind = doc::laneRefusalCable(p, *widths, o);
        std::string words = doc::laneCountRefusal(f.message, widths->of(o), kind.stereoLanes);
        targets.emplace_back(o, words.empty() ? doc::laneRefusal(f.message, kind) : std::move(words));
      }
    }
    for (const auto& [w, words] : targets) {
      const doc::Wire* x = doc::findWire(p, w);
      if (x == nullptr || cut.count(w.value) != 0) continue;
      CutWire c;
      c.message = words;
      if (c.message.empty()) c.message = cleaned(f.message);
      c.from = x->fromNoteSource() ? x->noteSource : trackOf(x->from);
      c.to = x->toMixer() ? x->mixer : trackOf(x->to);
      cut.emplace(w.value, std::move(c));
      added.push_back(w.value);
      any = true;
    }
  }
  return any;
}

std::string ProjectLink::wireError(doc::WireId w) const {
  std::lock_guard lock(cutMutex_);
  const auto it = cut_.find(w.value);
  return it != cut_.end() ? it->second.message : std::string();
}

void ProjectLink::handWireErrors(const CutSet& cut, std::string status) {
  std::vector<std::pair<doc::WireId, std::string>> errors;
  errors.reserve(cut.size());
  for (const auto& [w, c] : cut) errors.emplace_back(doc::WireId{w}, c.message);
  auto give = [this, errors = std::move(errors), status = std::move(status)]() mutable {
    // FD.5: the cut set changed: the controls a cut cable drove (or drives again) change between knob position and
    // value (applyParams reads the project without the cut wires).
    if (current_ != nullptr) applyParams(*current_, true);
    if (ctx_ == nullptr) return;
    ctx_->setWireErrors(std::move(errors));
    if (!status.empty()) ctx_->setStatus(status);
  };
  toUi(std::move(give));
}

void ProjectLink::runAloneJobs(std::unique_lock<std::mutex>& lock) {  // VS.53
  while (!aloneJobs_.empty() && !pending_ && !quit_) {  // (a compile asked for meanwhile goes first)
    const AloneJob j = std::move(aloneJobs_.front());
    aloneJobs_.erase(aloneJobs_.begin());
    lock.unlock();
    // (without compileMutex_ and busy_: it touches nothing of the link's but devices_, which stays, and nobody waits for it)
    std::shared_ptr<const doc::LoweredProject> lowered;
    if (auto low = doc::lowerTrackAlone(*j.of, j.track, *devices_)) lowered = std::make_shared<const doc::LoweredProject>(std::move(*low));
    toUi([this, j, lowered = std::move(lowered)] {
      if (ctx_ != nullptr) ctx_->groupResponses().setTrackLowering(j.of, j.track, lowered);
    });
    lock.lock();
  }
}

void ProjectLink::toUi(std::function<void()> fn) {  // compile path
  if (!cfg_.compileThread) {  // compiled on the UI thread (flush, init, a rate change)
    fn();
    return;
  }
  std::function<void(std::function<void()>)> post;
  {
    std::lock_guard lock(loadMutex_);
    post = post_;
  }
  if (post) post([alive = std::weak_ptr<int>(alive_), fn = std::move(fn)] {
    if (alive.lock()) fn();
  });
}

// BR22.M: a compile error or a refused publish: the last error (the F12 report) and the status line, which keeps it
// until a compile publishes (compileWorked) or something else is said.
Status ProjectLink::compileFailed(const Error& e) {  // compileMutex_ held
  ++stats_.compileErrors;
  setError(e.message);
  compileError_ = e.message;
  compileBroken_.store(true, std::memory_order_release);
  std::fprintf(stderr, "pqdaw: %s\n", e.message.c_str());
  toUi([this, message = "The last change is not played: " + e.message + ". The song plays as it was before it"] {
    if (ctx_ == nullptr) return;
    compileStatus_ = message;
    ctx_->setStatus(message);
  });
  return Status(e);
}

void ProjectLink::compileWorked() {  // compileMutex_ held
  compileBroken_.store(false, std::memory_order_release);
  if (compileError_.empty()) return;
  {
    std::lock_guard lock(errorMutex_);
    if (lastError_ == compileError_) lastError_.clear();
  }
  compileError_.clear();
  toUi([this] {
    if (ctx_ != nullptr && !compileStatus_.empty() && ctx_->status() == compileStatus_) ctx_->setStatus(std::string());
    compileStatus_.clear();
  });
}

doc::LowerOptions ProjectLink::lowerOptions(std::unordered_map<uint32_t, uint32_t> frozen) {
  doc::LowerOptions lo;
  lo.library = &devices_->library();
  lo.devices = devices_.get();  // T4.4-fix1: user devices
  lo.slotOf = [this](doc::TrackId id) { return slotForTrack(id); };
  // T5.3: an audio track's clip-player slot shares the event-slot allocator (stable per track, freed with it); T5.4:
  // publishAudio fills that slot of the engine's audio sequence image.
  lo.clipSlotOf = lo.slotOf;
  lo.tuningTableOf = [this](doc::TuningId id, const doc::TuningDef& def) { return tuningTable(id, def); };
  lo.metaSlotOf = [this](doc::DeviceId d, std::string_view path, uint32_t index) { return metaSlotFor(d, path, index); };
  lo.curveSlotOf = [this](doc::DeviceId d, std::string_view param) { return curveSlotFor(d, param); };
  lo.ringSlotBase = kRingSlotBase;  // AQ.8
  // VP.4: the plugin devices' slots and live latencies (the pool, synced on the UI thread before this compile).
  if (plugins_) {
    lo.pluginSlotOf = [this](doc::DeviceId d) { return plugins_->slotOf(d); };
    lo.pluginLatencyOf = [this](doc::DeviceId d) { return plugins_->latencyOf(d); };
    lo.shadowPluginSlotOf = [this](doc::DeviceId d, doc::TrackId by) { return plugins_->shadowSlotOf(d, by); };  // BR22.Q
    lo.shadowPluginLatencyOf = [this](doc::DeviceId d, doc::TrackId by) { return plugins_->shadowLatencyOf(d, by); };
  }
  lo.recording = !cfg_.offlinePlugins;  // BR22.Q: an offline render takes no takes
  {
    std::lock_guard lock(mutex_);
    lo.takes = resampleTakes_;
  }
  if (!frozen.empty()) {  // FZ.2
    auto shared = std::make_shared<const std::unordered_map<uint32_t, uint32_t>>(std::move(frozen));
    lo.frozenSlotOf = [shared](doc::TrackId t) {
      const auto it = shared->find(t.value);
      return it != shared->end() ? it->second & ~kFrozenMonoBit : graph::kNone;
    };
    lo.frozenMono = [shared](doc::TrackId t) {
      const auto it = shared->find(t.value);
      return it != shared->end() && (it->second & kFrozenMonoBit) != 0;
    };
  }
  if (!cfg_.captureOwn.empty())
    lo.captureOwn = [this](doc::TrackId t) {
      return std::find(cfg_.captureOwn.begin(), cfg_.captureOwn.end(), t) != cfg_.captureOwn.end();
    };
  // Every option there is. One more does not compile until it is named here: set it above, not where the document is lowered
  // (AQ.8's rings were set in the compile only, and no track beside a modulated knob could sleep).
  [[maybe_unused]] const auto& [oLibrary, oDevices, oSlotOf, oClipSlotOf, oSmoothingMs, oTuningTableOf, oMetaSlotOf, oCurveSlotOf,
                                oRingSlotBase, oCutWires, oFrozenSlotOf, oFrozenMono, oCaptureOwn, oPluginSlotOf, oPluginLatencyOf,
                                oShadowPluginSlotOf, oShadowPluginLatencyOf, oRecording, oTakes] = lo;
  return lo;
}

Status ProjectLink::compileNow(const doc::Snapshot& s, uint64_t serial, uint64_t ask) {
  std::lock_guard compileLock(compileMutex_);  // vs the JIT worker's deliveries (compiler_, program publishes)
  notePlayed();  // VS.54
  heldMeanwhile_.store(jitHeld_.empty() ? std::numeric_limits<uint64_t>::max() : played_, std::memory_order_release);
  {
    // The table slots this compile names (tuningTable) go to compileHeld_ (its images hold them through keepAlive) and to
    // jobHeld_; when it ends, compileHeld_ keeps only this compile's, so a later bind() of a schedule that still runs
    // (an image compiled in the background) finds its tables, and older ones are released.
    std::lock_guard lock(mutex_);
    jobHeld_.clear();
    taken_ = std::max(taken_.load(std::memory_order_relaxed), ask);  // VS.49
  }
  struct EndJob {
    ProjectLink& link;
    bool ok = false;
    ~EndJob() {  // a failed compile keeps the earlier compile's tables too (its schedules still run)
      std::lock_guard lock(link.mutex_);
      if (ok) link.compileHeld_ = std::move(link.jobHeld_);
      else link.compileHeld_.merge(link.jobHeld_);
      link.jobHeld_.clear();
      link.heldMeanwhile_.store(0, std::memory_order_release);
    }
  } endJob{*this};
  // TMM.2: the meta-module resource slots (created / kept / released by syncMetaSlots below).
  {
    std::lock_guard lock(mutex_);
    if (std::exchange(metaReset_, false)) {  // TMM.13-fix1 H2: a new document
      resetMetaSlotsLocked();
      continueNone_ = true;  // BR22.M: its slots are new objects, also where a unit's text is the old document's
    }
  }
  // FZ.2: the frozen tracks whose current render is in the published audio image play it (one clip player); the freeze
  // render's private link exports its tracks' own contribution.
  const uint64_t compileStart = compileStarts_.fetch_add(1, std::memory_order_acq_rel) + 1;
  std::unordered_map<uint32_t, uint32_t> frozen;
  {
    std::lock_guard lock(mutex_);
    frozen = frozenReady_;
  }
  {
    // Their blocks keep their meta and curve slot ids while they are not lowered (syncMetaSlots / syncCurveSlots), so
    // unfreezing lowers the very IR of before (its JIT images are cache hits).
    frozenDevices_.clear();
    doc::forEachTrack(*s, [&](const doc::Track& t, const doc::Track*) {
      if (frozen.count(t.id.value) != 0)
        for (const doc::DevicePtr& d : t.devices) frozenDevices_.push_back(d->id.value);
    });
    std::sort(frozenDevices_.begin(), frozenDevices_.end());
  }
  doc::LowerOptions lo = lowerOptions(std::move(frozen));
  auto fail = [&](const Error& e) { return compileFailed(e); };
  if (const double x = compileSleep_.load(std::memory_order_relaxed); x > 0.0) std::this_thread::sleep_for(std::chrono::duration<double>(x));  // VS.49 (tests)
  if (failNextCompile_.exchange(false, std::memory_order_relaxed))  // SW.1 (tests)
    return fail(linkError(ErrorCode::Unknown, "failNextCompile (a test)"));
  // WI.2 (ARCHITECTURE "Cut wires"): the wires earlier compiles cut (their signal failed type inference) stay out; a
  // compile that fails with type errors blamed on wires not cut yet cuts them and runs again (at most kCutRounds rounds,
  // while each finds a new wire), else it fails as before (nothing published; this compile's cuts are dropped). With no
  // cut the lowering is the plain one (cutWires unset): a clean project pays nothing.
  constexpr uint32_t kCutRounds = 8;
  CutSet cut;
  {
    std::lock_guard lock(cutMutex_);
    cut = cut_;
    cutTouched_.clear();
    cutReset_ = false;
  }
  std::vector<uint32_t> added;  // the wires this compile cut, in the order found
  std::shared_ptr<const doc::LoweredProject> shared;
  uint32_t compiledUnits = 0;
  auto retry = [&](uint32_t round, const doc::LoweredProject& low) {
    if (round + 1 >= kCutRounds || !cutBlamed(*s, low, cut, added)) return false;
    ++stats_.typeRetries;
    return true;
  };
  for (uint32_t round = 0;; ++round) {  // (the cut rounds; not indented)
  metaTouched_.clear();
  curveTouched_.clear();  // GU.1: the control curves' slots (syncCurveSlots below)
  lo.cutWires = nullptr;
  if (!cut.empty()) lo.cutWires = [&cut](doc::WireId w) { return cut.count(w.value) != 0; };
  auto lowered = doc::lower(*s, lo, lowered_.get());
  if (!lowered.ok()) return fail(lowered.error());
  // EQ.4b: shared (no copy) with the response displays, which get it now: before the build and the publish, so a
  // display draws the new structure as soon as it is lowered, whatever the build costs (or if it fails).
  shared = std::make_shared<const doc::LoweredProject>(std::move(lowered.value()));
  const doc::LoweredProject& lp = *shared;
  // SL.1 (lower.h "Lane cables" KINDS): the cables the lowering left out because mono lanes meet stereo lanes on them
  // join the cut set with that reason (shown like every cut cable; tried again once an edit touches their tracks). No
  // new round: this lowering is already the project without them.
  for (const doc::WireState& st : lp.wires) {
    const bool control = st.reason == doc::WireRefusal::LaneControl;  // BR25.A2 (lanes.h LaneWidths::refused)
    if (st.status != doc::WireStatus::Refused || (!control && st.reason != doc::WireRefusal::LaneKind) || cut.count(st.id.value) != 0) continue;
    const doc::Wire* x = doc::findWire(*s, st.id);
    if (x == nullptr) continue;
    auto trackOf = [&](doc::DeviceId d) {
      const doc::DeviceLoc l = doc::findDevice(*s, d);
      return l.track != nullptr ? l.track->id : doc::TrackId{};
    };
    CutWire c;
    c.message = std::string(control ? doc::kLaneControlRefusal : doc::kLaneKindRefusal);
    c.from = x->fromNoteSource() ? x->noteSource : trackOf(x->from);
    c.to = x->toMixer() ? x->mixer : trackOf(x->to);
    cut.emplace(st.id.value, std::move(c));
    added.push_back(st.id.value);
  }
  if (serial != 0) handLowering(s, serial, shared);
  metaFresh_.clear();
  syncMetaSlots(lp.metaResources);  // before any image is built: resourceFor reads the slots by id
  syncMetaStretchers(lp);            // SM.5: likewise, the Complex samplers' stretchers
  if (sampleRefreshDue_.load(std::memory_order_acquire)) scheduleSampleRefresh();  // SM.2: their samples
  syncCurveSlots(lp);                // GU.1: likewise, and the knobs' rings (AQ.8)
  if (std::exchange(tapsFresh_, false) && onAnalysisTaps) {  // TX.spectrum: displays waiting for a tap look again
    std::function<void(std::function<void()>)> post;
    {
      std::lock_guard lock(loadMutex_);
      post = post_;
    }
    if (post) post(onAnalysisTaps);
  }
  refreshMetaTables();              // TMM.5: new instances, settings (the warp mode), the rate: their tables
  // TMM.8-fix: a new frame-table slot (a new instance, or a table variant: a control switching between the baked and
  // the live path, Shape mode) gets its table before the image that reads it plays, so the switch never plays the
  // other path's table (the old image keeps its own slot until the swap). The compile path waits, never the audio
  // thread. TMM.13-fix1 H4: only for those slots, built before other jobs (a drag on another instance neither delays
  // the compile nor is forced into full builds), and only for their first table: a baked instance's preview (its own
  // state at 8 dense frames, ≈ 20 – 40 ms) lets the image play; its full table follows as a click-free swap. So
  // opening a project with n baked Wavetables blocks for about n previews, not n full bakes. Bounded at 2 s.
  if (!metaFresh_.empty() && tables_) (void)tables_->waitFor(metaFresh_, 2.0);
  std::vector<engine::ProjectParamLink> links;
  {
    std::vector<std::string> keys;
    keys.reserve(lp.params.size());
    for (const doc::LoweredParam& p : lp.params) keys.push_back(paramSlotKey(*s, p.key));  // L4: the slots of this compile's tables
    const std::vector<uint32_t> slots = slotsForParams(keys, ask);  // VS.49: … and of its document
    for (size_t i = 0; i < slots.size(); ++i)
      if (slots[i] != kNone) links.push_back({lp.params[i].track, lp.params[i].name, slots[i]});
  }
  // Dirty tracks: a patch that is not shared with the previous lowering (new text or a new track); VS.49: or a param in a slot that no
  // unit is linked to yet.
  std::vector<uint32_t> dirty;
  std::vector<uint8_t> linked, relinked(lp.patches.size(), 0);
  for (uint32_t u = 0; u < compiler_->numUnits(); ++u)
    for (const auto& [name, slot] : compiler_->unit(u).links) {
      if (slot >= linked.size()) linked.resize(std::max<size_t>(slot + 1, linked.size() * 2), 0);
      linked[slot] = 1;
    }
  for (const engine::ProjectParamLink& l : links)
    if ((l.projectParam >= linked.size() || linked[l.projectParam] == 0) && l.track < relinked.size()) relinked[l.track] = 1;
  compiler_->setParamLinks(std::move(links));
  for (uint32_t i = 0; i < lp.patches.size(); ++i) {
    bool same = false;
    if (lowered_)
      for (uint32_t j = 0; j < lowered_->patches.size() && !same; ++j)
        same = lowered_->trackIds[j] == lp.trackIds[i] && lowered_->patches[j] == lp.patches[i];
    if (!same || relinked[i] != 0) dirty.push_back(i);
  }
  auto meterMap = [&](const engine::ProjectLayout& layout) {
    std::unordered_map<uint32_t, uint32_t> m;
    for (uint32_t b = 0; b < layout.busKey.size(); ++b) {
      const std::string& k = layout.busKey[b];
      if (k.size() > 4 && k.ends_with(":out")) m[static_cast<uint32_t>(std::strtoul(k.c_str(), nullptr, 10))] = b;
    }
    return m;
  };
  // BR.K: what each track's meter reads: its `meter` export (the output stage before the mute / solo gate: a muted or
  // solo-muted track still meters what it plays), the master's `out` (it has no gate).
  auto levelMap = [&](const engine::ProjectLayout& layout) {
    std::unordered_map<uint32_t, uint32_t> m;
    for (uint32_t b = 0; b < layout.busKey.size(); ++b)
      if (const std::string& k = layout.busKey[b]; k.size() > 6 && k.ends_with(":meter"))
        m[static_cast<uint32_t>(std::strtoul(k.c_str(), nullptr, 10))] = b;
    for (uint32_t b = 0; b < layout.busKey.size(); ++b)
      if (const std::string& k = layout.busKey[b]; k.size() > 4 && k.ends_with(":out"))
        m.try_emplace(static_cast<uint32_t>(std::strtoul(k.c_str(), nullptr, 10)), b);
    return m;
  };
  auto metered = [&](engine::ProjectLayout& layout) {
    layout.busMetered.assign(layout.busKey.size(), 0);
    for (size_t b = 0; b < layout.busKey.size(); ++b) layout.busMetered[b] = layout.busKey[b].ends_with(":meter") ? 1 : 0;
    for (const auto& [id, b] : levelMap(layout)) layout.busMetered[b] = 1;  // BR.K: the master's `out`
    // AP.2b: the cables into note-device params: their buses' values, at the index the note chains map.
    layout.busValue.clear();
    for (const doc::LoweredNoteMod& m : lp.noteMods) {
      const std::string key = std::to_string(lp.trackIds[m.track].value) + ":" + m.port;
      for (size_t b = 0; b < layout.busKey.size(); ++b)
        if (layout.busKey[b] == key) {
          if (layout.busValue.empty()) layout.busValue.assign(layout.busKey.size(), engine::kNoBusValue);
          layout.busValue[b] = busValueIndex(m.wire);
        }
    }
    // RT.2: the recording tracks' capture buses ("<graph id>:rec"; BR22.Q: Resampling's capture has an id of its own),
    // each the internal source of its track's clip slot.
    layout.busRecord.clear();
    for (const doc::LoweredProject::AudioInTap& t : lp.audioInTaps) {
      const uint32_t slot = slotForTrack(t.id);
      if (slot == kNoSlot) continue;
      const std::string key = std::to_string(lp.graph.tracks[t.track].id) + ":rec";
      for (size_t b = 0; b < layout.busKey.size(); ++b)
        if (layout.busKey[b] == key) {
          if (layout.busRecord.empty()) layout.busRecord.assign(layout.busKey.size(), engine::kNoBusValue);
          layout.busRecord[b] = slot;
        }
    }
    viewBuses(layout);  // VS.1
  };
  // Publishing: in order, after whatever earlier compiles left deferred (drainDeferred waits, bounded, for the
  // audio thread to take earlier images / topologies, because a refused publish would destroy the image; when the
  // output is stopped it queues instead of waiting: T3.17-fix1, M3 review L11).
  engine::ProjectProgram* program = engine_->program();
  compiledUnits = 0;
  if (program == nullptr) {  // the first program (init): before any audio runs
    auto b = compiler_->build(lp.graph);
    if (!b.ok()) {
      if (retry(round, lp)) continue;
      return fail(b.error());
    }
    metered(b.value().layout);
    auto prog = engine::ProjectProgram::create(engine_->projectConfig(), b.value().layout);
    if (!prog.ok()) return fail(prog.error());
    {
      std::lock_guard lock(mutex_);  // M4: slots allocated before the program existed (init's applyParams)
      prog.value()->reserveProjectParams(paramCapacity_);
    }
    for (uint32_t u = 0; u < b.value().images.size(); ++u)
      if (auto pub = prog.value()->publish(u, std::move(b.value().images[u])); !pub.ok()) return fail(pub.error());
    compiledUnits = static_cast<uint32_t>(b.value().images.size());
    {  // T6.2: the first plan (a new program: nothing sent before)
      LatencyJob job = planLatency(lp);
      prog.value()->setUnitInputs(job.inputs);  // T6.7
      applySourceOffsets(job.sourceOffsets);  // RT.2
      lastPlan_.reset();
      planStale_ = false;
      pendingLatency_.reset();
      if (!job.plan.none()) {
        if (Status st = prog.value()->setCompensation(job.plan); !st.ok()) return fail(st.error());
        lastPlan_ = job.plan;
      }
      std::lock_guard lock(mutex_);
      if (paramShift_ != job.shift) shiftsChanged_.store(true, std::memory_order_release);
      paramShift_ = std::move(job.shift);
      busLatency_ = job.plan.busLatency;  // T6.6
      sourceLatenciesLocked(b.value().layout, busLatency_, job.delays);  // VS.1
      tapLatenciesLocked(job.taps);  // VS.11
    }
    {
      std::lock_guard lock(mutex_);
      meterBus_ = meterMap(b.value().layout);
      levelBus_ = levelMap(b.value().layout);
      ++layoutSerial_;
    }
    engine_->setProgram(std::move(prog.value()));
  } else {
    Deferred d;
    std::vector<std::shared_ptr<const graph::Schedule>> before;  // each unit's schedule before this compile
    std::vector<std::vector<uint32_t>> beforeMembers;            // … and its member tracks (M3: rebuilds)
    for (uint32_t u = 0; u < compiler_->numUnits(); ++u) {
      before.push_back(compiler_->unit(u).schedule);
      beforeMembers.push_back(compiler_->unit(u).memberIds);
    }
    auto upd = continueNone_ ? Result<std::vector<engine::UnitUpdate>>(linkError(ErrorCode::Unsupported, "no unit continues"))
                             : compiler_->update(lp.graph, dirty);
    if (!upd.ok() && upd.error().code == ErrorCode::Unsupported) {  // a topology change
      auto tb = compiler_->rebuild(lp.graph, dirty, nullptr, !continueNone_);
      if (!tb.ok()) {
        if (retry(round, lp)) continue;
        return fail(tb.error());
      }
      metered(tb.value().layout);
      compiledUnits = tb.value().compiled;
      d.topology = true;
      d.meterMap = meterMap(tb.value().layout);
      d.levelMap = levelMap(tb.value().layout);
      d.topo = std::move(tb.value());
      // M4 review M3: a rebuilt unit that continues an earlier one (the same member tracks) which plays a JIT image
      // waits for its own JIT image, like a unit update (holdForJit), instead of publishing an interpreted image that
      // would cost more than interpretBudget (Operator's `voices` setting at 64 voices: about a core).
      for (uint32_t u = 0; u < d.topo.units.size() && u < compiler_->numUnits(); ++u) {
        if (!d.topo.units[u].hasImage) continue;
        const std::vector<uint32_t>& members = compiler_->unit(u).memberIds;
        std::shared_ptr<const graph::Schedule> previous;
        for (size_t o = 0; o < beforeMembers.size() && !previous; ++o)
          if (beforeMembers[o] == members) previous = before[o];
        if (holdForJit(u, previous)) d.waiting.push_back(compiler_->unit(u).schedule);
      }
      if (!d.waiting.empty()) ++stats_.heldTopologies;
    } else if (!upd.ok()) {
      if (retry(round, lp)) continue;
      return fail(upd.error());
    } else {
      for (engine::UnitUpdate& u : upd.value()) {
        if (u.unchanged) continue;
        ++compiledUnits;
        if (holdForJit(u.unit, u.unit < before.size() ? before[u.unit] : nullptr)) continue;
        d.units.push_back(std::move(u));
      }
    }
    if (d.topology || !d.units.empty()) {
      d.latency = planLatency(lp);  // T6.2
      const bool queued = !deferred_.empty();
      // M3: a topology still waiting for JIT images is published interpreted now: this result supersedes it (its
      // schedules may no longer be the compiler's, so their JIT images might never come).
      for (Deferred& q : deferred_) {
        for (const auto& sc : q.waiting) std::erase(jitHeld_, sc);
        q.waiting.clear();
      }
      deferred_.push_back(std::move(d));
      bool drained = true;
      if (Status st = drainDeferred(drained); !st.ok()) return st;
      if (!drained || queued) ++stats_.deferredPublishes;
    } else if (deferred_.empty()) {
      program->setUnitInputs(unitInputs(lp));  // T6.7: an input change alone compiles nothing that differs
    }
  }
  break;
  }  // (the cut rounds)
  if (compiledUnits > 0) ++stats_.compiles;
  stats_.unitCompiles += compiledUnits;
  lowered_ = shared;
  loweredFrom_ = s;
  endJob.ok = true;
  continueNone_ = false;
  compileWorked();
  freeMetaSlots();
  {
    std::lock_guard lock(mutex_);
    freeDeadSlotsLocked(s.get());
  }
  heldMeanwhile_.store(jitHeld_.empty() ? std::numeric_limits<uint64_t>::max() : played_, std::memory_order_release);  // VS.54: (what it holds too)
  compiled_.store(ask, std::memory_order_release);
  notePlayed();
  compiledFrom_.store(compileStart, std::memory_order_release);  // FZ.2: retiring renders may go
  compilesPublished_.fetch_add(1, std::memory_order_acq_rel);
  {  // WI.2: keep this compile's cuts unless an edit since it began touched their tracks (that edit's compile re-tries)
    std::string status;
    CutSet post;
    bool same = true;
    {
      std::lock_guard lock(cutMutex_);
      const auto touched = [&](uint32_t id) { return std::find(cutTouched_.begin(), cutTouched_.end(), id) != cutTouched_.end(); };
      for (const uint32_t w : added) {
        const CutWire& c = cut.at(w);
        if (cutReset_ || touched(w) || touched(c.from.value) || touched(c.to.value)) continue;
        if (cut_.emplace(w, c).second && status.empty()) status = c.message;
      }
      stats_.typeCutWires = static_cast<uint32_t>(cut_.size());
      same = cut_.size() == cutPosted_.size() &&
             std::equal(cut_.begin(), cut_.end(), cutPosted_.begin(), [](const auto& a, const auto& b) {
               return a.first == b.first && a.second.message == b.second.message;
             });
      if (!same) post = cutPosted_ = cut_;
    }
    if (!same) {
      handWireErrors(post, status.empty() ? std::string()
                                          : "A wire is not played: " + status +
                                                (added.size() > 1 ? " (and " + std::to_string(added.size() - 1) + " more)" : "") +
                                                ". The rest plays.");
    }
  }
  engine_->wake();
  wantJit();
  return Ok{};
}

// ---- The interpreter → JIT live swap (T1b.5) --------------------------------------------------------------------

// compileMutex_ held, after compiler_->update(): whether unit u's new schedule waits for its JIT image while the unit
// keeps playing the JIT image of `previous` (LinkConfig::interpretBudget).
bool ProjectLink::holdForJit(uint32_t u, const std::shared_ptr<const graph::Schedule>& previous) {
  if (jit_ == nullptr || cfg_.interpretBudget <= 0.0f || previous == nullptr || !deferred_.empty()) return false;
  auto in = [&](const auto& list) { return std::find(list.begin(), list.end(), previous) != list.end(); };
  if (!in(jitLive_) && !in(jitHeld_)) return false;  // it plays an interpreted image: nothing to keep
  const std::shared_ptr<const graph::Schedule>& sc = compiler_->unit(u).schedule;
  const double ns = engine::estimateInterpretedNsPerFrame(*sc, compiler_->imageVoiceGroups(u));
  if (ns * cfg_.sampleRate * 1e-9 <= cfg_.interpretBudget) return false;
  jitHeld_.push_back(sc);
  ++stats_.heldForJit;
  return true;
}

void ProjectLink::wantJit() {
  if (jit_ == nullptr) return;
  std::vector<std::shared_ptr<const graph::Schedule>> done, first;
  std::vector<engine::BackgroundJob> jobs, refinements;
  for (uint32_t u = 0; u < compiler_->numUnits(); ++u) {
    const std::shared_ptr<const graph::Schedule>& sc = compiler_->unit(u).schedule;
    if (std::find(jitDone_.begin(), jitDone_.end(), sc) != jitDone_.end()) {
      done.push_back(sc);  // its JIT image is running (or the JIT failed on it): nothing to do
      continue;
    }
    engine::BackgroundJob j;
    j.schedule = sc;
    j.maxBlockFrames = compiler_->options().maxBlockFrames;
    j.maxVoiceGroups = compiler_->imageVoiceGroups(u);
    j.resources = compiler_->options().resources;
    j.tag = compiler_->unit(u).key;
    if (std::find(jitFirst_.begin(), jitFirst_.end(), sc) != jitFirst_.end()) {  // Q111 C: its final image, after
      first.push_back(sc);                                                       // every unit's first one
      j.refine = true;
      refinements.push_back(std::move(j));
      continue;
    }
    jobs.push_back(std::move(j));
  }
  jitDone_ = std::move(done);  // schedules no unit runs any more are forgotten (and freed)
  jitFirst_ = std::move(first);
  auto running = [&](std::vector<std::shared_ptr<const graph::Schedule>>& list) {
    std::erase_if(list, [&](const std::shared_ptr<const graph::Schedule>& sc) {
      for (uint32_t u = 0; u < compiler_->numUnits(); ++u)
        if (compiler_->unit(u).schedule == sc) return false;
      return true;
    });
  };
  running(jitLive_);
  running(jitHeld_);
  for (engine::BackgroundJob& j : refinements) jobs.push_back(std::move(j));
  {
    std::lock_guard lock(jitStatsMutex_);
    jitStats_.wanted += jobs.size();
  }
  jit_->want(std::move(jobs));
}

void ProjectLink::beforeJit(void* self, const engine::BackgroundJob&) {
  const ProjectLink& link = *static_cast<ProjectLink*>(self);
  link.cfg_.jitBeforeCompile(link.cfg_.jitUser);
}

// compileMutex_ held. Never waits: NoRoom when the unit cannot take an image now (deferred results first, a pending
// topology, a full queue — and T3.17-fix2: only while the queue keeps room for the compile path's next image).
ProjectLink::JitPublish ProjectLink::publishJit(const std::shared_ptr<const graph::Schedule>& sc, bool first, bool refine,
                                                std::unique_ptr<engine::ProgramImage>& image) {
  auto count = [&](auto&& f) {
    std::lock_guard lock(jitStatsMutex_);
    f(jitStats_);
  };
  engine::ProjectProgram* program = engine_->program();
  const uint32_t u = program != nullptr ? compiler_->unitOf(sc.get()) : engine::kNoUnit;
  if (u == engine::kNoUnit) return JitPublish::Stale;  // the unit was recompiled or removed meanwhile
  if (continueNone_) return JitPublish::Stale;  // BR22.M: the program's units are not the compiler's until the next compile
  if (!deferred_.empty() || !program->canPublish(u) || program->queued(u) > 1) return JitPublish::NoRoom;
  auto bound = compiler_->bind(u, std::move(image));
  // Bit-identical to the interpreted image (no contraction, T1b.1-fix1), and a first JIT image to its final one
  // (Q111 C: voice groups and pairs compute the same bits): an instant swap is sample-exact. A held edit
  // (interpretBudget) replaces an earlier schedule's image: the default policy (crossfaded while audible).
  const bool held = std::find(jitHeld_.begin(), jitHeld_.end(), sc) != jitHeld_.end();
  const engine::SwapPolicy policy = held ? engine::SwapPolicy{} : engine::SwapPolicy{engine::SwapMode::Instant};
  if (!bound.ok() || !program->publish(u, std::move(bound.value()), policy).ok()) {
    count([&](JitStats& st) { ++(refine ? st.refineErrors : st.errors); });
    return JitPublish::Failed;
  }
  std::erase(jitHeld_, sc);
  if (std::find(jitLive_.begin(), jitLive_.end(), sc) == jitLive_.end()) jitLive_.push_back(sc);
  std::erase(jitFirst_, sc);
  // (BR22.P: a parked first image whose refinement failed meanwhile: nothing better comes, so it counts as done)
  if (std::find(jitDone_.begin(), jitDone_.end(), sc) == jitDone_.end()) (first ? jitFirst_ : jitDone_).push_back(sc);
  count([&](JitStats& st) {
    if (refine) ++st.refined;
    else ++st.published, st.firstImages += first ? 1 : 0;
  });
  // AQ.21 (audit session-growth-4): the held edit published nothing when it was compiled, so no plan was made for a
  // latency it changed (a look-ahead limiter added): the track played late against the others until another edit.
  if (held && lowered_) (void)applyLatency(planLatency(*lowered_));
  return JitPublish::Published;
}

void ProjectLink::parkImage(ParkedJit p) {  // compileMutex_ held
  for (ParkedJit& q : parked_)
    if (q.schedule == p.schedule) {  // a newer image of the same schedule (the refined one) replaces it
      q = std::move(p);
      return;
    }
  parked_.push_back(std::move(p));
  ++stats_.parkedJit;
  anyDeferred_.store(true, std::memory_order_release);
  notifyWorker();
}

void ProjectLink::notifyWorker() {
  { std::lock_guard lock(mutex_); }  // the worker reads anyDeferred_ under mutex_ before it waits: no lost wake-up
  cv_.notify_all();
}

void ProjectLink::deliverJit(void* self, const engine::BackgroundJob& job, Result<std::unique_ptr<engine::ProgramImage>> img) {
  ProjectLink& link = *static_cast<ProjectLink*>(self);
  auto count = [&](auto&& f) {
    std::lock_guard lock(link.jitStatsMutex_);
    f(link.jitStats_);
  };
  // M4 review M3: the held topology change whose continued unit runs this schedule (compileMutex_ held). A waiting
  // topology is always the last deferred result (a later compile releases it).
  auto waitingTopology = [&]() -> Deferred* {
    if (link.deferred_.empty()) return nullptr;
    Deferred& d = link.deferred_.back();
    return d.topology && std::find(d.waiting.begin(), d.waiting.end(), job.schedule) != d.waiting.end() ? &d : nullptr;
  };
  if (!img.ok()) {
    std::string who;  // the unit's name: its tracks' ("" when it was recompiled or removed meanwhile)
    {
      std::lock_guard lock(link.compileMutex_);
      const uint32_t u = link.compiler_->unitOf(job.schedule.get());
      if (u < link.compiler_->partition().units.size()) who = link.compiler_->partition().units[u].name;
    }
    constexpr size_t kMaxName = 60;  // (a merged unit names every member)
    if (who.size() > kMaxName) {
      size_t n = kMaxName;
      while (n > 0 && (static_cast<unsigned char>(who[n]) & 0xC0u) == 0x80u) --n;  // (not inside a UTF-8 character)
      who = who.substr(0, n) + "...";
    }
    const std::string named = who.empty() ? std::string() : " ('" + who + "')";
    std::fprintf(stderr, "pqdaw: JIT%s: %s (the unit stays %s)\n", named.c_str(), img.error().message.c_str(),
                 job.refine ? "on its first JIT image" : "interpreted");
    count([&](JitStats& st) { ++(job.refine ? st.refineErrors : st.errors); });
    link.setError("JIT" + named + ": " + img.error().message);
    // AQ.21: interpreted is several times the CPU, and only stderr knew. (toUi runs in place without a compile thread:
    // this is the JIT's worker.)
    if (!job.refine && link.cfg_.compileThread)
      link.toUi([&link, why = img.error().message, track = who.empty() ? std::string("A track") : "'" + who + "'"] {
        if (link.ctx_ != nullptr)
          link.ctx_->setStatus(track + " plays in slow mode and costs more CPU: its compiled code could not be made (" + why +
                               "). Starting pqdaw again may help; please report it (F12)");
      });
    std::lock_guard lock(link.compileMutex_);
    std::erase(link.jitFirst_, job.schedule);
    link.jitDone_.push_back(job.schedule);  // not retried
    if (Deferred* d = waitingTopology()) {  // M3: the topology goes out with the interpreted image
      std::erase(d->waiting, job.schedule);
      std::erase(link.jitHeld_, job.schedule);
      link.anyDeferred_.store(true, std::memory_order_release);
      link.notifyWorker();
      return;
    }
    if (std::find(link.jitHeld_.begin(), link.jitHeld_.end(), job.schedule) == link.jitHeld_.end()) return;
    // A held edit (interpretBudget) whose JIT failed: play it interpreted after all, as an ordinary edit would. M4
    // review M2: through deferred_ (in order with every other compile result, published once the unit has room, the
    // result checked there: a refused publish is a compile error), never dropped.
    std::erase(link.jitHeld_, job.schedule);
    const uint32_t u = link.engine_->program() != nullptr ? link.compiler_->unitOf(job.schedule.get()) : engine::kNoUnit;
    if (u == engine::kNoUnit || link.continueNone_) return;  // recompiled meanwhile: the newer image is on its way
    engine::InterpretOptions io;
    io.maxBlockFrames = job.maxBlockFrames;
    io.maxVoiceGroups = job.maxVoiceGroups;
    io.resources = job.resources;
    auto interp = engine::buildInterpreted(*job.schedule, io);
    Result<engine::UnitImage> bound = interp.ok() ? link.compiler_->bind(u, std::move(interp.value()))
                                                  : Result<engine::UnitImage>(interp.error());
    if (!bound.ok()) {
      link.refused_.store(link.taken_, std::memory_order_release);    // VS.49: (that compile's other units have theirs)
      link.compiled_.store(link.played_, std::memory_order_release);  // VS.54
      (void)link.compileFailed(bound.error());
      return;
    }
    Deferred d;
    engine::UnitUpdate upd;
    upd.unit = u;
    upd.image = std::move(bound.value());
    d.units.push_back(std::move(upd));
    if (link.lowered_) d.latency = link.planLatency(*link.lowered_);  // AQ.21: as publishJit
    link.deferred_.push_back(std::move(d));
    link.anyDeferred_.store(true, std::memory_order_release);
    link.notifyWorker();
    return;
  }
  if (!job.refine) count([&](JitStats& st) { ++st.built; });
  {
    std::lock_guard lock(link.compileMutex_);
    if (Deferred* d = waitingTopology()) {  // M3: into the held topology, which is published with it
      const uint32_t u = link.compiler_->unitOf(job.schedule.get());
      if (u < d->topo.units.size() && d->topo.units[u].hasImage) {
        auto bound = link.compiler_->bind(u, std::move(img.value()));
        if (bound.ok()) {
          d->topo.units[u].image = std::move(bound.value());
          link.jitLive_.push_back(job.schedule);
          std::erase(link.jitFirst_, job.schedule);
          (job.first ? link.jitFirst_ : link.jitDone_).push_back(job.schedule);
          count([&](JitStats& st) {
            if (job.refine) ++st.refined;
            else ++st.published, st.firstImages += job.first ? 1 : 0;
          });
        } else {
          count([&](JitStats& st) { ++(job.refine ? st.refineErrors : st.errors); });
        }
      }
      std::erase(d->waiting, job.schedule);
      std::erase(link.jitHeld_, job.schedule);  // (also with the interpreted image: nothing waits any more, editsLanded)
      link.anyDeferred_.store(true, std::memory_order_release);
      link.notifyWorker();
      return;
    }
  }
  // Publish into the unit that still runs this schedule. While the audio thread runs, a full unit queue soon has room
  // again: retry without holding the lock (the compile path may need it, and on a test's own thread the engine only
  // runs once that path returns), as long as RoomWait says. M4 review M1: when the output is stopped or earlier compile results
  // wait (and after the wait), the image is parked for drainDeferred instead of dropped.
  std::optional<RoomWait> wait;  // (made and asked under the lock: a new sample rate replaces the engine)
  for (;;) {
    {
      std::lock_guard lock(link.compileMutex_);
      if (!wait) wait.emplace(link.engine_->program(), !link.cfg_.compileThread);
      const JitPublish r = link.publishJit(job.schedule, job.first, job.refine, img.value());
      if (r == JitPublish::Published && job.refine) {
        // BR22.P: its quick first image may still be parked (the output stopped, or a full queue, when that one came):
        // published by the next drain, it would replace this final one for good.
        const size_t n = std::erase_if(link.parked_, [&](const ParkedJit& p) { return p.schedule == job.schedule; });
        if (n != 0) count([&](JitStats& st) { st.superseded += n; });
      }
      if (r == JitPublish::Published || r == JitPublish::Failed) return;
      if (r == JitPublish::Stale || link.jitWorker_->stopping()) break;
      if (!link.deferred_.empty() || link.engine_->audioStopped() || wait->over(link.engine_->program())) {
        link.parkImage(ParkedJit{job.schedule, job.first, job.refine, std::move(img.value())});
        return;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  count([&](JitStats& st) { ++(job.refine ? st.refineStale : st.stale); });
}

bool ProjectLink::waitForJit(double timeoutSeconds) {
  flush();
  const bool idle = jit_ == nullptr || jit_->waitIdle(timeoutSeconds);
  if (anyDeferred_.load(std::memory_order_acquire)) {  // M4 review M1, M3: parked images, a held topology
    std::lock_guard compileLock(compileMutex_);
    bool drained = true;
    (void)drainDeferred(drained);
  }
  return idle;
}

uint32_t ProjectLink::quickTierUnits() {
  std::lock_guard lock(compileMutex_);
  uint32_t n = 0;
  for (uint32_t u = 0; u < compiler_->numUnits(); ++u)
    n += std::find(jitFirst_.begin(), jitFirst_.end(), compiler_->unit(u).schedule) != jitFirst_.end() ? 1u : 0u;
  return n;
}

std::string ProjectLink::jitStateText(bool wait) {
  std::unique_lock lock(compileMutex_, std::defer_lock);
  if (wait) lock.lock();
  else if (!lock.try_lock()) return "a compile is running";
  if (jit_ == nullptr) return "no JIT";
  const engine::BackgroundCompiler::Pending p = jit_->pending();
  const JitStats js = jitStats();
  const engine::ProjectProgram* program = engine_->program();
  std::string s = "queue " + std::to_string(p.queued.size()) + ", running " + std::to_string(p.running.size()) + ", parked " +
                  std::to_string(parked_.size()) + " (of " + std::to_string(stats_.parkedJit) + " so far), held edits " +
                  std::to_string(jitHeld_.size()) + " (of " + std::to_string(stats_.heldForJit) + " so far), deferred results " +
                  std::to_string(deferred_.size()) + ", output " +
                  (engine_->audioStopped() ? "stopped" : "running") + ", topology " +
                  (program != nullptr && program->topologyPending() ? "pending" : "taken") +
                  (continueNone_ ? ", the last compile failed or a Reset waits (no image is taken)" : "") + "; published " +
                  std::to_string(js.published) + " (" + std::to_string(js.firstImages) + " first), refined " +
                  std::to_string(js.refined) + ", stale " + std::to_string(js.stale) + " + " + std::to_string(js.refineStale) +
                  ", superseded " + std::to_string(js.superseded) + ", errors " + std::to_string(js.errors) + " + " + std::to_string(js.refineErrors);
  for (const auto& r : p.running)
    s += "; a " + std::string(r.refine ? "final" : "first") + " build has run for " + std::to_string(r.seconds) + " s" +
         (compiler_->unitOf(r.schedule) == engine::kNoUnit ? " (for a unit that has moved on)" : "");
  for (uint32_t u = 0; u < compiler_->numUnits(); ++u) {
    const auto& sc = compiler_->unit(u).schedule;
    auto in = [&](const auto& list) { return std::find(list.begin(), list.end(), sc) != list.end(); };
    if (in(jitDone_)) continue;
    s += "; unit " + std::to_string(u) + " (tracks";
    for (const uint32_t id : compiler_->unit(u).memberIds) s += " " + std::to_string(id);
    s += in(jitFirst_) ? ") in the quick tier" : ") interpreted";
    const bool queued = std::find(p.queued.begin(), p.queued.end(), sc.get()) != p.queued.end();
    const bool running = std::any_of(p.running.begin(), p.running.end(), [&](const auto& r) { return r.schedule == sc.get(); });
    const bool parked = std::any_of(parked_.begin(), parked_.end(), [&](const ParkedJit& k) { return k.schedule == sc; });
    s += running ? ", its build runs" : queued ? ", its build is queued" : parked ? ", its image is parked" : ", NOTHING is on its way";
  }
  return s;
}

JitStats ProjectLink::jitStats() const {
  std::lock_guard lock(jitStatsMutex_);
  JitStats st = jitStats_;
  if (jit_ != nullptr) st.totalCompileMs = jit_->stats().totalBuildMs;
  return st;
}

// ---- Transport (UI thread) --------------------------------------------------------------------------------------

void ProjectLink::postTransport(const engine::TransportCommand& c) {
  sleepOnTransport(c);  // AF.2
  (void)drainReports();  // older reports describe the state before this command
  if (engine_->post(c)) {
    ++commandsPosted_;
    using enum engine::TransportCommandKind;  // VS.26: which of them move the playhead
    const bool moves = c.kind == Play || c.kind == Stop || c.kind == Continue || c.kind == Locate || (c.kind == Record && !c.here);
    shownClock_.posted(commandsPosted_, moves, c.kind == Stop);
  }
  ++reportSeq_;
}

void ProjectLink::play(Ticks from) {
  if (!playhead().playing) prefetchAt(from);  // T5.4: usually done already by the locate that set `from`
  engageDisk(true);
  postTransport({engine::TransportCommandKind::Play, false, from, 0, 0});
  optimistic_ = {true, from, 0};
}

void ProjectLink::stop() {
  const views::PlayheadSnapshot now = playhead();
  postTransport({engine::TransportCommandKind::Stop, false, 0, 0, 0});
  optimistic_ = {false, now.tick, 0};
  engageDisk(false);  // T5.4: the disk thread blocks again once no stream is claimed
  prefetchAt(now.tick);
}

void ProjectLink::continuePlayback() {
  const views::PlayheadSnapshot now = playhead();
  if (!now.playing) prefetchAt(now.tick);
  engageDisk(true);
  postTransport({engine::TransportCommandKind::Continue, false, 0, 0, 0});
  optimistic_ = {true, now.tick, 0};
}

void ProjectLink::locate(Ticks tick) {
  const views::PlayheadSnapshot now = playhead();
  if (!now.playing) prefetchAt(tick);  // T5.4: Play then starts with the streams filled
  else if (pool_ != nullptr) pool_->wake();  // OP.4: the claims at the new position read at once (2 ms polling)
  postTransport({engine::TransportCommandKind::Locate, false, tick, 0, 0});
  optimistic_ = {now.playing, tick, 0};
}

void ProjectLink::setLoop(const views::TransportLoop& loop) {
  const views::PlayheadSnapshot now = playhead();
  postTransport({engine::TransportCommandKind::SetLoop, loop.enabled, 0, loop.start, loop.end});
  const bool loopStartMoved = loop.enabled && (!loopSent_ || !loop_.enabled || loop_.start != loop.start);
  loop_ = loop;
  loopSent_ = true;
  optimistic_ = now;
  if (loopStartMoved && !now.playing) {  // T5.4: the loop start's streams too
    prefetchedAt_ = INT64_MIN;
    prefetchAt(now.tick);
  }
}

bool ProjectLink::drainReports() {
  engine::TransportReport r;
  bool fresh = false;
  while (engine_->timeline().poll(r)) {
    report_ = r;
    shownClock_.report(r);
    fresh = true;
  }
  if (fresh) ++reportSeq_;
  return fresh;
}

std::optional<Ticks> ProjectLink::recordingTick() {  // AR.1: never commits (safe inside a document notification)
  (void)drainReports();
  if (report_.commands < commandsPosted_ || !report_.recording || report_.countingIn) return std::nullopt;
  return report_.tick;
}

views::PlayheadSnapshot ProjectLink::playhead() {
  (void)drainReports();
  collectIdle();
  takeLatencyShifts();  // T6.2
  pollRecording();      // T6.7: notes, punch-out, the end of a session (its commit)
  followLiveClips();    // KB.2: the playhead crossed into another clip (two comparisons while it stays)
  pumpAutoSleep();      // AF.3 (one test while it is off)
  pumpSleep();          // AF.2 (one test while no track was asked to sleep)
  tellRenders();        // AF.5 (the same)
  if (sourceWatch_ != nullptr) sourceWatch_->onTurn();  // VS.1
  views::PlayheadSnapshot s;
  if (report_.commands >= commandsPosted_) {
    s.playing = report_.playing || report_.countingIn;  // T6.6: a count-in is the transport running
    s.recording = report_.recording;  // T6.7
    s.tick = report_.tick;
    if (report_.countingIn) {
      s.countingIn = true;
      s.countInBeat = report_.countInBeat;
      s.countInBeats = report_.countInBeats;
      s.countInBeatsPerBar = report_.countInBeatsPerBar;
    }
  } else {  // the audio thread has not taken the last command yet: show what it will do
    s.playing = optimistic_.playing;
    s.tick = optimistic_.tick;
    s.countingIn = optimistic_.countingIn;
    s.recording = optimistic_.recording;
  }
  s.sequence = reportSeq_;
  return s;
}

void ProjectLink::setFrameTime(double fromNow) noexcept {
  frameTime_ = static_cast<int64_t>(cfg_.hostClock()) + static_cast<int64_t>(std::llround(fromNow * 1e7));
}

views::PlayheadSnapshot ProjectLink::shownPlayhead() {
  constexpr int64_t kFrameLasts = 500'000;  // 50 ms: a frame time older than that was another frame's
  views::PlayheadSnapshot s = playhead();
  const auto now = static_cast<int64_t>(cfg_.hostClock());
  const int64_t at = now - frameTime_ < kFrameLasts ? frameTime_ : now;
  const PlayheadClock::Place p = shownClock_.at(at, {s.tick, s.playing}, current_->timeline->tempoMap, cfg_.sampleRate, cfg_.blockFrames);
  s.tick = p.tick;
  s.jumpsIn = p.jumpsIn;
  s.sequence = shown_.sequence;
  if (!(s == shown_)) ++s.sequence;  // (it moves on when something else is shown, and only then)
  shown_ = s;
  return s;
}

void ProjectLink::auditionHz(float hz, float velocity, float durationMs) {
  uint32_t slot = kNone;
  if (ctx_ != nullptr) {
    const doc::TrackId t = ctx_->detailClip().track;
    if (t.value != 0) slot = eventSlot(t);
  }
  if (slot == kNone) {  // no clip in focus: the first MIDI track whose notes something plays (AF.0)
    const std::shared_ptr<const doc::LoweredProject> lp = lastLowering();
    forEachMidi(*current_, [&](const doc::TrackPath&, const doc::Track& t) {
      if (slot != kNone || lp == nullptr) return;
      const auto i = std::find(lp->trackIds.begin(), lp->trackIds.end(), t.id) - lp->trackIds.begin();
      if (static_cast<size_t>(i) < lp->graph.tracks.size() && lp->graph.tracks[static_cast<size_t>(i)].eventSlot != graph::kNone)
        slot = eventSlot(t.id);
    });
  }
  if (slot == kNone) return;
  const auto frames = static_cast<uint32_t>(std::clamp(durationMs, 1.0f, 10000.0f) * 1e-3 * cfg_.sampleRate);
  engine_->audition(slot, hz, velocity, frames);
}

// DR.1: a drum pad clicked — one note of `key` on the instrument slot of the track holding block `deviceId`. BR.AP:
// straight to the kit (Engine::audition's `direct`), past the track's note devices — a Drum Sequencer in front of it
// took the click as its gate and played its pattern (every pad at once).
void ProjectLink::auditionKey(uint32_t deviceId, int32_t key, float velocity, float durationMs) {
  if (!current_ || key < 0 || key > 127) return;
  const doc::DeviceLoc loc = doc::findDevice(*current_, doc::DeviceId{deviceId});
  if (loc.track == nullptr) return;
  const uint32_t slot = eventSlot(loc.track->id);
  if (slot == kNone) return;
  const auto frames = static_cast<uint32_t>(std::clamp(durationMs, 1.0f, 10000.0f) * 1e-3 * cfg_.sampleRate);
  const auto hz = static_cast<float>(440.0 * std::exp2((static_cast<double>(key) - 69.0) / 12.0));
  engine_->audition(slot, hz, velocity, frames, static_cast<int16_t>(key), true);
}

void ProjectLink::releaseAuditions() { engine_->releaseAuditions(); }

// ---- Meters (UI thread) -----------------------------------------------------------------------------------------

bool ProjectLink::live() const noexcept { return signalLive(metersLit_); }  // asleep ⇒ stopped

// KB.3: live while the engine runs, `lit` holds, or within kSignalWakeSeconds of the last activity seen. Before it says
// "not live" (the caller stops polling) it arms the notify, then looks at the activity once more: an activity racing with
// this call is either seen here or sees signalIdle_ set and notifies (both sides seq_cst).
bool ProjectLink::signalLive(bool lit) const noexcept {  // UI thread
  const double now = nowSeconds();
  auto seen = [&] {
    const uint64_t a = signalActivity_.load(std::memory_order_seq_cst);
    if (a == signalSeen_) return false;
    signalSeen_ = a;
    // PX.2: from when the activity happened, not from when this reader first saw it (a reader that had not polled for
    // a while — the CPU meter after a stop — used to count a stale activity as 2 s of fresh life).
    signalUntil_ = std::min(now, signalActivityAt_.load(std::memory_order_relaxed)) + kSignalWakeSeconds;
    return true;
  };
  (void)seen();
  if (!engine_->asleep() || lit || now < signalUntil_) return true;
  signalIdle_.store(true, std::memory_order_seq_cst);
  return seen();
}

void ProjectLink::signalActivity() noexcept {  // any thread
  signalActivityAt_.store(nowSeconds(), std::memory_order_relaxed);  // ordered before the count (seq_cst below)
  signalActivity_.fetch_add(1, std::memory_order_seq_cst);
  if (!signalIdle_.load(std::memory_order_seq_cst) || !signalIdle_.exchange(false, std::memory_order_seq_cst)) return;
  if (auto fn = signalNotify_.load(std::memory_order_acquire)) fn(signalNotifyUser_.load(std::memory_order_relaxed));
}

void ProjectLink::readLevels(std::span<const uint32_t> buses, std::span<engine::BusLevel> out) {
  engine::ProjectProgram* program = engine_->program();
  const double now = nowSeconds();
  // OPT A8: every mixer in sight asks for its own track in one tick of the views, and each read takes the meters of all: once per tick.
  bool drain = !(now - lastLevelRead_ < kMeterTickSeconds);
  {
    std::lock_guard lock(mutex_);  // the maps and the program's published layout change together (compileNow)
    if (layoutSerial_ != levelsSerial_) {  // other bus indices: what is pending belongs to the old layout
      pendingLevels_.clear();
      levelsSerial_ = layoutSerial_;
      drain = true;
    }
    if (drain) {
      // Every metered bus at once: the program restarts all of them at each read.
      meterBuses_.clear();
      for (const auto& [id, b] : levelBus_) meterBuses_.push_back(b);
      meterLevels_.assign(meterBuses_.size(), engine::BusLevel{});
      if (program != nullptr) program->readMeters(meterBuses_, meterLevels_);
    }
  }
  if (drain) {
    ++stats_.meterReads;
    const double dt = std::clamp(now - lastLevelRead_, 1e-3, 1.0);
    lastLevelRead_ = now;
    for (size_t i = 0; i < meterBuses_.size(); ++i) {
      LevelAcc& a = pendingLevels_[meterBuses_[i]];
      if (a.read) a = LevelAcc{};  // (what nobody has read yet stays in the peak)
      const engine::BusLevel& l = meterLevels_[i];
      a.channels = std::max(a.channels, l.channels);
      for (int c = 0; c < 2; ++c) {
        a.peak[c] = std::max(a.peak[c], l.peak[c]);
        a.msTime[c] += static_cast<double>(l.meanSquare[c]) * dt;
      }
      a.seconds += dt;
    }
  }
  for (size_t i = 0; i < buses.size() && i < out.size(); ++i) {
    engine::BusLevel l;
    const auto it = pendingLevels_.find(buses[i]);
    if (buses[i] != kNone && it != pendingLevels_.end()) {
      l.channels = it->second.channels;
      for (int c = 0; c < 2; ++c) {
        l.peak[c] = it->second.peak[c];
        l.meanSquare[c] = it->second.seconds > 0.0 ? static_cast<float>(it->second.msTime[c] / it->second.seconds) : 0.0f;
      }
      it->second.read = true;  // (it stays until the next drain: a second reader of this tick sees the same)
    }
    out[i] = l;
  }
}

engine::BusLevel ProjectLink::readTrackLevel(doc::TrackId id) {
  engine::BusLevel l;
  engine::ProjectProgram* program = engine_->program();
  std::lock_guard lock(mutex_);  // the map and the program's published layout change together (compileNow)
  const auto it = levelBus_.find(id.value);
  if (program != nullptr && it != levelBus_.end())
    program->readMeters(std::span<const uint32_t>(&it->second, 1), std::span<engine::BusLevel>(&l, 1));
  return l;
}

bool ProjectLink::modulationLive() const noexcept { return signalLive(false); }

// AQ.8: the curve slots of `targets` whose rings play (0: none). SW.P1: looked up again only for another query or other
// rings (one compare per target otherwise).
const std::vector<uint32_t>& ProjectLink::ringSlotsLocked(ModQuery& q, std::span<const views::ModTarget> targets) const {
  bool same = q.serial == ringSerial_ && q.targets.size() == targets.size();
  for (size_t i = 0; same && i < targets.size(); ++i)
    same = q.targets[i].device == targets[i].device && q.targets[i].param == targets[i].param;
  if (same) return q.slots;
  q.serial = ringSerial_;
  q.targets.assign(targets.begin(), targets.end());
  q.slots.assign(targets.size(), 0);
  for (size_t i = 0; i < targets.size(); ++i)
    if (const auto it = curveIds_.find(std::pair<uint32_t, std::string>{targets[i].device.value, targets[i].param});
        it != curveIds_.end() && curveSlots_[it->second].modulated)
      q.slots[i] = it->second;
  return q.slots;
}

// The ring of curve slot `slot`: where the cables have its control now, and (`sweep`) how far they moved it since the last
// call with `sweep`.
views::ModSweep ProjectLink::readRingLocked(uint32_t slot, bool sweep, bool asleep) {
  views::ModSweep s;
  if (slot == 0) return s;
  CurveEntry& e = curveSlots_[slot];
  s.known = true;
  if (e.ring->ask()) {  // nobody wanted it until now: what it holds is old, and what sleeps runs a block for it
    tapActivity_->refresh();
    e.from = e.at = e.ring->written();
  }
  const uint64_t end = e.ring->written();
  if (asleep || end <= e.from) return s;
  float v = 0.0f;
  if (e.ring->read(0, end - 1, 1, &v) == 1 && std::isfinite(v)) s.now = v;  // bug-mod-ghost
  if (!sweep) return s;
  __m256 up = _mm256_setzero_ps(), down = up;
  alignas(32) float x[256];
  for (uint64_t f = std::max({e.at, e.from, e.ring->oldestReadable()}); f < end;) {
    const uint32_t n = e.ring->read(0, f, static_cast<uint32_t>(std::min<uint64_t>(std::size(x), end - f)), x);
    if (n == 0) break;  // (overtaken by the writer: the next poll)
    for (uint32_t k = n; k < ((n + 7u) & ~7u); ++k) x[k] = 0.0f;
    for (uint32_t k = 0; k < n; k += 8) {  // (a NaN: the second operand)
      const __m256 y = _mm256_load_ps(x + k);
      up = _mm256_max_ps(y, up);
      down = _mm256_min_ps(y, down);
    }
    f += n;
  }
  e.at = end;
  alignas(32) float u[8], d[8];
  _mm256_store_ps(u, up);
  _mm256_store_ps(d, down);
  s.up = *std::max_element(u, u + 8);
  s.down = -*std::min_element(d, d + 8);
  return s;
}

void ProjectLink::readModulation(std::span<const views::ModTarget> targets, std::span<views::ModSweep> out) noexcept {
  const size_t n = std::min(targets.size(), out.size());
  const bool asleep = engine_->asleep();
  std::lock_guard lock(mutex_);
  const std::vector<uint32_t>& slots = ringSlotsLocked(modQuery_[0], targets.first(n));
  for (size_t i = 0; i < n; ++i) out[i] = readRingLocked(slots[i], true, asleep);
}

// bug-mod-ghost: the newest values only, consuming nothing, for the ghosts.
void ProjectLink::readModulationNow(std::span<const views::ModTarget> targets, std::span<views::ModSweep> out) noexcept {
  const size_t n = std::min(targets.size(), out.size());
  const bool asleep = engine_->asleep();
  std::lock_guard lock(mutex_);
  const std::vector<uint32_t>& slots = ringSlotsLocked(modQuery_[1], targets.first(n));
  for (size_t i = 0; i < n; ++i) out[i] = readRingLocked(slots[i], false, asleep);
}

void ProjectLink::read(std::span<const doc::TrackId> ids, std::span<ui::MeterLevels> out) noexcept {
  const size_t n = std::min(ids.size(), out.size());
  std::vector<uint32_t>& buses = readBuses_;  // OPT A8: (kept: a read allocates nothing)
  std::vector<engine::BusLevel>& levels = readLevels_;
  buses.assign(n, kNone);
  levels.assign(n, engine::BusLevel{});
  {
    std::lock_guard lock(mutex_);
    for (size_t i = 0; i < n; ++i)
      if (auto it = levelBus_.find(ids[i].value); it != levelBus_.end()) buses[i] = it->second;
  }
  readLevels(buses, levels);
  // Asleep, nothing runs and every bus is silent; the program's published levels are those of the last block it ran
  // (it restarts the accumulation only when it runs again), which froze the meters lit (T3.17-fix1, M3 review L13).
  if (engine_->asleep())
    for (engine::BusLevel& l : levels) l.peak[0] = l.peak[1] = l.meanSquare[0] = l.meanSquare[1] = 0.0f;
  // OP.2 (pq/app/meter_ballistics.h): fall and hold by time, each meter on its own clock, so the reading is the same
  // at any poll rate and for a track read by several readers.
  const double now = nowSeconds();
  bool lit = false;
  for (size_t i = 0; i < n; ++i) {
    ui::MeterLevels m;
    MeterBallistics& st = meters_[ids[i].value];
    const engine::BusLevel& l = levels[i];
    const double dt = st.advance(now);
    m.channels = 2;
    for (int c = 0; c < 2; ++c) {
      const float pk = l.channels > c ? dbFromLinear(l.peak[c], false) : MeterBallistics::kSilenceDb;
      const float rms = l.channels > c ? dbFromLinear(l.meanSquare[c], true) : -200.0f;
      st.step(c, pk, l.channels > c && l.peak[c] >= 1.0f, now, dt);
      m.peakDb[c] = st.shownPeakDb(c);
      m.rmsDb[c] = rms;
      m.holdDb[c] = st.holdDb[c];
      m.clip[c] = st.clip[c];
      constexpr float kFloor = ui::signal_theme::kMeterFloorDb;  // nothing below it is drawn
      // M4 review M5: a latched clip lamp is not "lit": it is static once drawn (its reset is a click, which redraws),
      // so it must not keep the 30 Hz meter poll (live()) running on an idle UI.
      lit = lit || m.peakDb[c] > kFloor || m.rmsDb[c] > kFloor || m.holdDb[c] > kFloor;
    }
    out[i] = m;
  }
  metersLit_ = lit;
  collectIdle();
}

void ProjectLink::resetClip(doc::TrackId id) noexcept {
  if (auto it = meters_.find(id.value); it != meters_.end()) it->second.clip[0] = it->second.clip[1] = false;
}

// ---- Offline ------------------------------------------------------------------------------------------------


}  // namespace pq::app
