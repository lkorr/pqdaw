#pragma once

// Shared helpers for the views tests: a scripted FileDialogs, a temporary project directory, a project with every
// kind of content built through the T3.6 edit operations.

#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <process.h>  // _getpid
#include <string>
#include <string_view>
#include <vector>

#include "pq/core/file_io.h"
#include "pq/ui/controls.h"

#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/store.h"
#include "pq/ui/damage.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views::test {

// TU.3: a new named tuning with `def` (there are no private tunings), one undo step. Returns its id.
inline doc::TuningId addTuning(doc::DocumentStore& store, doc::TuningDef def, std::string name = "Tuning X") {
  const doc::TuningId id = store.ids().tuning();
  REQUIRE(store.dispatch(doc::AddTuning{doc::TuningSlot{id, std::move(name), doc::Colour{0x8080C0}, std::move(def)}}).ok());
  return id;
}

// TU.3: a real left click on the item of the menu on top of `layer` whose label starts with `label` (REQUIREs both).
// BR22.E: the centre of − (0), the count (1) or + (2) of the lane stepper at (x, y), `w` wide, 14 high (lane_element.cpp).
inline ui::Vec2 laneStepperPart(float x, float y, float w, int part) {
  return {part == 0 ? x + 9.0f : part == 1 ? x + 0.5f * w : x + w - 9.0f, y + 7.0f};
}
inline void clickMenuItem(ui::TestDriver& d, ui::OverlayLayer& layer, std::string_view label) {
  INFO("menu item " << label);
  d.tree().layoutNow();
  auto* m = dynamic_cast<ui::Menu*>(layer.top());
  REQUIRE(m != nullptr);
  for (size_t i = 0; i < m->items().size(); ++i)
    if (m->items()[i].label.rfind(label, 0) == 0) {
      REQUIRE(m->selectable(static_cast<int32_t>(i)));
      const ui::IRect r = m->itemRect(static_cast<int32_t>(i));
      d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
      d.step();
      return;
    }
  FAIL("no menu item " << label);
}

// Dialogs that answer immediately with preset values (as if the user picked them).
struct ScriptedDialogs final : FileDialogs {
  std::string openPath, savePath, scalaPath, midiPath, midiSuggested, scalaSavePath, scalaSuggested;
  SaveChoice choice = SaveChoice::Discard;
  int opens = 0, saves = 0, asks = 0, scalas = 0, midis = 0, scalaSaves = 0;
  void chooseScalaFileToSave(std::string_view suggested, PathCallback done) override {  // VP.8
    ++scalaSaves;
    scalaSuggested = suggested;
    done(scalaSavePath);
  }
  void chooseMidiFileToSave(std::string_view suggested, PathCallback done) override {  // MF.3
    ++midis;
    midiSuggested = suggested;
    done(midiPath);
  }
  void chooseScalaFile(PathCallback done) override {
    ++scalas;
    done(scalaPath);
  }
  void chooseProjectToOpen(PathCallback done) override {
    ++opens;
    done(openPath);
  }
  void chooseProjectToSave(std::string_view, PathCallback done) override {
    ++saves;
    done(savePath);
  }
  SaveChoice askSaveChanges(std::string_view) override {
    ++asks;
    return choice;
  }
};

// Every toggle at or under `w` whose text is its state says the state it is in: none that is off reads "On". Returns how
// many such toggles there are.
inline int checkOnOffTexts(const ui::Widget& w) {
  int n = 0;
  if (const auto* t = dynamic_cast<const ui::Toggle*>(&w); t != nullptr && (t->shownText() == "On" || t->shownText() == "Off")) {
    ++n;
    CHECK_MESSAGE(t->shownText() == (t->on() ? "On" : "Off"), (w.parent() != nullptr ? w.parent()->name() : std::string()) << "/" << w.name());
  }
  for (size_t i = 0; i < w.childCount(); ++i) n += checkOnOffTexts(w.child(i));
  return n;
}

// A new time of last writing, the content as it is: what is known of the file is asked for again (FileProbes).
inline void touch(const std::string& path) {
  static int step = 0;
  std::filesystem::last_write_time(pathFromUtf8(path), std::filesystem::file_time_type::clock::now() + std::chrono::seconds(++step));
}
inline void touch(const std::vector<std::string>& paths) {
  for (const std::string& p : paths) touch(p);
}

// A fresh empty directory under the system temp directory (removed first if it exists).
inline std::string tempDir(std::string_view name) {
  const std::filesystem::path p = std::filesystem::temp_directory_path() / ("pq_views_" + std::string(name));
  std::error_code ec;
  std::filesystem::remove_all(p, ec);
  std::filesystem::create_directories(p, ec);
  return p.string();
}

// A partial frame as the window loop paints it (src/app commands.cpp, T3.x-fix-paint): the tree once per damage rect,
// each pass clipped to it. Fills `rects` with the frame's damage for FrameDesc::damage and returns their count.
inline uint32_t paintDamage(ui::UiTree& tree, ui::DrawList& dl, const ui::PaintResources& res, double now,
                            ui::ClipRect (&rects)[ui::Damage::kMaxRects]) {
  ui::IRect regions[ui::Damage::kMaxRects];
  int64_t area = 0;
  const uint32_t n = tree.damageRects(regions, area);
  for (uint32_t i = 0; i < n; ++i) rects[i] = {regions[i].x, regions[i].y, regions[i].right(), regions[i].bottom()};
  tree.paint(dl, res, now, std::span<const ui::IRect>(regions, n));
  return n;
}

// The checked-in fixture (tests that compare it with the builder that makes it, and PQ_UPDATE_FIXTURES=1 rewrites).
inline std::string fixtureSourceDir(std::string_view name) {
  return std::string(PQ_TEST_DATA_DIR) + "/views/fixtures/" + std::string(name);
}
// A fresh copy of the fixture in the build tree (the test's working directory, one folder per process: shards run in
// parallel), refreshed at every call, for tests that open it: a save, an autosave or a recording then writes the copy,
// never the checked-in file (M6 review L23: a -Full run left tests/views/fixtures/mixer/project.pqd modified).
inline std::string fixtureDir(std::string_view name) {
  namespace fs = std::filesystem;
  const fs::path from = fs::path(fixtureSourceDir(name));
  if (std::error_code missing; !fs::exists(from, missing)) return fixtureSourceDir(name);  // a test of a missing one
  const fs::path to = fs::current_path() / "fixture_copies" / std::to_string(_getpid()) / fs::path(std::string(name));
  std::error_code ec;
  fs::remove_all(to, ec);
  fs::create_directories(to.parent_path(), ec);
  fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
  REQUIRE_MESSAGE(!ec, "fixture copy " << from.string() << " -> " << to.string() << ": " << ec.message());
  return to.generic_string();
}

// Two MIDI tracks (one inside a group), a clip with notes of several pitch kinds, a changed tempo, signature and loop,
// a locator, view state (fold / height). Every edit through the store (history entries).
inline void buildRichProject(doc::DocumentStore& store) {
  using namespace pq::doc;
  auto run = [&](const ops::EditResult& e) {
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  };
  const ops::Edit t1 = run(ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "Bass"));
  const ops::Edit t2 = run(ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, t1.tracks[0], "Lead"));
  const ops::Edit g = run(ops::groupTracks(*store.current(), store.ids(), std::vector<TrackId>{t2.tracks[0]}, "Group"));
  const ops::Edit c = run(ops::insertEmptyClip(*store.current(), store.ids(), t1.tracks[0], 0, 2 * kTicksPerWhole, "Riff"));
  std::vector<Note> notes(3);
  notes[0].start = 0;
  notes[0].pitch = tuning::PitchId::fromDegree(7, 1);
  notes[1].start = kPpq;
  notes[1].pitch = tuning::PitchId::fromRatio(tuning::Rational(5, 4));
  notes[1].velocity = 64.5f;
  notes[2].start = 3 * kPpq;
  notes[2].pitch = tuning::PitchId::fromCents(-123.25);
  notes[2].chance = 0.5f;
  run(ops::addNotes(*store.current(), store.ids(), c.clips[0], notes));
  std::vector<TempoPoint> tempo{{0, 133.25, TempoCurve::Linear}, {4 * kTicksPerWhole, 90.0, TempoCurve::Step}};
  REQUIRE(store.dispatch(SetTempoMap{tempo}).ok());
  REQUIRE(store.dispatch(SetTimeSignatures{{{0, {6, 8}}, {8, {4, 4}}}}).ok());
  REQUIRE(store.dispatch(SetLoop{{kTicksPerWhole, 3 * kTicksPerWhole, true}}).ok());
  REQUIRE(store.dispatch(AddLocator{{store.ids().locator(), 2 * kTicksPerWhole, "Chorus"}}).ok());
  ops::setFolded(store.view(), g.tracks[0], true);
  store.view().tracks[t1.tracks[0]].height = 77;
}

}  // namespace pq::views::test
