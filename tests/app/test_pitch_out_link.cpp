// VP.5 (docs/plans/VP.md D2, "### VP.5"; pq/plugins/pitch_out.h): pitch out through the playback link with
// pq_test_synth (VST3, CLAP; it logs every event it receives, tests/plugins/pq_test_plugin_api.h):
//   interchange  for each mode (MPE, Tuning, Raw) a 31-EDO Hz clip and the same clip converted to a MIDI clip
//                (ops::convertClipMode) give the identical logged stream (keys, channels, bends / tuning expressions,
//                offsets); the pitch the plugin plays (key + bend · 48 / key + tuning) is within 0.293 c (MPE) /
//                0.01 c (Tuning) of the exact 31-EDO Hz; Raw sends only the keys (60 + the degree);
//   curves       a drawn pitch curve with a vibrato → points every 32 frames, matching effectiveNoteCurve (within the
//                lowering's 1 c tolerance and MPE's 0.293 c steps);
//   expression   pressure / timbre curves → MPE channel pressure and CC 74 (CLAP) / pressure and brightness expressions;
//   the setting  default Tuning (both synths take a tuning expression), the device setting changes it, saved; Tuning is
//                refused for a plugin without the expression;
//   Bounce       (VP.4b leftover, Q332) renders the plugin's live state with its instances made on the main thread.
// Every render runs on the test builds' 2-thread chaos pool (pq/core/parallel_test.h).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "../plugins/plugin_test_util.h"
#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/export_render.h"
#include "pq/app/plugin_pool.h"
#include "pq/app/project_link.h"
#include "pq/app/render_edits.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_ops.h"
#include "pq/document/note_bend.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/serialize.h"
#include "pq/engine/offline_render.h"
#include "pq/media/wav_file.h"
#include "pq/plugins/hosted_plugin.h"
#include "pq/views/render_edit_port.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;
using pq::plugins::PluginFormat;
namespace fs = std::filesystem;

namespace {

constexpr double kRate = 48000.0;
constexpr uint64_t kFrames = 48000;  // one second: two beats at 120 BPM

std::string fmt(PluginFormat f) { return f == PluginFormat::Vst3 ? "vst3" : "clap"; }

PluginRef refOf(const std::string& path) {
  const plugins::PluginDescriptor d = pqt::describeOne(path);
  REQUIRE_MESSAGE(!d.uid.empty(), path);
  return app::pluginRefOf(d);
}

// Keeps a plugin's binary loaded between links (its log lives in it).
struct KeepLoaded {
  HMODULE m;
  explicit KeepLoaded(const std::string& path) : m(LoadLibraryW(pqt::binaryPath(path).wstring().c_str())) { REQUIRE(m != nullptr); }
  ~KeepLoaded() { FreeLibrary(m); }
};

double edoHz(int32_t degree) { return tuning::kDefaultReferenceHz * std::exp2(double(degree) / 31.0); }
double keyOf(double hz) { return 69.0 + 12.0 * std::log2(hz / 440.0); }  // fractional key

// A MIDI track in 31-EDO with one Hz clip of `degrees` (quarter-beat apart, a beat long: up to four overlap), played by
// pq_test_synth.
struct Song {
  DocumentStore store;
  TrackId t;
  ClipId clip;
  DeviceId synth;
  std::vector<NoteId> notes;
  Song(PluginFormat f, const std::vector<int32_t>& degrees) {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "Lead");
    test_blocks::dispatchEdit(store, e);
    t = e->tracks.at(0);
    IdSource& ids = store.ids();
    const TuningId t31 = ids.tuning();
    TuningSlot s31{t31, "31-EDO", Colour{0x22AA44}, {}};
    s31.def.system = tuning::Edo::make(31).value();
    REQUIRE(store.dispatch(AddTuning{s31}).ok());
    REQUIRE(store.dispatch(SetTrackTuning{t, TuningAssignment::mainTuning(t31)}).ok());
    std::vector<Note> n;
    for (size_t i = 0; i < degrees.size(); ++i) {
      const int32_t d = degrees[i];
      const int32_t eq = d >= 0 ? d / 31 : -((-d + 30) / 31);
      n.push_back(playback_fixture::note(ids, Ticks(i) * kPpq / 4, kPpq, d - 31 * eq, eq, 100.0f));
      notes.push_back(n.back().id);
    }
    const ClipPtr c = playback_fixture::clip(ids, 0, 4 * kPpq, std::move(n), "Lead");
    clip = c->id;
    REQUIRE(store.dispatch(AddClip{t, c}).ok());
    auto p = ops::addPluginDevice(*store.current(), ids, t, refOf(pqt::synthPath(f)), true, kAppend);
    REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
    test_blocks::dispatchEdit(store, p);
    synth = p->devices.at(0);
  }
  void mode(PluginPitchOut m) {
    REQUIRE(store.dispatch(SetDeviceSetting{synth, std::string(kPluginPitchOutSetting), double(int(m))}).ok());
  }
  void toMidi() {
    const auto conv = ops::convertClipMode(*store.current(), ClipRef{t, clip}, NoteClipMode::Midi);
    REQUIRE_MESSAGE(conv.ok(), (conv.ok() ? std::string() : conv.error().message));
    REQUIRE(store.dispatch(conv->command).ok());
    REQUIRE(findTrackPtr(*store.current(), t)->clips.front().clip->mode == NoteClipMode::Midi);
  }
};

struct Logged {
  std::vector<PqTestLogEntry> log;
  uint32_t block = 0;  // the link's block size
};

Logged renderLog(const Snapshot& s, PluginFormat f) {
  const std::string path = pqt::synthPath(f);
  (void)pqt::drainLog(path);
  auto link = app::makeOfflineLink(s, kRate, "", 0, false);
  REQUIRE_MESSAGE(link.ok(), (link.ok() ? std::string() : link.error().message));
  REQUIRE((*link)->settleOffline(0, app::kSettleMinSeconds, app::kSettleMaxSeconds).ok());
  engine::BufferSink sink;
  REQUIRE((*link)->renderOffline(0, kFrames, sink).ok());
  Logged out;
  out.block = (*link)->engine().config().blockFrames;
  link->reset();
  out.log = pqt::drainLog(path);
  auto dropped = pqt::pluginFn<PqTestCounterFn>(path, "pq_test_plugin_log_dropped");
  REQUIRE(dropped != nullptr);
  CHECK(dropped() == 0);
  return out;
}

// The note stream: every note / pitch / expression entry (params and editor messages left out).
std::vector<PqTestLogEntry> notesOf(const std::vector<PqTestLogEntry>& log) {
  std::vector<PqTestLogEntry> r;
  for (const PqTestLogEntry& e : log)
    if (e.kind >= kPqLogNoteOn && e.kind <= kPqLogCc) r.push_back(e);
  return r;
}

bool same(const PqTestLogEntry& a, const PqTestLogEntry& b) {
  return a.kind == b.kind && a.offset == b.offset && a.block == b.block && a.key == b.key && a.channel == b.channel &&
         a.noteId == b.noteId && a.expr == b.expr && a.value == b.value;
}

// The pitch (fractional key) each note-on plays, in note-on order: MPE the key + its channel's bend · 48 (sent
// before it), Tuning the key + its tuning expression (right after it, same note id), Raw the key.
std::vector<double> playedKeys(const std::vector<PqTestLogEntry>& s) {
  std::vector<double> out;
  double bend[16] = {};
  for (size_t i = 0; i < s.size(); ++i) {
    const PqTestLogEntry& e = s[i];
    if (e.kind == kPqLogBend && e.channel >= 0 && e.channel < 16) bend[e.channel] = e.value;
    if (e.kind != kPqLogNoteOn) continue;
    double k = double(e.key) + (e.channel >= 1 ? bend[e.channel] * 48.0 : 0.0);
    for (size_t j = i + 1; j < s.size() && s[j].block == e.block && s[j].offset == e.offset; ++j)
      if (s[j].kind == kPqLogExpression && s[j].expr == 2 && s[j].noteId == e.noteId) k = double(e.key) + s[j].value;
    out.push_back(k);
  }
  return out;
}

}  // namespace

TEST_CASE("VP.5 pitch out: an Hz clip in 31-EDO and its MIDI-clip copy give the same stream, in tune, in every mode") {
  // Degrees 5 and 6 share key 62; 31 and 37 the next octave; −4 below the reference.
  const std::vector<int32_t> degrees{0, 5, 6, 10, 18, 31, 37, -4};
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    KeepLoaded keep(pqt::synthPath(f));
    for (PluginPitchOut m : {PluginPitchOut::Mpe, PluginPitchOut::Tuning, PluginPitchOut::Raw}) {
      CAPTURE(fmt(f));
      CAPTURE(int(m));
      Song s(f, degrees);
      s.mode(m);
      const auto hz = notesOf(renderLog(s.store.current(), f).log);
      s.toMidi();
      const auto midi = notesOf(renderLog(s.store.current(), f).log);
      // The interchange oracle: the same entries, in the same order, bit for bit.
      REQUIRE(hz.size() == midi.size());
      size_t differ = 0;
      for (size_t i = 0; i < hz.size(); ++i) differ += same(hz[i], midi[i]) ? 0 : 1;
      CHECK(differ == 0);
      // In tune: what the plugin plays against the exact 31-EDO pitch.
      const std::vector<double> keys = playedKeys(hz);
      REQUIRE(keys.size() == degrees.size());
      double worst = 0.0;
      for (size_t i = 0; i < degrees.size(); ++i) {
        if (m == PluginPitchOut::Raw) {
          CHECK(keys[i] == 60.0 + degrees[i]);  // the note's key (60 + its absolute degree), nothing else
          continue;
        }
        worst = std::max(worst, 100.0 * std::fabs(keys[i] - keyOf(edoHz(degrees[i]))));
      }
      MESSAGE(fmt(f) << " mode " << int(m) << ": worst pitch error " << worst << " c");
      if (m == PluginPitchOut::Mpe) CHECK(worst <= 0.2931);
      if (m == PluginPitchOut::Tuning) CHECK(worst <= 0.01);
      size_t pitchEvents = 0;
      for (const PqTestLogEntry& e : hz) pitchEvents += e.kind == kPqLogBend || e.kind == kPqLogExpression ? 1 : 0;
      if (m == PluginPitchOut::Raw) CHECK(pitchEvents == 0);
      if (m == PluginPitchOut::Mpe) {  // every note on a member channel of its own (8 notes, at most 4 at once)
        for (const PqTestLogEntry& e : hz)
          if (e.kind == kPqLogNoteOn) CHECK((e.channel >= 1 && e.channel <= 15));
      }
    }
  }
}

TEST_CASE("VP.5 pitch out: a drawn curve with a vibrato -> points every 32 frames matching effectiveNoteCurve") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    KeepLoaded keep(pqt::synthPath(f));
    for (PluginPitchOut m : {PluginPitchOut::Mpe, PluginPitchOut::Tuning}) {
      CAPTURE(fmt(f));
      CAPTURE(int(m));
      Song s(f, {0});
      s.mode(m);
      NoteCurves c;
      c.note = s.notes[0];
      c.pitch = {Breakpoint{0, 0.0f, 0.0f, {}}, Breakpoint{kPpq / 2, 100.0f, 0.0f, {}}, Breakpoint{kPpq, -50.0f, 0.0f, {}}};
      c.vibrato.depthCents = 20.0f;
      c.vibrato.rate = 6.0f;
      REQUIRE(s.store.dispatch(SetNoteCurves{ClipRef{s.t, s.clip}, {c}}).ok());
      const Logged L = renderLog(s.store.current(), f);
      const auto st = notesOf(L.log);
      NoteBendTargets vib;  // 120 BPM: 2 · kPpq ticks per second
      vib.vibratoPeriod = vibratoPeriodTicks(c.vibrato, 2.0 * double(kPpq));
      const std::vector<Breakpoint> curve = effectiveNoteCurve(c, kPpq, vib, 0.05);
      REQUIRE(curve.size() > 4);
      auto at = [&](double tick) {  // the effective curve (straight segments) at `tick`
        if (tick <= double(curve.front().tick)) return double(curve.front().value);
        for (size_t i = 1; i < curve.size(); ++i)
          if (tick <= double(curve[i].tick)) {
            const double u = (tick - double(curve[i - 1].tick)) / double(curve[i].tick - curve[i - 1].tick);
            return double(curve[i - 1].value) + u * double(curve[i].value - curve[i - 1].value);
          }
        return double(curve.back().value);
      };
      const PqTestLogEntry* on = nullptr;
      for (const PqTestLogEntry& e : st)
        if (e.kind == kPqLogNoteOn) on = on == nullptr ? &e : on;
      REQUIRE(on != nullptr);
      const double base = keyOf(edoHz(0));  // the note's own pitch as a key
      const double ticksPerFrame = double(kPpq) * 2.0 / kRate;  // 120 BPM
      int points = 0;
      double worst = 0.0;
      for (const PqTestLogEntry& e : st) {
        const bool pitch = e.kind == kPqLogBend || (e.kind == kPqLogExpression && e.expr == 2);
        if (!pitch || e.block < on->block || (e.block == on->block && e.offset <= on->offset)) continue;
        CHECK(e.offset % 32 == 0);  // the stride (a stride frame of the block)
        const int64_t dt = int64_t(e.block - on->block) * L.block + int64_t(e.offset) - int64_t(on->offset);
        const double tick = double(dt) * ticksPerFrame;
        if (tick > double(kPpq)) break;  // (the note's end)
        const double played = double(on->key) + (m == PluginPitchOut::Mpe ? e.value * 48.0 : e.value);
        worst = std::max(worst, std::fabs(100.0 * (played - base) - at(tick)));
        ++points;
      }
      MESSAGE(fmt(f) << " mode " << int(m) << ": " << points << " points, worst " << worst << " c from the curve");
      // A beat (24 000 frames) every 32 frames: 750 (MPE: fewer, a point that rounds to the bend already sent is left out).
      CHECK(points > (m == PluginPitchOut::Mpe ? 300 : 700));
      CHECK(worst <= (m == PluginPitchOut::Mpe ? 1.4 : 1.1));
    }
  }
}

TEST_CASE("VP.5 pitch out: pressure / timbre curves reach the plugin (MPE pressure + CC 74, Tuning expressions)") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    KeepLoaded keep(pqt::synthPath(f));
    for (PluginPitchOut m : {PluginPitchOut::Mpe, PluginPitchOut::Tuning}) {
      if (m == PluginPitchOut::Mpe && f == PluginFormat::Vst3) continue;  // (pq_test_synth's VST3 maps only the bend)
      CAPTURE(fmt(f));
      CAPTURE(int(m));
      Song s(f, {0});
      s.mode(m);
      NoteCurves c;
      c.note = s.notes[0];
      c.pressure = {Breakpoint{0, 0.2f, 0.0f, {}}, Breakpoint{kPpq / 2, 0.9f, 0.0f, {}}};
      c.timbre = {Breakpoint{0, 0.5f, 0.0f, {}}, Breakpoint{kPpq / 2, 0.1f, 0.0f, {}}};
      REQUIRE(s.store.dispatch(SetNoteCurves{ClipRef{s.t, s.clip}, {c}}).ok());
      const auto st = notesOf(renderLog(s.store.current(), f).log);
      std::vector<double> pressure, timbre;
      for (const PqTestLogEntry& e : st) {
        if (e.kind == kPqLogPressure) pressure.push_back(e.value);
        if (m == PluginPitchOut::Mpe && e.kind == kPqLogCc && e.key == 74) timbre.push_back(e.value);
        if (m == PluginPitchOut::Tuning && e.kind == kPqLogExpression && e.expr != 2) timbre.push_back(e.value);
      }
      REQUIRE(pressure.size() > 10);
      REQUIRE(timbre.size() > 10);
      const double q = m == PluginPitchOut::Mpe ? 1.0 / 127.0 : 0.002;
      CHECK(std::fabs(pressure.front() - 0.2) <= q);
      CHECK(std::fabs(pressure.back() - 0.9) <= q);
      CHECK(std::fabs(timbre.back() - 0.1) <= q);
      CHECK(std::is_sorted(pressure.begin(), pressure.end()));
    }
  }
}

TEST_CASE("VP.5 pitch out: the device setting (default Tuning when offered, saved, refused when not offered)") {
  Song s(PluginFormat::Clap, {0});
  const Device* d = findDevice(*s.store.current(), s.synth).device;
  REQUIRE(d != nullptr);
  REQUIRE(d->plugin != nullptr);
  CHECK(d->plugin->noteTuning);
  CHECK(d->plugin->noteTuningVerified);  // VP.13a (review M2): the scan heard the CLAP synth follow the expression
  CHECK(pluginPitchOut(*d) == PluginPitchOut::Tuning);
  s.mode(PluginPitchOut::Raw);
  d = findDevice(*s.store.current(), s.synth).device;
  CHECK(pluginPitchOut(*d) == PluginPitchOut::Raw);
  CHECK_FALSE(s.store.dispatch(SetDeviceSetting{s.synth, std::string(kPluginPitchOutSetting), 5.0}).ok());  // (4 is MTS-ESP since VP.11)
  CHECK_FALSE(s.store.dispatch(SetDeviceSetting{s.synth, "other", 1.0}).ok());
  // Saved and loaded with the device (noteTuning with its description).
  pqt::TempDir dir("vp5_setting");
  REQUIRE(saveProject(dir.str(), *s.store.current()).ok());
  auto loaded = loadProject(dir.str());
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  const Device* ld = findDevice(*loaded->project, s.synth).device;
  REQUIRE(ld != nullptr);
  CHECK(pluginPitchOut(*ld) == PluginPitchOut::Raw);
  CHECK(ld->plugin->noteTuning);
  // A plugin without the tuning expression: MPE by default, Tuning refused.
  PluginRef plain = *d->plugin;
  plain.noteTuning = false;
  auto e = ops::addPluginDevice(*s.store.current(), s.store.ids(), s.t, plain, true, kAppend);
  REQUIRE(e.ok());
  test_blocks::dispatchEdit(s.store, e);
  const DeviceId p2 = e->devices.at(0);
  CHECK(pluginPitchOut(*findDevice(*s.store.current(), p2).device) == PluginPitchOut::Mpe);
  CHECK_FALSE(s.store.dispatch(SetDeviceSetting{p2, std::string(kPluginPitchOutSetting), 2.0}).ok());
  CHECK(s.store.dispatch(SetDeviceSetting{p2, std::string(kPluginPitchOutSetting), 3.0}).ok());
  // The live instance follows the document (PluginPool::sync).
  app::PluginPool pool(app::PluginPool::Config{});
  (void)pool.sync(*s.store.current());
  REQUIRE(pool.find(p2) != nullptr);
  CHECK(pool.find(p2)->pitchOutMode() == plugins::PitchOutMode::Raw);
  // VP.13a (review M2): a note-dialect plugin the scan did not hear follow the expression: MPE by default, Tuning
  // still selectable by hand.
  PluginRef unheard = *d->plugin;
  unheard.noteTuningVerified = false;
  auto e3 = ops::addPluginDevice(*s.store.current(), s.store.ids(), s.t, unheard, true, kAppend);
  REQUIRE(e3.ok());
  test_blocks::dispatchEdit(s.store, e3);
  const DeviceId p3 = e3->devices.at(0);
  CHECK(pluginPitchOut(*findDevice(*s.store.current(), p3).device) == PluginPitchOut::Mpe);
  CHECK(s.store.dispatch(SetDeviceSetting{p3, std::string(kPluginPitchOutSetting), 2.0}).ok());
}

TEST_CASE("VP.5 (VP.4b leftover): Bounce renders the plugin's live state, its instances made on the main thread") {
  const PluginFormat f = PluginFormat::Clap;
  KeepLoaded keep(pqt::fxPath(f));
  playback_fixture::Fixture fx;
  // Lead (the default instrument) through pq_test_fx; the instance's gain is tweaked to x0.5 (the document: unity).
  auto e = ops::addPluginDevice(*fx.store.current(), fx.store.ids(), fx.lead, refOf(pqt::fxPath(f)), false, kAppend);
  REQUIRE(e.ok());
  test_blocks::dispatchEdit(fx.store, e);
  const DeviceId dev = e->devices.at(0);
  const fs::path dir = fs::temp_directory_path() / "pq_test_vp5_bounce";
  fs::remove_all(dir);
  fs::create_directories(dir);
  const std::u8string u8 = dir.u8string();
  const std::string dirs(u8.begin(), u8.end());
  {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.projectDir = dirs;
    auto l = app::ProjectLink::create(c, fx.snap());
    REQUIRE(l.ok());
    std::unique_ptr<app::ProjectLink> link = std::move(*l);
    auto ctx = std::make_unique<views::ViewContext>(*link);
    ctx->store().reset(fx.snap());
    link->attach(*ctx);
    REQUIRE(ctx->saveProjectAs(dirs).ok());
    plugins::HostedPlugin* h = link->pluginPool()->find(dev);
    REQUIRE(h != nullptr);
    h->instance()->setParam(1, 0.25);  // as the plugin's own editor would; a few blocks so its processor takes it
    {
      const uint32_t n = link->engine().config().blockFrames;
      std::vector<float> bl(n), br(n);
      for (int k = 0; k < 4; ++k) {
        float* ch[2] = {bl.data(), br.data()};
        RtScope rt;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, n, int64_t(k) * n});
      }
    }
    auto svc = std::make_unique<app::RenderEditService>(*link, *ctx, false);
    auto life = pqt::pluginFn<PqTestFxLifeFn>(pqt::fxPath(f), "pq_test_fx_lifecycle");
    REQUIRE(life != nullptr);
    PqTestFxLife buf[64];
    while (life(buf, 64) > 0) {
    }
    views::RenderEditJob job;
    job.kind = views::RenderEditJob::Kind::Bounce;
    job.tracks = {fx.lead};
    job.range = true;
    job.from = 0;
    job.to = kPpq;
    REQUIRE(svc->start(job));
    REQUIRE(svc->waitIdle());  // (drains the main-thread calls the render's pool makes)
    REQUIRE(svc->poll());
    INFO(ctx->status());
    const uint32_t main = GetCurrentThreadId();
    uint32_t creates = 0;
    for (uint32_t n; (n = life(buf, 64)) > 0;)
      for (uint32_t i = 0; i < n; ++i)
        if (buf[i].kind == kPqFxCreate || buf[i].kind == kPqFxActivate || buf[i].kind == kPqFxDestroy) {
          CHECK(buf[i].thread == main);
          creates += buf[i].kind == kPqFxCreate ? 1 : 0;
        }
    CHECK(creates == 1);
    // The bounced file at half the level of the document's own (saved-state) render of Lead.
    const fs::path wav = dir / "samples" / "bounced" / "Lead Bounce.wav";
    REQUIRE(fs::exists(wav));
    auto w = media::readWav(wav);
    REQUIRE(w.ok());
    float bounced = 0.0f;
    for (const auto& ch : w->channels)
      for (float v : ch) bounced = std::max(bounced, std::fabs(v));
    app::OwnRenderRequest rq;
    rq.project = fx.snap();
    rq.track = fx.lead;
    rq.from = 0;
    rq.to = kPpq;
    rq.tailMaxSeconds = 0.0;
    rq.file = dir / "doc.wav";
    rq.jit = false;
    REQUIRE(app::renderTrackOwn(rq).ok());
    auto d = media::readWav(rq.file);
    REQUIRE(d.ok());
    float docPeak = 0.0f;
    for (const auto& ch : d->channels)
      for (float v : ch) docPeak = std::max(docPeak, std::fabs(v));
    REQUIRE(docPeak > 0.01f);
    CHECK(bounced == doctest::Approx(0.5f * docPeak).epsilon(1e-3));
    svc.reset();
    link->detach();
    ctx.reset();
    link.reset();
  }
  std::error_code ec;
  fs::remove_all(dir, ec);
}
