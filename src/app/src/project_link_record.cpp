// T6.7: recording, the link's side (pq/app/project_link.h "Recording").
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include <windows.h>

#include "pq/core/file_io.h"
#include "pq/app/project_link.h"
#include "pq/document/audio_in.h"
#include "pq/document/edit_clips.h"
#include "pq/document/input_map.h"
#include "pq/document/lower.h"
#include "pq/document/samples.h"
#include "pq/media/probe.h"

namespace pq::app {

namespace {

std::string envUtf8(const wchar_t* name) {
  wchar_t buf[MAX_PATH];
  const DWORD n = GetEnvironmentVariableW(name, buf, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return {};
  return genericUtf8Of(std::filesystem::path(std::wstring(buf, n)));
}

// This run's session folders of unsaved recordings, "<pid>-<unix time>", one per link that records (TB.4: two open
// projects must never share one: discarding the one would delete the other's takes). The k-th is named k seconds after
// the first: the name keeps its form, and no two are the same.
struct RunSessions {
  const int64_t base = static_cast<int64_t>(std::time(nullptr));
  std::atomic<int64_t> count{0};
};
RunSessions& runSessions() {
  static RunSessions s;
  return s;
}

std::string newSessionName() {
  RunSessions& s = runSessions();
  char b[64];
  std::snprintf(b, sizeof b, "%lu-%lld", static_cast<unsigned long>(GetCurrentProcessId()),
                static_cast<long long>(s.base + s.count.fetch_add(1, std::memory_order_acq_rel)));
  return b;
}

// processAlive, and every session of this run for certain (whatever the clock did since the process began).
bool sessionAlive(uint32_t pid, int64_t started) {
  const RunSessions& s = runSessions();
  if (pid == GetCurrentProcessId() && started >= s.base && started < s.base + s.count.load(std::memory_order_acquire)) return true;
  return processAlive(pid, started);
}

// A file-name-safe version of a track name.
std::string safeName(std::string_view s) {
  std::string out;
  for (char c : s) out += std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || (c >= 0 && c < 32) ? '_' : c;
  while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
  return out.empty() ? std::string("Track") : out;
}

std::string inputLabel(const doc::AudioInput& in) {
  return in.channels <= 1 ? "In " + std::to_string(in.firstChannel + 1)
                          : "In " + std::to_string(in.firstChannel + 1) + "-" + std::to_string(in.firstChannel + in.channels);
}

std::string stamp() {
  const std::time_t t = std::time(nullptr);
  std::tm tm{};
  localtime_s(&tm, &t);
  char b[32];
  std::strftime(b, sizeof b, "%Y-%m-%d %H-%M-%S", &tm);
  return b;
}

// The song sample a note heard at engine time `e` sat on, through the session's passes (the pass containing it; before
// the first, the first's law extrapolated; between passes, the earlier one's), and the index of that pass.
std::pair<int64_t, size_t> songAt(const std::vector<RecordingPass>& passes, int64_t e) {
  size_t k = 0;
  for (size_t i = 0; i < passes.size(); ++i)
    if (passes[i].engineStart <= e) k = i;
  const RecordingPass& p = passes[k];
  return {p.songStart + (e - p.engineStart), k};
}

}  // namespace

std::string ProjectLink::recordDir() const {
  const std::string pdir = ctx_ != nullptr ? ctx_->projectDir() : cfg_.projectDir;
  if (!pdir.empty()) return genericUtf8Of(pathFromUtf8(pdir) / "samples" / "recorded");
  return unsavedDir_;
}

static std::filesystem::path defaultUnsavedRoot() {
  std::string base = envUtf8(L"LOCALAPPDATA");
  if (base.empty()) base = genericUtf8Of(std::filesystem::temp_directory_path());
  return pathFromUtf8(base) / "pqdaw" / "Unsaved";
}

std::string clipboardFolder() { return genericUtf8Of(defaultUnsavedRoot() / newSessionName() / "cache" / "clipboard"); }

std::string ProjectLink::unsavedRoot() const {
  if (!cfg_.unsavedDir.empty()) return genericUtf8Of(pathFromUtf8(cfg_.unsavedDir).lexically_normal());
  return genericUtf8Of(defaultUnsavedRoot());
}

std::string ProjectLink::unsavedBase() const {
  if (!cfg_.unsavedDir.empty()) return unsavedRoot();
  if (session_.empty()) session_ = newSessionName();
  return genericUtf8Of(pathFromUtf8(unsavedRoot()) / session_);
}

std::string ProjectLink::freshUnsavedDir() {  // UI thread
  takesStay_ = false;
  unsavedDir_ = genericUtf8Of(pathFromUtf8(unsavedBase()) / std::to_string(++unsavedSerial_));
  return unsavedDir_;
}

uint64_t ProjectLink::discardUnsavedRecordings(const std::string& dir) {  // UI thread
  if (dir.empty()) return 0;
  if (ctx_ != nullptr && ctx_->unsavedFolderInUse(dir, false)) {  // C1 / H1: the last line of defence, here too
    setError("unsaved recordings: kept " + dir + " (a project uses it)");
    return 0;
  }
  if (dir == unsavedDir_ && recording_ && recording_->active()) {
    // The session belongs to the discarded project: it ends without a commit.
    if (playhead().recording) postTransport({engine::TransportCommandKind::RecordOff, false, 0, 0, 0});
    const RecordingResult dropped = recording_->finish();
    (void)dropped;
    holdResampling({});  // BR22.Q
    if (inputUseFn_) inputUseFn_();
  }
  if (dir == unsavedDir_) pendingTakes_.clear();
  std::string why;
  const uint64_t n = recycleUnsavedFolder(pathFromUtf8(dir), pathFromUtf8(unsavedBase()), cfg_.recycle, &why);
  if (!why.empty()) {
    setError("unsaved recordings: " + why);
    unsavedKept_ = why;
    takesStay_ = true;
  }
  return n;
}

std::string ProjectLink::takeUnsavedKept() { return std::exchange(unsavedKept_, {}); }

void ProjectLink::recycleAutosave() {  // UI thread
  if (takesStay_) return;  // offered together at the next start
  const std::filesystem::path base = pathFromUtf8(unsavedBase());
  std::string why;
  (void)recycleUnsavedFolder(base / std::filesystem::path(kAutosaveFolderName), base, cfg_.recycle, &why);
  if (!why.empty()) setError("autosave: " + why);  // (it is offered at the next start)
  std::error_code ec;
  std::filesystem::remove(base, ec);  // only when empty
}

std::vector<views::ViewContext::StaleRecordings> ProjectLink::staleRecordings() const {  // UI thread
  std::vector<views::ViewContext::StaleRecordings> out;
  // AU.app M5: dead sessions holding only caches. TB.4: this run's, of every open project, are alive (sessionAlive).
  (void)sweepStaleUnsaved(pathFromUtf8(unsavedRoot()), {}, sessionAlive);
  for (const StaleUnsavedSession& s : findStaleUnsaved(pathFromUtf8(unsavedRoot()), {}, sessionAlive)) {
    views::ViewContext::StaleRecordings r;
    r.dir = genericUtf8Of(s.dir);
    for (const std::filesystem::path& w : s.wavs) r.files.push_back(genericUtf8Of(w));
    r.bytes = s.bytes;
    r.started = s.started;
    if (s.autosave) {  // AS.2
      views::ViewContext::StaleAutosave a;
      a.dir = genericUtf8Of(s.dir / pathFromUtf8(std::string(kAutosaveFolderName)));
      a.originDir = s.autosave->originDir;
      a.recordingsDir = s.autosave->recordingsDir;
      a.name = s.autosave->name;
      a.savedAt = s.autosave->savedAt;
      r.autosave = std::move(a);
    }
    out.push_back(std::move(r));
  }
  return out;
}

std::filesystem::path ProjectLink::staleSession(const std::string& dir) const {
  const std::filesystem::path root = pathFromUtf8(unsavedRoot()).lexically_normal();
  std::filesystem::path d = pathFromUtf8(dir).lexically_normal();
  if (!d.has_filename()) d = d.parent_path();  // a trailing separator
  // A session folder itself, or (AS.2: its document was recovered) only its autosave folder.
  const bool autosaveOnly = d.filename() == pathFromUtf8(std::string(kAutosaveFolderName)) && d.parent_path().parent_path() == root;
  const std::filesystem::path session = autosaveOnly ? d.parent_path() : d;
  if (session.parent_path() != root) return {};
  const std::string name = genericUtf8Of(session.filename());
  unsigned long pid = 0;
  long long started = 0;
  char tail = 0;
  if (std::sscanf(name.c_str(), "%lu-%lld%c", &pid, &started, &tail) != 2 || sessionAlive(static_cast<uint32_t>(pid), started))
    return {};  // not a session folder, or its run is still going (this one's too)
  return d;
}

bool ProjectLink::discardStaleRecordings(const std::string& dir) {  // UI thread
  const std::filesystem::path d = staleSession(dir);
  if (d.empty()) return false;
  std::string why;
  const uint64_t n = removeUnsavedFolder(d, pathFromUtf8(unsavedRoot()), &why);
  if (!why.empty()) setError("unsaved recordings: " + why);
  return n > 0;
}

Status ProjectLink::recycleStaleRecordings(const std::string& dir) {  // UI thread
  const std::filesystem::path d = staleSession(dir);
  if (d.empty()) return Error{ErrorCode::InvalidArgument, "its session is still running", {}};
  std::string why;
  const uint64_t n = recycleUnsavedFolder(d, pathFromUtf8(unsavedRoot()), cfg_.recycle, &why);
  if (n > 0) return Ok{};
  if (why.empty()) why = "it is not there any more";
  setError("unsaved recordings: " + why);
  return Error{ErrorCode::Io, std::move(why), {}};
}

bool ProjectLink::insideUnsaved(const std::filesystem::path& p) const {
  const std::filesystem::path rel = p.lexically_normal().lexically_relative(pathFromUtf8(unsavedRoot()).lexically_normal());
  return !rel.empty() && *rel.begin() != "..";
}

uint32_t ProjectLink::audioInputChannels() { return std::max(availableInputs_, engine_->recorder().deviceInputs()); }

void ProjectLink::setRecordOffsetMs(double ms) {  // UI thread
  recordOffsetMs_ = std::isfinite(ms) ? ms : 0.0;
  if (engine_) engine_->recorder().setManualOffset(static_cast<int32_t>(std::lround(recordOffsetMs_ * cfg_.sampleRate / 1000.0)));
}

std::vector<std::vector<engine::UnitInput>> ProjectLink::unitInputs(const doc::LoweredProject& lp) const {  // compile path
  // RT.2: every audio track's Ext. In is a binding of its own slot in its unit (two merged tracks keep both).
  const graph::ProjectPartition& part = compiler_->partition();
  std::vector<std::vector<engine::UnitInput>> in(part.units.size());
  for (const doc::AudioInputBinding& b : lp.audioInputs)
    for (uint32_t i = 0; i < lp.trackIds.size() && i < part.unitOf.size(); ++i) {
      if (lp.trackIds[i] != b.track) continue;
      const uint32_t u = part.unitOf[i];
      if (u < in.size()) in[u].push_back({b.slot, b.input.firstChannel, b.input.channels});
      break;
    }
  return in;
}

void ProjectLink::syncRecordInputs(const doc::Project& p, bool force) {  // UI thread
  // The monitor gates of the audio tracks with an input (RT.2: Ext. In or a cable), the channels the armed ones record
  // and the internal sources (their clip slots) of the armed ones recording a cable.
  auto img = std::make_shared<engine::MonitorImage>();
  std::vector<uint64_t> key;
  std::vector<uint16_t> channels;
  std::vector<uint32_t> sources;
  uint32_t used = 0;  // T6.7b
  std::optional<doc::AudioInCables> cables;  // (made at the first audio track without an Ext. In: one walk for all of them)
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    if (t.kind != doc::TrackKind::Audio) return;
    if (t.mixer.audioIn.none() && !cables) cables.emplace(p);
    const bool cable = t.mixer.audioIn.none() && cables->of(t.id) != nullptr;
    if (t.mixer.audioIn.none() && !cable) return;
    if (cable && t.mixer.monitor != doc::MonitorMode::In) {  // BR22.M: not heard: no gate in its patch, only the take
      if (t.mixer.arm && t.active && slotForTrack(t.id) != kNoSlot) sources.push_back(slotForTrack(t.id));
      return;
    }
    if (cable) {
      const uint32_t param = paramSlot(std::to_string(t.id.value) + ":monitor");
      if (param == kNoSlot) return;
      engine::MonitorEntry e;
      e.param = param;
      // BR.Q (lower.h monitorGate): an internal source is heard through this track under Monitor In only — its Auto
      // is the engine's Off (the take is captured before the gate either way).
      e.mode = engine::MonitorEntry::In;
      e.armed = t.mixer.arm;
      e.clipSlot = slotForTrack(t.id);
      img->entries.push_back(e);
      key.insert(key.end(), {param, static_cast<uint64_t>(e.mode), e.armed ? 1u : 0u, e.clipSlot});
      if (t.mixer.arm && t.active && e.clipSlot != kNoSlot) sources.push_back(e.clipSlot);
      return;
    }
    used = std::max<uint32_t>(used, uint32_t{t.mixer.audioIn.firstChannel} + t.mixer.audioIn.channels);
    const uint32_t param = paramSlot(std::to_string(t.id.value) + ":monitor");
    if (param == kNoSlot) return;
    engine::MonitorEntry e;
    e.param = param;
    e.mode = static_cast<engine::MonitorEntry::Mode>(t.mixer.monitor);
    e.armed = t.mixer.arm;
    e.clipSlot = slotForTrack(t.id);
    img->entries.push_back(e);
    key.insert(key.end(), {param, static_cast<uint64_t>(e.mode), e.armed ? 1u : 0u, e.clipSlot});
    if (t.mixer.arm && t.active)
      for (uint32_t c = 0; c < t.mixer.audioIn.channels; ++c)
        channels.push_back(static_cast<uint16_t>(t.mixer.audioIn.firstChannel + c));
  });
  if (force || key != monitorKey_) {
    engine_->recorder().setMonitors(img->entries.empty() ? nullptr : std::move(img));
    monitorKey_ = std::move(key);
    engine_->wake();  // a sleeping engine takes the gates (an armed input is heard at once)
  }
  std::sort(channels.begin(), channels.end());
  channels.erase(std::unique(channels.begin(), channels.end()), channels.end());
  std::sort(sources.begin(), sources.end());
  sources.erase(std::unique(sources.begin(), sources.end()), sources.end());
  recording_->prepareChannels(std::move(channels), std::move(sources));
  engine_->recorder().collect(engine_->audioStopped());
  if (used != inputsUsed_) {  // T6.7b: the device manager opens what the tracks use
    inputsUsed_ = used;
    if (inputUseFn_) inputUseFn_();
  }
  if (force || !punchSent_ || *punchSent_ != p.punch) {
    engine::TransportCommand c{engine::TransportCommandKind::SetPunch, false, 0, 0, 0};
    c.punchEnabled = p.punch.enabled;
    c.punchIn = p.punch.in;
    c.punchOut = p.punch.out;
    postTransport(c);
    punchSent_ = p.punch;
  }
}

// BR22.Q: arming made the second master in the background (a debounced compile, its plugins at later pumps). A take
// started before all that is in would begin with silence, or without a plugin: what is missing is done now.
void ProjectLink::readyResampling() {  // UI thread
  bool any = false;
  for (const doc::ResampleShadow& s : doc::resampleShadows(*current_)) {
    const doc::Track* t = doc::findTrackPtr(*current_, s.by);
    any = any || (t != nullptr && t->mixer.arm);
  }
  if (!any || parked()) return;
  if (plugins_ && plugins_->createShadows(*current_)) requestCompile();
  if (const std::vector<std::string> failed = plugins_ ? plugins_->failedShadows() : std::vector<std::string>{}; !failed.empty()) {
    const std::string text = "Resampling: a second '" + failed.front() + "' did not load: the take is recorded without it";
    setError(text);
    if (ctx_ != nullptr) ctx_->setStatus(text);
  }
  bool waiting = false;
  {
    std::lock_guard lock(mutex_);
    waiting = pending_ || busy_;
  }
  if (waiting) flush();
  (void)waitForSamples(0.5);  // (an impulse response still in its prep job; returns at once when nothing is loading)
  const engine::ProjectProgram* program = engine_->program();
  if (!cfg_.compileThread || program == nullptr || !(waiting || program->topologyPending())) return;  // (no thread: the caller runs the audio)
  // The audio thread takes the new units at its next block; their gains rise from silence (a 2 ms smoother: after 20 ms
  // 90 dB below the signal). A stopped output takes them as it starts, before the first frame of the song.
  using namespace std::chrono;
  for (const auto until = steady_clock::now() + milliseconds(250);
       program->topologyPending() && !engine_->audioStopped() && steady_clock::now() < until;) {
    engine_->wake();
    std::this_thread::sleep_for(milliseconds(1));
  }
  if (!engine_->audioStopped()) std::this_thread::sleep_for(milliseconds(20));
}

void ProjectLink::holdResampling(std::vector<doc::TrackId> takes) {  // UI thread
  std::vector<doc::TrackId> had;
  {
    std::lock_guard lock(mutex_);
    had = std::exchange(resampleTakes_, takes);
  }
  if (plugins_) plugins_->setTakes(std::move(takes));
  const std::vector<doc::ResampleShadow> now = doc::resampleShadows(*current_);
  const bool goes = std::any_of(had.begin(), had.end(), [&](doc::TrackId t) {
    return std::none_of(now.begin(), now.end(), [&](const doc::ResampleShadow& s) { return s.by == t; });
  });
  if (!goes) return;
  if (plugins_) (void)plugins_->sync(*current_);
  requestCompile();
}

void ProjectLink::record(Ticks from) {  // UI thread
  const views::PlayheadSnapshot ph = playhead();
  if (recording_->active() || ph.recording) {  // Record again: recording ends, playback goes on (the commit follows)
    postTransport({engine::TransportCommandKind::RecordOff, false, 0, 0, 0});
    optimistic_ = ph;
    optimistic_.recording = false;
    return;
  }
  readyResampling();  // BR22.Q
  // The session: every armed track — an audio track with an input records a file, a MIDI track its live notes.
  std::vector<RecordingTrack> tracks;
  const std::filesystem::path dir = pathFromUtf8(recordDir());
  const std::string when = stamp();
  std::vector<std::filesystem::path> taken;  // M6 review L11: two tracks of one session never share a file
  const doc::AudioInCables cables(*current_);
  doc::forEachTrack(*current_, [&](const doc::Track& t, const doc::Track*) {
    if (!armed(t) || !t.active) return;  // KB.1: the auto-armed MIDI track records too (Live)
    RecordingTrack rt;
    rt.track = t.id;
    // RT.2: recording a cable (an internal source: the track's clip slot), a stereo file named after its source.
    const doc::Wire* cable = t.kind == doc::TrackKind::Audio && t.mixer.audioIn.none() ? cables.of(t.id) : nullptr;
    const uint32_t source = cable != nullptr ? slotForTrack(t.id) : kNoSlot;
    if (t.kind == doc::TrackKind::Audio && (!t.mixer.audioIn.none() || source != kNoSlot)) {
      rt.audio = true;
      rt.input = source != kNoSlot ? doc::AudioInput{0, 2} : t.mixer.audioIn;
      rt.source = source != kNoSlot ? source : 0xFFFFFFFFu;
      std::string label = source != kNoSlot ? std::string("Resampling") : inputLabel(t.mixer.audioIn);
      if (source != kNoSlot && !(cable->fromMixerOut() && current_->master && cable->mixerOut == current_->master->id)) {
        const doc::Track* ft = cable->fromMixerOut()     ? doc::findTrackPtr(*current_, cable->mixerOut)
                               : cable->fromNoteSource() ? doc::findTrackPtr(*current_, cable->noteSource)
                                                         : doc::findDevice(*current_, cable->from).track;
        label = "From " + (ft != nullptr ? ft->name : std::string("a track"));
      }
      const std::string base = safeName(t.name) + " " + when + " " + label;
      std::filesystem::path path = dir / pathFromUtf8(base + ".wav");
      std::error_code ec;
      for (int n = 2; std::filesystem::exists(path, ec) || std::find(taken.begin(), taken.end(), path) != taken.end(); ++n)
        path = dir / pathFromUtf8(base + " (" + std::to_string(n) + ").wav");
      taken.push_back(path);
      rt.path = path;
      tracks.push_back(std::move(rt));
    } else if (t.kind == doc::TrackKind::Midi) {
      rt.slot = slotForTrack(t.id);
      if (rt.slot != kNoSlot) tracks.push_back(std::move(rt));
    }
  });
  // AR.1: with Automation Arm on a session runs without an armed track too (its passes place the automation's end).
  const bool automation = ctx_ != nullptr && current_ && current_->record.automationArm;
  if (!tracks.empty() || automation)
    if (Status st = recording_->begin(std::move(tracks), cfg_.sampleRate); !st.ok()) {
      setError("recording: " + st.error().message);
      if (ctx_ != nullptr) ctx_->setStatus("Recording failed: " + st.error().message);
    } else {  // BR22.Q
      std::vector<doc::TrackId> held;
      for (const doc::ResampleShadow& s : doc::resampleShadows(*current_))
        if (const doc::Track* t = doc::findTrackPtr(*current_, s.by); t != nullptr && armed(*t)) held.push_back(s.by);
      holdResampling(std::move(held));
    }
  engine::TransportCommand c{engine::TransportCommandKind::Record, false, from, 0, 0};
  if (ph.playing && !ph.countingIn) {
    c.here = true;  // recording starts where the playhead is
    optimistic_ = ph;
  } else {
    prefetchAt(from);
    engageDisk(true);
    c.countInBars = current_ ? current_->record.countInBars : 0;
    optimistic_ = {true, from, 0};
    optimistic_.countingIn = c.countInBars > 0;
  }
  optimistic_.recording = true;
  postTransport(c);
  recordCommand_ = commandsPosted_;
  recordOffSent_ = false;
}

void ProjectLink::pollRecording() {  // UI thread
  if (!pendingTakes_.empty()) commitTakes();
  if (!recording_ || !recording_->active()) return;
  recording_->pollNotes();
  for (const std::string& e : recording_->takeErrors()) {  // M6 review M8: a write error is shown while recording
    setError("recording: " + e);
    if (ctx_ != nullptr) ctx_->setStatus("Recording: " + e);
  }
  if (report_.commands < recordCommand_) return;  // the Record command is not taken yet
  if (!report_.recording) {
    finishRecording();
    return;
  }
  // Punch-out without a loop: recording ends once the playhead passed it (plus the record latency: the frames that
  // were played before it arrive that much later).
  const doc::Project& p = *current_;
  if (p.punch.enabled && !(loopSent_ && loop_.enabled) && !recordOffSent_) {
    const int64_t off = engine_->recorder().latencyOffset(outputLatency());
    if (report_.songSample >= p.timeline->tempoMap.ticksToSamples(p.punch.out, cfg_.sampleRate) + off) {
      postTransport({engine::TransportCommandKind::RecordOff, false, 0, 0, 0});
      recordOffSent_ = true;
    }
  }
}

void ProjectLink::endRecording() {
  if (recordingActive()) {
    stop();
    finishRecording();
  }
  if (!pendingTakes_.empty()) commitTakes();  // BR22.M: those that waited for a gesture, which closing has just ended
}

// The hand's value plays at once, on the sound that is at the control then. A lane is read as much later as that sound is behind the
// playhead (publishAutomation), so what was recorded belongs that much before the ticks it was recorded at. What would lie before
// the pass it was recorded in (a loop's start) is held there.
void ProjectLink::toLanePlaces(doc::ops::RecordedAutomation& a, const doc::Project& p, const RecordingResult& r) const {
  doc::AutomationLane lane;
  lane.param = a.param;
  lane.paramName = a.paramName;
  uint32_t shift = 0;
  for (const std::string& key : {doc::paramKey(p, lane), doc::paramKey(lane)}) {  // (a control that has no lane yet: its value's)
    const uint32_t slot = paramSlotIfAny(paramSlotKey(p, key));
    std::lock_guard lock(mutex_);
    if (slot < paramShift_.size()) shift = std::max(shift, paramShift_[slot]);
  }
  if (shift == 0) return;
  const TempoMap& tempo = p.timeline->tempoMap;
  const auto place = [&](Ticks tick) {
    const int64_t at = tempo.ticksToSamples(tick, r.sampleRate);
    int64_t start = std::min(at, r.passes.front().songStart);
    for (const RecordingPass& x : r.passes)
      if (x.songStart <= at) start = std::max(start, x.songStart);
    return static_cast<Ticks>(std::llround(tempo.samplesToTicks(std::max(start, at - int64_t{shift}), r.sampleRate)));
  };
  for (doc::ops::RecordedTouch& t : a.touches) {
    for (doc::Breakpoint& b : t.samples) b.tick = place(b.tick);
    t.end = place(t.end);
  }
}

void ProjectLink::finishRecording() {  // UI thread
  RecordingResult r = recording_->finish();
  holdResampling({});  // BR22.Q
  if (inputUseFn_) inputUseFn_();  // T6.7b: an input reopen held back during the session may go now
  for (const std::string& e : r.errors) setError("recording: " + e);
  doc::DocumentStore* store = ctx_ != nullptr ? &ctx_->store() : recordStore_;
  // AR.1: the touches recorded meanwhile (always taken: a session that recorded nothing drops them).
  PendingTake take;
  std::vector<doc::ops::RecordedAutomation>& automation = take.automation;
  if (ctx_ != nullptr && store == &ctx_->store()) {
    std::optional<Ticks> end;
    if (!r.passes.empty() && store->current())
      end = static_cast<Ticks>(std::llround(store->current()->timeline->tempoMap.samplesToTicks(r.passes.back().songEnd, r.sampleRate)));
    automation = ctx_->takeRecordedAutomation(end);
  }
  if (store == nullptr || r.passes.empty()) return;  // nothing to commit to (the files stay on disk)
  for (doc::ops::RecordedAutomation& a : automation) toLanePlaces(a, *store->current(), r);
  take.pdc = outputLatency();
  take.noteBack = int64_t{engine_->liveInput().latency()} + engine_->recorder().outputLatency();
  take.result = std::move(r);
  pendingTakes_.push_back(std::move(take));
  commitTakes();
}

// BR22.M: a take is its own undo step. While a gesture is open (a held knob, a Transform preview) a dispatch belongs to
// the gesture, and cancelling that would take the recording with it: the takes wait, shown as recorded, until a poll
// finds it closed.
void ProjectLink::commitTakes() {  // UI thread
  doc::DocumentStore* store = ctx_ != nullptr ? &ctx_->store() : recordStore_;
  if (store == nullptr || store->inGesture()) return;
  const std::vector<PendingTake> takes = std::exchange(pendingTakes_, {});
  for (const PendingTake& t : takes) commitTake(*store, t);
}

void ProjectLink::commitTake(doc::DocumentStore& target, const PendingTake& take) {  // UI thread
  doc::DocumentStore* store = &target;
  const RecordingResult& r = take.result;
  const doc::Project& p = *store->settled();  // VS.5: (a take ends by itself: no action comes before it)
  const TempoMap& tm = p.timeline->tempoMap;
  const double sr = r.sampleRate;
  const uint32_t pdc = take.pdc;
  const int64_t noteBack = take.noteBack;
  const std::string pdir = ctx_ != nullptr ? ctx_->projectDir() : cfg_.projectDir;
  const size_t np = r.passes.size();
  // The tick of song sample `s`: the nearest to its exact time, which plays on `s` itself whenever a tick does (ticks are
  // finer than samples at any sane tempo), else the first after it; and how far that tick's sample is past s.
  auto tickAt = [&](int64_t s) {
    Ticks t = static_cast<Ticks>(std::llround(tm.samplesToTicks(s, sr)));
    if (tm.ticksToSamples(t, sr) != s) t = std::max<Ticks>(0, tm.firstTickAtOrAfterSample(s, sr));
    return std::pair<Ticks, int64_t>{t, tm.ticksToSamples(t, sr) - s};
  };
  doc::ops::RecordingCommit commit;
  for (const RecordingTrack& rt : r.tracks) {
    const doc::Track* t = doc::findTrackPtr(p, rt.track);
    if (t == nullptr) continue;
    doc::ops::RecordedTrack out;
    out.track = rt.track;
    if (rt.audio) {
      std::error_code ec;
      if (r.fileFrames <= 0 || rt.frames <= 0) {
        std::filesystem::remove(rt.path, ec);
        continue;
      }
      // M6 review C1 (path A): a take recorded while untitled, into a project titled since (saved during the take),
      // goes into that project like the first save's move (a copy when a move is refused).
      std::filesystem::path path = rt.path;
      if (!pdir.empty() && insideUnsaved(path)) {
        const std::filesystem::path dir = pathFromUtf8(pdir) / "samples" / "recorded";
        std::filesystem::create_directories(dir, ec);
        std::filesystem::path to = dir / path.filename();
        for (int n = 2; std::filesystem::exists(to, ec); ++n)
          to = dir / pathFromUtf8(genericUtf8Of(path.stem()) + " (" + std::to_string(n) + ")" + genericUtf8Of(path.extension()));
        Status in = ctx_ != nullptr ? ctx_->renameTake(genericUtf8Of(path), genericUtf8Of(to)) : renameFile(path, to);
        if (!in) {  // (another volume: the original goes only once the copy is whole and on the disk)
          in = copyToNewFile(path, to);
          if (in) std::filesystem::remove(path, ec);
        }
        if (in) path = to;
        else setError("recording: could not move " + genericUtf8Of(rt.path) + " into the project: " + in.error().message);
      }
      // M6 review M8: the frames the file holds, as read back from it (a write error or RF64 included).
      const Result<media::SampleInfo> info = media::probe(path);
      if (!info.ok()) {
        setError("recording: " + info.error().message);
        continue;
      }
      const uint32_t ch = std::max<uint32_t>(1, std::min<uint32_t>(rt.input.channels, 2));
      const auto frames = static_cast<int64_t>(info.value().frames);
      doc::SampleProbeFn probe = [&](std::string_view) -> Result<doc::SampleProbe> {
        return doc::SampleProbe{frames, sr, ch};
      };
      auto ref = doc::makeSampleRef(store->ids(), genericUtf8Of(path), pdir, probe);
      if (!ref.ok()) {
        setError("recording: " + ref.error().message);
        continue;
      }
      for (size_t k = 0; k < np; ++k) {
        const RecordingPass& ps = r.passes[k];
        if (ps.audio1 <= ps.audio0) continue;
        // The pass's frames are what was played against song samples [audio0, audio1) (engine::Recorder "Capture").
        int64_t ts = ps.audio0, cf = ps.file0;
        int64_t te = ps.audio1;
        if (ts < 0) cf -= ts, ts = 0;
        const auto [tick, past] = tickAt(ts);
        ts += past;
        cf += past;
        te = std::min(te, ts + (frames - cf));
        if (te <= ts) continue;
        doc::AudioClip a;
        a.name = ref.value().displayName;
        a.colour = t->colour;
        a.start = tick;
        a.sample = ref.value().id;
        a.warp = doc::AudioWarp::Off;
        a.contentStartFrame = static_cast<double>(cf);
        a.seconds = static_cast<double>(te - ts) / sr;
        out.passes.push_back(doc::ClipSlot{doc::ClipId{}, nullptr, std::make_shared<const doc::AudioClip>(std::move(a))});
      }
      if (out.passes.empty()) continue;
      commit.samples.push_back(std::move(ref.value()));
    } else {
      // Notes: per pass, the On / Off records of the track's slot paired by (port, channel, key); VP.10: the Bend
      // records between them become the note's pitch curve.
      std::vector<std::vector<doc::Note>> notes(np);
      struct Played {
        int64_t on = 0, end = -1;  // song samples: the note-on, its note-off (-1: held to the pass end)
        Ticks onTick = 0;          // the note-on's own tick (the curve's origin, before snapping / quantising)
        float onCents = 0.0f;      // its bend at the note-on, relative to `base`
        float base = 0.0f;         // what the identity already holds (Hz mode: the note-on bend, frozen in)
        std::vector<BendPoint> steps;
        float onPressure = 0.0f, onTimbre = engine::kDefaultTimbre;  // VP.10b
        std::vector<BendPoint> pressure, timbre;
      };
      std::vector<std::vector<Played>> played(np);
      struct Held {
        size_t pass, index;
      };
      std::map<std::tuple<uint8_t, uint8_t, uint8_t>, Held> held;
      std::vector<Ticks> passStart(np), passEnd(np);
      std::vector<uint8_t> inside(np, 1);  // the pass overlaps the punch region
      for (size_t k = 0; k < np; ++k) {
        int64_t s0 = r.passes[k].songStart, s1 = r.passes[k].songEnd;
        if (p.punch.enabled) {
          s0 = std::max(s0, tm.ticksToSamples(p.punch.in, sr));
          s1 = std::min(s1, tm.ticksToSamples(p.punch.out, sr));
        }
        inside[k] = s1 > s0 ? 1 : 0;
        passStart[k] = tickAt(s0).first;
        passEnd[k] = std::max(passStart[k] + 1, tickAt(s1).first);
      }
      const Ticks tolerance = kPpq / 8;  // a note this early snaps onto its pass start (a 32nd)
      const Ticks q = p.record.recordQuantize;
      for (const engine::LiveNoteRecord& n : r.notes) {
        if (n.slot != rt.slot) continue;
        const auto [song, k] = songAt(r.passes, n.engineTime - noteBack);
        const auto tick = static_cast<Ticks>(std::llround(tm.samplesToTicks(song - pdc, sr)));
        const auto id = std::make_tuple(n.raw.port, static_cast<uint8_t>(n.raw.status & 15u), n.raw.d1);
        if (n.kind == engine::LiveNoteRecord::Kind::Bend || n.kind == engine::LiveNoteRecord::Kind::Pressure ||
            n.kind == engine::LiveNoteRecord::Kind::Timbre) {
          if (const auto it = held.find(id); it != held.end() && it->second.pass == k) {
            Played& pl = played[k][it->second.index];
            if (n.kind == engine::LiveNoteRecord::Kind::Bend) pl.steps.push_back({song, n.bendCents - pl.base});
            else if (n.kind == engine::LiveNoteRecord::Kind::Pressure) pl.pressure.push_back({song, n.pressure});  // VP.10b
            else pl.timbre.push_back({song, n.timbre});
          }
          continue;
        }
        if (n.kind == engine::LiveNoteRecord::Kind::On) {
          if (!n.pitch.mapped() || inside[k] == 0) continue;
          Ticks start = tick;
          if (start < passStart[k]) {
            if (passStart[k] - start > tolerance) continue;
            start = passStart[k];
          }
          if (start >= passEnd[k]) continue;
          // GR.6: starts are snapped by the document after the inverse of the track's groove
          // (RecordedTrack::quantize), so a swung played note lands on the written grid.
          const tuning::PitchId pitch = doc::playedIdentity(n.pitch.id, n.bendCents);  // M6 review M4 / M5
          doc::Note note;
          note.start = start - passStart[k];
          note.length = passEnd[k] - start;  // until its note-off (held at the end: to the pass end)
          note.pitch = pitch;
          note.velocity = std::clamp(n.velocity, 1.0f, 127.0f);
          held[id] = {k, notes[k].size()};
          notes[k].push_back(note);
          Played pl;
          pl.on = song;
          pl.onTick = tick;
          pl.base = pitch.kind() == tuning::PitchKind::Cents && pitch != n.pitch.id ? n.bendCents : 0.0f;
          pl.onCents = n.bendCents - pl.base;
          pl.onPressure = n.pressure;  // VP.10b
          pl.onTimbre = n.timbre;
          played[k].push_back(std::move(pl));
        } else if (auto it = held.find(id); it != held.end()) {
          doc::Note& note = notes[it->second.pass][it->second.index];
          const size_t hk = it->second.pass;
          const Ticks end = k == hk ? std::min(tick, passEnd[hk]) : passEnd[hk];
          note.length = std::max<Ticks>(1, end - (passStart[hk] + note.start));
          note.releaseVelocity = std::clamp(n.velocity, 0.0f, 127.0f);
          played[hk][it->second.index].end = k == hk ? song : r.passes[hk].songEnd;
          held.erase(it);
        }
      }
      for (size_t k = 0; k < np; ++k) {
        if (notes[k].empty()) continue;  // a pass without a note makes no take
        doc::NoteClip c;
        c.name = t->name;
        c.colour = t->colour;
        c.start = passStart[k];
        c.length = passEnd[k] - passStart[k];
        for (doc::Note& n : notes[k]) n.id = store->ids().note();
        // VP.10: the notes' pitch movements (bendCurve: within 1 cent, the longest lines), ticks from each note-on.
        auto curves = std::make_shared<doc::NoteCurveList>();
        const auto spacing = static_cast<int64_t>(std::llround(kBendCurveSpacingSeconds * sr));
        const auto ramp = static_cast<int64_t>(engine_->liveInput().bendRampFrames());
        // VP.10b: and their pressure / timbre (movesToCurves: the same rule, within half a MIDI step).
        const auto songTick = [&](int64_t s) { return static_cast<Ticks>(std::llround(tm.samplesToTicks(s - pdc, sr))); };
        for (size_t i = 0; i < notes[k].size(); ++i) {
          const Played& pl = played[k][i];
          if (pl.steps.empty() && pl.onCents == 0.0f && pl.pressure.empty() && pl.timbre.empty() &&
              pl.onPressure == 0.0f && pl.onTimbre == engine::kDefaultTimbre)
            continue;
          NoteMoves mv;
          mv.start = pl.on;
          mv.end = pl.end >= 0 ? pl.end : r.passes[k].songEnd;
          mv.startCents = pl.onCents;
          mv.startPressure = pl.onPressure;
          mv.startTimbre = pl.onTimbre;
          mv.bend = pl.steps;
          mv.pressure = pl.pressure;
          mv.timbre = pl.timbre;
          doc::NoteCurves nc;
          movesToCurves(mv, pl.onTick, songTick, ramp, spacing, nc);
          if (nc.empty()) continue;
          nc.note = notes[k][i].id;
          curves->push_back(std::move(nc));
        }
        std::sort(curves->begin(), curves->end(), [](const doc::NoteCurves& a, const doc::NoteCurves& b) { return a.note < b.note; });
        if (!curves->empty()) c.curves = std::move(curves);
        auto seq = doc::NoteSeq::fromNotes(std::move(notes[k]));
        if (!seq.ok()) {
          setError("recording: " + seq.error().message);
          continue;
        }
        c.notes = std::move(seq.value());
        out.passes.push_back(doc::ClipSlot{doc::ClipId{}, std::make_shared<const doc::NoteClip>(std::move(c)), nullptr});
      }
      out.overdub = p.record.overdub;
      out.quantize = q;  // GR.2 / GR.6
      if (out.passes.empty()) continue;
    }
    commit.tracks.push_back(std::move(out));
  }
  commit.automation = take.automation;
  if (commit.tracks.empty() && commit.automation.empty()) return;
  doc::ops::EditResult e = doc::ops::commitRecording(p, store->ids(), commit);
  if (!e.ok()) {
    setError("recording: " + e.error().message);
    if (ctx_ != nullptr) ctx_->setStatus("Recording could not be committed: " + e.error().message);
    return;
  }
  if (e.value().empty()) return;  // AR.1: touches that wrote nothing
  if (Status st = store->dispatch(e.value().command); !st.ok()) {
    setError("recording: " + st.error().message);
    return;
  }
  ++recordCommits_;
  if (ctx_ != nullptr && r.droppedFrames > 0)
    ctx_->setStatus("Recording: " + std::to_string(r.droppedFrames) + " frames were lost (the disk was too slow)");
}

bool ProjectLink::recordingOverlay(views::RecordingOverlay& out) {  // UI thread
  const uint32_t before = recLive_.session;
  const size_t passes = recLive_.passes.size();
  const int64_t frames = recLive_.fileFrames;
  const size_t notes = recLive_.notes.size();
  recording_->live(recLive_);
  const bool active = recording_->active() || !pendingTakes_.empty();  // (BR22.M: until the take is in the document)
  if (recLive_.session == before && recLive_.passes.size() == passes && recLive_.fileFrames == frames &&
      recLive_.notes.size() == notes && out.active == active && out.revision == overlayRevision_ && out.session == recLive_.session &&
      (recLive_.passes.empty() || recLive_.passes.back().songEnd == overlaySongEnd_))
    return false;
  overlaySongEnd_ = recLive_.passes.empty() ? 0 : recLive_.passes.back().songEnd;
  const doc::Project& p = *current_;
  const TempoMap& tm = p.timeline->tempoMap;
  const double sr = cfg_.sampleRate;
  auto ticks = [&](int64_t s) { return static_cast<Ticks>(std::llround(tm.samplesToTicks(std::max<int64_t>(0, s), sr))); };
  if (out.session != recLive_.session) out.peaks.clear();
  out.session = recLive_.session;
  out.active = active;
  out.regions.clear();
  if (out.peaks.size() != recLive_.peaks.size()) out.peaks.resize(recLive_.peaks.size());
  for (size_t i = 0; i < recLive_.peaks.size(); ++i)
    if (out.peaks[i].size() < recLive_.peaks[i].size())
      out.peaks[i].insert(out.peaks[i].end(), recLive_.peaks[i].begin() + static_cast<ptrdiff_t>(out.peaks[i].size()),
                          recLive_.peaks[i].end());
  // Which tracks record: the audio tracks of the files, the MIDI tracks of the notes' slots (any armed MIDI track).
  std::vector<uint32_t> midi;
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    if (t.kind == doc::TrackKind::Midi && armed(t) && t.active) midi.push_back(t.id.value);
  });
  for (const RecordingPass& ps : recLive_.passes) {
    for (size_t i = 0; i < recLive_.audioTracks.size(); ++i) {
      if (ps.audio1 <= ps.audio0) continue;
      views::RecordingOverlay::Region g;
      g.trackId = recLive_.audioTracks[i].value;
      g.audio = true;
      g.start = g.audioStart = ticks(ps.audio0);
      g.end = std::max(g.start + 1, ticks(ps.audio1));
      g.peakList = static_cast<uint32_t>(i);
      g.peak0 = static_cast<uint32_t>(ps.file0 / RecordingService::kPeakFrames);
      g.peakCount = static_cast<uint32_t>((ps.audio1 - ps.audio0) / RecordingService::kPeakFrames);
      out.regions.push_back(g);
    }
    for (uint32_t id : midi) {
      views::RecordingOverlay::Region g;
      g.trackId = id;
      g.start = ticks(ps.songStart);
      g.end = std::max(g.start + 1, ticks(ps.songEnd));
      out.regions.push_back(g);
    }
  }
  // Notes (the slots of the armed MIDI tracks), approximately placed (the commit maps them exactly). AQ.21: a read takes
  // the records since the last one and grows the held notes; it took all of them, 48 times a second. All are placed again
  // when what placed them is another one.
  const int64_t noteBack = int64_t{engine_->liveInput().latency()} + engine_->recorder().outputLatency();
  const int64_t latency = outputLatency();
  OverlayNotes& o = overlayNotes_;
  out.grown.clear();
  if (out.revision != overlayRevision_ || o.session != recLive_.session || o.passes != recLive_.passes.size() ||
      o.noteBack != noteBack || o.latency != latency || o.timeline != p.timeline || o.midi != midi) {
    out.notes.clear();
    out.ranges.clear();
    o = OverlayNotes{recLive_.session, recLive_.passes.size(), noteBack, latency, p.timeline, midi, 0, {}};
  }
  out.kept = static_cast<uint32_t>(out.notes.size());
  if (!recLive_.passes.empty()) {
    const Ticks now = ticks(recLive_.passes.back().songEnd);
    auto grow = [&](uint32_t i, Ticks length) {
      views::RecordingOverlay::Note& note = out.notes[i];
      if (note.length == length) return;
      if (i < out.kept) out.grown.push_back({i, note.length});
      note.length = length;
    };
    for (; o.read < recLive_.notes.size(); ++o.read) {
      const engine::LiveNoteRecord& n = recLive_.notes[o.read];
      const bool on = n.kind == engine::LiveNoteRecord::Kind::On;
      if (!on && n.kind != engine::LiveNoteRecord::Kind::Off) continue;  // (a bend, pressure or timbre ended the drawn note)
      if (on && !n.pitch.mapped()) continue;
      const auto track = std::find_if(midi.begin(), midi.end(), [&](uint32_t id) { return eventSlot(doc::TrackId{id}) == n.slot; });
      if (track == midi.end()) continue;
      const Ticks tick = ticks(songAt(recLive_.passes, n.engineTime - noteBack).first - latency);
      const auto channel = static_cast<uint8_t>(n.raw.status & 15u);
      const auto held = std::find_if(o.held.begin(), o.held.end(), [&](const OverlayNotes::Held& h) {
        return h.track == *track && h.port == n.raw.port && h.channel == channel && h.key == n.raw.d1;
      });
      if (held != o.held.end()) {  // let go, or struck again
        grow(held->note, std::max<Ticks>(1, tick - out.notes[held->note].start));
        o.held.erase(held);
      }
      if (!on) continue;
      o.held.push_back({*track, n.raw.port, channel, n.raw.d1, static_cast<uint32_t>(out.notes.size())});
      out.add({*track, tick, std::max<Ticks>(1, now - tick), n.pitch.hz, n.velocity});
    }
    for (const OverlayNotes::Held& h : o.held) grow(h.note, std::max<Ticks>(1, now - out.notes[h.note].start));
  }
  out.revision = ++overlayRevision_;
  return true;
}

}  // namespace pq::app
