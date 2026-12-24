// T5.x-bugreport: the F12 bug report's pure parts (pq/views/bug_report/): report.md compose / parse, the writer's
// folder layout and size budget, the recent-input ring's formatting, the pointer crop's clamping, closing a ticket (on
// disk and by the panel's x).
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "pq/document/carry.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/samples.h"
#include "pq/document/store.h"
#include "pq/ui/code_editor.h"
#include "pq/ui/input.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/widget.h"
#include "pq/views/bug_report/bug_panel.h"
#include "pq/views/bug_report/bug_report.h"
#include "pq/views/bug_report/input_log.h"
#include "pq/views/bug_report/report_project.h"
#include "pq/views/bug_report/shot_draw.h"

using namespace pq;
using namespace pq::views::bugreport;
namespace fs = std::filesystem;

namespace {

std::string readAll(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// A UI-like 1920x1080 picture: flat panels, lines, some text-like noise.
ui::Image uiLike(uint32_t w = 1920, uint32_t h = 1080) {
  ui::Image img;
  img.width = w;
  img.height = h;
  img.rgba.resize(size_t(w) * h * 4);
  uint32_t seed = 1;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      uint8_t* p = img.pixel(x, y);
      uint8_t v = (x / 96 + y / 54) % 2 ? 40 : 52;
      if (x % 96 == 0 || y % 54 == 0) v = 90;
      if (y % 54 > 10 && y % 54 < 20 && x % 96 > 8 && x % 96 < 70) {  // "text"
        seed = seed * 1664525u + 1013904223u;
        v = static_cast<uint8_t>(seed >> 24);
      }
      p[0] = v;
      p[1] = static_cast<uint8_t>(v + 10);
      p[2] = static_cast<uint8_t>(v + 20);
      p[3] = 255;
    }
  return img;
}

}  // namespace

TEST_CASE("bug report: report.md parse / compose round trip and appended shots") {
  const std::string md =
      "# Bug report 2026-10-31 12:00:00\n\ntags: ui, arrangement\n\nThe clip title is cut.\nSecond line.\n\n## Screenshots\n\n"
      "### Shot 1 (1920x1080)\n\n![shot 1](shot_1.png)\n\n- pointer: (1, 2)\n\n## Context (at the first shot)\n\n- build: x\n\n"
      "## Progress\n\n- 2026-11-01: fixed in abc\n";
  const ReportMd m = parseReportMd(md);
  CHECK(m.tags == std::vector<std::string>{"ui", "arrangement"});
  CHECK(m.text == "The clip title is cut.\nSecond line.");
  CHECK(m.shotCount == 1);
  CHECK(m.tail.rfind("## Context", 0) == 0);
  CHECK(composeReportMd(m, m.text, m.tags, "") == md);
  // Appending: a new section after the old one, the description and tags rewritten, the rest verbatim.
  const std::string out = composeReportMd(m, "New text", std::vector<std::string>{"perf"}, shotSection(2, 800, 600, true, "- added: now"));
  const ReportMd m2 = parseReportMd(out);
  CHECK(m2.shotCount == 2);
  CHECK(m2.text == "New text");
  CHECK(m2.tags == std::vector<std::string>{"perf"});
  CHECK(m2.tail == m.tail);
  CHECK(out.find("![shot 2 at the pointer](shot_2_cursor.png)") != std::string::npos);
  CHECK(normalizeTag("  Piano Roll! ") == "piano-roll");
  CHECK(normalizeTag("###") == "");
}

TEST_CASE("bug report: the writer's folder, files and size budget") {
  const fs::path root = fs::temp_directory_path() / "pq_bug_report_test";
  std::error_code ec;
  fs::remove_all(root, ec);
  Draft d;
  d.text = "Something is off.";
  d.tags = {"UI", "ui", "mixer"};
  Shot s;
  s.image = uiLike();
  s.crop = cursorCrop(s.image, 1900, 10);
  s.context = "- pointer: (1900, 10)\n";
  d.shots.push_back(std::move(s));
  d.trailer = "## Context (at the first shot)\n\n- build: test\n";
  d.project.text = "{\"schemaVersion\": 8}";
  d.attachProject = true;
  auto r = writeReport(root, d, "2026-10-31_12-00-00", "2026-10-31 12:00:00");
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
  CHECK(r->dir == root / "2026-10-31_12-00-00");
  for (const char* f : {"report.md", "shot_1.png", "shot_1_cursor.png", "project.pqd"}) CHECK(fs::exists(r->dir / f));
  const std::string md = readAll(r->dir / "report.md");
  CHECK(md.rfind("# Bug report 2026-10-31 12:00:00\n\ntags: ui, mixer\n\nSomething is off.\n\n## Screenshots\n\n### Shot 1 (1920x1080)", 0) == 0);
  CHECK(md.find("## Context (at the first shot)") != std::string::npos);
  uint64_t total = 0;
  for (const auto& e : fs::directory_iterator(r->dir)) total += fs::file_size(e.path());
  MESSAGE("synthetic 1920x1080 report: " << total << " bytes");
  CHECK(total < 600u * 1024u);
  // The same stamp again gets its own folder.
  auto r2 = writeReport(root, d, "2026-10-31_12-00-00", "2026-10-31 12:00:00");
  REQUIRE(r2.ok());
  CHECK(r2->dir == root / "2026-10-31_12-00-00_2");
  // A bug without a picture is refused.
  Draft empty;
  empty.text = "x";
  CHECK_FALSE(writeReport(root, empty, "s", "h").ok());
  fs::remove_all(root, ec);
}

namespace {

// BR26: an unsaved song in a folder of its own: two audio tracks in a group, a third beside it, each with a recording, a
// return, a cable from the third into the first, and the tuning's curve on the third.
struct Song {
  fs::path dir = fs::temp_directory_path() / ("pq_bug_song_" + std::to_string(std::random_device{}()));
  fs::path unsaved = dir / "Unsaved";
  doc::DocumentStore store;
  doc::TrackId vox, bass, kick, group;
  Song() {
    vox = track("Vox");
    bass = track("Bass");
    kick = track("Kick");
    edit(doc::ops::createTrack(p(), store.ids(), doc::TrackKind::Return, {}, "Room"));
    const std::vector<doc::TrackId> two{vox, bass};
    group = edit(doc::ops::groupTracks(p(), store.ids(), two, "Band")).tracks.at(0);
    record(vox, "1-1000/1/Vox.wav", 3000);
    record(bass, "1-1000/1/Bass.wav", 5000);
    record(kick, "1-1000/1/Kick.wav", 7000);
    doc::Wire w;
    w.id = store.ids().wire();
    w.noteSource = kick;
    w.port = std::string(doc::kMainPort);
    w.mixer = vox;
    w.param = std::string(doc::kMainPort);
    run(doc::AddWire{w});
    auto l = std::make_shared<doc::AutomationLane>();
    l->id = store.ids().lane();
    l->param = doc::ParamRef::tuning(doc::ParamKind::TuningReference, p().defaultTuning);
    l->points = {{0, 440.0f, 0.0f, store.ids().breakpoint()}, {kTicksPerWhole, 220.0f, 0.0f, store.ids().breakpoint()}};
    run(doc::AddAutomationLane{kick, l});
  }
  ~Song() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  const doc::Project& p() const { return *store.current(); }
  void run(const doc::Command& c) {
    const Status st = store.dispatch(c);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  doc::ops::Edit edit(const Result<doc::ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    run(e->command);
    return *e;
  }
  doc::TrackId track(const char* name) {
    return edit(doc::ops::createTrack(p(), store.ids(), doc::TrackKind::Audio, {}, name)).tracks.at(0);
  }
  void record(doc::TrackId t, const char* file, size_t bytes) {
    const fs::path at = unsaved / file;
    fs::create_directories(at.parent_path());
    std::ofstream(at, std::ios::binary) << std::string(bytes, at.stem().string()[0]);
    doc::SampleRef s;
    s.id = store.ids().sample();
    s.path = at.generic_string();
    s.size = bytes;
    s.frames = 48000;
    s.displayName = at.stem().string();
    run(doc::AddSample{s});
    const doc::ops::NewAudioClip nc{t, 0, s.id, {}};
    edit(doc::ops::addAudioClips(p(), store.ids(), {}, std::span<const doc::ops::NewAudioClip>(&nc, 1)));
  }
  ProjectCopy copy(const doc::Project& q) {
    auto c = copyProject(q, {}, "", unsaved.generic_string());
    REQUIRE_MESSAGE(c.ok(), (c.ok() ? std::string() : c.error().message));
    return std::move(*c);
  }
};

Draft shotDraft(const std::string& text) {
  Draft d;
  d.text = text;
  Shot s;
  s.image = uiLike(64, 48);
  d.shots.push_back(std::move(s));
  d.trailer = "## Context (at the first shot)\n\n- build: test\n\n## Recent input\n\n- (none)\n";
  d.attachProject = true;
  return d;
}

// The project of a report as it opens: the names of its samples whose file is there.
std::vector<std::string> playable(const fs::path& report) {
  auto l = doc::loadProject(report.generic_string());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  std::vector<std::string> out;
  for (const doc::SampleResolution& r : doc::resolveSamples(*l->project, {report.generic_string(), {}}))
    if (!r.path.empty()) out.push_back(doc::findSample(*l->project, r.id)->displayName);
  return out;
}
using Names = std::vector<std::string>;

}  // namespace

TEST_CASE("bug report (BR26): an unsaved song's recordings stay with the report when the song's own go") {
  Song song;
  const fs::path root = song.dir / "reports";
  Draft d = shotDraft("Clicks.");
  d.project = song.copy(song.p());
  REQUIRE(d.project.recordings.size() == 3);
  CHECK(d.project.recordedBytes() == 15000);
  CHECK(d.project.recordings[0].to == "recordings/1-1000/1/Vox.wav");
  auto r = writeReport(root, d, "a", "a");
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
  CHECK(r->recordings == 3);
  CHECK(r->recordedBytes == 15000);
  CHECK(r->notKept.empty());
  // Two more reports of the session hold the same bytes, not three copies.
  REQUIRE(writeReport(root, d, "b", "b").ok());
  CHECK(fs::hard_link_count(song.unsaved / "1-1000/1/Kick.wav") == 3);
  // One more shot on the first ticket: its recordings are there already.
  Draft more = shotDraft("Clicks.");
  more.project = d.project;
  more.target = r->dir;
  auto r2 = writeReport(root, more, "c", "c");
  REQUIRE(r2.ok());
  CHECK(r2->recordings == 3);
  CHECK(fs::exists(r->dir / "project_shot2.pqd"));
  CHECK(fs::hard_link_count(song.unsaved / "1-1000/1/Kick.wav") == 3);

  std::error_code ec;
  fs::remove_all(song.unsaved, ec);  // the song is closed without saving
  CHECK(playable(r->dir) == Names{"Vox", "Bass", "Kick"});
  CHECK(readAll(r->dir / "recordings/1-1000/1/Kick.wav") == std::string(7000, 'K'));
  const std::string md = readAll(r->dir / "report.md");
  CHECK(md.find("- unsaved recordings: 3 files, 0.0 MB in `recordings/`") < md.find("## Recent input"));
  CHECK(md.find("holds only") == std::string::npos);

  // Submitted after that: the report is written and says what it lacks.
  auto late = writeReport(root, d, "late", "late");
  REQUIRE(late.ok());
  CHECK(late->recordings == 0);
  CHECK(late->notKept.size() == 3);
  CHECK(readAll(late->dir / "report.md").find("- recording NOT kept: ") != std::string::npos);
  CHECK(playable(late->dir).empty());

  // What cannot be written leaves nothing behind, and the song's own files alone: a folder has the project's name.
  Song again;
  Draft bad = shotDraft("x");
  bad.project.text = "{}";
  auto t = writeReport(root, bad, "bad", "bad");
  REQUIRE(t.ok());
  fs::create_directories(t->dir / "project_shot2.pqd" / "in the way");
  bad.project = again.copy(again.p());
  bad.target = t->dir;
  CHECK_FALSE(writeReport(root, bad, "bad", "bad").ok());
  CHECK_FALSE(fs::exists(t->dir / "recordings"));
  CHECK_FALSE(fs::exists(t->dir / "shot_2.png"));
  CHECK(fs::exists(t->dir / "shot_1.png"));
  CHECK(fs::hard_link_count(again.unsaved / "1-1000/1/Kick.wav") == 1);

  // Without the project: no recordings either.
  d.attachProject = false;
  auto none = writeReport(root, d, "none", "none");
  REQUIRE(none.ok());
  CHECK_FALSE(fs::exists(none->dir / "recordings"));
  CHECK(readAll(none->dir / "report.md").find("- project copy: none") != std::string::npos);
}

TEST_CASE("bug report (BR26): the project's file is kept packed by Windows and reads as before") {
  const fs::path root = fs::temp_directory_path() / ("pq_bug_pack_" + std::to_string(std::random_device{}()));
  Draft d = shotDraft("x");
  while (d.project.text.size() < 400'000) d.project.text += "{\"id\": " + std::to_string(d.project.text.size()) + ", \"kind\": \"gain\"},\n";
  auto r = writeReport(root, d, "a", "a");
  REQUIRE(r.ok());
  const fs::path file = r->dir / "project.pqd";
  CHECK(readAll(file) == d.project.text);
  CHECK(fs::file_size(file) == d.project.text.size());
  const uint64_t onDisk = packFile(file);  // again: nothing changes
  MESSAGE(d.project.text.size() << " bytes take " << onDisk);
  CHECK(onDisk > 0);
  CHECK(onDisk < d.project.text.size() / 3);
  CHECK(r->bytes < d.project.text.size());
  CHECK(readAll(file) == d.project.text);
  // Written to again (a project opened from the report and saved there): an ordinary file.
  std::ofstream(file, std::ios::binary | std::ios::app) << "more";
  CHECK(readAll(file) == d.project.text + "more");
  CHECK(packFile(root / "none") == 0);
  std::error_code ec;
  fs::remove_all(root, ec);
}

TEST_CASE("bug report (BR26): other samples stay where they are, by absolute path") {
  Song song;
  doc::Project p = song.p();
  auto list = std::make_shared<doc::SampleList>(*p.samples);
  (*list)[0].path = "samples/imported/hat.wav";
  (*list)[1].path = "D:/library/snare.wav";
  (*list)[2].path = (song.unsaved / "1-1000/1/gone.wav").generic_string();
  p.samples = list;
  auto c = copyProject(p, {}, "C:/songs/one", song.unsaved.generic_string());
  REQUIRE(c.ok());
  CHECK(c->recordings.empty());
  auto l = doc::parseProject(c->text);
  REQUIRE(l.ok());
  CHECK(doc::samplesOf(*l->project)[0].path == "C:/songs/one/samples/imported/hat.wav");
  CHECK(doc::samplesOf(*l->project)[1].path == "D:/library/snare.wav");
  CHECK(doc::samplesOf(*l->project)[2].path == (song.unsaved / "1-1000/1/gone.wav").generic_string());
  // No Unsaved folder known: none is taken for a recording.
  c = copyProject(song.p(), {}, "", "");
  REQUIRE(c.ok());
  CHECK(c->recordings.empty());
}

TEST_CASE("bug report (BR26): only the tracks the user is on, with what is around them, and only their recordings") {
  Song song;
  const auto only = [&](std::vector<doc::TrackId> t) {
    auto r = onlyTracks(song.store.current(), t);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  };
  const auto names = [](const doc::Project& p) {
    Names out;
    doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) { out.push_back(t.name); });
    return out;
  };
  const OnlyTracks vox = only({song.vox});
  REQUIRE(vox.project);
  CHECK(names(*vox.project) == Names{"Band", "Vox", "Room", "Master"});
  CHECK(vox.label == "\xE2\x80\x9CVox\xE2\x80\x9D");
  CHECK(vox.cut == Names{"Kick"});
  CHECK(doc::curvesOf(*vox.project, song.p().defaultTuning).size() == 1);  // it lay on Kick
  const ProjectCopy c = song.copy(*vox.project);
  REQUIRE(c.recordings.size() == 1);
  CHECK(c.recordedBytes() == 3000);
  // It is a project like any other: it opens, nothing repaired, and plays its recording.
  Draft d = shotDraft("Only the voice.");
  d.project = song.copy(song.p());
  d.tracks = c;
  d.tracksLabel = vox.label;
  d.tracksCut = "Kick";
  d.onlyTracks = true;
  auto r = writeReport(song.dir / "reports", d, "a", "a");
  REQUIRE(r.ok());
  CHECK(playable(r->dir) == Names{"Vox"});
  CHECK_FALSE(fs::exists(r->dir / "recordings/1-1000/1/Kick.wav"));
  const std::string md = readAll(r->dir / "report.md");
  CHECK(md.find("- it holds only \xE2\x80\x9CVox\xE2\x80\x9D") != std::string::npos);
  CHECK(md.find("cables cut, to or from: Kick") != std::string::npos);

  CHECK(names(*only({song.group}).project) == Names{"Band", "Vox", "Bass", "Room", "Master"});
  const OnlyTracks two = only({song.bass, song.kick});
  CHECK(names(*two.project) == Names{"Band", "Bass", "Kick", "Room", "Master"});
  CHECK(two.label == "2 tracks");
  // Nothing to choose: no track, every track, the master.
  CHECK_FALSE(only({}).project);
  CHECK_FALSE(only({song.group, song.kick}).project);
  CHECK_FALSE(only({song.p().master->id}).project);
}

TEST_CASE("bug report panel (BR26, real dispatch): Only leaves the other tracks out, and the size follows") {
  ui::TestDriver d(1280, 800);
  ui::Widget& r = d.setRoot<ui::Widget>();
  auto& layer = r.add<ui::OverlayLayer>("overlay");
  Draft draft = shotDraft("x");
  draft.project = {std::string(2000, 'x'), {{"C:/a.wav", "recordings/a.wav", 3u << 20}, {"C:/b.wav", "recordings/b.wav", 1u << 20}}};
  draft.tracks = {std::string(1000, 'x'), {{"C:/a.wav", "recordings/a.wav", 3u << 20}}};
  draft.tracksLabel = "\xE2\x80\x9CVox\xE2\x80\x9D";
  const fs::path root = fs::temp_directory_path() / "pq_bug_only_panel_test";
  BugReportPanel* p = openBugReportPanel(layer, draft, root, {});
  REQUIRE(p != nullptr);
  d.tree().layoutNow();
  d.step();
  const auto press = [&](const char* name) {
    const ui::IRect at = d.rect(std::string("overlay/bug-report/") + name);
    REQUIRE_FALSE(at.empty());
    d.click({static_cast<float>(at.x + at.w / 2), static_cast<float>(at.y + at.h / 2)});
    d.step();
  };
  CHECK(p->onlyToggle().visible());
  CHECK_FALSE(p->onlyToggle().on());
  CHECK(p->attachedText() == "2 KB + 2 recordings, 4.0 MB");
  press("only-tracks");
  CHECK(draft.onlyTracks);
  CHECK(&draft.attached() == &draft.tracks);
  CHECK(p->attachedText() == "1000 B + 1 recording, 3.0 MB");
  press("attach");  // no project: nothing to choose from
  CHECK_FALSE(draft.attachProject);
  CHECK(p->attachedText().empty());
  press("only-tracks");
  CHECK(draft.onlyTracks);
  press("attach");
  CHECK(p->onlyToggle().on());
  press("only-tracks");
  CHECK(&draft.attached() == &draft.project);
  // The two rows of buttons don't touch.
  CHECK(d.rect("overlay/bug-report/only-tracks").bottom() < d.rect("overlay/bug-report/submit").y);
  CHECK(d.rect("overlay/bug-report/message").bottom() < d.rect("overlay/bug-report/attach").y);
}

TEST_CASE("bug report: the pointer crop is clamped inside the window") {
  CHECK(cursorCropRect(1920, 1080, 960, 540) == ui::IRect{704, 396, 512, 288});
  CHECK(cursorCropRect(1920, 1080, 3, 2) == ui::IRect{0, 0, 512, 288});
  CHECK(cursorCropRect(1920, 1080, 1919, 1079) == ui::IRect{1408, 792, 512, 288});
  CHECK(cursorCropRect(300, 200, 150, 100) == ui::IRect{0, 0, 300, 200});
  const ui::Image img = uiLike(640, 360);
  CHECK(cursorCrop(img, -1, 5).width == 0);  // outside: no crop
  const ui::Image c = cursorCrop(img, 600, 20);
  CHECK(c.width == 512);
  CHECK(c.height == 288);
}

TEST_CASE("bug report: the input ring formats clicks, drags, wheel bursts, keys and typing") {
  ui::UiTree tree;
  auto& root = tree.emplaceRoot<ui::Widget>();
  auto& lanes = root.add<ui::Widget>("lanes");
  lanes.setHittable(true);
  tree.setViewport(800, 600, ui::UiScale{});
  tree.layoutNow();
  InputLog log;
  auto ptr = [&](ui::PointerType t, float x, float y, double at, ui::Vec2 wheel = {0, 0}) {
    ui::InputEvent e;
    e.kind = ui::InputKind::Pointer;
    e.pointer.type = t;
    e.pointer.button = t == ui::PointerType::Wheel ? ui::PointerButton::None : ui::PointerButton::Left;
    e.pointer.pos = {x, y};
    e.pointer.wheel = wheel;
    e.pointer.clickCount = 1;
    log.record(e, tree, at);
  };
  ptr(ui::PointerType::Down, 10, 10, 1.0);
  ptr(ui::PointerType::Up, 11, 10, 1.1);
  ptr(ui::PointerType::Move, 50, 50, 1.2);  // not recorded
  ptr(ui::PointerType::Down, 10, 10, 2.0);
  ptr(ui::PointerType::Up, 200, 100, 2.5);
  for (int i = 0; i < 5; ++i) ptr(ui::PointerType::Wheel, 30, 30, 3.0 + 0.05 * i, {0, -1});
  ui::InputEvent k;
  k.kind = ui::InputKind::Key;
  k.key.down = true;
  k.key.key = 'z';
  k.key.mods = ui::mod::kCtrl;
  log.record(k, tree, 4.0);
  const std::string out = log.format(5.0);
  MESSAGE(out);
  CHECK(log.total() == 10);  // the move is not recorded
  CHECK(out.find("LMB click (10, 10) on lanes") != std::string::npos);
  CHECK(out.find("LMB drag (10, 10) \xE2\x86\x92 (200, 100) on lanes") != std::string::npos);
  CHECK(out.find("wheel x5 (dy -5.0)") != std::string::npos);
  CHECK(out.find("key Ctrl+Z") != std::string::npos);
  CHECK(out.find("-4.000 s") != std::string::npos);  // relative to F12
  // Lines are capped from the oldest.
  const std::string last = log.format(5.0, 1);
  CHECK(last.find("key Ctrl+Z") != std::string::npos);
  CHECK(last.find("click") == std::string::npos);
}

namespace {

void writeTicket(const fs::path& dir, std::string_view text) {
  fs::create_directories(dir);
  std::ofstream(dir / "report.md", std::ios::binary) << "# Bug report x\n\n" << text << "\n\n## Screenshots\n\n";
}

}  // namespace

TEST_CASE("bug report: closing a ticket moves its folder to closed/ and takes it off the list") {
  const fs::path root = fs::temp_directory_path() / "pq_bug_close_test";
  std::error_code ec;
  fs::remove_all(root, ec);
  writeTicket(root / "2026-11-01_10-00-00", "first");
  writeTicket(root / "2026-11-02_10-00-00", "second");
  writeTicket(root / "suggestions" / "2026-11-03_10-00-00", "idea");
  REQUIRE(listTickets(root, false).size() == 2);
  auto to = closeTicket(root / "2026-11-01_10-00-00");
  REQUIRE_MESSAGE(to.ok(), (to.ok() ? "" : to.error().message));
  CHECK(*to == root / "closed" / "2026-11-01_10-00-00");
  CHECK(fs::exists(*to / "report.md"));
  CHECK_FALSE(fs::exists(root / "2026-11-01_10-00-00"));
  const auto open = listTickets(root, false);
  REQUIRE(open.size() == 1);
  CHECK(open[0].id == "2026-11-02_10-00-00");
  // A taken name gets a suffix; a suggestion closes into suggestions/closed/.
  writeTicket(root / "2026-11-01_10-00-00", "again");
  CHECK(*closeTicket(root / "2026-11-01_10-00-00") == root / "closed" / "2026-11-01_10-00-00_2");
  CHECK(*closeTicket(root / "suggestions" / "2026-11-03_10-00-00") == root / "suggestions" / "closed" / "2026-11-03_10-00-00");
  CHECK(listTickets(root, true).empty());
  CHECK_FALSE(closeTicket(root / "nope").ok());
  fs::remove_all(root, ec);
}

TEST_CASE("bug report panel: the hovered ticket's x closes it (real dispatch)") {
  const fs::path root = fs::temp_directory_path() / "pq_bug_close_panel_test";
  std::error_code ec;
  fs::remove_all(root, ec);
  writeTicket(root / "2026-11-01_10-00-00", "older");
  writeTicket(root / "2026-11-02_10-00-00", "newer");
  ui::TestDriver d(1280, 800);
  ui::Widget& r = d.setRoot<ui::Widget>();
  auto& layer = r.add<ui::OverlayLayer>("overlay");
  d.tree().layoutNow();
  Draft draft;
  draft.text = "my new report";
  BugReportPanel* p = openBugReportPanel(layer, draft, root, {});
  REQUIRE(p != nullptr);
  d.tree().layoutNow();
  d.step();
  REQUIRE(p->tickets().size() == 2);
  const ui::IRect list = d.rect("overlay/bug-report/tickets");
  REQUIRE_FALSE(list.empty());
  // Row 0 is "new report"; row 1 the newest ticket. Pick it, then click its x (top right of the row).
  const float rh = 58.0f;
  const ui::Vec2 row1{static_cast<float>(list.x) + 150.0f, static_cast<float>(list.y) + rh + 30.0f};
  d.click(row1);
  CHECK(p->selectedTicket() == 0);
  CHECK(draft.target == root / "2026-11-02_10-00-00");
  const ui::Vec2 x{static_cast<float>(list.right()) - 14.0f, static_cast<float>(list.y) + rh + 14.0f};
  d.move(x);
  d.step();
  d.click(x);
  CHECK_FALSE(fs::exists(root / "2026-11-02_10-00-00"));
  CHECK(fs::exists(root / "closed" / "2026-11-02_10-00-00" / "report.md"));
  REQUIRE(p->tickets().size() == 1);
  CHECK(p->tickets()[0].id == "2026-11-01_10-00-00");
  // The closed ticket was picked: the panel is back on the new report, its text kept.
  CHECK(p->selectedTicket() == -1);
  CHECK(draft.target.empty());
  CHECK(draft.text == "my new report");
  CHECK(p->message().find("Closed 2026-11-02_10-00-00") == 0);
  // A click on the row body (not the x) only picks.
  d.click(row1);
  CHECK(p->selectedTicket() == 0);
  CHECK(fs::exists(root / "2026-11-01_10-00-00"));
  layer.closeAll();
  fs::remove_all(root, ec);
}

// BR.AD (ticket 12-13_18-39-15): the description box soft-wraps at its width: a long line is several visual rows, no
// horizontal scroll (every caret stop inside the box), Up / Down / Home / End move through the rows, a click on a lower
// row lands on it, and Enter still inserts a newline. Real dispatch (fonts: the GPU).
TEST_CASE("bug report panel (BR.AD, real dispatch): the description word-wraps at the box's width") {
  const fs::path root = fs::temp_directory_path() / "pq_bug_wrap_panel_test";
  std::error_code ec;
  fs::remove_all(root, ec);
  ui::TestDriver d(1280, 800);
  REQUIRE(d.enableGpu().ok());
  ui::Widget& r = d.setRoot<ui::Widget>();
  auto& layer = r.add<ui::OverlayLayer>("overlay");
  d.tree().layoutNow();
  Draft draft;
  BugReportPanel* p = openBugReportPanel(layer, draft, root, {});
  REQUIRE(p != nullptr);
  d.tree().layoutNow();
  d.step();
  auto* box = dynamic_cast<ui::CodeEditor*>(d.find("overlay/bug-report/description"));
  REQUIRE(box != nullptr);
  CHECK(box->wrap());
  const ui::IRect br = box->rect();
  REQUIRE(br.w > 100);
  d.click({static_cast<float>(br.x + 20), static_cast<float>(br.y + 10)});
  std::string words;
  for (int i = 0; i < 60; ++i) {
    const std::string w = "rhythm" + std::to_string(i) + " ";
    d.type(w);  // (a text event carries a few bytes: one per word)
    words += w;
  }
  d.type("end");
  words += "end";
  d.step();
  CHECK(draft.text == words);
  REQUIRE(box->lineCount() == 1);
  const uint32_t rows = box->rowCount();
  CHECK(rows >= 3);
  // Every caret stop inside the box (no horizontal scroll), rows breaking at spaces (a row starts with a word).
  for (uint32_t b = 0; b <= words.size(); ++b) {
    const ui::Vec2 at = box->positionOf(b);
    CHECK(at.x >= static_cast<float>(br.x));
    CHECK(at.x <= static_cast<float>(br.right()));
  }
  for (uint32_t b = 1; b < words.size(); ++b)
    if (box->rowOf(b) != box->rowOf(b - 1)) CHECK(words[b - 1] == ' ');
  // The caret at the end, on the last row; Up: the row above (the same line); Home / End: that row's ends.
  REQUIRE(box->caret() == words.size());
  CHECK(box->rowOf(box->caret()) == rows - 1);
  d.press("Up");
  CHECK(box->rowOf(box->caret()) == rows - 2);
  d.press("Home");
  const uint32_t rowStart = box->caret();
  CHECK(box->rowOf(rowStart) == rows - 2);
  CHECK(box->rowOf(rowStart - 1) == rows - 3);
  d.press("End");
  CHECK(box->rowOf(box->caret()) == rows - 2);
  CHECK(box->caret() > rowStart);
  d.press("Down");
  CHECK(box->rowOf(box->caret()) == rows - 1);
  // A click on the second row lands on it (from the top: Ctrl+Home scrolls there).
  d.press("Ctrl+Home");
  uint32_t second = 0;
  while (second < words.size() && box->rowOf(second) == 0) ++second;
  const ui::Vec2 row1 = box->positionOf(second);
  d.click({row1.x + 30.0f, row1.y + 0.5f * static_cast<float>(box->lineHeight())});
  CHECK(box->rowOf(box->caret()) == 1);
  // Enter: a newline (a new line, the rows rebuilt).
  d.press("End");
  d.press("Return");
  d.step();
  CHECK(box->lineCount() == 2);
  CHECK(draft.text.find('\n') != std::string::npos);
  CHECK(box->rowCount() >= rows);
  layer.closeAll();
  fs::remove_all(root, ec);
}

// DC.1: the Dictate button and Ctrl+D ask the app for the microphone, what it reports is shown, and the words go in at
// the caret. Without the hook there is no button.
TEST_CASE("bug report panel (DC.1, real dispatch): Dictate and Ctrl+D ask for the microphone; words come at the caret") {
  const fs::path root = fs::temp_directory_path() / "pq_bug_dictate_panel_test";
  std::error_code ec;
  fs::remove_all(root, ec);
  ui::TestDriver d(1280, 800);
  ui::Widget& r = d.setRoot<ui::Widget>();
  auto& layer = r.add<ui::OverlayLayer>("overlay");
  d.tree().layoutNow();
  Draft draft;
  draft.text = "One. Three.";
  std::vector<bool> asked;
  PanelHooks hooks;
  hooks.dictate = [&](bool on) { asked.push_back(on); };
  BugReportPanel* p = openBugReportPanel(layer, draft, root, std::move(hooks));
  REQUIRE(p != nullptr);
  d.tree().layoutNow();
  const ui::IRect button = d.rect("overlay/bug-report/dictate"), box = d.rect("overlay/bug-report/description");
  REQUIRE_FALSE(button.empty());
  CHECK(button.bottom() <= box.y);
  CHECK(box.h >= 100);
  d.click(d.center("overlay/bug-report/dictate"));
  CHECK(asked == std::vector<bool>{true});
  DictationView v;
  v.state = DictationView::State::Listening;
  v.note = "Test mic";
  v.levelDb = -20.0f;
  v.speaking = true;
  p->showDictation(v);
  p->focusDescription();
  d.keyDown('d', ui::mod::kCtrl);
  d.keyDown('d', ui::mod::kCtrl, true);  // held: once
  CHECK(asked == std::vector<bool>{true, false});
  // At the caret, behind a selection (nothing is typed over), single spaces.
  p->description().select(0, 4);
  Said last;
  p->insertDictated("Two.", false, last);
  CHECK(draft.text == "One. Two. Three.");
  CHECK(p->description().text() == draft.text);
  p->insertDictated("And a half", false, last);
  CHECK(draft.text == "One. Two. And a half Three.");
  // DC.2: said on: in its place, the caret behind it; a selection elsewhere is left alone.
  p->insertDictated("And a half of it.", true, last);
  CHECK(draft.text == "One. Two. And a half of it. Three.");
  CHECK(p->description().text() == draft.text);
  CHECK(p->description().caret() == std::string("One. Two. And a half of it.").size());
  p->description().select(static_cast<uint32_t>(draft.text.size() - 6), static_cast<uint32_t>(draft.text.size()));
  p->insertDictated("And a half.", true, last);
  CHECK(draft.text == "One. Two. And a half. Three.");
  CHECK(p->description().selBegin() == draft.text.size() - 6);
  CHECK(p->description().selEnd() == draft.text.size());
  p->showDictation({});
  d.keyDown('d', ui::mod::kCtrl);
  CHECK(asked == std::vector<bool>{true, false, true});
  CHECK(layer.isOpen(*p));
  layer.closeAll();

  Draft plain;
  p = openBugReportPanel(layer, plain, root, {});
  d.tree().layoutNow();
  CHECK(d.find("overlay/bug-report/dictate") == nullptr);
  d.keyDown('d', ui::mod::kCtrl);
  CHECK(asked.size() == 3);
  layer.closeAll();
  fs::remove_all(root, ec);
}

TEST_CASE("bug report (DC.1): dictated text joins what is written with single spaces") {
  const auto put = [](std::string text, size_t at, const char* said) {
    const size_t end = insertSaid(text, at, said);
    return text.insert(end, "|");
  };
  CHECK(put("", 0, "One.") == "One.|");
  CHECK(put("One.", 4, "Two.") == "One. Two.|");
  CHECK(put("One. ", 5, "Two.") == "One. Two.|");
  CHECK(put("One.\n", 5, "Two.") == "One.\nTwo.|");
  CHECK(put("One. Three.", 4, "Two.") == "One. Two.| Three.");
  CHECK(put("Three.", 0, "Two.") == "Two.| Three.");
  CHECK(put("One", 99, "two") == "One two|");
  // The recogniser starts a sentence in lower case now and then.
  CHECK(put("", 0, "the knob sticks.") == "The knob sticks.|");
  CHECK(put("One. ", 5, "two.") == "One. Two.|");
  CHECK(put("One.\n", 5, "two.") == "One.\nTwo.|");
  CHECK(put("When I scroll, ", 15, "the grid goes.") == "When I scroll, the grid goes.|");
}

TEST_CASE("bug report (DC.2): words recognised anew take the place of the old ones, wherever those are by now") {
  std::string text = "First.";
  size_t caret = text.size();
  Said last;
  const auto say = [&](const char* said, bool replacesLast) {
    const SaidEdit e = putSaid(text, caret, last, said, replacesLast);
    text.replace(e.at, e.removed, e.put);
    caret = e.caret;
    std::string shown = text;
    return shown.insert(caret, "|");
  };
  CHECK(say("if you click on", false) == "First. If you click on|");
  CHECK(say("if you click on a spot", true) == "First. If you click on a spot|");
  // Typed before it, and the caret left there.
  text = "Well. " + text;
  caret = 5;
  CHECK(say("If you click on a spot, it cuts.", true) == "Well.| First. If you click on a spot, it cuts.");
  // The nearest of several, and words of their own only.
  text = "It is. Bit is. It is. It is.";
  caret = text.size();
  last = {"It is.", 16, {}};
  CHECK(say("It is so.", true) == "It is. Bit is. It is so. It is.|");
  text = "Bit is.";
  caret = text.size();
  last = {"it is.", 1, {}};
  CHECK(say("it is so.", true) == "Bit is. So.|");  // (not in "Bit is.": what is new goes to the caret)
  // The caret inside the words stays in them.
  text = "One two.";
  caret = 3;
  last = {"One two.", 0, {}};
  CHECK(say("One two three.", true) == "One| two three.");
}

TEST_CASE("bug report (DC.2): words the user has changed stay; only what is new behind them goes in, also the next time") {
  std::string text = "Click on a sport";  // was "Click on a spot"
  size_t caret = text.size();
  Said last{"Click on a spot", 0, {}};
  const auto say = [&](const char* said) {
    const SaidEdit e = putSaid(text, caret, last, said, true);
    text.replace(e.at, e.removed, e.put);
    caret = e.caret;
    return text;
  };
  CHECK(say("click on a Spot, in the sample") == "Click on a sport in the sample");
  CHECK(say("Click on a spot in the sample and cut") == "Click on a sport in the sample and cut");
  CHECK(say("Click on the spot in the sample and cut it.") == "Click on a sport in the sample and cut it.");
  // Nothing new, and all of it deleted: nothing comes back.
  text.clear();
  caret = 0;
  CHECK(say("Click on the spot in the sample and cut it.") == "");
  CHECK(say("Click on the spot in the sample and cut it. Twice.") == "Twice.");
}

// SD.1: drawing on a screenshot.
TEST_CASE("bug report (SD.1): marks burned into a picture stay on their line; the rest of it is untouched") {
  const ui::Image before = uiLike(400, 300);
  ui::Image img = before;
  const Mark circle{MarkTool::Circle, kMarkColors[0].color, 6.0f, {{100, 100}, {200, 160}}};
  const Mark arrow{MarkTool::Arrow, kMarkColors[4].color, 4.0f, {{300, 250}, {350, 200}}};
  const Mark off{MarkTool::Line, kMarkColors[0].color, 4.0f, {{-50, -20}, {500, 320}}};  // reaches outside
  const Mark marks[] = {circle, arrow};
  burnMarks(img, marks);
  const auto is = [&](uint32_t x, uint32_t y, ui::Rgba c) {
    const uint8_t* p = img.pixel(x, y);
    return p[0] == ui::redOf(c) && p[1] == ui::greenOf(c) && p[2] == ui::blueOf(c) && p[3] == 255;
  };
  CHECK(is(150, 100, circle.color));  // its top, right, bottom, left
  CHECK(is(200, 130, circle.color));
  CHECK(is(150, 160, circle.color));
  CHECK(is(100, 130, circle.color));
  CHECK(is(325, 225, arrow.color));
  uint32_t outside = 0;
  for (uint32_t y = 0; y < img.height; ++y)
    for (uint32_t x = 0; x < img.width; ++x) {
      const bool changed = !std::equal(img.pixel(x, y), img.pixel(x, y) + 4, before.pixel(x, y));
      const ui::Vec2 p{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f};
      if (changed && !markTouched(circle, p, 1.0f) && !markTouched(arrow, p, 1.0f)) ++outside;
    }
  CHECK(outside == 0);
  burnMarks(img, {&off, 1});
  CHECK(is(225, 150, off.color));
  CHECK(describeMarks(marks) == "red circle at [97,97 106x66], blue arrow from 300,250 to 350,200");
}

TEST_CASE("bug report (SD.1): a shot that was drawn on is written with the marks, and once without them") {
  const fs::path root = fs::temp_directory_path() / "pq_bug_drawn_test";
  Draft d;
  d.text = "Look here.";
  d.shots.resize(2);
  d.shots[0].image = uiLike(320, 200);
  d.shots[1].image = uiLike(320, 200);
  d.shots[1].marks.push_back({MarkTool::Box, kMarkColors[2].color, 4.0f, {{40, 40}, {120, 90}}});
  auto r = writeReport(root, d, "2026-12-24_09-00-00", "2026-12-24 09:00:00");
  REQUIRE(r.ok());
  CHECK_FALSE(fs::exists(r->dir / "shot_1_clean.png"));
  const auto load = [&](const char* name) {
    const std::string png = readAll(r->dir / name);
    auto img = ui::decodePng(reinterpret_cast<const uint8_t*>(png.data()), png.size());
    REQUIRE(img.ok());
    return std::move(*img);
  };
  CHECK(load("shot_2_clean.png").rgba == d.shots[1].image.rgba);
  CHECK(load("shot_2.png").rgba == drawnImage(d.shots[1]).rgba);
  CHECK(load("shot_2.png").rgba != d.shots[1].image.rgba);
  const std::string md = readAll(r->dir / "report.md");
  CHECK(md.find("- drawn on it by the user: yellow box at [38,38 84x54] (without the drawing: `shot_2_clean.png`)") != std::string::npos);
  // The clean picture is no shot of its own: the list has two, and the next one appended is number 3.
  const std::vector<Ticket> list = listTickets(root, false);
  REQUIRE(list.size() == 1);
  CHECK(list[0].shots.size() == 2);
  Draft more;
  more.target = r->dir;
  more.shots.resize(1);
  more.shots[0].image = uiLike(64, 64);
  auto r2 = writeReport(root, more, "x", "y");
  REQUIRE(r2.ok());
  CHECK(r2->shotNumbers == std::vector<int>{3});
  std::error_code ec;
  fs::remove_all(root, ec);
}

TEST_CASE("bug report panel (SD.1, real dispatch): a click on a shot opens it; draw, undo, erase, done") {
  const fs::path root = fs::temp_directory_path() / "pq_bug_draw_panel_test";
  ui::TestDriver d(1280, 800);
  REQUIRE(d.enableGpu().ok());
  ui::Widget& r = d.setRoot<ui::Widget>();
  auto& layer = r.add<ui::OverlayLayer>("overlay");
  d.tree().layoutNow();
  Draft draft;
  draft.shots.resize(2);
  draft.shots[0].image = uiLike(1280, 800);
  draft.shots[1].image = uiLike(2560, 1000);  // taken in a larger window: shown at half size
  bool submitted = false, closed = false;
  PanelHooks hooks;
  hooks.submit = [&] { submitted = true; };
  hooks.close = [&] { closed = true; };
  BugReportPanel* p = openBugReportPanel(layer, draft, root, std::move(hooks));
  REQUIRE(p != nullptr);
  d.tree().layoutNow();
  d.step();
  ShotDraw& draw = p->drawing();
  CHECK_FALSE(draw.visible());
  const ui::IRect strip = d.rect("overlay/bug-report/shots");
  const auto thumb = [&](int i) { return ui::Vec2{static_cast<float>(strip.x + i * 168 + 60), static_cast<float>(strip.y + 45)}; };
  d.click(thumb(0));
  REQUIRE(draw.visible());
  d.step();
  CHECK(draw.pictureRect().w == 1280);  // pixel for pixel
  CHECK(draw.pictureRect().x == 0);
  std::vector<Mark>& marks = draft.shots[0].marks;

  // The pen is in hand; a drag is one mark, in the shot's pixels.
  d.drag({300, 300}, {400, 350}, 6);
  REQUIRE(marks.size() == 1);
  CHECK(marks[0].tool == MarkTool::Pen);
  CHECK(marks[0].color == kMarkColors[0].color);
  CHECK(marks[0].pts.size() > 3);
  CHECK(marks[0].pts.front().x == doctest::Approx(300));
  CHECK(marks[0].pts.back().y == doctest::Approx(350));
  // The bar: the circle, blue; Shift: round. A click without a drag leaves no shape.
  d.click(d.center("overlay/bug-report/draw/bar/circle"));
  CHECK(draw.tool() == MarkTool::Circle);
  const ui::IRect style = d.rect("overlay/bug-report/draw/bar/style");
  REQUIRE_FALSE(style.empty());
  d.click({static_cast<float>(style.x) + 4.5f * static_cast<float>(style.w) / 11.0f, static_cast<float>(style.y + style.h / 2)});
  d.click({600, 600});
  CHECK(marks.size() == 1);
  d.drag({600, 400}, {700, 440}, 4, ui::mod::kShift);
  REQUIRE(marks.size() == 2);
  CHECK(marks[1].tool == MarkTool::Circle);
  CHECK(marks[1].color == kMarkColors[4].color);
  CHECK(marks[1].pts.back().y == doctest::Approx(500));
  // On screen as it will be in the picture.
  auto shown = d.render();
  REQUIRE(shown.ok());
  const uint8_t* top = shown->pixel(650, 400);
  CHECK(top[2] > 240);
  CHECK(top[0] < 70);
  const uint8_t* plain = shown->pixel(500, 600);
  const uint8_t* source = draft.shots[0].image.pixel(500, 600);
  for (int c = 0; c < 3; ++c) CHECK(std::abs(plain[c] - source[c]) <= 1);
  // Undo, redo, the eraser (one step however many it takes), clear.
  d.press("Ctrl+Z");
  CHECK(marks.size() == 1);
  d.press("Ctrl+Y");
  REQUIRE(marks.size() == 2);
  d.press("E");
  d.drag({350, 260}, {350, 400}, 20);  // across the pen's line
  REQUIRE(marks.size() == 1);
  CHECK(marks[0].tool == MarkTool::Circle);
  d.drag({650, 380}, {650, 420}, 10);
  CHECK(marks.empty());
  d.press("Ctrl+Z");
  CHECK(marks.size() == 1);
  d.press("Ctrl+Z");
  CHECK(marks.size() == 2);
  d.click(d.center("overlay/bug-report/draw/bar/clear"));
  CHECK(marks.empty());
  d.click(d.center("overlay/bug-report/draw/bar/undo"));
  CHECK(marks.size() == 2);
  // Under the bar: it gets out of the way of a line, and comes back; it can go to the other edge.
  const ui::IRect bar = draw.bar().rect();
  d.press("L");
  const ui::Vec2 under{static_cast<float>(bar.x + 40), static_cast<float>(bar.y + 10)};
  d.move({200, 300});
  d.down({200, 300});
  d.move(under);
  CHECK_FALSE(draw.bar().visible());
  d.up(under);
  CHECK(draw.bar().visible());
  REQUIRE(marks.size() == 3);
  CHECK(marks[2].pts.back().y == doctest::Approx(under.y));
  d.tree().layoutNow();
  d.click(d.center("overlay/bug-report/draw/bar/move"));
  d.tree().layoutNow();
  CHECK(draw.bar().rect().y > 700);
  // Esc drops the line in hand, then goes back to the report; nothing went through to the report meanwhile.
  d.down({200, 300});
  d.move({260, 330});
  d.press("Escape");
  CHECK(draw.visible());
  d.up({260, 330});
  CHECK(marks.size() == 3);
  const std::vector<uint8_t> plainThumb = draft.shots[0].thumb.rgba;
  d.press("Escape");
  CHECK_FALSE(draw.visible());
  CHECK_FALSE(closed);
  CHECK_FALSE(submitted);
  CHECK(draft.text.empty());
  CHECK(draft.shots[0].thumb.rgba != plainThumb);  // the marks are on the thumbnail
  // The thumbnail is there in the first frame, pixel by pixel and not as a mosaic.
  d.tree().layoutNow();
  auto panel = d.render();
  REQUIRE(panel.ok());
  const ui::Image& small = draft.shots[0].thumb;
  const uint8_t* got = panel->pixel(static_cast<uint32_t>(strip.x) + (160 - small.width) / 2 + 40, static_cast<uint32_t>(strip.y) + (90 - small.height) / 2 + 37);
  for (int c = 0; c < 3; ++c) CHECK(std::abs(got[c] - small.pixel(40, 37)[c]) <= 2);
  CHECK(p->description().focused());

  // The larger shot: drawn at half size, kept in its own pixels, the tool still in hand.
  d.tree().layoutNow();
  d.click(thumb(1));
  REQUIRE(draw.visible());
  d.step();
  CHECK(draw.pictureRect().w == 1280);
  CHECK(draw.pictureRect().y == 150);
  d.drag({200, 250}, {300, 250}, 4);
  REQUIRE(draft.shots[1].marks.size() == 1);
  CHECK(draft.shots[1].marks[0].tool == MarkTool::Line);
  CHECK(draft.shots[1].marks[0].pts.front().x == doctest::Approx(400));
  CHECK(draft.shots[1].marks[0].pts.front().y == doctest::Approx(200));
  CHECK(draft.shots[1].marks[0].width == doctest::Approx(10));
  if (const char* keep = std::getenv("PQ_SHOT_DRAW_PICTURES"); keep != nullptr && *keep != '\0') {  // to look at
    REQUIRE(ui::writePng(std::string(keep) + "/draw_scaled.png", *d.render()).ok());
    d.press("Enter");
    d.tree().layoutNow();
    REQUIRE(ui::writePng(std::string(keep) + "/panel.png", *d.render()).ok());
    d.click(thumb(0));
    d.tree().layoutNow();
    d.press("A");
    d.press("3");
    d.drag({900, 600}, {760, 500}, 4);
    d.press("B");
    d.press("6");
    d.drag({800, 100}, {1000, 200}, 4);
    REQUIRE(ui::writePng(std::string(keep) + "/draw.png", *d.render()).ok());
  }
  layer.closeAll();
  d.step();
}
