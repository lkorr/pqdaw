// FZ.4 (docs/plans/RB.md D5, "### FZ.4"; pq/app/render_edits.h): the edits that render first, through the app's
// service on the playback link with a ViewContext (a titled project in a temp folder), on the playback fixture
// (120 BPM: a bar is 2 s, 96 000 frames):
//   flatten      frozen Lead (MIDI, the default instrument) becomes an audio track playing its render: the master and
//                Lead's out bus null against the frozen playback (<= -100 dB); one undo step restores the frozen MIDI
//                track; save / load keeps the new sample (samples/frozen/Lead.wav)
//   bounce       the whole of Lead onto a new audio track below it (same mixer): its out bus nulls against Lead's own
//                out bus; Lead stays as it was (TA.1); a time selection bounces exactly that range
//   consolidate  an audio track's clips (gain, a crossfade) over a selection become one clip of its clip player's
//                render: the track's out bus nulls against the original clips'
//   stale        an edit of the track while it renders drops the result (no edit, no file)
//   held         done while a gesture is open: it waits for the end, then is a step of its own (BR25)
// FZ.x-fix: render clips have no edge declick (flatten / bounce null from frame 0, a selection's hard edges included);
// Flatten keeps the blocks that feed another track (Lead's LFO into Mos: Mos's out bus unchanged).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "playback_fixture.h"
#include "pq/app/export_render.h"
#include "pq/document/lower.h"
#include "pq/app/project_link.h"
#include "pq/app/render_edits.h"
#include "pq/document/samples.h"
#include "pq/media/probe.h"
#include "pq/media/wav_file.h"
#include "pq/views/render_edit_port.h"
#include "pq/views/view_context.h"
#include "pq/document/edit_clips.h"
#include "../support/blocks.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/edit_notes.h"
#include "../document/groove_util.h"

using namespace pq;
using namespace pq::doc;
namespace fs = std::filesystem;

namespace {

using Channels = std::vector<std::vector<float>>;

fs::path freshDir(const std::string& name) {
  const fs::path d = fs::temp_directory_path() / ("pq_test_render_edits_" + name);
  fs::remove_all(d);
  fs::create_directories(d);
  return d;
}

std::string utf8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

struct Collect final : engine::AudioSink {
  Channels ch;
  Status begin(uint32_t n, uint32_t, uint64_t) override {
    ch.assign(n, {});
    return Ok{};
  }
  Status write(const float* const* x, uint32_t frames) override {
    for (size_t c = 0; c < ch.size(); ++c) ch[c].insert(ch[c].end(), x[c], x[c] + frames);
    return Ok{};
  }
  Status end() override { return Ok{}; }
};

// Buses (kNoBus: the master) over [from, to), PDC-trimmed, all heard in one render.
std::vector<Channels> passes(app::ProjectLink& link, const Project& p, Ticks from, Ticks to, const std::vector<uint32_t>& buses) {
  std::vector<Collect> out(buses.size());
  app::PassSpec spec;
  spec.from = from;
  spec.to = to;
  for (size_t k = 0; k < buses.size(); ++k) spec.targets.push_back(app::PassTarget{buses[k], &out[k]});
  auto r = app::renderPass(link, p, spec);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  std::vector<Channels> ch;
  for (Collect& c : out) ch.push_back(std::move(c.ch));
  return ch;
}
Channels pass(app::ProjectLink& link, const Project& p, Ticks from, Ticks to, uint32_t bus = engine::kNoBus) {
  return std::move(passes(link, p, from, to, {bus}).front());
}

// 20·log10(max |a − b| / max |a|) over frames [skip, size − skipEnd).
double nullDb(const Channels& a, const Channels& b, size_t skip = 0, size_t skipEnd = 0) {
  REQUIRE(a.size() == b.size());
  double peak = 0.0, diff = 0.0;
  for (size_t c = 0; c < a.size(); ++c) {
    REQUIRE(a[c].size() == b[c].size());
    for (size_t i = skip; i + skipEnd < a[c].size(); ++i) {
      peak = std::max(peak, std::fabs(static_cast<double>(a[c][i])));
      diff = std::max(diff, std::fabs(static_cast<double>(a[c][i]) - static_cast<double>(b[c][i])));
    }
  }
  REQUIRE(peak > 0.01);
  return 20.0 * std::log10(std::max(diff, 1e-30) / peak);
}

// The link, a ViewContext on it (the app's wiring), the project saved into `dir` (titled).
struct App {
  playback_fixture::Fixture f;
  fs::path dir;
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  std::unique_ptr<app::RenderEditService> svc;
  explicit App(const std::string& name) : dir(freshDir(name)) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.freeze = true;
    c.projectDir = utf8(dir);
    auto l = app::ProjectLink::create(c, f.snap());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(*l);
    ctx = std::make_unique<views::ViewContext>(*link);
    ctx->store().reset(f.snap());
    link->attach(*ctx);
    REQUIRE(ctx->saveProjectAs(utf8(dir)).ok());
    svc = std::make_unique<app::RenderEditService>(*link, *ctx, false);
  }
  ~App() {
    svc.reset();
    link->detach();
    ctx.reset();
    link.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  const Project& doc() const { return *ctx->doc(); }
  const Track& track(TrackId id) const {
    const Track* t = findTrackPtr(doc(), id);
    REQUIRE(t != nullptr);
    return *t;
  }
  void dispatch(const Command& c) {
    const Status s = ctx->store().dispatch(c);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
    link->flush();
  }
  size_t history() const { return ctx->store().history().cursor(); }
  // Runs `job` to its edit (or its refusal), then lets the link take the new samples and compile.
  void run(const views::RenderEditJob& job) {
    REQUIRE(svc->start(job));
    CHECK(svc->busy());
    REQUIRE(svc->waitIdle());
    REQUIRE(svc->poll());
    CHECK_FALSE(svc->busy());
    settle();
  }
  void settle() {
    link->flush();
    (void)link->waitForSamples();
    link->flush();
  }
  // One pass (EX.x-fix-settle: every pass starts settled, the first like any other).
  Channels bus(Ticks from, Ticks to, uint32_t b = engine::kNoBus) { return pass(*link, doc(), from, to, b); }
  std::vector<Channels> buses(Ticks from, Ticks to, const std::vector<uint32_t>& b) { return passes(*link, doc(), from, to, b); }
};

constexpr Ticks kBar = kTicksPerWhole;  // 4/4

Command must(const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  return e->command;
}

}  // namespace

TEST_CASE("FZ.4: Flatten — frozen Lead becomes audio clips of its render, plays the same (<= -100 dB), one undo step, save / load") {
  App a("flatten");
  const Ticks to = 3 * kBar;
  a.dispatch(SetTrackFrozen{a.f.lead, true});
  REQUIRE(a.link->waitForFreeze());
  REQUIRE(a.link->freezeStatus(a.f.lead).state == app::FreezeState::Ready);
  const Snapshot frozenDoc = a.ctx->doc();
  const std::vector<Channels> live = a.buses(0, to, {engine::kNoBus, a.link->trackOutBus(a.f.lead)});
  const Channels &master = live[0], &lead = live[1];
  const size_t h = a.history();

  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Flatten;
  job.tracks = {a.f.lead};
  a.run(job);
  INFO(a.ctx->status());
  REQUIRE(a.history() == h + 1);
  CHECK(a.ctx->store().history().entries()[h].label == "Flatten");
  const Track& t = a.track(a.f.lead);
  CHECK(t.kind == TrackKind::Audio);
  CHECK_FALSE(t.frozen);
  CHECK(t.devices.empty());
  REQUIRE_FALSE(t.clips.empty());
  const fs::path file = a.dir / "samples" / "frozen" / "Lead.wav";
  CHECK(fs::exists(file));
  const SampleRef* s = findSample(a.doc(), t.clips[0].audio->sample);
  REQUIRE(s != nullptr);
  CHECK(s->path == "samples/frozen/Lead.wav");
  CHECK(a.link->freezeStatus(a.f.lead).state == app::FreezeState::None);

  // Lead sounds from song sample 0: the clip at tick 0 has no edge declick (FZ.x-fix: AudioClip::noEdgeFade), as the
  // frozen render's clip: the two are the same from frame 0.
  CHECK(t.clips[0].audio->noEdgeFade);
  const std::vector<Channels> flat = a.buses(0, to, {engine::kNoBus, a.link->trackOutBus(a.f.lead)});
  const Channels &flatMaster = flat[0], &flatLead = flat[1];
  const double dbMaster = nullDb(master, flatMaster);
  const double dbLead = nullDb(lead, flatLead);
  MESSAGE("flattened vs frozen from frame 0: the master " << dbMaster << " dB, Lead's out " << dbLead << " dB; "
          << t.clips.size() << " clip(s)");
  CHECK(dbMaster <= -100.0);
  CHECK(dbLead <= -100.0);
  double first = 0.0;  // the first 2 ms on their own (what the declick ramped)
  for (size_t c = 0; c < lead.size(); ++c)
    for (size_t k = 0; k < 96; ++k) first = std::max(first, static_cast<double>(std::fabs(flatLead[c][k] - lead[c][k])));
  CHECK(first <= 1e-5 * std::max(1e-3, static_cast<double>(std::fabs(lead[0][95]))));

  // Undo: the frozen MIDI track, exactly; it plays its render again (the cache file stayed).
  REQUIRE(a.ctx->store().undo());
  CHECK(a.ctx->doc() == frozenDoc);
  a.settle();
  REQUIRE(a.link->waitForFreeze());
  CHECK(a.link->freezeStatus(a.f.lead).state == app::FreezeState::Ready);
  CHECK(nullDb(master, a.bus(0, to)) <= -100.0);
  // Redo, save, load: the sample is in the project and resolves.
  REQUIRE(a.ctx->store().redo());
  const SampleId sid = a.track(a.f.lead).clips[0].audio->sample;
  REQUIRE(a.ctx->saveProject().ok());
  REQUIRE(a.ctx->openProject(utf8(a.dir)).ok());
  CHECK(a.track(a.f.lead).kind == TrackKind::Audio);
  CHECK(findSample(a.doc(), sid) != nullptr);
  CHECK_FALSE(a.ctx->samplePath(sid).empty());
}

TEST_CASE("FZ.4: Bounce to New Track — Lead's own render on a new audio track below; nulls against Lead's out bus; Lead untouched") {
  App a("bounce");
  const Ticks to = 3 * kBar;
  const Channels lead = a.bus(0, to, a.link->trackOutBus(a.f.lead));
  const Snapshot before = a.ctx->doc();
  const size_t h = a.history();
  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Bounce;
  job.tracks = {a.f.lead};
  a.run(job);
  INFO(a.ctx->status());
  REQUIRE(a.history() == h + 1);
  CHECK(a.ctx->store().history().entries()[h].label == "Bounce to New Track");
  CHECK(a.track(a.f.lead) == *findTrackPtr(*before, a.f.lead));  // TA.1: Lead as it was
  // The new track: right after Lead, audio, Lead's mixer, a colour of its own (BR25.B).
  const std::vector<TrackPtr>& top = a.doc().tracks;
  size_t at = 0;
  while (at < top.size() && top[at]->id != a.f.lead) ++at;
  REQUIRE(at + 1 < top.size());
  const Track& n = *top[at + 1];
  CHECK(n.kind == TrackKind::Audio);
  CHECK(n.name == "Lead Bounce");
  CHECK_FALSE(n.colour == a.track(a.f.lead).colour);
  CHECK(n.mixer.volumeDb == a.track(a.f.lead).mixer.volumeDb);
  CHECK(n.mixer.sends == a.track(a.f.lead).mixer.sends);
  REQUIRE_FALSE(n.clips.empty());
  CHECK(fs::exists(a.dir / "samples" / "bounced" / "Lead Bounce.wav"));
  const double db = nullDb(lead, a.bus(0, to, a.link->trackOutBus(n.id)));  // from frame 0: no edge declick
  MESSAGE("bounced vs Lead's out (from frame 0): " << db << " dB, " << n.clips.size() << " clip(s)");
  CHECK(db <= -100.0);
  REQUIRE(a.ctx->store().undo());
  CHECK(a.ctx->doc() == before);

  // A time selection: exactly that range, one clip over it, cut into sound at both edges (no edge declick).
  a.settle();
  const Ticks s = kBar / 2 + kPpq / 3, e = 3 * kBar / 2;
  const Channels part = a.bus(s, e, a.link->trackOutBus(a.f.lead));
  job.range = true;
  job.from = s;
  job.to = e;
  a.run(job);
  INFO(a.ctx->status());
  REQUIRE(a.history() == h + 1);
  const std::vector<TrackPtr>& top2 = a.doc().tracks;
  const Track& m = *top2[at + 1];
  REQUIRE(m.clips.size() == 1);
  CHECK(m.clips[0].start() == s);
  CHECK(m.clips[0].end() == e);
  CHECK(m.clips[0].audio->noEdgeFade);
  const double dbPart = nullDb(part, a.bus(s, e, a.link->trackOutBus(m.id)));
  MESSAGE("bounced selection vs Lead's out over it: " << dbPart << " dB (edges included)");
  CHECK(dbPart <= -100.0);
}

TEST_CASE("FZ.4: Consolidate on audio — the clips over the selection become one render clip; nulls against them") {
  App a("consolidate");
  // A stereo test file (two sines), an audio track with two clips: A at −6 dB, B adjacent with a crossfade.
  const fs::path src = a.dir / "samples" / "src.wav";
  fs::create_directories(src.parent_path());
  {
    Channels w(2, std::vector<float>(4 * 48000));
    for (size_t i = 0; i < w[0].size(); ++i) {
      w[0][i] = 0.5f * static_cast<float>(std::sin(2.0 * 3.141592653589793 * 220.0 * static_cast<double>(i) / 48000.0));
      w[1][i] = 0.4f * static_cast<float>(std::sin(2.0 * 3.141592653589793 * 331.0 * static_cast<double>(i) / 48000.0));
    }
    REQUIRE(media::writeWav(src, w, 48000).ok());
  }
  IdSource& ids = a.ctx->store().ids();
  const SampleProbeFn probe = [](std::string_view) -> Result<SampleProbe> { return SampleProbe{4 * 48000, 48000.0, 2}; };
  auto ref = makeSampleRef(ids, utf8(src), utf8(a.dir), probe);
  REQUIRE(ref.ok());
  auto tr = ops::createTrack(a.doc(), ids, TrackKind::Audio, a.f.lead, "Loop");
  REQUIRE(tr.ok());
  a.dispatch(tr->command);
  const TrackId loop = tr->tracks.at(0);
  const ops::NewAudioClip ncs[] = {{loop, kBar / 4, ref->id, {}}, {loop, kBar + kBar / 4, ref->id, {}}};
  auto add = ops::addAudioClips(a.doc(), ids, std::span<const SampleRef>(&*ref, 1), ncs);
  REQUIRE(add.ok());
  a.dispatch(add->command);
  REQUIRE(a.track(loop).clips.size() == 2);  // the first clip (2 s) is trimmed by the second at bar 1.25
  const ClipRef ca{loop, a.track(loop).clips[0].id}, cb{loop, a.track(loop).clips[1].id};
  a.dispatch(must(ops::setAudioClipGain(a.doc(), std::span<const ClipRef>(&ca, 1), -6.0f)));
  a.dispatch(must(ops::setAudioClipCrossfade(a.doc(), cb, kPpq / 2)));
  a.settle();
  const Ticks s = 0, e = 3 * kBar + kBar / 2;  // B ends at bar 3.25: every edge of the selection is quiet
  const Channels before = a.bus(0, e + kBar, a.link->trackOutBus(loop));
  const size_t h = a.history();
  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Consolidate;
  job.tracks = {loop};
  job.range = true;
  job.from = s;
  job.to = e;
  a.run(job);
  INFO(a.ctx->status());
  REQUIRE(a.history() == h + 1);
  const Track& t = a.track(loop);
  REQUIRE(t.clips.size() == 1);
  CHECK(t.clips[0].start() == s);
  CHECK(t.clips[0].end() == e);
  CHECK(fs::exists(a.dir / "samples" / "consolidated" / "Loop.wav"));
  const double db = nullDb(before, a.bus(0, e + kBar, a.link->trackOutBus(loop)));
  MESSAGE("consolidated vs the clips: " << db << " dB");
  CHECK(db <= -100.0);
  REQUIRE(a.ctx->store().undo());
  CHECK(a.track(loop).clips.size() == 2);
}

TEST_CASE("FZ.4: Flatten a frozen audio track with a long silence: one clip per region, the gap left empty; nulls") {
  App a("flatten_regions");
  const fs::path src = a.dir / "samples" / "tone.wav";
  fs::create_directories(src.parent_path());
  {
    Channels w(1, std::vector<float>(48000));  // 1 s of a decaying tone
    for (size_t i = 0; i < w[0].size(); ++i)
      w[0][i] = 0.6f * static_cast<float>(std::exp(-3.0 * static_cast<double>(i) / 48000.0) *
                                          std::sin(2.0 * 3.141592653589793 * 440.0 * static_cast<double>(i) / 48000.0));
    REQUIRE(media::writeWav(src, w, 48000).ok());
  }
  IdSource& ids = a.ctx->store().ids();
  const SampleProbeFn probe = [](std::string_view) -> Result<SampleProbe> { return SampleProbe{48000, 48000.0, 1}; };
  auto ref = makeSampleRef(ids, utf8(src), utf8(a.dir), probe);
  REQUIRE(ref.ok());
  auto tr = ops::createTrack(a.doc(), ids, TrackKind::Audio, a.f.lead, "Tone");
  REQUIRE(tr.ok());
  a.dispatch(tr->command);
  const TrackId tone = tr->tracks.at(0);
  // At bar 0.5 and bar 3 (1.5 s of silence between them, more than kRegionGapSeconds).
  const ops::NewAudioClip ncs[] = {{tone, kBar / 2, ref->id, {}}, {tone, 3 * kBar, ref->id, {}}};
  a.dispatch(must(ops::addAudioClips(a.doc(), ids, std::span<const SampleRef>(&*ref, 1), ncs)));
  a.dispatch(SetTrackFrozen{tone, true});
  REQUIRE(a.link->waitForFreeze());
  REQUIRE(a.link->freezeStatus(tone).state == app::FreezeState::Ready);
  const Ticks to = 4 * kBar;
  const Channels frozen = a.bus(0, to, a.link->trackOutBus(tone));
  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Flatten;
  job.tracks = {tone};
  a.run(job);
  INFO(a.ctx->status());
  const Track& t = a.track(tone);
  CHECK_FALSE(t.frozen);
  REQUIRE(t.clips.size() == 2);
  // Each region: its clip's sound widened by kRegionPadSeconds (and the tone's own tail above −120 dBFS).
  const TempoMap& tm = a.doc().timeline->tempoMap;
  CHECK(t.clips[0].start() < kBar / 2);
  CHECK(t.clips[0].start() > kBar / 2 - kPpq / 8);
  CHECK(t.clips[0].end() < 3 * kBar);
  CHECK(t.clips[1].start() < 3 * kBar);
  CHECK(t.clips[1].audio->contentStartFrame == static_cast<double>(tm.ticksToSamples(t.clips[1].start(), 48000.0)));
  const double db = nullDb(frozen, a.bus(0, to, a.link->trackOutBus(tone)));
  MESSAGE("flattened (2 regions) vs frozen: " << db << " dB");
  CHECK(db <= -100.0);
}

// AF.0: the clips of a frozen audio track were still streamed, resampled and stretched into a slot no unit read.
TEST_CASE("AF.0: a frozen audio track's own clips are not rendered, unless another track still hears its source") {
  App a("own_clips");
  const fs::path src = a.dir / "samples" / "tone.wav";
  fs::create_directories(src.parent_path());
  {
    Channels w(1, std::vector<float>(48000));
    for (size_t i = 0; i < w[0].size(); ++i) w[0][i] = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
    REQUIRE(media::writeWav(src, w, 48000).ok());
  }
  IdSource& ids = a.ctx->store().ids();
  const SampleProbeFn probe = [](std::string_view) -> Result<SampleProbe> { return SampleProbe{48000, 48000.0, 1}; };
  auto ref = makeSampleRef(ids, utf8(src), utf8(a.dir), probe);
  REQUIRE(ref.ok());
  auto tr = ops::createTrack(a.doc(), ids, TrackKind::Audio, a.f.lead, "Tone");
  REQUIRE(tr.ok());
  a.dispatch(tr->command);
  const TrackId tone = tr->tracks.at(0);
  const ops::NewAudioClip ncs[] = {{tone, 0, ref->id, {}}, {tone, kBar, ref->id, {}}};
  a.dispatch(must(ops::addAudioClips(a.doc(), ids, std::span<const SampleRef>(&*ref, 1), ncs)));
  a.settle();
  const Ticks to = 2 * kBar;
  uint64_t voices = 0;  // clip voices the pass started
  auto play = [&](uint32_t bus) {
    const uint64_t before = a.link->engine().timeline().clipPlayer().stats().voicesStarted;
    Channels c = a.bus(0, to, bus);
    voices = a.link->engine().timeline().clipPlayer().stats().voicesStarted - before;
    return c;
  };
  const Channels live = play(a.link->trackOutBus(tone));
  CHECK(voices == 2);
  auto freeze = [&](bool on) {
    a.dispatch(SetTrackFrozen{tone, on});
    REQUIRE(a.link->waitForFreeze());
    (void)a.bus(0, kPpq);  // (the engine takes the compile's image; the link's idle turn follows it)
    (void)a.link->playhead();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    (void)a.link->playhead();
  };
  freeze(true);
  REQUIRE(a.link->freezeStatus(tone).state == app::FreezeState::Ready);
  CHECK(nullDb(live, play(a.link->trackOutBus(tone))) <= -100.0);
  CHECK(voices == 1);  // the render only

  // An edit elsewhere republishes nothing of them; unfrozen, they are back at once.
  a.dispatch(RenameTrack{a.f.lead, "Lead 2"});
  a.dispatch(SetTempoMap{{TempoPoint{0, 90.0}}});  // stale: live again before any compile
  CHECK(a.link->frozenSlot(tone) == app::ProjectLink::kNoSlot);
  (void)play(a.link->trackOutBus(tone));
  CHECK(voices >= 2);
  a.dispatch(SetTempoMap{{TempoPoint{0, 120.0}}});
  freeze(false);
  CHECK(nullDb(live, play(a.link->trackOutBus(tone))) <= -100.0);
  CHECK(voices == 2);

  // Its source patched into Lead's mixer: that cable still carries the clips while the track is frozen.
  Wire w;
  w.noteSource = tone;
  w.port = kMainPort;
  w.mixer = a.f.lead;
  a.dispatch(must(ops::connect(a.doc(), ids, w)));
  const Channels both = play(a.link->trackOutBus(a.f.lead));
  freeze(true);
  REQUIRE(a.link->freezeStatus(tone).state == app::FreezeState::Ready);
  REQUIRE(frozenKeep(a.doc(), a.track(tone)).source);
  CHECK(nullDb(both, play(a.link->trackOutBus(a.f.lead))) <= -100.0);
  CHECK(voices == 3);
}

TEST_CASE("FZ.x-fix: Flatten keeps Lead's LFO that modulates Mos: Mos sounds the same, the LFO and its cable stay") {
  App a("flatten_keep");
  DocumentStore& st = a.ctx->store();
  auto setValue = [&](DeviceId group, std::string_view member, double units) {
    auto e = ops::setDeviceParamValue(a.doc(), playback_fixture::unitsLibrary(), test_blocks::member(a.doc(), group, member),
                                      std::string(kValueParam), units);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    a.dispatch(e->command);
  };
  // An LFO on Lead (off its path; synced to the song, so its phase is the song's), into the Gain of a Utility on Mos.
  const DeviceId lfo = test_blocks::addModule(st, a.f.lead, "lfo", ops::kOffPath);
  setValue(lfo, "Sync", 1.0);
  setValue(lfo, "Depth", 0.25);
  const DeviceId util = test_blocks::addModule(st, a.f.mos, "utility");
  Wire mod;
  mod.from = lfo;
  mod.to = test_blocks::member(a.doc(), util, "Gain");
  mod.param = std::string(kValueParam);
  REQUIRE(mod.to.valid());
  auto connected = ops::connect(a.doc(), st.ids(), mod);
  REQUIRE_MESSAGE(connected.ok(), (connected.ok() ? std::string() : connected.error().message));
  a.dispatch(connected->command);
  const WireId cable = connected->wires.at(0);
  a.dispatch(SetTrackFrozen{a.f.lead, true});
  REQUIRE(a.link->waitForFreeze());
  REQUIRE(a.link->freezeStatus(a.f.lead).state == app::FreezeState::Ready);
  const FrozenKeep keep = frozenKeep(a.doc(), a.track(a.f.lead));
  REQUIRE_FALSE(keep.blocks.empty());
  const Ticks to = 2 * kBar;
  const std::vector<Channels> live = a.buses(0, to, {a.link->trackOutBus(a.f.mos), engine::kNoBus});
  const Channels &mos = live[0], &master = live[1];

  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Flatten;
  job.tracks = {a.f.lead};
  a.run(job);
  INFO(a.ctx->status());
  const Track& t = a.track(a.f.lead);
  REQUIRE(t.kind == TrackKind::Audio);
  std::vector<DeviceId> left;
  for (const DevicePtr& d : t.devices) left.push_back(d->id);
  CHECK(left == keep.blocks);
  CHECK(findWire(a.doc(), cable) != nullptr);
  const std::vector<Channels> flat = a.buses(0, to, {a.link->trackOutBus(a.f.mos), engine::kNoBus});
  const double dbMos = nullDb(mos, flat[0]);
  const double dbMaster = nullDb(master, flat[1]);
  MESSAGE("flattened vs frozen: Mos's out " << dbMos << " dB, the master " << dbMaster << " dB");
  CHECK(dbMos <= -120.0);
  CHECK(dbMaster <= -100.0);
  // Without the cable the LFO would not run, and Mos would differ: the null above is the LFO kept, not a no-op.
  const Channels mosLive = a.bus(0, to, a.link->trackOutBus(a.f.mos));
  a.dispatch(RemoveWire{cable});
  CHECK(nullDb(mosLive, a.bus(0, to, a.link->trackOutBus(a.f.mos))) > -60.0);
}

TEST_CASE("FZ.4: an edit of the track while it renders drops the result: no edit, no file; cancel likewise") {
  App a("stale");
  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Bounce;
  job.tracks = {a.f.lead};
  const size_t h = a.history();
  REQUIRE(a.svc->start(job));
  CHECK_FALSE(a.svc->start(job));  // one at a time
  // An edit of what Lead's own contribution depends on (its clip): the render is stale.
  a.dispatch(RemoveClip{{a.f.lead, a.f.leadClip}});
  REQUIRE(a.svc->waitIdle());
  REQUIRE(a.svc->poll());
  CHECK(a.history() == h + 1);  // the RemoveClip only
  CHECK(a.ctx->status().find("changed") != std::string::npos);
  CHECK_FALSE(fs::exists(a.dir / "samples" / "bounced" / "Lead Bounce.wav"));
  // A cancel drops it.
  REQUIRE(a.ctx->store().undo());
  REQUIRE(a.svc->start(job));
  a.svc->cancel();
  REQUIRE(a.svc->waitIdle());
  REQUIRE(a.svc->poll());
  CHECK(a.ctx->status().find("cancelled") != std::string::npos);
  CHECK_FALSE(fs::exists(a.dir / "samples" / "bounced" / "Lead Bounce.wav"));
}

// ---- BR25: a render that is done while a drag (any gesture) is open ----------------------------------------------------
// It was dispatched into the gesture: it had no undo step of its own, and Esc on the drag took it out of the song for good.

namespace {

views::RenderEditJob bounceLead(const App& a) {
  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Bounce;
  job.tracks = {a.f.lead};
  job.range = true;  // (short: what is rendered does not matter here)
  job.from = 0;
  job.to = kPpq;
  return job;
}

const Track* named(const App& a, std::string_view name) {
  const Track* found = nullptr;
  forEachTrack(a.doc(), [&](const Track& t, const Track*) { found = t.name == name ? &t : found; });
  return found;
}

fs::path bouncedFile(const App& a) { return a.dir / "samples" / "bounced" / "Lead Bounce.wav"; }

}  // namespace

TEST_CASE("BR25 render edits: a Bounce that is done during a drag waits for its end, kept or taken back, and is a step of its own") {
  for (const bool cancel : {true, false}) {
    CAPTURE(cancel);
    App a(cancel ? "held_esc" : "held_kept");
    DocumentStore& st = a.ctx->store();
    const size_t h = a.history();
    const std::string mos = a.track(a.f.mos).name;
    REQUIRE(a.svc->start(bounceLead(a)));
    REQUIRE(st.beginGesture("Drag").ok());
    a.dispatch(RenameTrack{a.f.mos, "Dragged"});
    REQUIRE(a.svc->waitIdle());
    const Snapshot during = a.ctx->doc();
    CHECK_FALSE(a.svc->poll());
    CHECK(a.ctx->doc() == during);  // nothing of it is in the drag
    CHECK(a.svc->busy());
    CHECK(fs::exists(bouncedFile(a)));
    // The status line says that it waits (not a percentage for ever), once: what the drag says there itself stays.
    CHECK_MESSAGE(a.ctx->status().find("rendered") != std::string::npos, a.ctx->status());
    CHECK(a.ctx->statusAction().label == "Cancel");
    a.ctx->setStatus("+3.0 dB");
    CHECK_FALSE(a.svc->poll());
    CHECK(a.ctx->status() == "+3.0 dB");
    CHECK_FALSE(a.svc->start(bounceLead(a)));  // still one at a time: no second result can wait behind it
    if (cancel) REQUIRE(st.cancelGesture().ok());
    else REQUIRE(st.commitGesture().ok());
    CHECK(a.svc->poll());
    CHECK_FALSE(a.svc->busy());
    INFO(a.ctx->status());
    REQUIRE(named(a, "Lead Bounce") != nullptr);
    CHECK(a.track(a.f.mos).name == (cancel ? mos : "Dragged"));
    CHECK(a.history() == h + (cancel ? 1 : 2));
    REQUIRE(st.undo());  // the bounce alone
    CHECK(named(a, "Lead Bounce") == nullptr);
    CHECK(a.track(a.f.mos).name == (cancel ? mos : "Dragged"));
  }
}

TEST_CASE("BR25 render edits: what waits is dropped when the drag changed or removed what was rendered; taken back, it is not") {
  enum class Drag { Clip, Track };
  for (const Drag drag : {Drag::Clip, Drag::Track})
    for (const bool cancel : {true, false}) {
      CAPTURE(static_cast<int>(drag));
      CAPTURE(cancel);
      App a("held_stale");
      DocumentStore& st = a.ctx->store();
      REQUIRE(a.svc->start(bounceLead(a)));
      REQUIRE(a.svc->waitIdle());
      REQUIRE(st.beginGesture("Drag").ok());
      if (drag == Drag::Clip) a.dispatch(RemoveClip{{a.f.lead, a.f.leadClip}});
      else a.dispatch(RemoveTrack{a.f.lead});
      CHECK_FALSE(a.svc->poll());
      CHECK(fs::exists(bouncedFile(a)));  // not judged by a document that may be taken back
      if (cancel) REQUIRE(st.cancelGesture().ok());
      else REQUIRE(st.commitGesture().ok());
      REQUIRE(a.svc->poll());
      INFO(a.ctx->status());
      CHECK((named(a, "Lead Bounce") != nullptr) == cancel);
      CHECK(fs::exists(bouncedFile(a)) == cancel);
      if (!cancel) CHECK(a.ctx->status().find("changed") != std::string::npos);
    }
}

TEST_CASE("BR25 render edits: a Flatten waits too; a tempo drag that is taken back does not make its render stale") {
  App a("held_flatten");
  DocumentStore& st = a.ctx->store();
  a.dispatch(SetTrackFrozen{a.f.lead, true});
  REQUIRE(a.link->waitForFreeze());
  REQUIRE(a.link->freezeStatus(a.f.lead).state == app::FreezeState::Ready);
  const size_t h = a.history();
  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Flatten;
  job.tracks = {a.f.lead};
  REQUIRE(a.svc->start(job));
  REQUIRE(a.svc->waitIdle());
  REQUIRE(st.beginGesture("Tempo").ok());
  a.dispatch(SetTempoMap{{TempoPoint{0, 90.0}}});
  CHECK_FALSE(a.link->frozenRender(a.f.lead).has_value());  // at this tempo it has none
  CHECK_FALSE(a.svc->poll());
  CHECK(a.track(a.f.lead).frozen);
  REQUIRE(st.cancelGesture().ok());
  REQUIRE(a.svc->poll());
  INFO(a.ctx->status());
  CHECK(a.track(a.f.lead).kind == TrackKind::Audio);
  CHECK_FALSE(a.track(a.f.lead).frozen);
  CHECK(a.history() == h + 1);
}

TEST_CASE("BR25 render edits: Cancel, or the end of the project, while a result waits leaves no edit and no file") {
  App a("held_dropped");
  DocumentStore& st = a.ctx->store();
  auto wait = [&] {  // a result that waits in an open drag
    REQUIRE(a.svc->start(bounceLead(a)));
    REQUIRE(a.svc->waitIdle());
    REQUIRE(st.beginGesture("Drag").ok());
    a.dispatch(RenameTrack{a.f.mos, "Dragged"});
    REQUIRE_FALSE(a.svc->poll());
    REQUIRE(fs::exists(bouncedFile(a)));
  };
  const Snapshot before = a.ctx->doc();
  wait();
  a.ctx->runStatusAction();  // Cancel
  CHECK_FALSE(a.svc->busy());
  CHECK_FALSE(fs::exists(bouncedFile(a)));
  CHECK(a.ctx->status().find("cancelled") != std::string::npos);
  CHECK(st.inGesture());  // the drag goes on
  CHECK(a.track(a.f.mos).name == "Dragged");
  REQUIRE(st.cancelGesture().ok());
  CHECK_FALSE(a.svc->poll());
  CHECK(a.ctx->doc() == before);
  wait();
  a.svc = std::make_unique<app::RenderEditService>(*a.link, *a.ctx, false);  // the old one goes, as with its tab
  CHECK_FALSE(fs::exists(bouncedFile(a)));
  REQUIRE(st.cancelGesture().ok());
  CHECK(a.ctx->doc() == before);
}

// In the app nobody calls poll(): the worker's thread asks for it until the result is taken. A drag that changed nothing
// ends without a word from the store, so its end is no event to wait for.
TEST_CASE("BR25 render edits: a result that waits goes in by itself soon after the drag, also after one that changed nothing") {
  App a("held_alone");
  DocumentStore& st = a.ctx->store();
  std::mutex m;
  std::vector<std::function<void()>> posted;
  a.ctx->setUiPoster([&](std::function<void()> fn) {
    std::lock_guard lock(m);
    posted.push_back(std::move(fn));
  });
  size_t ran = 0;
  auto pump = [&] {
    std::vector<std::function<void()>> now;
    {
      std::lock_guard lock(m);
      now.swap(posted);
    }
    for (const auto& fn : now) fn();
    ran += now.size();
  };
  auto until = [&](const auto& done, double seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (!done() && std::chrono::steady_clock::now() < end) {
      pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return done();
  };
  auto never = [] { return false; };
  REQUIRE(a.svc->start(bounceLead(a)));
  REQUIRE(st.beginGesture("Drag").ok());
  REQUIRE(until([&] { return a.ctx->status().find("rendered") != std::string::npos; }, 30.0));
  pump();
  ran = 0;
  const auto from = std::chrono::steady_clock::now();
  (void)until(never, 0.5);
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
  CHECK(named(a, "Lead Bounce") == nullptr);
  CHECK(ran >= 1);
  CHECK(static_cast<double>(ran) <= 2.0 + seconds * 11.0);  // about ten looks a second, no more
  REQUIRE(st.commitGesture().ok());
  CHECK(until([&] { return named(a, "Lead Bounce") != nullptr; }, 5.0));
  CHECK_FALSE(a.svc->busy());
  pump();
  ran = 0;
  (void)until(never, 0.3);
  CHECK(ran == 0);  // taken: nobody asks any more
  a.svc.reset();
  a.ctx->setUiPoster({});
}

// AU.app L6 (docs/reviews/RB-DY.md): the project is saved elsewhere while a Bounce renders: the result lands in the
// folder the document belongs to when it is applied (a relative ref), not in the one it started in.
TEST_CASE("AU.app L6: a Bounce whose project is saved elsewhere while it renders lands in the new project's folder") {
  App a("l6");
  const fs::path moved = freshDir("l6_moved");
  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Bounce;
  job.tracks = {a.f.lead};
  REQUIRE(a.svc->start(job));
  REQUIRE(a.svc->waitIdle());
  REQUIRE(a.ctx->saveProjectAs(utf8(moved)).ok());  // before the result is taken
  REQUIRE(a.svc->poll());
  INFO(a.ctx->status());
  const Track* bounced = nullptr;
  for (const TrackPtr& t : a.doc().tracks)
    if (t->name == "Lead Bounce") bounced = t.get();
  REQUIRE(bounced != nullptr);
  REQUIRE_FALSE(bounced->clips.empty());
  REQUIRE(bounced->clips[0].audio != nullptr);
  const SampleRef* ref = findSample(a.doc(), bounced->clips[0].audio->sample);
  REQUIRE(ref != nullptr);
  CHECK(ref->path == "samples/bounced/Lead Bounce.wav");  // relative to the project it belongs to now
  CHECK(fs::exists(moved / "samples" / "bounced" / "Lead Bounce.wav"));
  CHECK_FALSE(fs::exists(a.dir / "samples" / "bounced" / "Lead Bounce.wav"));
  a.ctx->store().reset(a.f.snap());
  std::error_code ec;
  fs::remove_all(moved, ec);
}

// ---- BR22.M (audit document-8): a render holds the groove already ----------------------------------------------------

namespace {

GrooveLayers swing67() {  // the off-beat 8ths play a third of an 8th late; the beats do not move
  GrooveLayers l;
  l.beat = grooveSwing(grooveDivide(kPpq, 2), 1.0 / 3.0);
  return l;
}

// Every clip of `t` moved by `by` (starts off the points a groove leaves alone).
void shiftClips(App& a, TrackId t, Ticks by) {
  Batch b{"shift", {}};
  const std::vector<ClipSlot> clips = a.track(t).clips;
  for (const ClipSlot& c : clips) b.commands.push_back(RemoveClip{{t, c.id}});
  for (const ClipSlot& c : clips) {
    NoteClip n = *c.clip;
    n.start += by;
    b.commands.push_back(AddClip{t, std::make_shared<const NoteClip>(std::move(n))});
  }
  a.dispatch(b);
}

void masterGroove(App& a, std::vector<GrooveSection> sections) {
  const GrooveSlot* m = findGroove(a.doc(), a.doc().masterGroove);
  REQUIRE(m != nullptr);
  GrooveSlot g = *m;
  g.enabled = true;
  g.sections = std::move(sections);
  a.dispatch(SetGroove{std::move(g)});
}

}  // namespace

TEST_CASE("BR22.M groove: Flatten plays a grooved track as before; a cut of its clips stays where it is") {
  double straight = 0.0;  // what a split leaves without a groove
  for (const bool grooved : {false, true}) {
  CAPTURE(grooved);
  App a(grooved ? "groove_flatten" : "straight_flatten");
  const Ticks to = 3 * kBar;
  shiftClips(a, a.f.lead, kPpq / 2);
  if (grooved) groove_test::trackGroove(a.ctx->store(), a.f.lead, {groove_test::section({0, 8 * kBar}, swing67())});
  a.dispatch(SetTrackFrozen{a.f.lead, true});
  REQUIRE(a.link->waitForFreeze());
  REQUIRE(a.link->freezeStatus(a.f.lead).state == app::FreezeState::Ready);
  const Channels lead = a.bus(0, to, a.link->trackOutBus(a.f.lead));
  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Flatten;
  job.tracks = {a.f.lead};
  a.run(job);
  INFO(a.ctx->status());
  REQUIRE_FALSE(a.track(a.f.lead).clips.empty());
  const double db = nullDb(lead, a.bus(0, to, a.link->trackOutBus(a.f.lead)));
  MESSAGE("flattened under a groove vs frozen: " << db << " dB");
  CHECK(db <= -100.0);
  // Split on an off-beat: nothing moves.
  const ClipRef c{a.f.lead, a.track(a.f.lead).clips[0].id};
  const Ticks at = kPpq + kPpq / 2;
  REQUIRE(a.track(a.f.lead).clips[0].end() > at);
  REQUIRE(a.track(a.f.lead).clips[0].start() < at);
  a.dispatch(must(ops::splitClips(a.doc(), a.ctx->store().ids(), std::span<const ClipRef>(&c, 1), std::span<const Ticks>(&at, 1))));
  a.settle();
  const double cut = nullDb(lead, a.bus(0, to, a.link->trackOutBus(a.f.lead)));
  MESSAGE("split: " << cut << " dB");
  if (!grooved) straight = cut;
  CHECK(cut <= straight + 0.5);
  CHECK(cut <= -30.0);
  // Saved and opened again it plays the same.
  REQUIRE(a.ctx->saveProject().ok());
  REQUIRE(a.ctx->openProject(utf8(a.dir)).ok());
  a.settle();
  CHECK(nullDb(lead, a.bus(0, to, a.link->trackOutBus(a.f.lead))) <= cut + 0.5);
  }
}

TEST_CASE("BR22.M groove: Bounce under the Master's groove plays as the track did (whole, and from an off-beat)") {
  App a("groove_bounce");
  const Ticks to = 3 * kBar;
  shiftClips(a, a.f.lead, kPpq / 2);
  masterGroove(a, {groove_test::section({0, 8 * kBar}, swing67())});
  for (const bool range : {false, true}) {
    CAPTURE(range);
    a.settle();
    const Ticks s = range ? kPpq + kPpq / 2 : 0;
    const Channels lead = a.bus(s, to, a.link->trackOutBus(a.f.lead));
    size_t at = 0;
    while (a.doc().tracks[at]->id != a.f.lead) ++at;
    views::RenderEditJob job;
    job.kind = views::RenderEditJob::Kind::Bounce;
    job.tracks = {a.f.lead};
    job.range = range;
    job.from = s;
    job.to = to;
    a.run(job);
    INFO(a.ctx->status());
    const TrackId n = a.doc().tracks[at + 1]->id;
    REQUIRE_FALSE(a.track(n).clips.empty());
    const double db = nullDb(lead, a.bus(s, to, a.link->trackOutBus(n)));
    MESSAGE("bounced under a groove: " << db << " dB");
    CHECK(db <= -100.0);
    REQUIRE(a.ctx->store().undo());
  }
}

TEST_CASE("BR22.M groove: Consolidate keeps the swing of the slices it renders; a neighbour that moves into a render is cut") {
  App a("groove_consolidate");
  const fs::path src = a.dir / "samples" / "hit.wav";
  fs::create_directories(src.parent_path());
  {
    Channels w(1, std::vector<float>(9000));  // shorter than an 8th
    for (size_t i = 0; i < w[0].size(); ++i)
      w[0][i] = 0.6f * static_cast<float>(std::exp(-static_cast<double>(i) / 1500.0) *
                                          std::sin(2.0 * 3.141592653589793 * 440.0 * static_cast<double>(i) / 48000.0));
    REQUIRE(media::writeWav(src, w, 48000).ok());
  }
  IdSource& ids = a.ctx->store().ids();
  const SampleProbeFn probe = [](std::string_view) -> Result<SampleProbe> { return SampleProbe{9000, 48000.0, 1}; };
  auto ref = makeSampleRef(ids, utf8(src), utf8(a.dir), probe);
  REQUIRE(ref.ok());
  auto tr = ops::createTrack(a.doc(), ids, TrackKind::Audio, a.f.lead, "Slices");
  REQUIRE(tr.ok());
  a.dispatch(tr->command);
  const TrackId t = tr->tracks.at(0);
  std::vector<ops::NewAudioClip> ncs;
  for (Ticks k = 0; k < 16; ++k) ncs.push_back({t, k * kPpq / 2, ref->id, {}});
  a.dispatch(must(ops::addAudioClips(a.doc(), ids, std::span<const SampleRef>(&*ref, 1), ncs)));
  groove_test::trackGroove(a.ctx->store(), t, {groove_test::section({0, 8 * kBar}, swing67())});
  a.settle();
  const Ticks to = 3 * kBar;
  const Channels before = a.bus(0, to, a.link->trackOutBus(t));
  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Consolidate;
  job.tracks = {t};
  job.range = true;
  job.from = 0;
  job.to = kBar;
  a.run(job);
  INFO(a.ctx->status());
  REQUIRE(a.track(t).clips.size() == 9);
  const double db = nullDb(before, a.bus(0, to, a.link->trackOutBus(t)));
  MESSAGE("consolidated slices under a groove: " << db << " dB");
  CHECK(db <= -100.0);
}

TEST_CASE("FZ.5: Flatten keeps what comes or goes without a cable: a Return X's sum, a heard Audio In; with a Send X it says why not") {
  App a("flatten_uncabled");
  DocumentStore& st = a.ctx->store();
  auto bus = [&](TrackId t, bool send) {
    const DeviceId d = test_blocks::appendAfter(st, t, std::string(send ? kBusSendDevice : kBusReturnDevice));
    a.dispatch(SetDeviceSetting{d, std::string(kBusSetting), static_cast<double>(a.f.echo.value)});
    return d;
  };
  const DeviceId send = bus(a.f.lead, true);
  (void)bus(a.f.mos, false);
  a.dispatch(must(ops::createTrack(a.doc(), st.ids(), TrackKind::Audio, {}, "In")));
  TrackId in;
  forEachTrack(a.doc(), [&](const Track& t, const Track*) { in = t.name == "In" ? t.id : in; });
  REQUIRE(in.valid());
  Wire w;
  w.id = st.ids().wire();
  w.mixerOut = a.f.lead;
  w.recordInput = in;
  a.dispatch(AddWire{w});
  a.dispatch(SetTrackMonitor{in, MonitorMode::In});
  const Ticks to = 2 * kBar;
  const TrackId tracks[] = {a.f.lead, a.f.mos, in, a.f.echo};
  auto all = [&] {
    (void)a.bus(0, kPpq / 8);  // (the engine takes what was published)
    std::vector<uint32_t> b;
    for (const TrackId t : tracks) b.push_back(a.link->trackOutBus(t));
    return a.buses(0, to, b);
  };
  const std::vector<Channels> before = all();
  for (const TrackId t : {a.f.lead, a.f.mos, in}) {
    a.dispatch(SetTrackFrozen{t, true});
    REQUIRE(a.link->waitForFreeze());
    a.settle();
    (void)a.bus(0, kPpq / 8);  // (the engine takes what was published)
    REQUIRE_MESSAGE(a.link->frozenSlot(t) != app::ProjectLink::kNoSlot, a.link->freezeStatus(t).error);
  }
  // Lead's notes play into the Send X through its blocks: gone once it is audio, so Flatten says so.
  const Status can = ops::flattenable(a.doc(), a.f.lead);
  REQUIRE_FALSE(can.ok());
  CHECK(can.error().message.find("Send") != std::string::npos);
  views::RenderEditJob job;
  job.kind = views::RenderEditJob::Kind::Flatten;
  job.tracks = {a.f.mos, in};
  a.run(job);
  INFO(a.ctx->status());
  CHECK(a.track(a.f.mos).kind == TrackKind::Audio);
  CHECK(findDevice(a.doc(), send).track != nullptr);
  CHECK(a.track(a.f.mos).devices.empty());
  CHECK(findWire(a.doc(), w.id) == nullptr);
  const std::vector<Channels> after = all();
  for (size_t k = 0; k < before.size(); ++k) {
    CAPTURE(k);
    const double db = nullDb(before[k], after[k]);
    MESSAGE("flattened vs live: track " << k << " " << db << " dB");
    CHECK(db <= -100.0);
  }
}
