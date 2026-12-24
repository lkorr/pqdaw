// AF.3 (docs/plans/AF.md "Rules"): heavy tracks nobody touches fall asleep by themselves. sleep_policy.h decides; this
// file tells it, once a second, what each track costs, when it was last touched, what the project would cost with every
// track awake, and how its requests ended. Everything on the UI thread; off, one test per tick.
//
//   cost     readTrackCosts' `steady`, read kCostsEvery while the transport runs and averaged over kCostSeconds, only
//            while the track plays live: asleep it keeps what it cost awake.
//   load     the CPU meter's own figure (setEngineLoad: callback time / wall time) plus what the sleeping tracks save.
//            Costs are summed over the threads and the meter is not, so with a worker pool a cost counts by the share the
//            meter shows of the sum (`ratio`). Seconds in which a track renders or wakes, or the set of sleeping ones
//            changed are not counted.
//   touched  an edit that moves the track's freeze document (looked at once a second, only for tracks dear enough to
//            matter; a mapped knob is such an edit), or a calm reason: selected, open clip / devices / circuit, armed,
//            monitored, a watched display; an automated knob turned by hand.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <optional>
#include <vector>

#include "sleep_reasons.h"

namespace pq::app {

namespace {
constexpr double kEvery = 1.0, kCostsEvery = 0.05;      // s
constexpr double kCostSeconds = 10.0, kLoadSeconds = 5.0;  // smoothing
constexpr uint32_t kCostReadings = 3;                   // s of playback before a cost counts
constexpr uint32_t kTouchReasons = kCalmReasons | bit(StayLive::Override);
float toward(float from, float to, double dt, double seconds) { return from + static_cast<float>(1.0 - std::exp(-dt / seconds)) * (to - from); }
}  // namespace

struct ProjectLink::AutoState {
  struct Watch {
    float cost = 0.0f;       // awake, % of a core
    uint32_t readings = 0;
    bool asked = false, slept = false;
    bool sourced = false;    // `source` and `document` hold what it played when last looked at
    FreezeSource source;
    std::optional<doc::Project> document;
  };
  SleepPolicy policy;
  std::map<uint32_t, Watch> tracks;
  doc::Snapshot seen;
  double at = -1.0, costsAt = -1.0;  // the last tick; the last reading of the costs
  float load = -1.0f;                // the meter with every track awake (%; < 0: not known)
  float ratio = 1.0f;                // of a summed cost, what the meter shows
  bool steady = false;               // the last tick found playback that nothing disturbs, with `asleep`
  std::vector<uint32_t> asleep;
};

void ProjectLink::AutoStateDeleter::operator()(AutoState* s) const noexcept { delete s; }
ProjectLink::AutoState* ProjectLink::newAutoState() { return new AutoState; }

void ProjectLink::forgetAutoSleep() {
  *auto_ = AutoState{};
  sleepDue_.clear();
  sleepNever_.clear();
}

void ProjectLink::setAutoSleep(const AutoSleep& a) {
  if (freeze_ != nullptr && a.diskBytes != autoSleep_.diskBytes) {
    freeze_->setSleepLimit(a.diskBytes);
    if (freeze_->sleepBytes()) countSleepRenders();  // (what is over it goes)
  }
  const bool off = autoSleep_.on && !a.on;
  autoSleep_ = a;
  if (!off) return;
  std::vector<doc::TrackId> asked;
  for (const auto& [id, w] : auto_->tracks)
    if (w.asked) asked.push_back(doc::TrackId{id});
  forgetAutoSleep();
  for (const doc::TrackId t : asked) requestWake(t, false);
  forgetFailure(0);  // AF.5: off, no track says why it could not
  tellRenders();
}

void ProjectLink::holdBackgroundRenders(bool on) {
  backgroundHold_ = on;
  if (on && freeze_ != nullptr) freeze_->holdSleepRenders(true);
  if (!on) pumpSleep();
}

std::string ProjectLink::sleepDir() { return !cfg_.sleepDir.empty() ? cfg_.sleepDir : freezeCacheDir() + "/cache/sleep"; }

void ProjectLink::countSleepRenders() {
  if (freeze_ != nullptr) freeze_->tidySleepRenders(sleepDir(), false);
}

void ProjectLink::clearSleepRenders() {
  if (freeze_ == nullptr) return;
  freeze_->tidySleepRenders(sleepDir(), true);
  std::vector<doc::TrackId> hold;
  if (current_)
    doc::forEachTrack(*current_, [&](const doc::Track& t, const doc::Track*) {
      if (const TrackSleep s = trackSleep(t.id); s.state != TrackSleepState::Live) hold.push_back(t.id);
    });
  if (hold.empty()) return;
  sleepClearing_ = true;
  for (const doc::TrackId t : hold) requestWake(t, false);
}

double ProjectLink::awakeLoad() const {
  return !auto_->asleep.empty() && auto_->load >= 0.0f ? static_cast<double>(auto_->load) : -1.0;
}

void ProjectLink::pumpAutoSleep() {
  if (!autoSleep_.on || parked() || freeze_ == nullptr || !current_ || engine_->program() == nullptr) return;
  AutoState& st = *auto_;
  const double now = cfg_.policyClock != nullptr
                         ? cfg_.policyClock()
                         : std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  const bool playing = report_.commands >= commandsPosted_ && report_.playing && !report_.countingIn;
  if (playing && now - st.costsAt >= kCostsEvery) {
    st.costsAt = now;
    (void)readTrackCosts();
  }
  if (st.at >= 0.0 && now - st.at < kEvery) return;
  const std::span<const TrackAwake> awake = readTrackAwake();
  if (awake.empty()) return;  // (a compile: at the next tick)
  const double dt = st.at >= 0.0 ? now - st.at : kEvery;
  st.at = now;
  st.policy.trackPercent = autoSleep_.trackPercent;
  st.policy.projectPercent = autoSleep_.projectPercent;
  const std::span<const TrackCost> costs = readTrackCosts();
  const float least = std::min(SleepPolicy::kMutedShare * autoSleep_.trackPercent, SleepPolicy::kBusyLeast);

  // ---- each track: how its request ended, what it costs, whether it was touched -----------------------------------------
  std::vector<SleepPolicy::Track> tracks;
  sleepNever_.clear();
  std::vector<uint32_t> asleep;
  std::map<uint32_t, float> now_;  // what each costs at this moment
  bool rendering = false, waking = false;
  std::optional<FreezeIndex> ix;
  for (const TrackAwake& a : awake) {
    const doc::Track* t = doc::findTrackPtr(*current_, a.track);
    if (t == nullptr) continue;
    AutoState::Watch& w = st.tracks[a.track.value];
    const TrackSleep s = trackSleep(a.track);
    if (w.asked) {
      if (s.state == TrackSleepState::Asleep && !w.slept) {
        w.slept = true;
        st.policy.slept(a.track.value, now);
      } else if (!s.asked) {
        w.asked = w.slept = false;
        st.policy.ended(a.track.value, now, s.end);
      }
    }
    if (s.state == TrackSleepState::Asleep) asleep.push_back(a.track.value);
    rendering |= s.state == TrackSleepState::Rendering;
    waking |= s.state == TrackSleepState::Waking;
    for (const TrackCost& c : costs)
      if (c.track == a.track) {
        now_[a.track.value] = c.percent;
        if (playing && s.state == TrackSleepState::Live && std::isfinite(c.steady)) {
          w.cost = w.readings == 0 ? c.steady : toward(w.cost, c.steady, dt, kCostSeconds);
          ++w.readings;
        }
      }
    if ((a.why & kTouchReasons) != 0) st.policy.touch(a.track.value, now, false);
    if (w.cost >= least && (!w.sourced || current_ != st.seen)) {
      if (!ix) ix.emplace(*current_);
      if (!w.sourced || !w.source.unchangedIn(current_, *ix)) {
        FreezeSource source;
        source.from = current_;
        std::optional<doc::Project> d = freezeDocument(*current_, a.track, *ix, &source);
        if (w.sourced && !(d && w.document && sameRenderDocument(*w.document, *d))) {
          st.policy.touch(a.track.value, now, true);
          forgetFailure(a.track.value);  // AF.5
        }
        w.source = std::move(source);
        w.document = std::move(d);
        w.sourced = true;
      }
    }
    const Unheard silent = unheard(*t);
    const uint32_t why = silent != Unheard::No ? a.why & kNeverReasons : a.why;
    tracks.push_back({.id = a.track.value,
                      .cost = w.readings >= kCostReadings ? w.cost : 0.0f,
                      .may = why == 0,
                      .unheard = silent != Unheard::No,
                      .muted = silent == Unheard::Muted,
                      .asked = w.asked});
    // Dear enough by itself to go (as SleepPolicy), if it could.
    const uint32_t never = why & kLastingReasons;
    if (never != 0 && !t->frozen && tracks.back().cost >= (silent != Unheard::No ? SleepPolicy::kMutedShare : 1.0f) * autoSleep_.trackPercent)
      sleepNever_.emplace_back(a.track.value, never);
  }
  std::erase_if(st.tracks, [&](const auto& e) { return std::none_of(tracks.begin(), tracks.end(), [&](const auto& t) { return t.id == e.first; }); });
  st.seen = current_;

  // ---- the load with every track awake ---------------------------------------------------------------------------------
  const double meter = engineLoad_ ? engineLoad_() : -1.0;
  const bool steady = playing && !rendering && !waking;
  if (steady && st.steady && asleep == st.asleep && meter >= 0.0) {
    float sum = 0.0f, saved = 0.0f;
    for (const TrackCost& c : costs) sum += c.percent;
    if (sum > 0.0f) st.ratio = toward(st.ratio, std::clamp(static_cast<float>(meter) / sum, 0.1f, 1.0f), dt, kLoadSeconds);
    for (const uint32_t id : asleep) saved += std::max(0.0f, st.tracks[id].cost - now_[id]);
    const float x = static_cast<float>(meter) + st.ratio * saved;
    st.load = st.load < 0.0f ? x : toward(st.load, x, dt, kLoadSeconds);
  }
  st.steady = steady;
  st.asleep = std::move(asleep);

  // ---- the next one ----------------------------------------------------------------------------------------------------
  for (SleepPolicy::Track& t : tracks) {
    const bool sleeps = std::find(st.asleep.begin(), st.asleep.end(), t.id) != st.asleep.end();
    t.saves = st.ratio * std::max(0.0f, sleeps ? t.cost - now_[t.id] : t.cost);
  }
  const std::optional<uint32_t> next = st.policy.next(now, st.load, tracks);
  sleepDue_ = st.policy.due();  // AF.5
  if (!next || rendering || waking || backgroundHold_ || sleepClearing_ || recordingActive()) return;
  st.tracks[*next].asked = true;
  const bool asked = requestSleep(doc::TrackId{*next});
  if (!asked) {
    st.tracks[*next].asked = false;
    st.policy.ended(*next, now, trackSleep(doc::TrackId{*next}).end);
  }
  for (SleepPolicy::Track& t : tracks)
    if (t.id == *next) t.asked = asked;
  (void)st.policy.next(now, st.load, tracks);  // AF.5: whose turn comes after it
  sleepDue_ = st.policy.due();
}

}  // namespace pq::app
