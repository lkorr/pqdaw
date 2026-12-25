// AF.2 (docs/plans/AF.md "How AF.2 changes over"): tracks that sleep: they play their render while their circuit rests.
// A state of the link, not of the document. Nothing starts by itself: requestSleep / requestWake (tests, project_link_autosleep.cpp).
//
//   request    the track must be eligible (readTrackAwake; muted: only what its song reasons say may be ignored), then its
//              render is made or found (FreezeService::requestSleepRender: one lap of the loop, or the song), loaded into a
//              clip slot of its own, and the understudy is built on the compile path: the project lowered with this one
//              track frozen, that one unit compiled, handed to the program (ProjectProgram::setUnderstudy).
//   asleep     asked while the transport runs inside what was rendered; the program falls asleep once both sides agree.
//              Then its live side is cleared on the compile path (clearSleeper; its convolvers here).
//   awake      calm (selected, armed, watched, …) or urgent (an edit that moves the render's key, …): the program's rules.
//              The request is used up; the understudy, the slot and the stream are given back. A stop wakes too, but keeps
//              them: a start sounds from nothing (no tails of what lies before), so it begins live and falls asleep again.
//
// All but the jobs of the compile path runs on the UI thread. Without a request: one test per tick.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <optional>
#include <unordered_map>

#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/document/audibility.h"
#include "pq/document/store.h"
#include "pq/dsp/sample_slot.h"
#include "pq/views/view_context.h"
#include "sleep_reasons.h"

namespace pq::app {

namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr double kAwakeEvery = 0.1;            // s: how often the reasons to stay live are asked again
constexpr double kCalmLimit = 10.0;            // s: a calm wake that finds no agreement becomes an urgent one
// How long a calm wake must agree: as long as its feedback fades (TrackAwake::settle), 1 s at least, 4 s at most and
// whenever the circuit has a delay line or a convolution (their echo may come after a gap in which both sides agree).
constexpr uint32_t kCalmLeast = static_cast<uint32_t>(1.0 / engine::kSleepWindowSeconds + 0.5);
constexpr uint32_t kCalmMost = 4 * kCalmLeast;
constexpr double kListenLimit = 60.0;          // s (at least 4 laps): no agreement: it stays live
constexpr double kSleepPollSeconds = 0.5;
constexpr double kLoopSettle = 1.0;            // s: a loop that is being dragged
constexpr float kCalmTogether = 25.0f;         // % of a core: calm wakes beyond that wait their turn (one always goes)

double nowSeconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::string textOf(uint32_t why) {
  std::string s;
  for (uint32_t k = 0; k < static_cast<uint32_t>(StayLive::Count); ++k)
    if ((why >> k & 1u) != 0) s += (s.empty() ? "" : ", ") + std::string(toText(static_cast<StayLive>(k)));
  return s;
}

// The render document. Arming and monitoring are no edits of it: they wake the track by themselves, calmly.
std::optional<doc::Project> sleepDocument(const doc::Snapshot& s, doc::TrackId track, const FreezeIndex& ix, FreezeSource& source) {
  source = {};
  source.from = s;
  std::optional<doc::Project> d = freezeDocument(*s, track, ix, &source);
  const doc::Track* t = d ? doc::findTrackPtr(*d, track) : nullptr;
  if (t == nullptr || (!t->mixer.arm && t->mixer.monitor == doc::MonitorMode::Auto)) return d;
  doc::DocumentStore store(std::make_shared<const doc::Project>(std::move(*d)));
  if (!store.dispatch(doc::SetTrackArm{track, false}).ok() || !store.dispatch(doc::SetTrackMonitor{track, doc::MonitorMode::Auto}).ok()) return std::nullopt;
  return *store.current();
}

// CP.6b: the ways from a track's mixer to the master, over the document. In doubt it is heard. The common track costs its chain of
// groups; the cables are looked at only where that ends at a mute.
class WaysOut {
public:
  WaysOut(const doc::Project& p, WaysPastMute& past) : p_(p), past_(past) {}
  bool heard(const doc::Track& t) { return heard(t, true); }

private:
  bool heard(const doc::Track& t, bool first) {
    if (t.kind == doc::TrackKind::Master) return true;
    if (std::find(seen_.begin(), seen_.end(), t.id) != seen_.end()) return false;  // (what it was found to reach is counted)
    seen_.push_back(t.id);
    if (!t.mixer.mute || lane(t, doc::ParamKind::TrackMute, 0)) {
      if (outputHeard(t)) return true;
      for (const doc::TrackPtr& r : p_.returns)
        if (r->active && r->id != t.id && sends(t, r->id) && heard(*r, false)) return true;
      if (taken(t.id)) return true;  // (an Audio In: it may be recorded)
    }
    if (first) return false;
    const auto [it, isNew] = past_.inside.try_emplace(t.id.value, false);
    if (isNew) it->second = leavesInside(t);
    return it->second;
  }
  bool taken(doc::TrackId t) {
    if (!past_.taken) {
      ++past_.walks;
      std::vector<uint32_t>& v = past_.taken.emplace();
      for (const doc::Wire& w : doc::wiresOf(p_))
        if (w.mixerOut.valid()) v.push_back(w.mixerOut.value);
      std::sort(v.begin(), v.end());
    }
    return std::binary_search(past_.taken->begin(), past_.taken->end(), t.value);
  }
  bool outputHeard(const doc::Track& t) {
    const doc::Output& o = t.mixer.output;
    if (o.kind == doc::OutputKind::None) return false;
    const doc::Track* to = nullptr;
    if (o.kind == doc::OutputKind::Track) to = doc::findTrackPtr(p_, o.track);
    else if (o.kind == doc::OutputKind::Default)
      doc::forEachTrack(p_, [&](const doc::Track& x, const doc::Track* parent) {
        if (x.id == t.id) to = parent;
      });
    return to == nullptr || to->kind != doc::TrackKind::Group || heard(*to, false);
  }
  static bool lane(const doc::Track& t, doc::ParamKind kind, uint32_t target) {
    return std::any_of(t.lanes.begin(), t.lanes.end(), [&](const doc::LanePtr& l) { return l->param.kind == kind && l->param.target == target; });
  }
  static bool sends(const doc::Track& t, doc::TrackId to) {
    return lane(t, doc::ParamKind::TrackSend, to.value) ||
           std::any_of(t.mixer.sends.begin(), t.mixer.sends.end(), [&](const doc::Send& s) { return s.target == to && s.levelDb > doc::kMinVolumeDb; });
  }
  // Whether a cable, a Send X block or another track's Return X block takes what sounds in `t` elsewhere before its mixer.
  bool leavesInside(const doc::Track& t) {
    std::vector<uint32_t> own;
    own.reserve(t.devices.size());
    for (const doc::DevicePtr& d : t.devices) {
      if (doc::isBusSendDevice(*d)) return true;
      own.push_back(d->id.value);
    }
    std::sort(own.begin(), own.end());
    const auto inside = [&](doc::DeviceId d) { return d.valid() && std::binary_search(own.begin(), own.end(), d.value); };
    ++past_.walks;
    for (const doc::Wire& w : doc::wiresOf(p_))
      if ((inside(w.from) || w.noteSource == t.id) && !inside(w.to) && w.mixer != t.id) return true;
    bool read = false;
    if (t.kind == doc::TrackKind::Return)
      doc::forEachTrack(p_, [&](const doc::Track& x, const doc::Track*) {
        for (const doc::DevicePtr& d : x.devices) read = read || (doc::isBusReturnDevice(*d) && doc::busOf(*d) == t.id);
      });
    return read;
  }

  const doc::Project& p_;
  WaysPastMute& past_;
  std::vector<doc::TrackId> seen_;
};

Unheard whyUnheard(const doc::Project& p, const doc::Track& t, const std::vector<doc::TrackId>* listening, WaysPastMute& past) {
  for (const doc::LanePtr& l : t.lanes)
    if (l->param.kind == doc::ParamKind::TrackMute) return Unheard::No;
  if (t.mixer.mute || !WaysOut(p, past).heard(t)) return Unheard::Muted;
  const auto shut = [&](const std::vector<doc::TrackId>* soloed) {
    const doc::AudibilityMap aud = doc::computeAudibility(p, {.soloed = soloed});
    const doc::TrackAudibility* a = aud.find(t.id);
    return a != nullptr && !a->output && !a->sends;
  };
  return shut(nullptr) && (listening == nullptr || shut(listening)) ? Unheard::Soloed : Unheard::No;
}

}  // namespace

Unheard whyUnheard(const doc::Project& p, const doc::Track& t, const std::vector<doc::TrackId>* listening) {
  WaysPastMute past;
  return whyUnheard(p, t, listening, past);
}

Unheard UnheardTracks::why(const doc::Snapshot& p, const doc::Track& t, const std::vector<doc::TrackId>* listening) {
  const bool same = of_.lock() == p && (listening != nullptr ? to_ && *to_ == *listening : !to_);
  if (!same) {
    of_ = p;
    to_ = listening != nullptr ? std::optional(*listening) : std::nullopt;
    known_.clear();
    ways_.taken.reset();
    ways_.inside.clear();
  }
  const auto [it, isNew] = known_.try_emplace(t.id.value, Unheard::No);
  if (isNew) it->second = whyUnheard(*p, t, listening, ways_);
  return it->second;
}

struct ProjectLink::Sleeper {
  enum class Stage : uint8_t { None, Rendering, Loading, Building, Built };
  doc::TrackId track;
  bool want = false;
  Stage stage = Stage::None;
  std::string why;            // it is live although it was asked to sleep, or why it woke
  SleepEnd end = SleepEnd::Woken;
  uint64_t serial = 0;        // of the job on the compile path that its answer must name
  // What it was rendered from.
  FreezeSource source;
  doc::Snapshot document;
  views::TransportLoop loop;
  bool unheard = false;
  bool unsettled = false;     // CP.6a: no two laps of its last full render agreed: while nobody hears it any lap will do
  FreezeService::Render file;
  SleepRenderStats stats;
  bool cached = false;
  double renderSeconds = 0.0, buildMs = 0.0, clearMs = 0.0;
  media::SampleRef ref;
  uint32_t slot = kNone;
  // The understudy.
  const graph::Schedule* of = nullptr;  // the live unit's schedule when it was built (its mixer is the same while it is)
  bool asked = false;         // it is to fall asleep / asleep
  bool waking = false, urgent = false, give = false;  // give: everything back once it is live
  bool clearing = false;
  double since = 0.0;         // this phase of the change-over
  double notBefore = 0.0;     // a render again (a loop being dragged)
  float cost = 0.0f;          // % of a core, live
  uint32_t calmWindows = engine::kSleepCalmWindows;  // how long it must agree before a calm wake: what it remembers
  engine::SleepInfo info;
};

struct ProjectLink::SleepState {
  std::map<uint32_t, Sleeper> all;  // by track id
  double awakeAt = 0.0;
  uint64_t serial = 0;
  uint64_t compiles = 0;            // compilesPublished_ when the units were last looked at
  struct Told {  // AF.5: what the views show
    uint32_t track = 0;
    views::TrackRender::State state = views::TrackRender::State::None;
    uint8_t percent = 0;
    uint32_t never = 0;  // Never: StayLive bits
    friend bool operator==(const Told&, const Told&) = default;
  };
  std::vector<Told> told, telling;
  UnheardTracks unheard;
};

void ProjectLink::SleepStateDeleter::operator()(SleepState* s) const noexcept { delete s; }
ProjectLink::SleepState* ProjectLink::newSleepState() { return new SleepState; }
Unheard ProjectLink::unheard(const doc::Track& t) const { return sleep_->unheard.why(current_, t, listening()); }
uint64_t ProjectLink::unheardWalks() const noexcept { return sleep_->unheard.walks(); }

// ---- What others ask -------------------------------------------------------------------------------------------------

bool ProjectLink::requestSleep(doc::TrackId track) {
  if (freeze_ == nullptr || !current_ || doc::findTrackPtr(*current_, track) == nullptr) return false;
  Sleeper& s = sleep_->all[track.value];
  s.track = track;
  s.want = true;
  if (!s.waking) s.why.clear();
  sleep_->awakeAt = 0.0;
  pumpSleep();
  tellRenders();
  return s.want;
}

void ProjectLink::requestWake(doc::TrackId track, bool urgent) {
  const auto it = sleep_->all.find(track.value);
  if (it == sleep_->all.end()) return;
  wakeSleeper(it->second, urgent, "asked to wake", SleepEnd::Woken);
  pumpSleep();
  tellRenders();
}

ProjectLink::TrackSleep ProjectLink::trackSleep(doc::TrackId track) const {
  TrackSleep r;
  const auto it = sleep_->all.find(track.value);
  if (it == sleep_->all.end()) return r;
  const Sleeper& s = it->second;
  r.asked = s.want;
  r.why = s.why;
  r.end = s.end;
  r.stats = s.stats;
  r.cached = s.cached;
  r.renderSeconds = s.renderSeconds;
  r.buildMs = s.buildMs;
  r.clearMs = s.clearMs;
  r.frames = s.file.frames;
  r.channels = s.file.channels;
  r.differenceDb = s.info.differenceDb;
  using P = engine::SleepPhase;
  if (s.stage == Sleeper::Stage::Rendering) {
    r.state = TrackSleepState::Rendering;
    r.progress = freeze_ != nullptr ? freeze_->sleepProgress(track) : 0.0f;
  } else if (s.stage == Sleeper::Stage::Loading || s.stage == Sleeper::Stage::Building) {
    r.state = TrackSleepState::Rendering;
    r.progress = 1.0f;
  } else if (s.stage != Sleeper::Stage::None) {
    r.state = s.info.phase == P::Asleep || s.info.phase == P::FallingAsleep  ? TrackSleepState::Asleep
              : s.info.phase == P::Hidden || s.info.phase == P::Waking       ? TrackSleepState::Waking
                                                                             : TrackSleepState::Ready;
    if (s.waking && r.state == TrackSleepState::Asleep) r.state = TrackSleepState::Waking;
  }
  return r;
}

// ---- What the views show (AF.5) ----------------------------------------------------------------------------------------

// Whether the render is heard is the program's word (SleepInfo::phase), not the request's: asleep, and while the live side
// warms up unheard. Not during a fade (20 ms going, up to 300 ms coming back), and an urgent wake takes it back at once: the
// program does what was asked between two ticks, and the icon must not claim a render while the circuit sounds.
void ProjectLink::tellRenders(bool anew) {
  if (ctx_ == nullptr || (sleep_->all.empty() && sleepDue_.empty() && sleepNever_.empty() && sleep_->told.empty() && !anew)) return;
  using R = views::TrackRender;
  using P = engine::SleepPhase;
  using Stage = Sleeper::Stage;
  std::vector<SleepState::Told>& now = sleep_->telling;
  now.clear();
  const auto due = [&](uint32_t id) { return std::find(sleepDue_.begin(), sleepDue_.end(), id) != sleepDue_.end(); };
  const auto percent = [](const Sleeper& s, float p) {
    return s.loop.enabled ? R::kUnknown : static_cast<uint8_t>(100.0f * std::clamp(p, 0.0f, 1.0f));
  };
  bool same = true;
  for (const auto& [id, s] : sleep_->all) {
    SleepState::Told t{id, R::State::None, 0, 0};
    if (s.stage == Stage::None) {
      if (s.want || due(id)) t.state = R::State::Waiting;
      else if (s.end == SleepEnd::Failed && !s.why.empty()) t.state = R::State::Failed;
    } else if (s.stage == Stage::Rendering) {
      const bool runs = freeze_ != nullptr && freeze_->sleepRuns(s.track);
      t.state = runs ? R::State::Rendering : R::State::Waiting;
      if (runs) t.percent = percent(s, freeze_->sleepProgress(s.track));
    } else if (s.stage != Stage::Built) {
      t.state = R::State::Rendering;
      t.percent = percent(s, 1.0f);
    } else {
      const bool heard = (s.info.phase == P::Asleep || s.info.phase == P::Hidden) && !(s.waking && s.urgent);
      if (heard) t.state = R::State::Playing;
      else if (s.want) t.state = s.give ? R::State::Waiting : R::State::Ready;  // (give: that render is of no use any more)
    }
    if (t.state == R::State::None) continue;
    if (t.state == R::State::Failed) same = same && ctx_->renders()->of(s.track).why == s.why;
    now.push_back(t);
  }
  for (const uint32_t id : sleepDue_)
    if (sleep_->all.count(id) == 0) now.push_back({id, R::State::Waiting, 0, 0});
  const size_t under = now.size();
  for (const std::pair<uint32_t, uint32_t>& n : sleepNever_)
    if (std::none_of(now.begin(), now.begin() + static_cast<std::ptrdiff_t>(under), [&](const auto& t) { return t.track == n.first; }))
      now.push_back({n.first, R::State::Never, 0, n.second});
  std::sort(now.begin(), now.end(), [](const auto& a, const auto& b) { return a.track < b.track; });
  if (same && !anew && now == sleep_->told) return armSleepPoll();
  std::swap(sleep_->told, sleep_->telling);
  armSleepPoll();
  views::TrackRenders::States states;
  states.reserve(sleep_->told.size());
  for (const SleepState::Told& t : sleep_->told) {
    R r;
    r.state = t.state;
    r.percent = t.percent;
    if (t.state == R::State::Failed) r.why = sleep_->all.at(t.track).why;
    if (t.state == R::State::Never) r.why = std::string(whyNever(t.never));
    states.emplace_back(t.track, std::move(r));
  }
  ctx_->renders()->set(std::move(states));
}

void ProjectLink::pollSleep() {
  sleepPollArmed_ = false;
  if (parked() || ctx_ == nullptr) return;  // (unpark arms it again)
  pumpAutoSleep();
  takeLoadedSamples();  // (a render's file whose post was lost, or without a poster: else only playhead() would find it)
  pumpSleep();
  tellRenders();
}

void ProjectLink::armSleepPoll() {
  if (sleepPollArmed_ || !sleepTimer_ || parked()) return;
  using S = views::TrackRender::State;
  if (std::none_of(sleep_->told.begin(), sleep_->told.end(), [](const auto& t) { return t.state == S::Waiting || t.state == S::Rendering; }) &&
      std::none_of(sleep_->all.begin(), sleep_->all.end(), [](const auto& x) { return x.second.waking; }))
    return;
  sleepPollArmed_ = true;
  sleepTimer_(kSleepPollSeconds);
}

void ProjectLink::forgetFailure(uint32_t track) {
  for (auto& [id, s] : sleep_->all)
    if ((track == 0 || id == track) && !s.want && s.stage == Sleeper::Stage::None) s.end = SleepEnd::Woken;
}

// ---- Waking ------------------------------------------------------------------------------------------------------------

uint32_t ProjectLink::sleepUnit(doc::TrackId track) const {
  const engine::ProjectProgram* program = engine_ ? engine_->program() : nullptr;
  if (program == nullptr) return kNone;
  std::lock_guard lock(mutex_);
  const auto it = meterBus_.find(track.value);
  return it != meterBus_.end() && it->second < program->layout().busProducer.size() ? program->layout().busProducer[it->second] : kNone;
}

// The track goes live; what it held is given back (pumpSleep, once it is).
void ProjectLink::wakeSleeper(Sleeper& s, bool urgent, std::string why, SleepEnd end) {
  if (s.want) s.end = end;
  s.want = false;
  if (!why.empty()) s.why = std::move(why);
  if (s.stage != Sleeper::Stage::Built) {
    giveSleeper(s);
    return;
  }
  s.give = true;
  leaveSleep(s, urgent);
}

void ProjectLink::leaveSleep(Sleeper& s, bool urgent) {
  s.asked = false;
  if (s.waking && (s.urgent || !urgent)) return;
  if (!s.waking) s.since = nowSeconds();
  s.waking = true;
  s.urgent = urgent;
  if (urgent || calmTurn(s)) {
    if (engine::ProjectProgram* program = engine_->program())
      program->askSleep(sleepUnit(s.track), urgent ? engine::SleepWant::Urgent : engine::SleepWant::Live, s.calmWindows);
    engine_->wake();
  }
  if (freeze_) freeze_->holdSleepRenders(true);
}

// Whether a calm wake may begin now: those that run are cheap together, or there is none.
bool ProjectLink::calmTurn(const Sleeper& s) const {
  float sum = s.cost;
  bool other = false;
  for (const auto& [id, x] : sleep_->all)
    if (&x != &s && x.waking && (x.info.phase == engine::SleepPhase::Hidden || x.info.phase == engine::SleepPhase::Waking)) {
      sum += x.cost;
      other = true;
    }
  return !other || sum <= kCalmTogether;
}

// Render, slot, sample: back (nothing plays them any more).
void ProjectLink::giveSleeper(Sleeper& s) {
  if (freeze_) freeze_->dropSleepRender(s.track);
  s.serial = 0;  // (an answer of the compile path comes to nobody)
  if (!s.file.path.empty()) {
    std::lock_guard lock(loadMutex_);
    if (const auto it = loaded_.find(s.file.path); it != loaded_.end() && it->second.done) loaded_.erase(it);
  }
  const bool published = s.slot != kNone;
  s.ref = {};
  s.file = {};
  s.slot = kNone;
  s.of = nullptr;
  s.stage = Sleeper::Stage::None;
  s.asked = s.waking = s.urgent = s.give = s.clearing = false;
  s.info = {};
  s.source = {};
  s.document = {};
  if (published) {
    if (current_) publishAudio(*current_);
    std::lock_guard lock(mutex_);
    releaseFrozenSlot(s.track.value | kSleepSlotKey);
  }
}

// publishAudio: the sleep renders, each in its slot (a file that is not loaded yet is asked for).
void ProjectLink::sleepSlots(const std::function<void(const FrozenPub&, Ticks, Ticks)>& add) {
  for (auto& [id, s] : sleep_->all) {
    if (s.slot == kNone || s.file.path.empty()) continue;
    if (s.ref == nullptr) {
      requestLoad(s.file.path);  // (a no-op while it loads)
      std::lock_guard lock(loadMutex_);
      if (const auto l = loaded_.find(s.file.path); l != loaded_.end() && l->second.done) s.ref = l->second.ref;
    }
    if (s.ref == nullptr) continue;
    FrozenPub f;
    f.render = s.file;
    f.ref = s.ref;
    f.slot = s.slot;
    add(f, s.loop.enabled ? s.loop.start : 0, s.loop.enabled ? s.loop.end : 0);
  }
}

// A Reset (New / Open), another engine: what sleeps is gone with it.
void ProjectLink::clearSleepers() {
  forgetAutoSleep();  // AF.3
  if (sleep_->all.empty()) return tellRenders();  // (AF.5: those that only waited)
  auto all = std::exchange(sleep_->all, {});
  for (auto& [id, s] : all) giveSleeper(s);
  if (freeze_) freeze_->holdSleepRenders(false);
  tellRenders();
}

void ProjectLink::dropSleepers() noexcept { sleep_->all.clear(); }

// Before a document change is applied: a track whose render no longer says what the document does wakes first.
void ProjectLink::sleepOnChange() {
  if (sleep_->all.empty() || !current_) return;
  std::optional<FreezeIndex> ix;
  sleep_->awakeAt = 0.0;
  for (auto& [id, s] : sleep_->all) {
    if (s.stage == Sleeper::Stage::None) continue;
    const doc::Track* t = doc::findTrackPtr(*current_, s.track);
    if (t == nullptr) {
      wakeSleeper(s, true, "deleted", SleepEnd::Woken);
      continue;
    }
    if (s.unheard && unheard(*t) == Unheard::No) {
      wakeSleeper(s, true, "heard again", SleepEnd::Heard);
      continue;
    }
    if (!ix) ix.emplace(*current_);
    if (s.source.unchangedIn(current_, *ix)) continue;
    FreezeSource source;
    const std::optional<doc::Project> d = sleepDocument(current_, s.track, *ix, source);
    if (d && s.document && sameRenderDocument(*s.document, *d)) s.source = std::move(source);
    else wakeSleeper(s, true, "edited", SleepEnd::Edited);
  }
  tellRenders();
}

// Before a transport command is posted.
void ProjectLink::sleepOnTransport(const engine::TransportCommand& c) {
  using K = engine::TransportCommandKind;
  for (auto& [id, s] : sleep_->all) {
    if (s.stage == Sleeper::Stage::None) continue;
    if (c.kind == K::SetLoop) {
      const bool same = c.loopEnabled == s.loop.enabled && (!c.loopEnabled || (c.loopStart == s.loop.start && c.loopEnd == s.loop.end));
      if (same) continue;
      const bool again = s.want;
      wakeSleeper(s, true, "the loop changed");
      s.want = again;  // (rendered again once the loop stands still)
      s.notBefore = nowSeconds() + kLoopSettle;
    } else if (s.stage == Sleeper::Stage::Built && (s.asked || s.waking) &&  // (waking: calmly, what is heard is the render)
               (c.kind == K::Stop || ((c.kind == K::Locate || c.kind == K::Play) && s.loop.enabled &&
                                      (c.tick < s.loop.start || c.tick >= s.loop.end)))) {
      leaveSleep(s, true);
    }
  }
  tellRenders();
}

// ---- The tick ------------------------------------------------------------------------------------------------------------

void ProjectLink::pumpSleep() {
  if (sleep_->all.empty() || !current_ || freeze_ == nullptr || engine_->program() == nullptr) return;
  engine::ProjectProgram& program = *engine_->program();
  using Stage = Sleeper::Stage;
  using P = engine::SleepPhase;
  const double now = nowSeconds();
  // The renders that ended.
  for (FreezeService::SleepResult& r : freeze_->takeSleepResults()) {
    const auto it = sleep_->all.find(r.file.track.value);
    if (it == sleep_->all.end() || it->second.stage != Stage::Rendering) continue;
    Sleeper& s = it->second;
    s.stats = r.stats;
    s.cached = r.cached;
    s.renderSeconds = r.renderSeconds;
    if (!s.unheard) s.unsettled = !r.ok && r.stats.unsettled;
    if (!r.ok) {
      const doc::Track* t = doc::findTrackPtr(*current_, s.track);
      if (s.unsettled && !s.unheard && t != nullptr && unheard(*t) != Unheard::No) {
        s.stage = Stage::None;  // (asked for again below, as it is)
        sleep_->awakeAt = 0.0;
      } else {
        wakeSleeper(s, true, r.error);
      }
      continue;
    }
    s.file = std::move(r.file);
    s.stage = Stage::Loading;
    s.slot = slotForTrack(doc::TrackId{s.track.value | kSleepSlotKey | kFrozenSlotKey});
    if (s.slot == kNone) wakeSleeper(s, true, "the project has no room for one more recording");
    else publishAudio(*current_);
  }
  // What the compile path built or cleared.
  std::vector<SleepAnswer> answers;
  {
    std::lock_guard lock(mutex_);
    answers.swap(sleepAnswers_);
  }
  for (SleepAnswer& a : answers) {
    const auto it = sleep_->all.find(a.track);
    if (it == sleep_->all.end() || it->second.serial != a.serial) {
      if (a.built && a.error.empty()) (void)program.dropUnderstudy(sleepUnit(doc::TrackId{a.track}));  // (asked for nothing yet)
      continue;
    }
    Sleeper& s = it->second;
    if (!a.built) {
      s.clearing = false;
      s.clearMs = a.ms;
      continue;
    }
    s.buildMs = a.ms;
    if (!a.error.empty()) {
      wakeSleeper(s, true, a.error);
      continue;
    }
    s.of = a.of;
    if (a.delays) s.calmWindows = kCalmMost;
    s.stage = Stage::Built;
  }
  // The reasons to stay live.
  std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> why;  // and how long a calm wake must agree
  bool looked = false;
  const bool active = std::any_of(sleep_->all.begin(), sleep_->all.end(), [](const auto& x) { return x.second.want; });
  if (active && now >= sleep_->awakeAt) {
    for (const TrackAwake& a : readTrackAwake()) {
      const double windows = std::ceil(a.settle / engine::kSleepWindowSeconds);
      why.emplace(a.track.value, std::pair{a.why, a.convolves || !(windows < kCalmMost) ? kCalmMost : std::max(kCalmLeast, static_cast<uint32_t>(windows))});
      looked = true;
    }
    if (looked) sleep_->awakeAt = now + kAwakeEvery;
  }
  // The units after a compile (a new mixer: the understudy's is the old one).
  std::unordered_map<uint32_t, const graph::Schedule*> units;
  if (const uint64_t n = compilesPublished_.load(std::memory_order_acquire); n != sleep_->compiles) {
    std::unique_lock lock(compileMutex_, std::try_to_lock);
    if (lock.owns_lock() && deferred_.empty() && compiler_ && lowered_) {
      sleep_->compiles = n;
      const std::vector<uint32_t>& unitOf = compiler_->partition().unitOf;
      for (size_t i = 0; i < lowered_->trackIds.size() && i < unitOf.size(); ++i)
        if (unitOf[i] < compiler_->numUnits()) units.emplace(lowered_->trackIds[i].value, sleepDelayed(unitOf[i]) ? nullptr : compiler_->unit(unitOf[i]).schedule.get());
    }
  }
  const bool known = report_.commands >= commandsPosted_;
  const bool playing = known && report_.playing && !report_.countingIn;
  bool waking = false;
  for (auto& [id, s] : sleep_->all) {
    const doc::Track* t = doc::findTrackPtr(*current_, s.track);
    if (looked && s.want) {
      const auto it = why.find(id);
      const bool silent = t != nullptr && unheard(*t) != Unheard::No;
      const uint32_t w = it == why.end() ? kNone : silent ? it->second.first & kNeverReasons : it->second.first;
      if (w != 0) wakeSleeper(s, (w & ~kCalmReasons) != 0, it == why.end() ? "not a track that plays" : textOf(w), SleepEnd::Woken);
      else if (s.stage == Stage::None && !s.waking && now >= s.notBefore) {
        s.unheard = silent && (it->second.first != 0 || s.unsettled);
        s.calmWindows = it->second.second;
        s.loop = loop_;
        if (!s.loop.enabled) s.loop = {0, 0, false};
        FreezeIndex ix(*current_);
        std::optional<doc::Project> d = sleepDocument(current_, s.track, ix, s.source);
        if (!d) {
          wakeSleeper(s, true, "it has nothing to record");
          continue;
        }
        s.document = std::make_shared<const doc::Project>(std::move(*d));
        s.why.clear();
        for (const TrackCost& c : readTrackCosts())
          if (c.track == s.track) s.cost = c.steady / static_cast<float>(std::max(1u, c.members));
        FreezeService::SleepRequest rq;
        rq.track = s.track;
        rq.document = s.document;
        rq.loop = s.loop.enabled;
        rq.unheard = s.unheard;
        rq.from = s.loop.start;
        rq.to = s.loop.end;
        rq.dir = sleepDir();
        rq.projectDir = ctx_ != nullptr ? ctx_->projectDir() : cfg_.projectDir;
        s.stage = Stage::Rendering;
        freeze_->requestSleepRender(std::move(rq));
      }
    }
    if (s.stage == Stage::Loading) {
      bool done = false;
      std::string error;
      {
        std::lock_guard lock(loadMutex_);
        if (const auto l = loaded_.find(s.file.path); l != loaded_.end() && l->second.done) {
          done = true;
          error = l->second.error;
        }
      }
      if (done && s.ref == nullptr && !error.empty()) wakeSleeper(s, true, error);
      else if (s.ref != nullptr) {
        s.stage = Stage::Building;
        s.serial = ++sleep_->serial;
        postSleepJob(SleepJob{true, id, s.serial, s.slot, s.file.channels == 1});
      }
    }
    if (s.stage != Stage::Built) continue;
    const uint32_t unit = sleepUnit(s.track);
    s.info = program.sleepInfo(unit);
    if (!s.info.understudy || s.info.evicted) {  // (a topology it does not fit into; a deleted track's went with its unit)
      (void)program.askSleep(unit, engine::SleepWant::Live);
      if (s.info.understudy && !program.dropUnderstudy(unit).ok()) {
        waking = true;
        continue;
      }
      if (s.why.empty()) s.why = "its connections changed";
      const bool again = s.want;
      giveSleeper(s);
      s.want = again && t != nullptr;
      continue;
    }
    if (const auto u = units.find(id); u != units.end() && u->second != s.of && !s.give) {
      const bool again = s.want;
      wakeSleeper(s, true, "its mixer changed");
      s.want = again;
    }
    if (s.info.starved && !s.give) wakeSleeper(s, true, "the disk is too slow");  // (it wakes already: the program saw it first)
    if (s.info.phase == P::Asleep && !s.info.cleared && !s.clearing) {
      s.clearing = true;
      s.serial = ++sleep_->serial;
      postSleepJob(SleepJob{false, id, s.serial, 0, false});
    }
    if (s.waking) {
      if (s.info.phase == P::Asleep) s.since = now;  // (waiting for its turn is no search for agreement)
      if (!s.urgent && (now - s.since > kCalmLimit || (known && !playing))) leaveSleep(s, true);  // (or it stopped by itself)
      else if (!s.urgent && s.info.phase == P::Asleep && s.info.cleared && calmTurn(s)) {
        program.askSleep(unit, engine::SleepWant::Live, s.calmWindows);
        engine_->wake();
      }
      if (s.info.phase != P::Live) {
        waking = true;
        continue;
      }
      s.waking = s.urgent = false;
      if (s.give) {
        if (!program.dropUnderstudy(unit).ok()) {
          s.waking = waking = true;
          continue;
        }
        const bool again = s.want;
        giveSleeper(s);
        s.want = again;
        continue;
      }
    }
    const bool inside = playing && (!s.loop.enabled || (report_.tick >= s.loop.start && report_.tick < s.loop.end));
    if (s.want && !s.asked && inside) {
      s.asked = program.askSleep(unit, s.unheard ? engine::SleepWant::SleepUnheard : engine::SleepWant::Sleep);
      s.since = now;
    } else if (s.asked && known && !playing) {  // (it stopped by itself)
      leaveSleep(s, true);
      waking = true;
    } else if (s.asked && s.info.phase == P::Listening) {
      double limit = kListenLimit;
      if (s.loop.enabled) limit = std::max(limit, 4.0 * static_cast<double>(s.file.frames) / cfg_.sampleRate);
      if (static_cast<double>(s.info.windows) * engine::kSleepWindowSeconds > limit) {
        char db[96];
        std::snprintf(db, sizeof(db), "it does not sound the same every time it plays (its recording differs by %.0f dB)", static_cast<double>(s.info.differenceDb));
        wakeSleeper(s, true, db);
      }
    }
  }
  freeze_->holdSleepRenders(waking || backgroundHold_ || recordingActive());
  if (sleepClearing_ && std::all_of(sleep_->all.begin(), sleep_->all.end(), [](const auto& x) { return x.second.stage == Stage::None; })) {
    sleepClearing_ = false;  // AF.3: what played a render has given it back
    freeze_->tidySleepRenders(sleepDir(), true);
  }
}

// ---- The compile path ----------------------------------------------------------------------------------------------------

void ProjectLink::postSleepJob(const SleepJob& j) {
  if (!cfg_.compileThread) {
    runSleepJob(j);
    return;
  }
  {
    std::lock_guard lock(mutex_);
    sleepJobs_.push_back(j);
  }
  cv_.notify_all();
}

void ProjectLink::runSleepJob(const SleepJob& j) {
  SleepAnswer a;
  a.track = j.track;
  a.serial = j.serial;
  a.built = j.build;
  std::lock_guard compileLock(compileMutex_);
  const double t0 = nowSeconds();
  if (j.build) a.error = buildUnderstudy(j, a);
  else clearLiveSide(doc::TrackId{j.track});
  a.ms = (nowSeconds() - t0) * 1e3;
  std::lock_guard lock(mutex_);
  sleepAnswers_.push_back(std::move(a));
}

// compileMutex_ held; the unit sleeps and cannot wake before clearSleeper: its state outside the image first.
void ProjectLink::clearLiveSide(doc::TrackId track) {
  std::vector<std::shared_ptr<dsp::SampleSlot>> slots;
  {
    std::lock_guard lock(mutex_);
    if (loweredFrom_)
      for (const MetaSlot& m : metaSlots_)
        if (m.live && m.convolve && m.sample)
          if (const doc::Track* t = doc::findDevice(*loweredFrom_, m.device).track; t != nullptr && t->id == track) slots.push_back(m.sample);
  }
  engine::ProjectProgram* program = engine_->program();
  const uint32_t unit = sleepUnit(track);
  if (program == nullptr || program->sleepInfo(unit).phase != engine::SleepPhase::Asleep) return;
  for (const auto& s : slots) s->resetConvolver();
  (void)program->clearSleeper(unit);
}

// Whether the compensation plan delays what unit `u` (compiler_'s) reads: its render has no such delay.
bool ProjectLink::sleepDelayed(uint32_t u) const {  // compileMutex_ held
  if (!lastPlan_) return false;
  const engine::CompensationPlan& p = *lastPlan_;
  return (u < p.delays.size() && !p.delays[u].empty()) || (u < p.clipDelays.size() && !p.clipDelays[u].empty()) ||
         (u < p.eventDelay.size() && p.eventDelay[u] != 0);
}

// compileMutex_ held. "" with the live unit's schedule and what it remembers, or why not.
std::string ProjectLink::buildUnderstudy(const SleepJob& j, SleepAnswer& a) {
  engine::ProjectProgram* program = engine_->program();
  if (program == nullptr || !compiler_ || !lowered_ || !loweredFrom_ || !deferred_.empty() || program->topologyPending())
    return "the project was being changed at that moment";
  const auto at = std::find(lowered_->trackIds.begin(), lowered_->trackIds.end(), doc::TrackId{j.track});
  if (at == lowered_->trackIds.end()) return "it is not playing";
  const auto index = static_cast<uint32_t>(at - lowered_->trackIds.begin());
  const uint32_t liveUnit = compiler_->partition().unitOf[index];
  if (compiler_->partition().units[liveUnit].merged()) return std::string(whyNever(bit(StayLive::Merged)));
  if (sleepDelayed(liveUnit)) return "it is delayed to stay in time with a track that has latency";
  // The project with this track frozen.
  doc::DocumentStore store(loweredFrom_);
  if (Status s = store.dispatch(doc::SetTrackFrozen{doc::TrackId{j.track}, true}); !s.ok()) return s.error().message;
  std::unordered_map<uint32_t, uint32_t> frozen;
  {
    std::lock_guard lock(mutex_);
    frozen = frozenReady_;
  }
  frozen[j.track] = j.slot | (j.mono ? kFrozenMonoBit : 0u);
  doc::LowerOptions lo = lowerOptions(std::move(frozen));
  CutSet cut;
  {
    std::lock_guard lock(cutMutex_);
    cut = cut_;
  }
  if (!cut.empty()) lo.cutWires = [&](doc::WireId w) { return cut.count(w.value) != 0; };
  auto lowered = doc::lower(*store.current(), lo, lowered_.get());
  if (!lowered.ok()) return lowered.error().message;
  doc::LoweredProject& lp = lowered.value();
  lp.graph.tracks[index].shadow = true;  // (its displays are the live circuit's: no taps of its own, AQ.8)
  if (lp.trackIds != lowered_->trackIds) return "other tracks depend on what is inside it";
  for (size_t i = 0; i < lp.patches.size(); ++i)
    if (i != index && lp.patches[i] != lowered_->patches[i]) return "another track takes a signal from inside it";
  engine::ProjectCompiler side = *compiler_;  // (its units are shared; `compiler_` stays what the program runs)
  std::vector<engine::ProjectParamLink> links;
  std::vector<std::string> keys;
  keys.reserve(lp.params.size());
  for (const doc::LoweredParam& x : lp.params) keys.push_back(paramSlotKey(*loweredFrom_, x.key));
  const std::vector<uint32_t> slots = slotsForParams(keys, compiled_.load(std::memory_order_acquire));  // VS.49: as the circuit it stands in for
  for (size_t i = 0; i < slots.size(); ++i)
    if (slots[i] != kNone) links.push_back({lp.params[i].track, lp.params[i].name, slots[i]});
  side.setParamLinks(std::move(links));
  side.setOnBind({});  // (no probes, no cost meters: those are the live circuit's)
  const engine::UnitBackend jit = compile::jitUnitBackend(true);
  const uint32_t dirty[1] = {index};
  auto tb = side.rebuild(lp.graph, dirty, jit_ != nullptr ? &jit : nullptr);
  if (!tb.ok()) return tb.error().message;
  if (tb.value().compiled != 1) return "another track takes a signal from inside it";
  const uint32_t unit = side.partition().unitOf[index];
  engine::UnitImage image = std::move(tb.value().units[unit].image);
  // Its buses, as the running layout numbers them.
  const engine::ProjectLayout& from = tb.value().layout;
  uint32_t liveIndex = kNone;
  {
    std::lock_guard lock(mutex_);
    const engine::ProjectLayout& to = program->layout();
    auto map = [&](engine::BusRef& r) {
      if (r.bus == engine::kNoBus) return true;
      const auto it = std::find(to.busKey.begin(), to.busKey.end(), from.busKey[r.bus]);
      if (it == to.busKey.end() || to.busWidth[static_cast<size_t>(it - to.busKey.begin())] != from.busWidth[r.bus]) return false;
      r.bus = static_cast<uint32_t>(it - to.busKey.begin());
      return true;
    };
    bool fits = true;
    for (engine::BusRef& r : image.in) fits = map(r) && fits;
    for (engine::BusRef& r : image.out) fits = map(r) && fits;
    if (!fits) return "its recording has another number of channels";
    const auto it = meterBus_.find(j.track);
    if (it != meterBus_.end()) liveIndex = to.busProducer[it->second];
  }
  if (liveIndex == kNone) return "it has no output";
  for (const std::string& k : compiler_->unit(liveUnit).writeKeys) {  // a bus only the circuit fills must have no reader
    const std::vector<std::string>& w = side.unit(unit).writeKeys;
    if (std::find(w.begin(), w.end(), k) != w.end()) continue;
    for (uint32_t u = 0; u < compiler_->numUnits(); ++u)
      if (const std::vector<std::string>& r = compiler_->unit(u).readKeys; u != liveUnit && std::find(r.begin(), r.end(), k) != r.end())
        return "another track takes a signal from inside it";
  }
  if (Status s = program->setUnderstudy(liveIndex, std::move(image)); !s.ok()) return s.error().message;
  a.of = compiler_->unit(liveUnit).schedule.get();
  a.delays = std::max(a.of->state.globalBytes, a.of->state.voiceBytes) >= cfg_.sampleRate * sizeof(float);
  return {};
}

}  // namespace pq::app
