// AR.1 (docs/plans/TU.md "AR.1"): automation recording through the app's wiring (a ViewContext on the ProjectLink, the
// Shell, real pointer and key events). Arrangement Record with Automation Arm on: a drag of the Tunings panel's
// Generator box writes the MOS generator's lane (made on the selected track) at the engine's record ticks while a live
// note is recorded; the drag plays at once (the held note follows it, no compile); Stop commits the take and the lane as
// ONE undo step (Ctrl+Z removes both). Automation Arm off (the control bar's button): the same pass records the notes
// and no automation. Behind a latent device a lane waits for the sound (VS.15): what was recorded is written as much earlier, and is
// heard again on the sound it was heard on, played and exported.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/export_render.h"
#include "pq/app/project_link.h"
#include "pq/core/rt_scope.h"
#include "pq/document/automation_curve.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_panels.h"
#include "pq/engine/wav_file.h"
#include "pq/media/wav_file.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/shell/shell.h"
#include "pq/views/tunings/tunings_panel.h"
#include "pq/views/view_context.h"
#include "pq/document/edit_tracks.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kRate = 48000.0;

TuningDef mosDef(double generator) {
  TuningDef d;
  tuning::MosParams m;
  m.n = 7;
  m.period = 1200.0;
  m.generator = generator;
  d.system = m;
  return d;
}

engine::RawMidi midi(uint8_t status, uint8_t d1, uint8_t d2) {
  engine::RawMidi m;
  m.port = 0;
  m.status = status;
  m.d1 = d1;
  m.d2 = d2;
  return m;
}

// One armed MIDI track (Keys input, the default instrument) following a 5L 2s main tuning; a ViewContext on the link,
// the Shell with the Tunings panel shown; the track selected (a tuning lane's new home).
struct App {
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  ui::TestDriver d{1600, 900};
  std::unique_ptr<views::Shell> shell;
  TrackId track;
  TuningId tuning;

  App() {
    DocumentStore st{playback_fixture::unwiredDefaultProject()};
    IdSource& ids = st.ids();
    track = ids.track();
    tuning = st.current()->tunings->front()->id;
    Batch b{"fixture", {}};
    b.commands.push_back(SetTuningDef{tuning, mosDef(700.0)});
    b.commands.push_back(AddTrack{playback_fixture::track(track, TrackKind::Midi, "Live"), {}, kAppend});
    b.commands.push_back(SetTrackTuning{track, TuningAssignment::mainTuning(tuning)});
    b.commands.push_back(SetNoteInput{track, NoteInput{NoteInputMode::Keys, InputKeyMap::Tuning}});
    (void)playback_fixture::instrument(b, ids, track, ids.device());
    REQUIRE(st.dispatch(b).ok());
    playback_fixture::wireSeries(st);
    auto arm = ops::armTrack(*st.current(), track, false);
    REQUIRE(arm.ok());
    REQUIRE(st.dispatch(arm->command).ok());

    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    auto l = app::ProjectLink::create(c, st.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(*l);
    ctx = std::make_unique<views::ViewContext>(*link);
    ctx->store().reset(st.current());
    link->attach(*ctx);
    ctx->setDeviceLibrary(&link->devices());
    auto s = views::Shell::create(d.tree(), *ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    ctx->setTuningsVisible(true);
    ctx->setSelectedTrack(track);
    d.tree().layoutNow();
    d.step();
    link->setLivePorts({"Port"}, {2.0f});
    link->flush();
  }
  ~App() {
    d.tree().setRoot(std::make_unique<ui::Widget>());
    shell.reset();
    link->detach();
    ctx.reset();
    link.reset();
  }

  std::vector<float> right;  // of the last run(), which returns the left

  // `seconds` of engine blocks (under RtScope), the UI's playhead poll (the session's notes and its end) as it goes.
  std::vector<float> run(double seconds) {
    right.clear();
    link->flush();
    engine::Engine& e = link->engine();
    const auto blocks = static_cast<uint32_t>(std::lround(seconds * kRate / kBlock));
    std::vector<float> out;
    float l[kBlock], r[kBlock];
    float* outs[2] = {l, r};
    for (uint32_t b = 0; b < blocks; ++b) {
      {
        RtScope rt;
        e.process(engine::AudioBlock{nullptr, 0, outs, 2, kBlock, 0, 0, 0});
      }
      out.insert(out.end(), l, l + kBlock);
      right.insert(right.end(), r, r + kBlock);
      if ((b & 15) == 15) (void)link->playhead();
      if ((b & 63) == 0) e.collect();
    }
    (void)link->playhead();
    return out;
  }
  void stop() {
    ctx->stopButton();
    (void)run(0.05);
  }

  ui::DragBox& generator() {
    auto* panel = dynamic_cast<views::TuningsPanel*>(d.find("main/body/top/tunings/tunings-panel"));
    REQUIRE(panel != nullptr);
    views::TuningCard* c = panel->card(tuning);
    REQUIRE(c != nullptr);
    return c->row(ParamKind::MosGenerator)->box();
  }
  const AutomationLane* generatorLane() const {
    const ParamRef g = ParamRef::tuning(ParamKind::MosGenerator, tuning);
    const AutomationLane* out = nullptr;
    forEachTrack(*ctx->doc(), [&](const Track& t, const Track*) {
      for (const LanePtr& l : t.lanes)
        if (l->param == g) out = l.get();
    });
    return out;
  }
  const Track& theTrack() const { return *findTrackPtr(*ctx->doc(), track); }
  double gen() const { return findTuning(*ctx->doc(), tuning)->def.mos()->generator; }
};

ui::Vec2 centre(const ui::IRect& r) { return {static_cast<float>(r.x) + r.w / 2.0f, static_cast<float>(r.y) + r.h / 2.0f}; }

}  // namespace

TEST_CASE("automation recording: a Generator drag while recording writes the tuning's lane at the record ticks; Stop "
          "commits take + lane as one undo step; Ctrl+Z removes both; Automation Arm off writes none (AR.1)") {
  App a;
  REQUIRE(a.ctx->doc()->record.automationArm);
  engine::LivePorts& ports = *a.link->livePorts();
  const size_t h0 = a.ctx->store().history().cursor();
  const uint64_t commits0 = a.link->recordCommits();

  a.ctx->record();
  (void)a.run(0.1);
  REQUIRE(a.link->playhead().recording);
  REQUIRE(ports.push(0, midi(0x90, 64, 100)));
  (void)a.run(0.1);

  // The drag: each step's generator at the tick the engine records at (what the link reports when the step lands).
  const uint64_t compiles = a.link->stats().compiles;
  ui::DragBox& gen = a.generator();
  const ui::Vec2 c = centre(gen.rect());
  a.d.move(c);
  a.d.down(c);
  std::vector<std::pair<Ticks, double>> written;
  for (int i = 1; i <= 6; ++i) {
    a.d.move({c.x, c.y - 6.0f * static_cast<float>(i)});  // 0.5 ¢ per px: +3 ¢ per step
    const std::optional<Ticks> at = a.link->recordingTick();
    REQUIRE(at.has_value());
    written.emplace_back(*at, a.gen());
    (void)a.run(0.05);
  }
  a.d.up({c.x, c.y - 36.0f});
  CHECK(a.link->stats().compiles == compiles);  // the drag plays at once: param writes, no compile
  CHECK(a.ctx->recordingAutomation());
  CHECK(a.generatorLane() == nullptr);  // nothing in the document while recording
  REQUIRE(ports.push(0, midi(0x80, 64, 0)));
  (void)a.run(0.1);
  const Ticks after = *a.link->recordingTick();
  a.stop();

  REQUIRE(a.link->recordCommits() == commits0 + 1);
  CHECK_FALSE(a.ctx->recordingAutomation());
  REQUIRE(a.theTrack().takes.size() == 1);  // the notes' take
  const AutomationLane* lane = a.generatorLane();
  REQUIRE(lane != nullptr);
  bool onTrack = false;
  for (const LanePtr& l : a.theTrack().lanes) onTrack = onTrack || l.get() == lane;
  CHECK(onTrack);  // the selected track
  CHECK(lane->points.size() <= written.size() + 1);  // thinned (the drag is a straight ramp per step)
  CHECK(automationValueBefore(lane->points, written.front().first) == doctest::Approx(700.0));  // before the touch
  for (const auto& [tick, value] : written) {
    CAPTURE(tick);
    CHECK(std::fabs(automationValueAt(lane->points, tick) - value) <= 0.05 + 1e-3);
  }
  CHECK(automationValueAt(lane->points, after) == doctest::Approx(written.back().second));  // held after the release
  CHECK(a.ctx->store().history().cursor() == h0 + 2);  // the drag's own step, then "Record"

  // Ctrl+Z: the take and the lane go together.
  REQUIRE(a.d.press("Ctrl+Z") == ui::KeyResult::Action);
  CHECK(a.theTrack().takes.empty());
  CHECK(a.generatorLane() == nullptr);

  // Automation Arm off (the control bar's button): the next pass records its notes and no automation.
  ui::Widget* arm = a.d.find("main/control-bar/automation-arm");
  REQUIRE(arm != nullptr);
  a.d.click(centre(arm->rect()));
  REQUIRE_FALSE(a.ctx->doc()->record.automationArm);
  a.ctx->record();
  (void)a.run(0.1);
  REQUIRE(ports.push(0, midi(0x90, 64, 100)));
  (void)a.run(0.05);
  ui::DragBox& gen2 = a.generator();
  const ui::Vec2 c2 = centre(gen2.rect());
  a.d.move(c2);
  a.d.down(c2);
  a.d.move({c2.x, c2.y - 12.0f});
  (void)a.run(0.05);
  a.d.up({c2.x, c2.y - 12.0f});
  REQUIRE(ports.push(0, midi(0x80, 64, 0)));
  (void)a.run(0.05);
  CHECK_FALSE(a.ctx->recordingAutomation());
  a.stop();
  REQUIRE(a.link->recordCommits() == commits0 + 2);
  CHECK(a.theTrack().takes.size() == 1);
  CHECK(a.generatorLane() == nullptr);
}

// BR.Z (bug 2026-12-06_12-07-47 "after recording some audio there's leftover recording visual artifacts all over"):
// through the real link. Space while recording stops the transport at once, but the session ends (and commits) only
// at a playhead read after the engine took the stop — and no notification follows it. With nothing but the views' own
// timers reading the port (the test reads no playhead itself), the take is committed and the arrangement's recording
// overlay is gone.
TEST_CASE("BR.Z recording: Stop by Space — the session's commit and the end of the arrangement's overlay need no "
          "playhead read but the views' own") {
  App a;
  auto* view = dynamic_cast<views::ArrangementView*>(a.d.find("main/body/top/track-area/arrangement"));
  REQUIRE(view != nullptr);
  engine::LivePorts& ports = *a.link->livePorts();
  const uint64_t commits0 = a.link->recordCommits();
  // Engine blocks and UI time side by side: 20 ms of each per step.
  auto pump = [&](double seconds) {
    engine::Engine& e = a.link->engine();
    float l[kBlock], r[kBlock];
    float* outs[2] = {l, r};
    for (int step = 0; step < static_cast<int>(std::lround(seconds / 0.02)); ++step) {
      for (uint32_t b = 0; b < static_cast<uint32_t>(0.02 * kRate / kBlock); ++b) {
        RtScope rt;
        e.process(engine::AudioBlock{nullptr, 0, outs, 2, kBlock, 0, 0, 0});
      }
      e.collect();
      a.d.advance(0.02);
    }
  };
  a.d.tree().setFocus(view);
  REQUIRE(a.d.press("F9") == ui::KeyResult::Action);
  pump(0.3);
  REQUIRE(view->recording().active);
  REQUIRE(ports.push(0, midi(0x90, 64, 100)));
  pump(0.2);
  REQUIRE(ports.push(0, midi(0x80, 64, 0)));
  pump(0.2);
  CHECK_FALSE(view->recording().regions.empty());
  CHECK_FALSE(view->recording().notes.empty());

  REQUIRE(a.d.press("Space") == ui::KeyResult::Action);
  pump(0.5);
  CHECK(a.link->recordCommits() == commits0 + 1);
  CHECK(a.theTrack().takes.size() == 1);
  CHECK_FALSE(view->recording().active);
  // Idle after it: no frames, no timers left.
  const uint64_t frames = a.d.framesDrawn();
  a.d.advance(1.0);
  CHECK(a.d.framesDrawn() == frames);
}

// Audit views-timeline-4: a take committed while a gesture is open became part of the gesture (no history entry), and
// Esc on the gesture took the recording out of the song for good.
TEST_CASE("BR22.M recording: a take that ends inside an open gesture survives the gesture's cancel, as its own undo step") {
  for (const bool cancel : {true, false}) {
    CAPTURE(cancel);
    App a;
    DocumentStore& st = a.ctx->store();
    engine::LivePorts& ports = *a.link->livePorts();
    const uint64_t commits0 = a.link->recordCommits();
    const double gen0 = a.gen();
    a.ctx->record();
    (void)a.run(0.1);
    REQUIRE(ports.push(0, midi(0x90, 64, 100)));
    (void)a.run(0.2);
    REQUIRE(ports.push(0, midi(0x80, 64, 0)));
    (void)a.run(0.05);
    ui::DragBox& gen = a.generator();
    const ui::Vec2 c = centre(gen.rect());
    a.d.move(c);
    a.d.down(c);
    a.d.move({c.x, c.y - 12.0f});
    (void)a.run(0.05);
    REQUIRE(st.inGesture());
    REQUIRE(a.gen() != gen0);
    a.stop();
    REQUIRE(st.inGesture());
    views::RecordingOverlay o;
    (void)a.link->recordingOverlay(o);
    CHECK(o.active);  // still drawn as recorded: the views keep polling
    // Record again meanwhile is a new recording, not the end of the one that waits.
    a.ctx->record();
    (void)a.run(0.1);
    CHECK(a.link->playhead().recording);
    a.stop();
    if (cancel) REQUIRE(a.d.press("Escape") != ui::KeyResult::Unhandled);
    else a.d.up({c.x, c.y - 12.0f});
    REQUIRE_FALSE(st.inGesture());
    (void)a.run(0.05);
    CHECK(a.link->recordCommits() > commits0);
    REQUIRE(a.theTrack().takes.size() >= 1);
    if (cancel) CHECK(a.gen() == doctest::Approx(gen0));
    (void)a.link->recordingOverlay(o);
    CHECK_FALSE(o.active);
    while (st.undo()) {
    }
    CHECK(a.theTrack().takes.empty());
  }
}

TEST_CASE("automation recording: what is recorded behind a latent device lies where it was heard: before the playhead by as much as the "
          "lane waits (VS.15)") {
  constexpr double kLate = 4800.0;
  struct Case {
    bool knob, loop;
  };
  for (const Case& k : {Case{false, false}, Case{false, true}, Case{true, false}}) {  // the volume, in a loop, a device's knob
    CAPTURE(k.knob);
    CAPTURE(k.loop);
    App a;
    const DeviceId d = test_blocks::appendAfter(a.ctx->store(), a.track, std::string(kAtomDevicePrefix) + "latency");
    test_blocks::dispatchEdit(a.ctx->store(), ops::setDeviceSetting(*a.ctx->doc(), d, "frames", kLate));
    const DeviceId util = test_blocks::appendAfter(a.ctx->store(), a.track, std::string(kModuleItemPrefix) + "utility");
    const DeviceId gain = test_blocks::member(*a.ctx->doc(), util, "Gain");
    const ParamRef param = k.knob ? ParamRef::device(gain, kValueParam) : ParamRef::track(ParamKind::TrackVolume, a.track);
    if (k.loop) a.link->setLoop({0, kTicksPerWhole / 2, true});  // 1 s
    a.ctx->record();
    (void)a.run(k.loop ? 1.05 : 1.0);  // (in a loop: 50 ms into the second pass, where the sound is of the end of the first)
    REQUIRE(a.link->playhead().recording);
    const float value = k.knob ? 0.25f : -9.0f;
    REQUIRE((k.knob ? a.ctx->store().dispatch(SetDeviceParam{gain, std::string(kValueParam), 0.25}) : a.ctx->store().dispatch(SetTrackVolume{a.track, value})).ok());
    const Ticks at = a.link->recordingTick().value_or(-1);
    REQUIRE(at > 0);
    (void)a.run(0.2);
    a.stop();
    const AutomationLane* lane = nullptr;
    for (const LanePtr& l : a.theTrack().lanes)
      if (l->param == param) lane = l.get();
    REQUIRE(lane != nullptr);
    const TempoMap& tempo = a.ctx->doc()->timeline->tempoMap;
    const auto heard = static_cast<double>(std::max<int64_t>(0, tempo.ticksToSamples(at, kRate) - static_cast<int64_t>(kLate)));
    const auto step = std::find_if(lane->points.begin(), lane->points.end(), [&](const Breakpoint& b) { return b.value == value; });
    REQUIRE(step != lane->points.end());
    CHECK(static_cast<double>(tempo.ticksToSamples(step->tick, kRate)) == doctest::Approx(heard).epsilon(0.001));
  }
}

namespace {

// A song that says where in it a sound is from, whatever is done to both sides alike: left rises over it, right stays.
constexpr int64_t kSongFrames = 8 * 48000;

TrackId placeTrack(App& a, const std::filesystem::path& wav) {
  DocumentStore& st = a.ctx->store();
  std::vector<std::vector<float>> ch(2, std::vector<float>(static_cast<size_t>(kSongFrames), 0.5f));
  for (int64_t i = 0; i < kSongFrames; ++i) ch[0][static_cast<size_t>(i)] = static_cast<float>(0.2 + 0.3 * static_cast<double>(i) / kSongFrames);
  REQUIRE(engine::writeWav(wav, ch, 48000).ok());
  SampleRef s;
  s.id = st.ids().sample();
  s.path = wav.generic_string();
  s.size = std::filesystem::file_size(wav);
  s.frames = kSongFrames;
  s.rate = kRate;
  s.channels = 2;
  s.displayName = "place";
  const auto made = ops::createTrack(*st.current(), st.ids(), TrackKind::Audio);
  test_blocks::dispatchEdit(st, made);
  const TrackId t = made->tracks.at(0);
  const ops::NewAudioClip clip{t, 0, s.id, {}};
  test_blocks::dispatchEdit(st, ops::addAudioClips(*st.current(), st.ids(), std::span(&s, 1), std::span(&clip, 1)));
  return t;
}

// The places in the song (frames) of the sound on which its level changes, from the first `from` frames on; a change is over within
// 200 ms.
std::vector<double> changes(const std::vector<float>& l, const std::vector<float>& r, size_t from) {
  std::vector<double> out;
  for (size_t i = from; i < r.size(); ++i)
    if (std::fabs(r[i] - r[i - 1]) > 2e-5f * std::fabs(r[i - 1])) {
      out.push_back((0.5 * static_cast<double>(l[i]) / static_cast<double>(r[i]) - 0.2) / 0.3 * kSongFrames);
      i += 9600;
    }
  return out;
}

}  // namespace

TEST_CASE("automation recording: a move behind a latent device is heard on the same sound when it is made, played again and exported (VS.15)") {
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / "pq_test_automation_record";
  std::filesystem::create_directories(dir);
  enum class What { Knob, Volume, Group, Master };
  struct Case {
    What what;
    float delayMs;
  };
  for (const Case& k : {Case{What::Knob, 0.0f}, Case{What::Volume, 0.0f}, Case{What::Volume, 250.0f}, Case{What::Group, 0.0f}, Case{What::Master, 0.0f}}) {
    CAPTURE(static_cast<int>(k.what));
    CAPTURE(k.delayMs);
    App a;
    DocumentStore& st = a.ctx->store();
    const TrackId t = placeTrack(a, dir / "place.wav");
    const DeviceId d = test_blocks::appendAfter(st, t, std::string(kAtomDevicePrefix) + "latency");
    test_blocks::dispatchEdit(st, ops::setDeviceSetting(*st.current(), d, "frames", 4800.0));
    const DeviceId gain = test_blocks::member(*st.current(), test_blocks::appendAfter(st, t, std::string(kModuleItemPrefix) + "utility"), "Gain");
    TrackId on = k.what == What::Master ? st.current()->master->id : t;
    if (k.what == What::Group) {
      const auto g = ops::groupTracks(*st.current(), st.ids(), std::span(&t, 1), "G");
      test_blocks::dispatchEdit(st, g);
      on = g->tracks.at(0);
    }
    if (k.delayMs != 0.0f) REQUIRE(st.dispatch(SetTrackDelay{t, k.delayMs}).ok());
    const auto move = [&](double knob, float db) {
      REQUIRE((k.what == What::Knob ? st.dispatch(SetDeviceParam{gain, std::string(kValueParam), knob}) : st.dispatch(SetTrackVolume{on, db})).ok());
    };
    (void)a.link->waitForSamples();
    const auto heard = [&](double seconds) {
      const std::vector<float> l = a.run(seconds);
      return changes(l, a.right, 24000);
    };

    a.ctx->record();
    std::vector<float> l = a.run(1.0), r = a.right;
    REQUIRE(a.link->playhead().recording);
    for (const auto& [knob, db] : {std::pair{0.5, -9.0f}, {0.6, -3.0f}}) {
      move(knob, db);
      const std::vector<float> more = a.run(0.7);
      l.insert(l.end(), more.begin(), more.end()), r.insert(r.end(), a.right.begin(), a.right.end());
    }
    a.stop();
    const std::vector<double> made = changes(l, r, 24000);
    REQUIRE(made.size() == 2);

    a.link->play(0);
    const std::vector<double> played = heard(2.6);
    a.stop();
    app::ExportRequest e;
    e.snapshot = st.current();
    e.to = 5 * kPpq;
    e.bits = app::ExportBits::Float32;
    e.folder = dir;
    e.baseName = "export";
    e.jit = false;
    const auto done = app::runExport(e);
    REQUIRE_MESSAGE(done.ok(), (done.ok() ? std::string() : done.error().message));
    const auto file = media::readWav(done->files.at(0).path);
    REQUIRE(file.ok());
    const std::vector<double> exported = changes(file->channels.at(0), file->channels.at(1), 24000);
    REQUIRE(played.size() == 2);
    REQUIRE(exported.size() == 2);
    MESSAGE("made on the sound of " << made[0] << " and " << made[1] << ", played on " << played[0] << " and " << played[1] << ", exported on " << exported[0] << " and " << exported[1]);
    for (size_t i = 0; i < 2; ++i) {  // (a lane is read once a block)
      CHECK(std::fabs(played[i] - made[i]) <= kBlock + 1.0);
      CHECK(std::fabs(exported[i] - made[i]) <= kBlock + 1.0);
    }
  }
}
