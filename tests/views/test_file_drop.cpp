// T5.7: dropping files into the arrangement — every rule of docs/plans/M5.md "Decisions" through simulated drag
// sessions (UiTree::dragEnter / dragMove / dragDrop, the path Explorer drops and browser drags share): onto an audio
// track (overwrite), several files (one new track each), Ctrl (one track, one after another), onto MIDI and group tracks
// (new tracks after them), below the tracks, refused rows, MIDI / preset files (status), folders (browser places),
// browser items; each drop one undo step; ghosts at probed lengths while hovering; the preloader; 100 files ≤ 300 ms.
// MF.2: .mid files (built with MF.1's writer) onto a MIDI track, below the tracks, with audio files in one drop.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "../support/ui_queue.h"
#include "../../src/views/src/arrangement/internal.h"
#include "pq/document/audio_clip.h"
#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/input_map.h"
#include "pq/document/midi_file.h"
#include "pq/document/samples.h"
#include "pq/media/transients.h"
#include "pq/media/wav_file.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/fake_transport.h"
#include "pq/views/file_probes.h"
#include "pq/views/sample_analysis.h"
#include "pq/views/sample_drop.h"
#include "pq/views/shell/shell.h"
#include "pq/views/waveforms.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
namespace fs = std::filesystem;

namespace {

constexpr Ticks kBar = kTicksPerWhole;
constexpr const char* kArr = "main/body/top/track-area/arrangement";

std::string u8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// A stereo float WAV of `seconds` at `rate`.
std::string makeWav(const fs::path& dir, const std::string& name, double seconds, uint32_t rate = 48000) {
  const auto n = static_cast<size_t>(std::llround(seconds * rate));
  std::vector<std::vector<float>> ch(2, std::vector<float>(n, 0.0f));
  for (size_t i = 0; i < n; ++i) ch[0][i] = ch[1][i] = 0.25f * static_cast<float>(std::sin(0.01 * static_cast<double>(i)));
  const fs::path p = dir / name;
  REQUIRE(media::writeWav(p, ch, rate).ok());
  return u8(p);
}

// T6.8: a drum loop (kick on 1 and 3, snare on 2 and 4, 8th hats) of `seconds` at `bpm`, stereo float.
std::string makeLoopWav(const fs::path& dir, const std::string& name, double bpm, double seconds, uint32_t rate = 48000) {
  const auto n = static_cast<size_t>(std::llround(seconds * rate));
  std::vector<std::vector<float>> ch(2, std::vector<float>(n, 0.0f));
  const double beat = 60.0 / bpm;
  uint32_t rng = 7u;
  for (int k = 0; k * beat * 0.5 < seconds; ++k) {  // 8th notes
    const auto s0 = static_cast<size_t>((k * beat * 0.5 + 0.01) * rate);
    const bool onBeat = k % 2 == 0, kick = onBeat && (k / 2) % 2 == 0, snare = onBeat && !kick;
    for (size_t i = s0; i < std::min(n, s0 + static_cast<size_t>(0.3 * rate)); ++i) {
      const double t = static_cast<double>(i - s0) / rate;
      rng = rng * 1664525u + 1013904223u;
      const double noise = static_cast<double>(rng >> 8) / 8388608.0 - 1.0;
      double v = 0.12 * noise * std::exp(-t / 0.012);
      if (kick) v += 0.9 * std::exp(-t * 14.0) * std::sin(2.0 * 3.14159265358979 * 55.0 * t);
      if (snare) v += 0.5 * noise * std::exp(-t / 0.06);
      ch[0][i] += static_cast<float>(v);
      ch[1][i] += static_cast<float>(v);
    }
  }
  const fs::path p = dir / name;
  REQUIRE(media::writeWav(p, ch, rate).ok());
  return u8(p);
}

struct Fixture {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  fs::path dir;
  doc::TrackId audio, midi, group, member;
  std::vector<std::string> preloaded;

  explicit Fixture(std::string_view name) {
    dir = fs::path(views::test::tempDir(std::string("drop_") + std::string(name)));
    ctx.setSamplePreloader([this](const std::string& abs) { preloaded.push_back(abs); });
    doc::DocumentStore& st = ctx.store();
    auto run = [&](const doc::ops::EditResult& e) {
      REQUIRE(e.ok());
      REQUIRE(st.dispatch(e->command).ok());
      return *e;
    };
    audio = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Drums")).tracks[0];
    midi = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, audio, "Keys")).tracks[0];
    member = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, midi, "Pad")).tracks[0];
    group = run(doc::ops::groupTracks(*st.current(), st.ids(), std::vector<doc::TrackId>{member}, "Group")).tracks[0];
    run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Return, {}, "A Return"));
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    arr->setTimeView(0.0, 200.0 / static_cast<double>(kBar));
    d.tree().layoutNow();
    d.step();
  }
  ~Fixture() { d.tree().setRoot(std::make_unique<Widget>()); }

  size_t history() const { return ctx.store().history().cursor(); }
  int32_t rowOf(doc::TrackId id) const {
    const auto rows = arr->rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (rows[i].id == id) return static_cast<int32_t>(i);
    return -1;
  }
  // A point in the lane of `id` at tick t.
  Vec2 at(doc::TrackId id, Ticks t) {
    d.tree().layoutNow();  // a drop that selected its clip may have opened the detail view
    const IRect r = arr->rowLaneRect(rowOf(id));
    return {arr->xOfTick(static_cast<double>(t)) + 1.0f, static_cast<float>(r.y + r.h / 2)};
  }
  Vec2 belowTracks(Ticks t) {
    d.tree().layoutNow();
    arr->scrollToY(1 << 20);  // the drop area under the last track
    d.tree().layoutNow();
    const auto rows = arr->rows();
    const IRect r = arr->rowLaneRect(static_cast<int32_t>(rows.size()) - 1);
    return {arr->xOfTick(static_cast<double>(t)) + 1.0f, static_cast<float>(r.bottom() + 30)};
  }
  DropEffect dropFiles(std::vector<std::string> paths, Vec2 pos, Mods mods = 0,
                       DragKind kind = DragKind::Files) {
    DragPayload p;
    p.kind = kind;
    p.paths = std::move(paths);
    p.label = "files";
    d.tree().dragEnter(p, {pos.x, pos.y - 3.0f}, mods);
    (void)d.tree().dragMove(pos, mods);
    return d.tree().dragDrop(pos, mods);
  }
  const doc::Track& track(doc::TrackId id) const {
    const doc::Track* t = doc::findTrackPtr(*ctx.doc(), id);
    REQUIRE(t != nullptr);
    return *t;
  }
  // Top-level and nested tracks in tree order (name, kind).
  std::vector<std::string> names() const {
    std::vector<std::string> out;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.kind != doc::TrackKind::Master && t.kind != doc::TrackKind::Return) out.push_back(t.name);
    });
    return out;
  }
  const doc::AudioClip& clip(const doc::Track& t, size_t i) const {
    REQUIRE(i < t.clips.size());
    REQUIRE(t.clips[i].audio != nullptr);
    return *t.clips[i].audio;
  }
  const doc::Track& byName(std::string_view n) const {
    const doc::Track* f = nullptr;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (!f && t.name == n) f = &t;
    });
    REQUIRE(f != nullptr);
    return *f;
  }
};

}  // namespace

TEST_CASE("file drop: one file onto an audio track lands at the snapped tick and overwrites what lies under it") {
  Fixture f("one");
  const std::string kick = makeWav(f.dir, "Kick.wav", 0.5);
  const std::string loop = makeWav(f.dir, "Loop.wav", 4.0);
  const size_t h0 = f.history();
  CHECK(f.dropFiles({loop}, f.at(f.audio, kBar)) == DropEffect::Copy);
  CHECK(f.history() == h0 + 1);
  const doc::Track& t = f.track(f.audio);
  REQUIRE(t.clips.size() == 1);
  CHECK(f.clip(t, 0).start == kBar);
  CHECK(f.clip(t, 0).name == "Loop");
  CHECK(std::abs(f.clip(t, 0).seconds - 4.0) < 1e-9);
  CHECK(doc::samplesOf(*f.ctx.doc()).size() == 1);
  // The new clip is selected and shown in the clip view.
  CHECK(f.arr->selection().clips.size() == 1);
  // A short file dropped into its middle overwrites that part (Live): the loop is split around it.
  CHECK(f.dropFiles({kick}, f.at(f.audio, 2 * kBar)) == DropEffect::Copy);
  CHECK(f.history() == h0 + 2);
  const doc::Track& t2 = f.track(f.audio);
  REQUIRE(t2.clips.size() == 3);
  CHECK(f.clip(t2, 1).name == "Kick");
  CHECK(f.clip(t2, 1).start == 2 * kBar);
  CHECK(f.clip(t2, 0).start + f.clip(t2, 0).length == 2 * kBar);
  CHECK(f.clip(t2, 2).start == f.clip(t2, 1).start + f.clip(t2, 1).length);
  // The same file again reuses its table entry.
  CHECK(f.dropFiles({kick}, f.at(f.audio, 3 * kBar + kBar / 2)) == DropEffect::Copy);
  CHECK(doc::samplesOf(*f.ctx.doc()).size() == 2);
  // The preloader saw each file once, in the form the document resolves it.
  CHECK(f.preloaded.size() >= 2);
  CHECK(std::find(f.preloaded.begin(), f.preloaded.end(), doc::absoluteSamplePath(kick, {})) != f.preloaded.end());
  // Undo takes each drop back as one step.
  REQUIRE(f.ctx.undo());
  REQUIRE(f.ctx.undo());
  REQUIRE(f.ctx.undo());
  CHECK(f.track(f.audio).clips.empty());
  CHECK(doc::samplesOf(*f.ctx.doc()).empty());
}

TEST_CASE("file drop: several files onto an audio track: the first there, one new audio track each after it") {
  Fixture f("stems");
  const std::vector<std::string> files = {makeWav(f.dir, "Bass.wav", 1.0), makeWav(f.dir, "Gtr.wav", 2.0),
                                          makeWav(f.dir, "Vox.wav", 1.5)};
  const size_t h0 = f.history();
  CHECK(f.dropFiles(files, f.at(f.audio, 0)) == DropEffect::Copy);
  CHECK(f.history() == h0 + 1);
  CHECK(f.names() == std::vector<std::string>{"Drums", "Gtr", "Vox", "Keys", "Group", "Pad"});
  CHECK(f.clip(f.track(f.audio), 0).name == "Bass");
  const doc::Track& gtr = f.byName("Gtr");
  CHECK(gtr.kind == doc::TrackKind::Audio);
  CHECK(f.clip(gtr, 0).start == 0);
  CHECK(f.clip(f.byName("Vox"), 0).name == "Vox");
  REQUIRE(f.ctx.undo());
  CHECK(f.names() == std::vector<std::string>{"Drums", "Keys", "Group", "Pad"});
}

TEST_CASE("file drop: Ctrl puts every file on one track, one after another") {
  Fixture f("ctrl");
  const std::vector<std::string> files = {makeWav(f.dir, "a.wav", 1.0), makeWav(f.dir, "b.wav", 0.75),
                                          makeWav(f.dir, "c.wav", 0.5)};
  const size_t h0 = f.history();
  CHECK(f.dropFiles(files, f.at(f.audio, kBar), mod::kCtrl) == DropEffect::Copy);
  CHECK(f.history() == h0 + 1);
  const doc::Track& t = f.track(f.audio);
  REQUIRE(t.clips.size() == 3);
  CHECK(f.clip(t, 0).start == kBar);
  CHECK(f.clip(t, 1).start == f.clip(t, 0).start + f.clip(t, 0).length);
  CHECK(f.clip(t, 2).start == f.clip(t, 1).start + f.clip(t, 1).length);
  CHECK(f.names().size() == 4);  // no new tracks
  // Ctrl onto a MIDI track: ONE new audio track with all of them.
  CHECK(f.dropFiles(files, f.at(f.midi, 0), mod::kCtrl) == DropEffect::Copy);
  CHECK(f.names() == std::vector<std::string>{"Drums", "Keys", "a", "Group", "Pad"});
  CHECK(f.byName("a").clips.size() == 3);
}

TEST_CASE("file drop: onto a MIDI track or a group: new audio tracks after it; below the tracks: at the end") {
  Fixture f("midi");
  const std::string a = makeWav(f.dir, "One.wav", 1.0), b = makeWav(f.dir, "Two.wav", 1.0);
  CHECK(f.dropFiles({a}, f.at(f.midi, 0)) == DropEffect::Copy);
  CHECK(f.names() == std::vector<std::string>{"Drums", "Keys", "One", "Group", "Pad"});
  CHECK(f.track(f.midi).clips.empty());
  CHECK(f.dropFiles({a, b}, f.at(f.group, kBar)) == DropEffect::Copy);
  CHECK(f.names() == std::vector<std::string>{"Drums", "Keys", "One", "Group", "Pad", "One 2", "Two"});
  CHECK(f.dropFiles({b}, f.belowTracks(0)) == DropEffect::Copy);
  CHECK(f.names().back() == "Two 2");  // BR22.A: a track name is never given twice
  CHECK(f.names().size() == 8);
}

TEST_CASE("file drop: refused where no clip can go; MIDI and preset files explain themselves") {
  Fixture f("refuse");
  const std::string a = makeWav(f.dir, "One.wav", 1.0);
  const size_t h0 = f.history();
  // The return rows (pinned at the bottom) take no drop.
  const IRect bottom = f.arr->bottomRect();
  REQUIRE_FALSE(bottom.empty());
  const Vec2 ret{f.arr->xOfTick(0) + 10.0f, static_cast<float>(bottom.y + bottom.h / 2)};
  CHECK(f.dropFiles({a}, ret) == DropEffect::None);
  CHECK(f.history() == h0);
  // MF.2: a broken MIDI file: offered (MIDI files import), nothing imported, the status line names it.
  const fs::path mid = f.dir / "beat.mid";
  std::ofstream(mid, std::ios::binary) << "MThd";
  DragPayload p;
  p.paths = {u8(mid)};
  f.d.tree().dragEnter(p, f.at(f.audio, 0), 0);
  CHECK(f.d.tree().dropFeedback().effect == DropEffect::Copy);
  CHECK(f.d.tree().dragDrop(f.at(f.audio, 0), 0) == DropEffect::None);
  CHECK(f.history() == h0);
  CHECK(f.ctx.status().find("beat.mid") != std::string::npos);
  // Audio + the broken MIDI file: the audio lands, the MIDI file is reported.
  CHECK(f.dropFiles({u8(mid), a}, f.at(f.audio, 0)) == DropEffect::Copy);
  CHECK(f.history() == h0 + 1);
  CHECK(f.ctx.status().find("could not import beat.mid") != std::string::npos);
  // A file that is not audio although named so: reported, nothing added.
  const fs::path bad = f.dir / "broken.wav";
  std::ofstream(bad, std::ios::binary) << "not a wave file at all";
  f.dropFiles({u8(bad)}, f.at(f.audio, 4 * kBar));
  CHECK(f.history() == h0 + 1);
  CHECK(f.ctx.status().find("Could not read") != std::string::npos);
}

TEST_CASE("file drop: a folder becomes a browser place") {
  Fixture f("folder");
  const fs::path sub = f.dir / "Kits";
  fs::create_directories(sub);
  CHECK(f.dropFiles({u8(sub)}, f.at(f.audio, 0)) == DropEffect::Link);
  bool found = false;
  for (const library::PlaceSpec& p : f.ctx.library().places()) found = found || placeKey(p.root) == placeKey(u8(sub));
  CHECK(found);
  CHECK(f.ctx.browserVisible());
  // Again: already there, nothing added.
  const size_t n = f.ctx.library().places().size();
  f.dropFiles({u8(sub)}, f.at(f.audio, 0));
  CHECK(f.ctx.library().places().size() == n);
}

TEST_CASE("file drop: browser items drop like files") {
  Fixture f("browser");
  const std::string a = makeWav(f.dir, "Snare.wav", 0.5);
  CHECK(f.dropFiles({a}, f.at(f.audio, 0), 0, DragKind::BrowserItems) == DropEffect::Copy);
  CHECK(f.clip(f.track(f.audio), 0).name == "Snare");
}

TEST_CASE("file drop (SW-A-26, real dispatch): several devices dropped on a track are one undo step") {
  Fixture f("devices");
  const std::string vca = catalogItemPath(std::string(doc::kModuleItemPrefix) + "vca");
  const size_t n0 = f.track(f.audio).devices.size();
  const size_t h0 = f.history();
  CHECK(f.dropFiles({vca, vca, vca}, f.at(f.audio, 0), 0, DragKind::BrowserItems) == DropEffect::Copy);
  CHECK(f.track(f.audio).devices.size() >= n0 + 3);
  CHECK(f.history() == h0 + 1);
  CHECK(f.ctx.store().history().entries()[h0].label == "Add Devices");
  REQUIRE(f.ctx.undo());
  CHECK(f.track(f.audio).devices.size() == n0);
}

TEST_CASE("file drop: ghosts show the probed lengths while hovering; leaving removes them without an edit") {
  Fixture f("ghost");
  const std::string a = makeWav(f.dir, "Long.wav", 3.0), b = makeWav(f.dir, "Short.wav", 0.5);
  const size_t h0 = f.history();
  DragPayload p;
  p.paths = {a, b};
  f.d.tree().dragEnter(p, f.at(f.audio, kBar), 0);
  REQUIRE(f.ctx.fileProbes().wait(p.paths, std::chrono::seconds(10)));
  f.d.tree().dragMove(f.at(f.audio, kBar), 0);
  const auto& plan = f.arr->dropPlan();
  REQUIRE(plan.items.size() == 2);
  CHECK_FALSE(plan.items[0].pending);
  const TempoMap& tm = f.ctx.doc()->timeline->tempoMap;
  CHECK(plan.items[0].length == doc::offClipLength(tm, kBar, 3.0));
  CHECK(plan.items[1].length == doc::offClipLength(tm, kBar, 0.5));
  CHECK(plan.newTracks == 1);
  CHECK(f.d.tree().needsPaint());
  f.d.step();
  // Ctrl: one track, the second ghost after the first.
  f.d.tree().dragMove(f.at(f.audio, kBar), mod::kCtrl);
  REQUIRE(f.arr->dropPlan().items.size() == 2);
  CHECK(f.arr->dropPlan().newTracks == 0);
  CHECK(f.arr->dropPlan().items[1].start == kBar + f.arr->dropPlan().items[0].length);
  CHECK(f.d.tree().needsPaint());
  f.d.step();
  f.d.tree().dragExit();
  CHECK_FALSE(f.arr->dropHovering());
  CHECK(f.d.tree().needsPaint());
  CHECK(f.history() == h0);
}

TEST_CASE("file drop: planSampleDrop and sampleDropEdit (pure)") {
  Fixture f("plan");
  ProbedFile a;
  a.state = ProbedFile::State::Ready;
  a.path = a.absPath = "C:/x/a.wav";
  a.frames = 96000;
  a.rate = 48000;
  a.channels = 2;
  a.displayName = "a";
  ProbedFile b = a;
  b.path = b.absPath = "C:/x/b.wav";
  b.displayName = "b";
  b.state = ProbedFile::State::Pending;
  const std::vector<ProbedFile> files{a, b};
  const SampleDropTarget on = sampleDropTargetFor(*f.ctx.doc(), f.audio);
  CHECK(on.kind == SampleDropTarget::Kind::OnTrack);
  CHECK(sampleDropTargetFor(*f.ctx.doc(), f.midi).kind == SampleDropTarget::Kind::AfterTrack);
  CHECK(sampleDropTargetFor(*f.ctx.doc(), f.group).kind == SampleDropTarget::Kind::AfterTrack);
  CHECK(sampleDropTargetFor(*f.ctx.doc(), {}).kind == SampleDropTarget::Kind::AtEnd);
  CHECK(sampleDropTargetFor(*f.ctx.doc(), f.ctx.doc()->master->id).kind == SampleDropTarget::Kind::Refused);
  const SampleDropPlan plan = planSampleDrop(*f.ctx.doc(), on, files, 0, false);
  REQUIRE(plan.items.size() == 2);
  CHECK(plan.items[0].newTrack == -1);
  CHECK(plan.items[1].newTrack == 0);
  CHECK(plan.items[1].pending);
  CHECK(plan.items[1].length == kBar);  // a placeholder bar while pending
  // Pending files cannot be committed.
  CHECK_FALSE(sampleDropEdit(*f.ctx.doc(), f.ctx.store().ids(), plan, files, {}, {}).ok());
}

// The whole drop of 100 files: the first hover starts the probes, the drop waits for them (no UI poster here) and
// commits one Batch. Returns the milliseconds from the first hover to the committed state.
double dropHundred(Fixture& f) {
  std::vector<std::string> files;
  for (int i = 0; i < 100; ++i) files.push_back(makeWav(f.dir, "stem" + std::to_string(100 + i) + ".wav", 0.25));
  const size_t h0 = f.history();
  const Vec2 pos = f.at(f.audio, 0);
  DragPayload p;
  p.paths = files;
  p.label = "100 files";
  const auto t0 = std::chrono::steady_clock::now();
  f.d.tree().dragEnter(p, pos, 0);
  CHECK(f.d.tree().dragDrop(pos, 0) == DropEffect::Copy);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  MESSAGE("100 dropped files probed + committed in " << ms << " ms (" << f.ctx.fileProbes().workers() << " probe workers)");
  CHECK(f.history() == h0 + 1);
  CHECK(f.names().size() == 4 + 99);
  CHECK(doc::samplesOf(*f.ctx.doc()).size() == 100);
  return ms;
}

// M5 review M16: leaving and re-entering while files are still queued for probing. clear() (every re-hover) emptied
// the queue but kept the entries Pending, so request() never queued them again: the drop waited forever and the
// arrangement refused every later drop. Repeated leave / re-enter with 200 files, then a drop that commits.
TEST_CASE("file drop: leaving and re-entering mid-probe never strands a file; the drop commits") {
  Fixture f("rehover");
  std::vector<std::string> paths;
  for (int i = 0; i < 200; ++i) paths.push_back(makeWav(f.dir, "r" + std::to_string(i) + ".wav", 0.05));
  DragPayload p;
  p.paths = paths;
  for (int k = 0; k < 6; ++k) {
    f.d.tree().dragEnter(p, f.at(f.audio, kBar), 0);
    f.d.tree().dragExit();
  }
  f.d.tree().dragEnter(p, f.at(f.audio, kBar), mod::kCtrl);
  CHECK(f.ctx.fileProbes().wait(p.paths, std::chrono::seconds(20)));
  const size_t h0 = f.history();
  CHECK(f.d.tree().dragDrop(f.at(f.audio, kBar), mod::kCtrl) == DropEffect::Copy);
  CHECK(f.history() == h0 + 1);
  CHECK_FALSE(f.arr->dropHovering());
}

// ---- BR25: what comes from the background while the mouse holds something ------------------------------------------------
// In the app the probes and the analysis answer through the UI poster. An answer during a drag was dispatched into the drag:
// it had no undo step of its own, and Esc on the drag took the files out of the song.

namespace {

struct Late {
  pq::test_support::UiQueue ui;  // before the context
  Fixture f;
  explicit Late(std::string_view name) : f(name) { f.ctx.setUiPoster(ui.poster()); }
  // Files dropped on the audio track at bar 2, with probes that are still running after the drop.
  void dropLate(const std::vector<std::string>& files, Mods mods = 0) {
    const size_t h = f.history();
    for (int tries = 0; tries < 20; ++tries) {
      REQUIRE(f.dropFiles(files, f.at(f.audio, kBar), mods) == DropEffect::Copy);
      if (f.history() == h) break;  // (else they were all probed within the drop: again)
      REQUIRE(f.ctx.undo());
      test::touch(files);
    }
    REQUIRE(f.history() == h);
    REQUIRE(f.ctx.fileProbes().wait(files, std::chrono::seconds(30)));
  }
  std::vector<std::string> wavs(int n) const {
    std::vector<std::string> out;
    for (int i = 0; i < n; ++i) out.push_back(makeWav(f.dir, "Hit " + std::to_string(i) + ".wav", 1.0));
    return out;
  }
  double bpm() const { return f.ctx.doc()->timeline->tempo.front().bpm; }
  Vec2 tempo() { return f.d.center("main/control-bar/tempo"); }
};

}  // namespace

TEST_CASE("BR25 file drop (real dispatch): files probed while the tempo is dragged go in after the drag, kept or taken back, as a step of their own") {
  for (const bool esc : {true, false}) {
    CAPTURE(esc);
    Late l(esc ? "late_esc" : "late_kept");
    Fixture& f = l.f;
    const std::vector<std::string> files = l.wavs(40);
    const size_t h = f.history();
    const double bpm = l.bpm();
    l.dropLate(files, mod::kCtrl);  // on the one track, one after another
    const Vec2 at = l.tempo();
    f.d.move(at);
    f.d.down(at);
    f.d.move({at.x, at.y - 30.0f});
    REQUIRE(f.ctx.store().inGesture());
    REQUIRE(l.bpm() != bpm);
    (void)l.ui.pump();  // the probes answer
    CHECK(f.track(f.audio).clips.empty());
    CHECK(doc::samplesOf(*f.ctx.doc()).empty());
    if (esc) CHECK(f.d.press("Escape") == KeyResult::Widget);
    f.d.up({at.x, at.y - 30.0f});
    REQUIRE_FALSE(f.ctx.store().inGesture());
    CHECK((l.bpm() == bpm) == esc);
    CHECK(l.ui.until([&] { return f.track(f.audio).clips.size() == files.size(); }, 10.0));
    CHECK(f.clip(f.track(f.audio), 0).start == kBar);
    CHECK(f.history() == h + (esc ? 1 : 2));
    const double dragged = l.bpm();
    REQUIRE(f.ctx.undo());  // the files alone
    CHECK(f.track(f.audio).clips.empty());
    CHECK(l.bpm() == dragged);
    CHECK(f.dropFiles({files[0]}, f.at(f.audio, 0)) == DropEffect::Copy);  // and the next drop is taken
  }
}

TEST_CASE("BR25 file drop: files that wait: the track gone by then, they go on new ones; another project opened, nowhere; another drag of files changes nothing") {
  Late l("late_gone");
  Fixture& f = l.f;
  const std::vector<std::string> files = l.wavs(40);
  l.dropLate(files);
  doc::DocumentStore& st = f.ctx.store();
  REQUIRE(st.beginGesture("Drag").ok());
  (void)l.ui.pump();
  SUBCASE("the track went with the drag") {
    REQUIRE(st.dispatch(doc::RemoveTrack{f.audio}).ok());
    REQUIRE(st.commitGesture().ok());
    CHECK(l.ui.until([&] { return doc::samplesOf(*f.ctx.doc()).size() == files.size(); }, 10.0));
    CHECK(f.byName("Hit 0").clips.size() == 1);
  }
  SUBCASE("it came back with it") {
    REQUIRE(st.dispatch(doc::RemoveTrack{f.audio}).ok());
    REQUIRE(st.cancelGesture().ok());
    CHECK(l.ui.until([&] { return doc::samplesOf(*f.ctx.doc()).size() == files.size(); }, 10.0));
    CHECK(f.track(f.audio).clips.size() == 1);
  }
  SUBCASE("another drag has them read again") {
    test::touch(files);
    (void)f.ctx.fileProbes().request(files);
    REQUIRE(st.cancelGesture().ok());
    CHECK(l.ui.until([&] { return doc::samplesOf(*f.ctx.doc()).size() == files.size(); }, 10.0));
  }
  SUBCASE("another project") {
    f.ctx.newProject();
    const size_t tracks = f.ctx.doc()->tracks.size();
    CHECK(l.ui.until([&] { return f.ctx.status().find("another project") != std::string::npos; }, 10.0));
    CHECK(doc::samplesOf(*f.ctx.doc()).empty());
    CHECK(f.ctx.doc()->tracks.size() == tracks);
    CHECK_FALSE(f.ctx.store().history().canUndo());
  }
}

TEST_CASE("BR25 file probes: every drop waits for its own files; what is written to or asked for meanwhile takes none of them away") {
  Late l("own");
  const std::vector<std::string> many = l.wavs(60);
  const std::vector<std::string> two = {many[59], makeWav(l.f.dir, "Other.wav", 0.5)};
  const std::vector<std::string> none = {u8(l.f.dir / "gone.wav")};
  FileProbes& probes = l.f.ctx.fileProbes();
  std::vector<std::string> landed;
  const auto land = [&](const char* name, const std::vector<std::string>& paths, size_t failed) {
    return [&landed, name, paths, failed](const std::vector<ProbedFile>& files) {
      landed.push_back(name);
      REQUIRE(files.size() == paths.size());
      size_t bad = 0;
      for (size_t i = 0; i < files.size(); ++i) {
        CHECK(files[i].path == paths[i]);
        CHECK(files[i].state != ProbedFile::State::Pending);
        bad += files[i].state == ProbedFile::State::Failed ? 1u : 0u;
      }
      CHECK(bad == failed);
    };
  };
  int heard = 0;
  probes.setListener([&] { ++heard; });
  probes.whenRead(many, land("many", many, 0));
  test::touch(many);
  (void)probes.request(many);  // as a new drag of files does, most of them not begun
  probes.whenRead(two, land("two", two, 0));
  test::touch(two);
  (void)probes.request(two);
  probes.setListener(nullptr);  // the drag has gone
  probes.whenRead(none, land("none", none, 1));  // it is known at once
  CHECK(landed.front() == "none");
  CHECK(l.ui.until([&] { return landed.size() == 3; }));
  CHECK(heard == 0);
  // Nothing waits any more: read once more, they land nowhere.
  test::touch(many);
  (void)probes.request(many);
  REQUIRE(probes.wait(many, std::chrono::seconds(30)));
  (void)l.ui.pump();
  CHECK(landed.size() == 3);
}

TEST_CASE("BR25 file drop: a second drop while the first is still being read: both land, each at its place, a step each") {
  Late l("two");
  Fixture& f = l.f;
  const std::vector<std::string> files = l.wavs(40);
  const std::string kick = makeWav(f.dir, "Kick.wav", 0.5);
  const size_t h = f.history();
  l.dropLate(files);  // at bar 2, a new track each after the first
  CHECK(f.dropFiles({kick}, f.at(f.audio, 3 * kBar)) == DropEffect::Copy);
  CHECK(l.ui.until([&] { return doc::samplesOf(*f.ctx.doc()).size() == files.size() + 1; }, 10.0));
  CHECK(f.history() == h + 2);
  const doc::Track& t = f.track(f.audio);
  REQUIRE(t.clips.size() == 2);
  CHECK(f.clip(t, 0).name == "Hit 0");
  CHECK(f.clip(t, 0).start == kBar);
  CHECK(f.clip(t, 1).name == "Kick");
  CHECK(f.clip(t, 1).start == 3 * kBar);
}

TEST_CASE("BR25 file drop: files dropped while a preview is open (their probes are there) go in when it is closed, also with Cancel") {
  Fixture f("late_preview");
  const std::string kick = makeWav(f.dir, "Kick.wav", 0.5);
  const size_t h = f.history();
  doc::DocumentStore& st = f.ctx.store();
  REQUIRE(st.beginGesture("Transform").ok());
  REQUIRE(st.dispatch(doc::RenameTrack{f.midi, "Preview"}).ok());
  CHECK(f.dropFiles({kick}, f.at(f.audio, kBar)) == DropEffect::Copy);
  CHECK(f.track(f.audio).clips.empty());
  CHECK(f.ctx.status().find("Importing 1 file") == 0);
  REQUIRE(st.cancelGesture().ok());
  f.ctx.applyWaitingEdits();  // (no poster here: what the app's does after the gesture)
  REQUIRE(f.track(f.audio).clips.size() == 1);
  CHECK(f.track(f.midi).name == "Keys");
  CHECK(f.history() == h + 1);
}

TEST_CASE("BR25 auto-warp: a loop analysed during a drag is warped after it, kept or taken back; moved by it, it is left alone") {
  enum class Drag { TakenBack, Kept, OfTheClip };
  for (const Drag drag : {Drag::TakenBack, Drag::Kept, Drag::OfTheClip}) {
    CAPTURE(static_cast<int>(drag));
    Late l("late_warp");
    Fixture& f = l.f;
    ViewPrefs p = f.ctx.viewPrefs();
    p.autoWarpLongSamples = true;
    f.ctx.setViewPrefs(p);
    const std::string loop = makeLoopWav(f.dir, "Groove.wav", 100.0, 9.6);
    REQUIRE(f.dropFiles({loop}, f.at(f.audio, 0)) == DropEffect::Copy);
    // (the analysis answers only when this thread pumps: not before the drag)
    REQUIRE(l.ui.until([&] { return !f.track(f.audio).clips.empty(); }));
    const auto warp = [&] { return f.clip(f.track(f.audio), 0).warp; };
    REQUIRE(warp() == doc::AudioWarp::Off);
    const size_t h = f.history();
    doc::DocumentStore& st = f.ctx.store();
    REQUIRE(st.beginGesture("Drag").ok());
    REQUIRE(st.dispatch(doc::RenameTrack{f.midi, "Dragged"}).ok());
    if (drag == Drag::OfTheClip) REQUIRE(st.dispatch(doc::MoveClip{{f.audio, f.clip(f.track(f.audio), 0).id}, f.audio, kBar}).ok());
    const doc::Snapshot during = f.ctx.doc();
    f.ctx.sampleAnalysis().waitIdle();  // it answers
    CHECK(f.ctx.doc() == during);
    if (drag == Drag::TakenBack) REQUIRE(st.cancelGesture().ok());
    else REQUIRE(st.commitGesture().ok());
    if (drag == Drag::OfTheClip) {
      (void)l.ui.pump();
      CHECK(warp() == doc::AudioWarp::Off);
      CHECK(f.history() == h + 1);
      continue;
    }
    CHECK(l.ui.until([&] { return warp() == doc::AudioWarp::Beats; }, 10.0));
    CHECK(std::abs(f.clip(f.track(f.audio), 0).sourceBpm - 100.0) <= 1.0);
    CHECK(f.track(f.midi).name == (drag == Drag::Kept ? "Dragged" : "Keys"));
    CHECK(f.history() == h + (drag == Drag::Kept ? 2 : 1));
    REQUIRE(f.ctx.undo());  // a step of its own by now
    CHECK(warp() == doc::AudioWarp::Off);
  }
}

TEST_CASE("file drop: 100 files are probed in parallel and committed as one undo step") {
  Fixture f("hundred");
  (void)dropHundred(f);
  REQUIRE(f.ctx.undo());
  CHECK(f.names().size() == 4);
}

TEST_CASE("file drop: 100 files probed and committed within 300 ms" * doctest::test_suite("perf")) {
  Fixture f("hundred_perf");
  double best = 1e9;
  for (int k = 0; k < 3; ++k) {
    best = std::min(best, dropHundred(f));
    REQUIRE(f.ctx.undo());
  }
  CHECK(best <= 300.0);
}

TEST_CASE("file drop: auto-warp (T6.8) — off by default; on, a long loop warps at its detected tempo in the drop's "
          "undo step, a tempo in its name wins, short files stay Off, the default mode is used") {
  Fixture f("autowarp");
  const std::string loop = makeLoopWav(f.dir, "Groove.wav", 100.0, 9.6);
  const std::string named = makeLoopWav(f.dir, "Break 96bpm.wav", 100.0, 9.6);
  const std::string shortLoop = makeLoopWav(f.dir, "Short.wav", 100.0, 4.8);
  // Off by default: the clip keeps its own speed.
  size_t h = f.history();
  CHECK(f.dropFiles({loop}, f.at(f.audio, 0)) == DropEffect::Copy);
  CHECK(f.clip(f.track(f.audio), 0).warp == doc::AudioWarp::Off);
  REQUIRE(f.ctx.undo());
  CHECK(f.history() == h);

  ViewPrefs p = f.ctx.viewPrefs();
  p.autoWarpLongSamples = true;
  f.ctx.setViewPrefs(p);
  CHECK(f.dropFiles({loop}, f.at(f.audio, 0)) == DropEffect::Copy);
  const doc::AudioClip& a = f.clip(f.track(f.audio), 0);
  CHECK(a.warp == doc::AudioWarp::Beats);
  CHECK(std::abs(a.sourceBpm - 100.0) <= 1.0);
  // The clip still plays the whole file (its length re-derived in content).
  const double fpt = doc::framesPerContentTick(48000.0, a.sourceBpm);
  CHECK(static_cast<double>(a.contentStart + a.length) * fpt == doctest::Approx(9.6 * 48000.0).epsilon(2e-3));
  CHECK(f.history() == h + 1);  // the drop and its auto-warp: one step
  REQUIRE(f.ctx.undo());
  CHECK(f.track(f.audio).clips.empty());

  // The tempo in the name wins over the detection.
  CHECK(f.dropFiles({named}, f.at(f.audio, 0)) == DropEffect::Copy);
  CHECK(f.clip(f.track(f.audio), 0).warp == doc::AudioWarp::Beats);
  CHECK(f.clip(f.track(f.audio), 0).sourceBpm == 96.0);
  REQUIRE(f.ctx.undo());
  // 8 s or shorter: Off.
  CHECK(f.dropFiles({shortLoop}, f.at(f.audio, 0)) == DropEffect::Copy);
  CHECK(f.clip(f.track(f.audio), 0).warp == doc::AudioWarp::Off);
  REQUIRE(f.ctx.undo());
  // The default warp mode.
  p.defaultWarpMode = doc::AudioWarp::Complex;
  f.ctx.setViewPrefs(p);
  CHECK(f.dropFiles({loop}, f.at(f.audio, 0)) == DropEffect::Copy);
  CHECK(f.clip(f.track(f.audio), 0).warp == doc::AudioWarp::Complex);
}

namespace {

// A format-1 .mid (PPQ 480): a conductor track (100 BPM, 3/4), "Bass" (keys 40, 43; beats 0 and 1) and "Lead" (key 72,
// beat 2, two beats).
std::string makeMid(const fs::path& dir, const std::string& name) {
  doc::MidiFile file;
  file.format = 1;
  file.division.ppq = 480;
  doc::MidiTrack conductor;
  conductor.tempo(0, 600000);
  conductor.timeSignature(0, 3, 4);
  doc::MidiTrack bass, lead;
  bass.name("Bass");
  bass.noteOn(0, 0, 40, 100);
  bass.noteOff(480, 0, 40);
  bass.noteOn(480, 0, 43, 90);
  bass.noteOff(960, 0, 43);
  lead.name("Lead");
  lead.noteOn(960, 1, 72, 80);
  lead.noteOff(1920, 1, 72);
  file.tracks = {conductor, bass, lead};
  const std::vector<uint8_t> bytes = doc::writeMidiFile(file);
  const fs::path p = dir / name;
  std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return u8(p);
}

}  // namespace

TEST_CASE("file drop: a .mid onto a MIDI track imports there (the rest on new tracks after it, tempo into a project "
          "without clips), one undo step; with audio files in one drop: one step for both") {
  Fixture f("midi");
  const std::string song = makeMid(f.dir, "song.mid");
  const size_t h0 = f.history();
  CHECK(f.dropFiles({song}, f.at(f.midi, 2 * kBar)) == DropEffect::Copy);
  CHECK(f.history() == h0 + 1);
  CHECK(f.ctx.status().find("Imported song.mid: 2 tracks, 3 notes") != std::string::npos);
  CHECK(f.ctx.status().find("tempo and time signatures set") != std::string::npos);
  const doc::Track& keys = f.track(f.midi);
  REQUIRE(keys.clips.size() == 1);
  CHECK(keys.clips[0].start() == 2 * kBar);
  CHECK(keys.clips[0].clip->name == "Bass");
  CHECK(keys.clips[0].clip->notes.size() == 2);
  const auto map = doc::buildInputPitchMap(*f.ctx.doc(), f.midi);
  REQUIRE(map.ok());
  CHECK(keys.clips[0].clip->notes.begin()->pitch == (*map)->at(40).id);  // what live input on Keys gives
  const std::vector<std::string> order = f.names();
  const auto at = std::find(order.begin(), order.end(), "Keys");
  REQUIRE(at != order.end());
  REQUIRE(at + 1 != order.end());
  CHECK(*(at + 1) == "Lead");
  CHECK(f.byName("Lead").clips.size() == 1);
  CHECK(f.ctx.doc()->timeline->tempo.back().bpm == doctest::Approx(100.0));
  CHECK(f.ctx.doc()->timeline->signatures.size() >= 1);
  REQUIRE(f.ctx.undo());
  CHECK(f.history() == h0);
  CHECK(f.track(f.midi).clips.empty());
  const std::vector<std::string> undone = f.names();
  CHECK(std::find(undone.begin(), undone.end(), "Lead") == undone.end());

  // A .mid together with a sample onto the audio track: the sample there, the MIDI tracks new after it; one step.
  const std::string a = makeWav(f.dir, "Hit.wav", 0.5);
  CHECK(f.dropFiles({song, a}, f.at(f.audio, 0)) == DropEffect::Copy);
  CHECK(f.history() == h0 + 1);
  CHECK(f.track(f.audio).clips.size() == 1);
  CHECK(f.byName("Bass").clips.size() == 1);
  CHECK(f.byName("Lead").clips.size() == 1);
  CHECK(f.ctx.status().find("1 sample added") != std::string::npos);
  CHECK(f.ctx.status().find("Imported song.mid") != std::string::npos);
  REQUIRE(f.ctx.undo());
  CHECK(f.history() == h0);
  CHECK(f.track(f.audio).clips.empty());

  // Below the tracks: every track new, at the end.
  CHECK(f.dropFiles({song}, f.belowTracks(0)) == DropEffect::Copy);
  CHECK(f.history() == h0 + 1);
  const std::vector<std::string> end = f.names();
  REQUIRE(end.size() >= 2);
  CHECK(end[end.size() - 2] == "Bass");
  CHECK(end.back() == "Lead");
}

namespace {

// AL.1: the hand-written Live Set (tests/document/fixtures/als) as an .als (plain XML: parseAls reads both), its sample
// beside it in Samples/Imported.
std::string makeAls(const fs::path& dir) {
  const fs::path src = fs::path(std::string(PQ_TEST_DATA_DIR)) / "document" / "fixtures" / "als" / "small_set.xml";
  fs::create_directories(dir / "Set" / "Samples" / "Imported");
  const fs::path dst = dir / "Set" / "Small.als";
  fs::copy_file(src, dst, fs::copy_options::overwrite_existing);
  makeWav(dir / "Set" / "Samples" / "Imported", "tone.wav", 1.0);
  return u8(dst);
}

struct AlsDialogs final : FileDialogs {
  std::string pick;
  std::string reportTitle, reportText;
  void chooseProjectToOpen(PathCallback done) override { done(pick); }
  void chooseProjectToSave(std::string_view, PathCallback done) override { done({}); }
  SaveChoice askSaveChanges(std::string_view) override { return SaveChoice::Discard; }
  void chooseAbletonSet(PathCallback done) override { done(pick); }
  void showReport(std::string_view title, std::string_view text) override {
    reportTitle = title;
    reportText = text;
  }
};

}  // namespace

// ---- BR25: a sample file that has been written again since it was read ---------------------------------------------------
// The probes kept what a file had been until another drag over a lane, and the song's entry for a file was used as it was,
// whatever was in the file: a loop bounced again, longer, came in with its old length and its old picture.

namespace {

int64_t framesOf(const Fixture& f, size_t entry = 0) { return doc::samplesOf(*f.ctx.doc()).at(entry).frames; }
int64_t drawnFrames(Fixture& f, size_t entry = 0) {
  const media::WaveformOverview* o = f.ctx.waveforms().overview(doc::samplesOf(*f.ctx.doc()).at(entry).id);
  return o != nullptr ? static_cast<int64_t>(o->frames()) : -1;
}

// Another program writes the file at `path` again, as `now` is. (A file that is just being read here cannot be.)
void writeAgain(const std::string& path, const std::string& now) {
  std::error_code ec;
  for (int tries = 0; tries < 1000; ++tries) {
    if (fs::copy_file(pathFromUtf8(now), pathFromUtf8(path), fs::copy_options::overwrite_existing, ec)) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  FAIL("the file could not be written again: " << ec.message());
}

}  // namespace

TEST_CASE("BR25 changed file: written again since the song has it, it is loaded as it is now, by any way; the song's own entry too") {
  enum Way { Drop, Browser, Field, LiveSet };
  for (const Way way : {Drop, Browser, Field, LiveSet}) {
    CAPTURE(static_cast<int>(way));
    Fixture f("changed" + std::to_string(way));
    const std::string als = makeAls(f.dir);
    const fs::path folder = f.dir / "Set" / "Samples" / "Imported";
    const std::string tone = u8(folder / "tone.wav");  // 1 s
    SamplePlace at;
    at.track = f.audio;
    REQUIRE(placeSample(f.ctx, tone, &at).ok());
    REQUIRE(framesOf(f) == 48000);
    REQUIRE(drawnFrames(f) == 48000);
    const doc::AudioClip old = *f.track(f.audio).clips.at(0).audio;
    const size_t h = f.history();
    writeAgain(tone, makeWav(f.dir, "longer.wav", 2.5));  // bounced again, longer
    at.at = 4 * kBar;
    switch (way) {
      case Drop: CHECK(f.dropFiles({tone}, f.at(f.audio, 3 * kBar)) == DropEffect::Copy); break;
      case Browser: CHECK(placeSample(f.ctx, tone, &at).ok()); break;
      case Field:
        CHECK(withSampleFile(f.ctx, tone, "Use", [&](const doc::Project& p, doc::SampleId id) {
                return doc::ops::addAudioClips(p, f.ctx.store().ids(), {}, std::vector<doc::ops::NewAudioClip>{{f.audio, 4 * kBar, id, {}}});
              }).ok());
        break;
      case LiveSet: CHECK(f.dropFiles({als}, f.at(f.audio, 0)) == DropEffect::Copy); break;
    }
    CHECK(f.history() == h + 1);
    const doc::Project& p = *f.ctx.doc();
    REQUIRE(doc::samplesOf(p).size() == (way == LiveSet ? 2u : 1u));  // (a set brings entries of its own)
    const Result<doc::FileIdentity> now = doc::fileIdentity(tone);
    REQUIRE(now.ok());
    for (const doc::SampleRef& s : doc::samplesOf(p)) {
      CHECK(s.frames == 120000);
      CHECK(s.contentHash == now->hash);
      CHECK(s.size == now->size);
    }
    if (way != LiveSet) {
      REQUIRE(f.track(f.audio).clips.size() == 2);
      CHECK(f.track(f.audio).clips[1].audio->seconds == doctest::Approx(2.5));
    }
    CHECK(f.track(f.audio).clips[0].audio->seconds == old.seconds);  // the clip of before is as long as it was ...
    CHECK(drawnFrames(f) == 120000);                                 // ... and shows what it plays now
    REQUIRE(f.ctx.undo());  // the load alone: the old file is nowhere any more
    CHECK(f.track(f.audio).clips.size() == 1);
    CHECK(framesOf(f) == 120000);
    REQUIRE(f.ctx.redo());
    CHECK(framesOf(f) == 120000);
  }
}

TEST_CASE("BR25 changed file: an analysis that is asked for while the file is loaded again answers with the new one, once") {
  pq::test_support::UiQueue ui;  // before the context
  Fixture f("changed_analysis");
  f.ctx.setUiPoster(ui.poster());
  const std::string loop = makeLoopWav(f.dir, "Loop.wav", 120.0, 2.0);
  SamplePlace at;
  at.track = f.audio;
  REQUIRE(placeSample(f.ctx, loop, &at).ok());
  std::vector<int64_t> answers;
  f.ctx.sampleAnalysis().whenAnalysed(doc::samplesOf(*f.ctx.doc()).at(0).id, [&](const SampleAnalysisResult* a) {
    answers.push_back(a != nullptr && a->transients != nullptr ? a->transients->frames : -1);
  });
  writeAgain(loop, makeLoopWav(f.dir, "Longer.wav", 120.0, 3.0));
  at.at = 4 * kBar;
  REQUIRE(placeSample(f.ctx, loop, &at).ok());
  CHECK(ui.until([&] { return !answers.empty(); }, 10.0));
  f.ctx.sampleAnalysis().waitIdle();
  (void)ui.pump();
  CHECK(answers == std::vector<int64_t>{144000});
}

TEST_CASE("BR25 changed file: a song that was saved has still nothing to save, also after Undo and after a drag that was taken back") {
  Fixture f("changed_clean");
  const std::string kick = makeWav(f.dir, "Kick.wav", 0.5);
  SamplePlace at;
  at.track = f.audio;
  REQUIRE(placeSample(f.ctx, kick, &at).ok());
  REQUIRE(f.ctx.saveProjectAs(u8(f.dir / "Song.pqd")).ok());
  doc::DocumentStore& st = f.ctx.store();
  double seconds = 0.5;
  const auto again = [&] {
    seconds += 0.5;
    writeAgain(kick, makeWav(f.dir, "longer.wav", seconds));
    REQUIRE(f.ctx.fileProbes().readNow(kick).ok());
    CHECK(framesOf(f) == static_cast<int64_t>(seconds * 48000.0));
  };
  again();
  CHECK_FALSE(f.ctx.dirty());
  REQUIRE(st.dispatch(doc::RenameTrack{f.audio, "Edited"}).ok());
  again();
  CHECK(f.ctx.dirty());
  REQUIRE(f.ctx.undo());
  CHECK_FALSE(f.ctx.dirty());
  REQUIRE(st.beginGesture("Drag").ok());
  REQUIRE(st.dispatch(doc::RenameTrack{f.audio, "Dragged"}).ok());
  again();
  CHECK(f.ctx.dirty());
  REQUIRE(st.cancelGesture().ok());
  CHECK_FALSE(f.ctx.dirty());
}

TEST_CASE("BR25 changed file: one that nobody has written to is not read again; one with a new time is, and changes nothing when it is the same") {
  Fixture f("unchanged");
  const std::string kick = makeWav(f.dir, "Kick.wav", 0.5), snare = makeWav(f.dir, "Snare.wav", 0.5);
  FileProbes& probes = f.ctx.fileProbes();
  SamplePlace at;
  at.track = f.audio;
  REQUIRE(placeSample(f.ctx, kick, &at).ok());
  CHECK(f.dropFiles({kick, snare}, f.at(f.audio, 2 * kBar)) == DropEffect::Copy);
  CHECK(f.dropFiles({snare, kick}, f.at(f.audio, 4 * kBar)) == DropEffect::Copy);
  CHECK(probes.filesRead() == 2);
  CHECK(f.preloaded.size() == 2);  // the playback's loader hears of a file as often as it is read
  const std::shared_ptr<const doc::SampleList> table = f.ctx.doc()->samples;
  test::touch(kick);
  REQUIRE(placeSample(f.ctx, kick, &at).ok());
  CHECK(probes.filesRead() == 3);
  CHECK(f.preloaded.size() == 3);
  CHECK(f.ctx.doc()->samples == table);
}

// A loop of 2 s in which one hit lies at `hit`: the content hash (three windows of 64 KB: here the frames below 8000, those
// from 44000 to 52000 and the last 8000) does not see it in between.
std::string makeHitWav(const fs::path& dir, const std::string& name, size_t hit) {
  std::vector<std::vector<float>> ch(2, std::vector<float>(96000, 0.0f));
  for (const size_t at : {size_t{2000}, hit})
    for (size_t i = 0; i < 4000; ++i)
      ch[0][at + i] = ch[1][at + i] = static_cast<float>(0.8 * std::exp(-static_cast<double>(i) / 600.0) * std::sin(0.05 * static_cast<double>(i)));
  const fs::path p = dir / name;
  REQUIRE(media::writeWav(p, ch, 48000).ok());
  return u8(p);
}

TEST_CASE("BR25 changed file: written again at the same length, where the content hash does not look: picture, onsets and what was rendered of it are made anew") {
  Fixture f("rewritten");
  const std::string loop = makeHitWav(f.dir, "Loop.wav", 24000);
  SamplePlace at;
  at.track = f.audio;
  REQUIRE(placeSample(f.ctx, loop, &at).ok());
  const doc::SampleId id = doc::samplesOf(*f.ctx.doc()).at(0).id;
  const doc::ClipRef clip{f.audio, f.track(f.audio).clips.at(0).id};
  const auto warped = doc::ops::setAudioClipWarp(*f.ctx.doc(), std::span<const doc::ClipRef>(&clip, 1), doc::AudioWarp::Beats, 120.0);
  REQUIRE(warped.ok());
  REQUIRE(f.ctx.store().dispatch(warped->command).ok());
  int renders = 0;
  f.ctx.waveforms().setClipRenderer([&](const doc::Project&, const ClipWaveRequest&) -> Result<std::vector<std::vector<float>>> {
    ++renders;
    return std::vector<std::vector<float>>(2, std::vector<float>(96000, 0.1f * static_cast<float>(renders)));
  });
  const auto draw = [&] {
    const doc::AudioClip& c = f.clip(f.track(f.audio), 0);
    return f.ctx.waveforms().rendered(f.ctx.doc(), clip, c, clipRenderKey(*f.ctx.doc(), f.audio, c));
  };
  // How loud the picture is around a frame, and the onsets there.
  const auto shown = [&](int64_t frame) {
    const media::WaveformOverview* o = f.ctx.waveforms().overview(id);
    REQUIRE(o != nullptr);
    return static_cast<int>(o->minMax(0, 0)[2 * (static_cast<size_t>(frame) / media::kOverviewBucketFrames) + 1]);
  };
  const auto onsetAt = [&](int64_t frame) {
    const SampleAnalysisResult* a = f.ctx.sampleAnalysis().get(id);
    REQUIRE(a != nullptr);
    REQUIRE(a->transients != nullptr);
    return std::ranges::any_of(a->transients->onsets, [&](double o) { return std::abs(o - static_cast<double>(frame)) < 500.0; });
  };
  CHECK(shown(24200) > 1000);
  CHECK(shown(70200) == 0);
  CHECK(onsetAt(24000));
  CHECK_FALSE(onsetAt(70000));
  REQUIRE(draw().wave != nullptr);
  (void)draw();
  REQUIRE(renders == 1);
  const doc::Track& lane = f.track(f.audio);
  (void)f.arr->model().audioLayout(f.arr->model().rows.at(static_cast<size_t>(f.rowOf(lane.id))), lane.clips.at(0).audio);
  REQUIRE(f.arr->model().audioLayoutCount() > 0);
  const doc::Snapshot doc = f.ctx.doc();
  const size_t h = f.history();

  const std::string bounced = makeHitWav(f.dir, "bounced.wav", 70000);
  REQUIRE(doc::fileIdentity(bounced)->hash == doc::fileIdentity(loop)->hash);  // (else this shows nothing)
  writeAgain(loop, bounced);
  REQUIRE(f.ctx.fileProbes().readNow(loop).ok());
  CHECK(f.ctx.doc() == doc);  // the song's entry says the same as before: nothing to save, no step
  CHECK(f.history() == h);
  CHECK(f.ctx.status().find("Loop was written again on disk: the song plays it as it is now") == 0);
  CHECK(f.arr->model().audioLayoutCount() == 0);
  CHECK(shown(24200) == 0);
  CHECK(shown(70200) > 1000);
  CHECK_FALSE(onsetAt(24000));
  CHECK(onsetAt(70000));
  REQUIRE(draw().wave != nullptr);
  CHECK(renders == 2);
  // Nobody has written to it since: all of it stays.
  const media::WaveformOverview* o = f.ctx.waveforms().overview(id);
  at.at = 4 * kBar;
  REQUIRE(placeSample(f.ctx, loop, &at).ok());
  CHECK(f.ctx.waveforms().overview(id) == o);
  (void)draw();
  CHECK(renders == 2);
  f.ctx.waveforms().setClipRenderer({});
}

TEST_CASE("BR25 changed file: the time of a sample is the one of what is heard, not of what somebody writes meanwhile") {
  Fixture f("sample_time");
  const std::string loop = makeHitWav(f.dir, "Loop.wav", 24000);
  SamplePlace at;
  at.track = f.audio;
  REQUIRE(placeSample(f.ctx, loop, &at).ok());
  const doc::SampleId id = doc::samplesOf(*f.ctx.doc()).at(0).id;
  const int64_t was = f.ctx.sampleTime(id);
  CHECK(was == fileStamp(pathFromUtf8(loop))->mtime);
  const media::WaveformOverview* o = f.ctx.waveforms().overview(id);
  writeAgain(loop, makeHitWav(f.dir, "bounced.wav", 70000));
  // Another file comes in: the table is resolved again, and the loop is what it was, also when it goes and comes back.
  at.at = 4 * kBar;
  REQUIRE(placeSample(f.ctx, makeWav(f.dir, "Kick.wav", 0.5), &at).ok());
  CHECK(f.ctx.sampleTime(id) == was);
  CHECK(f.ctx.waveforms().overview(id) == o);
  REQUIRE(f.ctx.undo());
  REQUIRE(f.ctx.undo());
  CHECK(f.ctx.sampleTime(id) == 0);
  REQUIRE(f.ctx.redo());
  CHECK(f.ctx.sampleTime(id) == was);
  // Loaded again: now it is the other one. A new project knows nothing of all that.
  REQUIRE(f.ctx.fileProbes().readNow(loop).ok());
  CHECK(f.ctx.sampleTime(id) == fileStamp(pathFromUtf8(loop))->mtime);
  CHECK(f.ctx.sampleTime(id) != was);
  // Its entry gone when it is written once more: loaded again it is a normal load, with the time of what was read.
  REQUIRE(f.ctx.undo());
  REQUIRE(doc::samplesOf(*f.ctx.doc()).empty());
  writeAgain(loop, makeHitWav(f.dir, "bounced.wav", 30000));
  const uint64_t rewritten = f.ctx.samplesRewritten();
  f.ctx.setStatus("");
  at.at = 0;
  REQUIRE(placeSample(f.ctx, loop, &at).ok());
  CHECK(f.ctx.sampleTime(doc::samplesOf(*f.ctx.doc()).at(0).id) == fileStamp(pathFromUtf8(loop))->mtime);
  CHECK(f.ctx.samplesRewritten() == rewritten);
  CHECK(f.ctx.status().find("on disk") == std::string::npos);
}

TEST_CASE("file drop: an .als on the lanes adds the set's tracks after the project's (its timing only into a project "
          "without clips, as MF.2), one undo step, the report on the status line") {
  Fixture f("als");
  const std::string als = makeAls(f.dir);
  const size_t h0 = f.history();
  const size_t returns0 = f.ctx.doc()->returns.size();
  CHECK(f.dropFiles({als}, f.at(f.audio, kBar)) == DropEffect::Copy);
  CHECK(f.history() == h0 + 1);
  const std::vector<std::string> order = f.names();
  REQUIRE(order.size() >= 3);
  CHECK(order[order.size() - 3] == "Band");  // after the project's tracks, the group holding Keys
  CHECK(order[order.size() - 2] == "Keys 2");
  CHECK(order.back() == "Tone Track");
  CHECK(f.ctx.doc()->returns.size() == returns0 + 1);
  CHECK(f.byName("Tone Track").clips.size() == 1);  // its sample found beside the set
  CHECK(f.ctx.status().find("Imported Small: 3 tracks, 2 clips") == 0);
  const auto& rep = f.ctx.lastImportReport();
  CHECK(std::any_of(rep.begin(), rep.end(), [](const std::string& l) { return l.find("Session View") != std::string::npos; }));
  CHECK(std::any_of(rep.begin(), rep.end(), [](const std::string& l) { return l.find("gone.wav") != std::string::npos; }));
  REQUIRE(f.ctx.undo());
  CHECK(f.history() == h0);
  CHECK(f.ctx.doc()->returns.size() == returns0);
}

TEST_CASE("als: File > Import Ableton Set and an .als picked in Open make a new project holding the set; the status "
          "line's Report action shows the report; a broken set changes nothing") {
  Fixture f("als_menu");
  const std::string als = makeAls(f.dir);
  AlsDialogs dlg;
  dlg.pick = als;
  f.ctx.setFileDialogs(&dlg);
  const ui::ActionIndex imp = f.ctx.actions().find("file.importAls");
  REQUIRE(f.ctx.actions().enabled(imp));
  REQUIRE(f.ctx.actions().invoke(imp));
  {
    const doc::Project& p = *f.ctx.doc();
    REQUIRE(p.tracks.size() == 2);  // the project's own tracks gone: Band (holding Keys), Tone Track
    CHECK(p.tracks[0]->name == "Band");
    CHECK(p.tracks[1]->name == "Tone Track");
    REQUIRE(p.returns.size() == 1);
    CHECK(p.returns[0]->name == "A-Verb");
    CHECK(p.timeline->tempo.front().bpm == doctest::Approx(128.0));
  }
  CHECK(f.ctx.store().history().canUndo());
  REQUIRE(f.ctx.statusAction());
  CHECK(f.ctx.statusAction().label == "Report");
  f.ctx.statusAction().run();
  CHECK(dlg.reportTitle == "Ableton Set import");
  CHECK(dlg.reportText.find("Session View") != std::string::npos);
  // Open with an .als: the same.
  REQUIRE(f.ctx.actions().invoke(f.ctx.actions().find("file.open")));
  CHECK(f.ctx.doc()->tracks.size() == 2);
  CHECK(f.ctx.doc()->tracks[0]->name == "Band");
  // A file that is no Live Set: nothing changes, the status line says why.
  const fs::path bad = f.dir / "bad.als";
  { std::ofstream(bad) << "not xml"; }
  dlg.pick = u8(bad);
  const size_t h = f.history();
  REQUIRE(f.ctx.actions().invoke(imp));
  CHECK(f.ctx.status().find("Import Ableton Set: ") == 0);
  CHECK(f.history() == h);
  CHECK(f.ctx.doc()->tracks.size() == 2);
  f.ctx.setFileDialogs(nullptr);
}
