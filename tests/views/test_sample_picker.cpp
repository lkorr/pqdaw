// SP.1: the sample picker (pq/views/browser/sample_picker.h) — Tab in the arrangement, through real window events: Tab
// over a lane opens it at the pointer, typing searches a scanned index on the Searcher's worker (results through the UI
// poster), the arrows audition through the preview port, Enter places the clip on that lane at the pointer's snapped
// time (one undo step) and counts the use; a click places too; Tab with a text field focused does not open it; Most used
// reorders two equally matching samples after one was placed twice; the counts are written to a usage.json in %TEMP%
// (never the user's %LOCALAPPDATA%); Esc stops the audition. Golden: arrangement-sample-picker.

#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/edit_tracks.h"
#include "pq/library/scan.h"
#include "pq/library/usage.h"
#include "pq/media/wav_file.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/overlay.h"
#include "pq/library/tags.h"
#include "../../src/views/src/browser/browser_parts.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/preview_port.h"
#include "pq/views/browser/sample_picker.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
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

void makeWav(const fs::path& p, double seconds, uint32_t rate = 48000) {
  const auto n = static_cast<size_t>(std::llround(seconds * rate));
  std::vector<std::vector<float>> ch(2, std::vector<float>(n, 0.0f));
  for (size_t i = 0; i < n; ++i) ch[0][i] = ch[1][i] = 0.25f * static_cast<float>(std::sin(0.01 * static_cast<double>(i)));
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  REQUIRE(media::writeWav(p, ch, rate).ok());
}

// The app's UI poster: what the workers post runs when the test pumps it (the window loop's user events).
struct QueuePoster {
  std::mutex m;
  std::vector<std::function<void()>> q;
  ViewContext::UiPoster poster() {
    return [this](std::function<void()> f) {
      std::lock_guard<std::mutex> l(m);
      q.push_back(std::move(f));
    };
  }
  int pump() {
    std::vector<std::function<void()>> run;
    {
      std::lock_guard<std::mutex> l(m);
      run.swap(q);
    }
    for (auto& f : run) f();
    return static_cast<int>(run.size());
  }
};

// Two audio tracks over a scanned library in %TEMP%: Drums/Kick Deep.wav, Drums/Kick Tight.wav, Drums/Snare.wav,
// Loops/Break.wav, and a text file the index leaves out.
struct Fixture {
  QueuePoster qp;
  FakeTransport port;
  ViewContext ctx{port};
  FakePreviewPort preview;
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  fs::path dir;
  std::shared_ptr<const library::Index> index;
  doc::TrackId drums, other;

  explicit Fixture(std::string_view name) {
    dir = fs::path(views::test::tempDir(std::string("picker_") + std::string(name)));
    const fs::path lib = dir / "lib";
    makeWav(lib / "Drums" / "Kick Deep.wav", 0.5);
    makeWav(lib / "Drums" / "Kick Tight.wav", 0.25);
    makeWav(lib / "Drums" / "Snare.wav", 0.3);
    makeWav(lib / "Loops" / "Break.wav", 2.0);
    library::ScanRequest req;
    req.places = {{u8(lib), library::PlaceKind::Folder, "Lib"}};
    library::DiskSource disk;
    index = library::rebuild(nullptr, req, disk, {}).index;
    REQUIRE(index != nullptr);
    REQUIRE(index->entryCount() == 4);
    ctx.setUiPoster(qp.poster());
    ctx.library().setPreview(&preview);
    ctx.library().setIndex(index);
    doc::DocumentStore& st = ctx.store();
    auto run = [&](const doc::ops::EditResult& e) {
      REQUIRE(e.ok());
      REQUIRE(st.dispatch(e->command).ok());
      return *e;
    };
    drums = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Drums")).tracks[0];
    other = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, drums, "Other")).tracks[0];
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    arr->setTimeView(0.0, 200.0 / static_cast<double>(kBar));
    d.tree().layoutNow();
    d.step();
  }
  ~Fixture() {
    d.tree().setRoot(std::make_unique<Widget>());
    qp.pump();  // late posts find no owner
    ctx.setUiPoster({});
  }

  size_t history() const { return ctx.store().history().cursor(); }
  int32_t rowOf(doc::TrackId id) const {
    const auto rows = arr->rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (rows[i].id == id) return static_cast<int32_t>(i);
    return -1;
  }
  // A point in the lane of `id` at tick t.
  Vec2 at(doc::TrackId id, Ticks t) {
    d.tree().layoutNow();
    const IRect r = arr->rowLaneRect(rowOf(id));
    return {arr->xOfTick(static_cast<double>(t)) + 1.0f, static_cast<float>(r.y + r.h / 2)};
  }
  const doc::Track& track(doc::TrackId id) const {
    const doc::Track* t = doc::findTrackPtr(*ctx.doc(), id);
    REQUIRE(t != nullptr);
    return *t;
  }
  SamplePicker* picker() const { return dynamic_cast<SamplePicker*>(shell->overlay().top()); }
  uint32_t entry(std::string_view name) const {
    for (uint32_t e = 0; e < index->entryCount(); ++e)
      if (index->name(e) == name) return e;
    FAIL("no entry " << name);
    return 0;
  }
  // The window loop until `done`: the worker's posts run as the app's user events would (never a blocking wait on the
  // search from the UI side).
  bool pumpUntil(const std::function<bool()>& done) {
    const auto t0 = std::chrono::steady_clock::now();
    while (!done()) {
      qp.pump();
      d.step();
      if (done()) break;
      if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(10)) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
  }
  std::vector<std::string> names() const {
    std::vector<std::string> v;
    if (const SamplePicker* p = picker())
      for (int32_t i = 0; i < static_cast<int32_t>(p->rows().size()); ++i) v.push_back(p->rowName(i));
    return v;
  }
  // BR17.D: the sample rows only (the tree's folders left out).
  std::vector<std::string> samples() const {
    std::vector<std::string> v;
    if (const SamplePicker* p = picker())
      for (int32_t i = 0; i < static_cast<int32_t>(p->rows().size()); ++i)
        if (!p->rows()[static_cast<size_t>(i)].dir) v.push_back(p->rowName(i));
    return v;
  }
  int32_t rowNamed(std::string_view n) const {
    if (const SamplePicker* p = picker())
      for (int32_t i = 0; i < static_cast<int32_t>(p->rows().size()); ++i)
        if (p->rowName(i) == n) return i;
    return -1;
  }
  // BR17.D: a real click on a folder row of the tree (it opens / closes).
  void clickFolder(std::string_view n) {
    SamplePicker* p = picker();
    REQUIRE(p != nullptr);
    d.tree().layoutNow();
    const int32_t r = rowNamed(n);
    REQUIRE_MESSAGE(r >= 0, n);
    REQUIRE(p->rows()[static_cast<size_t>(r)].dir);
    const IRect rr = p->rowRect(r);
    d.click({static_cast<float>(rr.x + rr.w / 3), static_cast<float>(rr.y + rr.h / 2)});
    d.step();
  }
  // A real click in a lane: the arrangement has the keyboard (and the insert marker moves there).
  void focusArrangement(doc::TrackId id, Ticks t) {
    d.click(at(id, t));
    d.step();
    REQUIRE(d.tree().focus() != nullptr);
    REQUIRE_FALSE(d.tree().focus()->acceptsTextInput());
  }
  // Tab at `p`, typed text, and the rows the search delivered for it.
  SamplePicker* openAndType(Vec2 p, std::string_view text) {
    d.move(p);
    REQUIRE(d.press("Tab") == KeyResult::Widget);
    d.step();
    SamplePicker* m = picker();
    REQUIRE(m != nullptr);
    if (!text.empty()) REQUIRE(d.type(text));
    const uint64_t asked = m->searches();
    REQUIRE(pumpUntil([&] {
      if (picker() == nullptr) return true;
      // Delivered: the rows are of the newest query.
      return m->searches() == asked && !m->rows().empty() && m->query() == std::string(text) && delivered(*m, text);
    }));
    return m;
  }
  static bool delivered(const SamplePicker& m, std::string_view text) { return !m.rows().empty() && m.shownQuery() == text; }
  // SP.4: a searched tree shows its folders closed: a real click on one.
  SamplePicker* openAndType(Vec2 p, std::string_view text, std::string_view folder) {
    SamplePicker* m = openAndType(p, text);
    clickFolder(folder);
    return m;
  }
};

}  // namespace

TEST_CASE("sample picker: Tab over a lane, type, arrow (audition), Enter — the clip is on that lane at the pointer's time, one undo step") {
  Fixture f("place");
  f.focusArrangement(f.other, 0);
  const Vec2 p = f.at(f.drums, 2 * kBar);
  f.d.move(p);
  REQUIRE(f.d.press("Tab") == KeyResult::Widget);
  f.d.step();
  SamplePicker* m = f.picker();
  REQUIRE(m != nullptr);
  CHECK(f.d.tree().focus() == m);
  // Beside the pointer as the node menu is (its top-left kPointerGap right of and below it, or left of it), in the window.
  const IRect r = m->rect();
  const float g = SamplePicker::kPointerGap;
  CHECK(SamplePicker::kPointerGap == circuit::NodeMenu::kPointerGap);
  CHECK((std::abs(static_cast<float>(r.x) - (p.x + g)) <= 1.0f || std::abs(static_cast<float>(r.right()) - (p.x - g)) <= 1.0f));
  CHECK((std::abs(static_cast<float>(r.y) - (p.y + g)) <= 1.0f || r.bottom() == 800));
  CHECK(r.right() <= 1280);
  // BR17.D: no text: the place's folder tree (closed folders), delivered by the worker through the poster — the
  // submit itself returned at once.
  REQUIRE(f.pumpUntil([&] { return m->rows().size() == 2; }));
  CHECK(f.names() == std::vector<std::string>{"Drums", "Loops"});
  CHECK(m->treeShown());
  // Typing goes straight in (no click on the field). SP.4: the tree stays, narrowed to the folder with the kicks; Enter
  // opens it (nothing is placed).
  REQUIRE(f.d.type("kick"));
  CHECK(m->query() == "kick");
  REQUIRE(f.pumpUntil([&] { return f.names() == std::vector<std::string>{"Drums"}; }));
  CHECK(m->treeShown());
  CHECK(m->highlighted() == 0);
  CHECK(f.d.press("Return") == KeyResult::Widget);
  REQUIRE(f.picker() == m);
  CHECK(f.names() == std::vector<std::string>{"Drums", "Kick Deep.wav", "Kick Tight.wav"});
  CHECK(m->highlighted() == 0);
  CHECK(f.preview.played.empty());  // a result arriving is not an audition
  // Down: the preview port loads and plays the kick (the browser's preview: on by default).
  CHECK(f.d.press("Down") == KeyResult::Widget);
  REQUIRE(f.preview.played.size() == 1);
  CHECK(f.preview.played[0].path == f.index->path(f.entry("Kick Deep.wav")));
  f.preview.selected.clear();
  f.preview.played.clear();
  CHECK(f.d.press("Down") == KeyResult::Widget);
  CHECK(m->highlighted() == 2);
  REQUIRE(f.preview.selected.size() == 1);
  REQUIRE(f.preview.played.size() == 1);
  CHECK(f.preview.selected[0] == f.index->path(f.entry("Kick Tight.wav")));
  CHECK(f.preview.played[0].path == f.index->path(f.entry("Kick Tight.wav")));
  CHECK(f.preview.volumeDb == doctest::Approx(-6.0f));
  CHECK(f.d.press("Up") == KeyResult::Widget);
  REQUIRE(f.preview.played.size() == 2);
  CHECK(f.preview.played[1].path == f.index->path(f.entry("Kick Deep.wav")));
  CHECK(f.d.press("Down") == KeyResult::Widget);
  CHECK(f.d.press("Down") == KeyResult::Widget);  // the last row stays (no wrap, no second play of it)
  CHECK(f.preview.played.size() == 3);
  // Enter: placed on the lane under the pointer at its snapped time, one undo step; the picker is gone, the audition off.
  const doc::Snapshot before = f.ctx.doc();
  const size_t h0 = f.history();
  CHECK(f.d.press("Return") == KeyResult::Widget);
  f.d.step();
  CHECK(f.picker() == nullptr);
  CHECK_FALSE(f.preview.isPlaying);
  CHECK(f.preview.stops == 1);
  CHECK(f.history() == h0 + 1);
  const doc::Track& t = f.track(f.drums);
  REQUIRE(t.clips.size() == 1);
  REQUIRE(t.clips[0].audio != nullptr);
  CHECK(t.clips[0].audio->start == 2 * kBar);
  CHECK(t.clips[0].audio->name == "Kick Tight");
  CHECK(f.track(f.other).clips.empty());
  CHECK(f.arr->selection().clips.size() == 1);  // selected, as a dropped clip is
  // The keyboard is the arrangement's again: Tab opens the picker anew.
  f.d.step();
  REQUIRE(f.d.tree().focus() != nullptr);
  CHECK_FALSE(f.d.tree().focus()->acceptsTextInput());
  // The use is counted where the placement happened.
  CHECK(f.ctx.library().usage().countOf(*f.index, f.entry("Kick Tight.wav")) == 1);
  CHECK(f.ctx.library().usage().countOf(*f.index, f.entry("Kick Deep.wav")) == 0);
  // One undo step takes the clip back (the count stays: undo does not decrement).
  REQUIRE(f.ctx.undo());
  CHECK(f.ctx.doc() == before);
  CHECK(f.ctx.library().usage().countOf(*f.index, f.entry("Kick Tight.wav")) == 1);
}

TEST_CASE("sample picker: a double-click on a row places it (SP.2: a click auditions); Esc closes without an edit and stops "
          "the audition; hovering only highlights") {
  Fixture f("click");
  f.focusArrangement(f.other, 0);
  SamplePicker* m = f.openAndType(f.at(f.other, 3 * kBar), "snare");
  REQUIRE(f.names() == std::vector<std::string>{"Drums", "Snare.wav"});  // SP.4: a single match: its folder is open
  CHECK(m->highlighted() == 1);
  const size_t h0 = f.history();
  // Hovering a row moves the highlight there (BR.X: without playing it); an arrow plays; Esc closes: no edit, the
  // preview stopped.
  f.d.press("Backspace");
  f.d.press("Backspace");
  f.d.press("Backspace");
  f.d.press("Backspace");
  f.d.press("Backspace");
  REQUIRE(f.pumpUntil([&] { return Fixture::delivered(*m, ""); }));  // BR17.D: the tree (Drums, Loops)
  f.clickFolder("Drums");
  REQUIRE(f.names() == std::vector<std::string>{"Drums", "Kick Deep.wav", "Kick Tight.wav", "Snare.wav", "Loops"});
  f.d.tree().layoutNow();
  const IRect r2 = m->rowRect(3);
  REQUIRE_FALSE(r2.empty());
  const size_t played0 = f.preview.played.size();
  f.d.move({static_cast<float>(r2.x + r2.w / 3), static_cast<float>(r2.y + r2.h / 2)});
  CHECK(m->highlighted() == 3);
  CHECK(f.preview.played.size() == played0);
  f.d.press("Up");
  f.d.press("Down");
  CHECK(m->highlighted() == 3);
  REQUIRE(f.preview.played.size() == played0 + 2);
  CHECK(f.preview.played.back().path == f.index->path(f.entry("Snare.wav")));
  CHECK(f.preview.isPlaying);
  CHECK(f.d.press("Escape") == KeyResult::Widget);
  f.d.step();
  CHECK(f.picker() == nullptr);
  CHECK(f.history() == h0);
  CHECK_FALSE(f.preview.isPlaying);
  CHECK(f.ctx.library().usage().empty());
  // With the browser's preview switched off the arrows only load the head (as the browser's selection does).
  f.ctx.library().setPreviewOn(false);
  m = f.openAndType(f.at(f.other, 3 * kBar), "kick", "Drums");
  const size_t played = f.preview.played.size(), selected = f.preview.selected.size();
  f.d.press("Down");
  CHECK(f.preview.played.size() == played);
  CHECK(f.preview.selected.size() == selected + 1);
  f.ctx.library().setPreviewOn(true);
  // SP.2: a double-click on a row: placed on the lane the picker was opened over, at that time.
  f.d.tree().layoutNow();
  const IRect r0 = m->rowRect(1);
  f.d.doubleClick({static_cast<float>(r0.x + r0.w / 3), static_cast<float>(r0.y + r0.h / 2)});
  f.d.step();
  f.d.step();  // (the closed picker is destroyed here: nothing of it is used again)
  CHECK(f.picker() == nullptr);
  CHECK(f.history() == h0 + 1);
  const doc::Track& t = f.track(f.other);
  REQUIRE(t.clips.size() == 1);
  REQUIRE(t.clips[0].audio != nullptr);
  CHECK(t.clips[0].audio->start == 3 * kBar);
  CHECK(t.clips[0].audio->name == "Kick Deep");
}

TEST_CASE("sample picker: opened away from the lanes it places on the selected track at the insert marker (the browser's Enter)") {
  Fixture f("marker");
  f.focusArrangement(f.other, 0);
  f.ctx.setSelectedTrack(f.other);
  f.ctx.setStartMarker(5 * kBar);
  // The pointer over the track headers (the arrangement, not a lane).
  f.d.tree().layoutNow();
  TrackHeader* h = f.arr->header(f.drums);
  REQUIRE(h != nullptr);
  const IRect hr = h->titleRect();
  SamplePicker* m = f.openAndType({static_cast<float>(hr.x + hr.w / 2), static_cast<float>(hr.y + hr.h / 2)}, "break");
  REQUIRE(f.samples() == std::vector<std::string>{"Break.wav"});
  CHECK(m->highlighted() == 1);  // (type, Enter: a single match is right there)
  const size_t h0 = f.history();
  f.d.press("Return");
  f.d.step();
  CHECK(f.history() == h0 + 1);
  CHECK(f.track(f.drums).clips.empty());
  const doc::Track& t = f.track(f.other);
  REQUIRE(t.clips.size() == 1);
  CHECK(t.clips[0].audio->start == 5 * kBar);
  CHECK(t.clips[0].audio->name == "Break");
}

TEST_CASE("sample picker: Tab with a text field focused does not open it (the field keeps Tab: the focus moves)") {
  Fixture f("textfield");
  f.focusArrangement(f.other, 0);
  // A track's rename field: a text field inside the arrangement (its ancestors see the key first).
  TrackHeader* h = f.arr->header(f.drums);
  REQUIRE(h != nullptr);
  h->beginRename();
  f.d.step();
  REQUIRE(h->renaming());
  REQUIRE(f.d.tree().focus() == h->renameField());
  f.d.move(f.at(f.drums, kBar));
  CHECK(f.d.press("Tab") == KeyResult::Focus);
  f.d.step();
  CHECK(f.picker() == nullptr);
  CHECK(f.shell->overlay().openCount() == 0);
  // Shift+Tab is not the picker's either (a global view toggle).
  f.focusArrangement(f.other, 0);
  CHECK(f.d.press("Shift+Tab") != KeyResult::Widget);
  f.d.step();
  CHECK(f.picker() == nullptr);
}

TEST_CASE("sample picker: Most used puts the sample placed twice before an equal match; the choice is a view preference") {
  Fixture f("mostused");
  f.focusArrangement(f.other, 0);
  CHECK(f.ctx.viewPrefs().samplePickerSort == SampleSort::Relevance);
  // Relevance: "kick" matches both kicks alike; the shorter name first, then index order: Kick Deep, Kick Tight.
  SamplePicker* m = f.openAndType(f.at(f.drums, 0), "kick", "Drums");
  REQUIRE(f.samples() == std::vector<std::string>{"Kick Deep.wav", "Kick Tight.wav"});
  // Place Kick Tight twice (through the picker: Down, Down, Enter).
  f.d.press("Down");
  f.d.press("Down");
  f.d.press("Return");
  f.d.step();
  m = f.openAndType(f.at(f.drums, 2 * kBar), "kick", "Drums");
  f.d.press("Down");
  f.d.press("Down");
  f.d.press("Return");
  f.d.step();
  CHECK(f.track(f.drums).clips.size() == 2);
  CHECK(f.ctx.library().usage().countOf(*f.index, f.entry("Kick Tight.wav")) == 2);
  // Relevance still lists them as the search does; the row says how often it was used.
  m = f.openAndType(f.at(f.drums, 4 * kBar), "kick", "Drums");
  CHECK(f.samples() == std::vector<std::string>{"Kick Deep.wav", "Kick Tight.wav"});
  CHECK(m->rows()[2].uses == 2);
  CHECK(m->rowDetail(2).find("used 2\xC3\x97") != std::string::npos);
  // Most used (a click on the header's choice): the used one first; no new search for it.
  std::vector<ViewPrefs> saved;
  f.ctx.setViewPrefsListener([&](const ViewPrefs& p) { saved.push_back(p); });
  const uint64_t searches = m->searches();
  f.d.tree().layoutNow();
  const IRect sr = m->sortRect(SampleSort::MostUsed);
  f.d.click({static_cast<float>(sr.x + sr.w / 2), static_cast<float>(sr.y + sr.h / 2)});
  CHECK(f.picker() == m);  // (a press inside the picker does not dismiss it)
  CHECK(m->sort() == SampleSort::MostUsed);
  CHECK(f.samples() == std::vector<std::string>{"Kick Tight.wav", "Kick Deep.wav"});
  CHECK(m->searches() == searches);
  CHECK(f.ctx.viewPrefs().samplePickerSort == SampleSort::MostUsed);
  REQUIRE(saved.size() == 1);  // the app saves it (user settings)
  CHECK(saved[0].samplePickerSort == SampleSort::MostUsed);
  // A click on Relevance switches back (BR17.D: Tab closes the picker now; the order is the pill's).
  const IRect rr = m->sortRect(SampleSort::Relevance);
  f.d.click({static_cast<float>(rr.x + rr.w / 2), static_cast<float>(rr.y + rr.h / 2)});
  CHECK(m->sort() == SampleSort::Relevance);
  CHECK(f.samples() == std::vector<std::string>{"Kick Deep.wav", "Kick Tight.wav"});
  f.d.click({static_cast<float>(sr.x + sr.w / 2), static_cast<float>(sr.y + sr.h / 2)});
  CHECK(m->sort() == SampleSort::MostUsed);
  f.d.press("Escape");
  f.d.step();
  // The next picker opens in the chosen order. With no text it is the tree (BR17.D), the use count on its row.
  m = f.openAndType(f.at(f.drums, 6 * kBar), "");
  CHECK(m->sort() == SampleSort::MostUsed);
  f.clickFolder("Drums");
  REQUIRE(f.rowNamed("Kick Tight.wav") >= 0);
  CHECK(m->rows()[static_cast<size_t>(f.rowNamed("Kick Tight.wav"))].uses == 2);
  REQUIRE(f.d.type("kick"));
  REQUIRE(f.pumpUntil([&] { return Fixture::delivered(*m, "kick"); }));
  f.clickFolder("Drums");  // (what is open in the unsearched tree does not count for a search)
  CHECK(f.samples() == std::vector<std::string>{"Kick Tight.wav", "Kick Deep.wav"});
  f.d.press("Escape");
  f.d.step();
  f.ctx.setViewPrefsListener({});
}

TEST_CASE("sample picker: use counts are counted by every placement route and written to usage.json off the UI thread") {
  Fixture f("usagefile");
  const fs::path file = f.dir / "data" / "usage.json";  // (%TEMP%: a test never names the user's %LOCALAPPDATA%)
  REQUIRE(f.ctx.library().setUsageFile(file).ok());
  f.focusArrangement(f.other, 0);
  // 1. The picker.
  (void)f.openAndType(f.at(f.drums, 0), "snare");
  f.d.press("Return");
  f.d.step();
  // 2. A file dropped on a lane (the drag-and-drop route).
  const std::string snare = f.index->path(f.entry("Snare.wav")), brk = f.index->path(f.entry("Break.wav"));
  DragPayload p;
  p.kind = DragKind::Files;
  p.paths = {brk};
  const Vec2 pos = f.at(f.other, 4 * kBar);
  f.d.tree().dragEnter(p, {pos.x, pos.y - 3.0f}, 0);
  (void)f.d.tree().dragMove(pos, 0);
  CHECK(f.d.tree().dragDrop(pos, 0) == DropEffect::Copy);
  REQUIRE(f.pumpUntil([&] { return f.track(f.other).clips.size() == 1; }));  // (with a poster the drop commits when probed)
  // 3. The shared keyboard route (placeSample: the browser's Enter).
  f.ctx.setSelectedTrack(f.other);
  f.ctx.setStartMarker(8 * kBar);
  REQUIRE(placeSample(f.ctx, snare).ok());
  const library::UsageStore& usage = f.ctx.library().usage();
  CHECK(usage.countOf(*f.index, f.entry("Snare.wav")) == 2);
  CHECK(usage.countOf(*f.index, f.entry("Break.wav")) == 1);
  CHECK(usage.countOf(*f.index, f.entry("Kick Deep.wav")) == 0);
  // The file is written by the saver's thread (debounced): flushed here, it holds the counts under the files' IDs.
  f.ctx.library().flushUsage();
  REQUIRE(fs::exists(file));
  library::UsageStore loaded(file);
  REQUIRE(loaded.load());
  CHECK(loaded.countOf(*f.index, f.entry("Snare.wav")) == 2);
  CHECK(loaded.countOf(*f.index, f.entry("Break.wav")) == 1);
  CHECK(loaded.items().size() == 2);
  // A new session's library (the file loaded): the picker's rows carry the counts (BR17.D: the tree, both folders open).
  REQUIRE(f.ctx.library().setUsageFile(file).ok());
  SamplePicker* m = f.openAndType(f.at(f.drums, 10 * kBar), "");
  f.clickFolder("Drums");
  f.clickFolder("Loops");
  REQUIRE(f.rowNamed("Snare.wav") >= 0);
  REQUIRE(f.rowNamed("Break.wav") >= 0);
  CHECK(m->rows()[static_cast<size_t>(f.rowNamed("Snare.wav"))].uses == 2);
  CHECK(m->rows()[static_cast<size_t>(f.rowNamed("Break.wav"))].uses == 1);
  CHECK(m->rows()[static_cast<size_t>(f.rowNamed("Kick Deep.wav"))].uses == 0);
  f.d.press("Escape");
  f.d.step();
}

TEST_CASE("sample picker: opening it and a keystroke never search on the UI thread; idle, it draws no frames") {
  Fixture f("idle");
  f.focusArrangement(f.other, 0);
  SamplePicker* m = f.openAndType(f.at(f.drums, kBar), "k");
  REQUIRE(m != nullptr);
  // Past the open animation, with its results in: nothing repaints.
  f.d.advance(0.5);
  f.qp.pump();
  f.d.advance(0.1);
  const uint64_t frames = f.d.framesDrawn();
  f.d.advance(2.0);
  CHECK(f.d.framesDrawn() == frames);
  CHECK(m->openProgress() == 1.0f);
  // A keystroke submits (the ticket moves) and returns with the old rows still shown; the new rows come by the poster.
  const std::vector<std::string> before = f.names();
  const uint64_t asked = m->searches();
  REQUIRE(f.d.type("i"));
  CHECK(m->searches() == asked + 1);
  CHECK(m->query() == "ki");
  CHECK(f.names() == before);  // not applied synchronously
  REQUIRE(f.pumpUntil([&] { return Fixture::delivered(*m, "ki"); }));
  CHECK(f.names() == std::vector<std::string>{"Drums"});
  f.d.press("Escape");
  f.d.step();
}

TEST_CASE("render: arrangement-sample-picker (Tab in the arrangement: BR17.D, the sidebar and the place's folder tree) matches the golden image") {
  const char* name = "arrangement-sample-picker";
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(name, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(name, views::test::fixtureDir("audio"), w, h, {}, o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(name) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &d));
  MESSAGE(std::string(name) << ": " << pq::ui::test::describe(d));
}

TEST_CASE("BR.X sample picker: hover never auditions; after the arrows a nudge of the mouse keeps their highlight, a real move takes it") {
  Fixture f("hover");
  f.focusArrangement(f.other, 0);
  SamplePicker* m = f.openAndType(f.at(f.other, 3 * kBar), "");
  f.clickFolder("Drums");  // BR17.D: Drums, Kick Deep, Kick Tight, Snare, Loops
  REQUIRE(m->rows().size() == 5);
  f.d.tree().layoutNow();
  const IRect r1 = m->rowRect(1), r3 = m->rowRect(3);
  const size_t played0 = f.preview.played.size();
  // A sweep across every row: highlighted on the way, nothing played.
  for (int32_t i = 0; i < 5; ++i) {
    const IRect r = m->rowRect(i);
    f.d.move({static_cast<float>(r.x + r.w / 3), static_cast<float>(r.y + r.h / 2)});
    CHECK(m->highlighted() == i);
  }
  CHECK(f.preview.played.size() == played0);
  // The pointer rests on row 1 (a sample); the arrows go to row 3 and play each sample on the way.
  const Vec2 rest{static_cast<float>(r1.x + r1.w / 3), static_cast<float>(r1.y + r1.h / 2)};
  f.d.move(rest);
  REQUIRE(m->highlighted() == 1);
  f.d.press("Down");
  f.d.press("Down");
  CHECK(m->highlighted() == 3);
  CHECK(f.preview.played.size() == played0 + 2);
  // A nudge (2 px): the keyboard's row stays, nothing plays again.
  f.d.move({rest.x + 2.0f, rest.y + 1.0f});
  CHECK(m->highlighted() == 3);
  CHECK(f.preview.played.size() == played0 + 2);
  // A real move: hover takes over (no audition).
  f.d.move({static_cast<float>(r3.x + r3.w / 3), static_cast<float>(r1.y + r1.h / 2) - 12.0f});
  f.d.move(rest);
  CHECK(m->highlighted() == 1);
  CHECK(f.preview.played.size() == played0 + 2);
  f.d.press("Escape");
}

TEST_CASE("BR.X sample picker: the panic chord and the F-keys pass through; the pill with no text; BR17.D: Tab closes it, "
          "held Tab does not") {
  Fixture f("keys");
  f.focusArrangement(f.other, 0);
  SamplePicker* m = f.openAndType(f.at(f.other, 3 * kBar), "");
  // What a focused text field lets through is not kept from the app's bindings (the panic; F12, which the app's window
  // loop takes before the tree anyway; Ctrl+S goes the same way, not pressed here: no save in a test).
  for (const char* chord : {"F12", "Ctrl+Shift+Space"}) {
    CAPTURE(chord);
    CHECK(f.d.press(chord) != KeyResult::Widget);
    CHECK(f.picker() == m);
  }
  CHECK(f.d.press("Ctrl+A") == KeyResult::Widget);  // (the field's own: kept)
  // No text: the pill is inert (quiet: the tree has no order to choose); a click does not change it.
  f.ctx.setViewPrefs([&] { ViewPrefs p = f.ctx.viewPrefs(); p.samplePickerSort = SampleSort::Relevance; return p; }());
  CHECK(m->shownSort() == SampleSort::MostUsed);
  f.d.tree().layoutNow();
  const IRect sr = m->sortRect(SampleSort::MostUsed);
  f.d.click({static_cast<float>(sr.x + sr.w / 2), static_cast<float>(sr.y + sr.h / 2)});
  CHECK(m->sort() == SampleSort::Relevance);
  CHECK(f.picker() == m);
  // With text: a click switches.
  REQUIRE(f.d.type("k"));
  REQUIRE(f.pumpUntil([&] { return Fixture::delivered(*m, "k") && m->query() == "k"; }));
  CHECK(m->shownSort() == SampleSort::Relevance);
  f.d.click({static_cast<float>(sr.x + sr.w / 2), static_cast<float>(sr.y + sr.h / 2)});
  CHECK(m->sort() == SampleSort::MostUsed);
  // BR17.D (ticket 2026-12-17_18-34-22): Tab closes the picker, with or without text — but not its auto-repeat (the
  // Tab that opened it, held).
  for (int i = 0; i < 5; ++i) (void)f.d.keyDown(key::kTab, mod::kNone, true);
  CHECK(f.picker() == m);
  CHECK(f.d.press("Tab") == KeyResult::Widget);
  f.d.step();
  CHECK(f.picker() == nullptr);
  f.d.tree().setFocus(f.arr);
  (void)f.openAndType(f.at(f.other, 3 * kBar), "");
  CHECK(f.d.press("Tab") == KeyResult::Widget);
  f.d.step();
  CHECK(f.picker() == nullptr);
}

TEST_CASE("BR.X sample picker: a new index from the indexer keeps the highlighted sample and the scroll") {
  Fixture f("reindex");
  f.focusArrangement(f.other, 0);
  SamplePicker* m = f.openAndType(f.at(f.other, 3 * kBar), "k", "Drums");
  REQUIRE(m->rows().size() == 4);  // Drums, its two kicks, Loops (the Break)
  f.d.press("Down");
  f.d.press("Down");
  const int32_t hi = m->highlighted();
  const std::string name = m->rowName(hi);
  REQUIRE_FALSE(name.empty());
  // A background scan publishes a new index (one more file): the same query runs again over it.
  makeWav(f.dir / "lib" / "Drums" / "Kick Another.wav", 0.2);
  library::ScanRequest req;
  req.places = {{u8(f.dir / "lib"), library::PlaceKind::Folder, "Lib"}};
  library::DiskSource disk;
  auto idx = library::rebuild(nullptr, req, disk, {}).index;
  REQUIRE(idx != nullptr);
  REQUIRE(idx->entryCount() == 5);
  f.ctx.library().setIndex(idx);
  REQUIRE(f.pumpUntil([&] { return m->index() == idx; }));
  CHECK(m->rowName(m->highlighted()) == name);  // the same sample, wherever its row is now
  CHECK(f.samples().size() == 3);  // (its folder still open)
  f.d.press("Escape");
}

TEST_CASE("BR.X sample picker: Tab with the pointer outside the arrangement places on the selected track at the insert marker; the help says so") {
  Fixture f("outside");
  f.focusArrangement(f.drums, 0);
  f.ctx.setSelectedTrack(f.other);
  f.ctx.setStartMarker(6 * kBar);
  // The pointer over a lane: the help names the lane.
  {
    SamplePicker* m = f.openAndType(f.at(f.drums, 2 * kBar), "");
    CHECK(std::string(m->info().body).find("lane under the pointer") != std::string::npos);
    f.d.press("Escape");
    f.d.step();
    f.d.tree().setFocus(f.arr);  // (the keyboard back on the arrangement, as before the Tab)
  }
  // The pointer outside the arrangement (over the window's top edge): the panel opens, Enter places at the marker.
  f.d.move({3.0f, 3.0f});
  REQUIRE(f.d.press("Tab") == KeyResult::Widget);
  f.d.step();
  SamplePicker* m = f.picker();
  REQUIRE(m != nullptr);
  CHECK(std::string(m->info().body).find("selected track at the insert marker") != std::string::npos);
  REQUIRE(f.d.type("break"));
  REQUIRE(f.pumpUntil([&] { return m->query() == "break" && f.samples().size() == 1 && Fixture::delivered(*m, "break"); }));
  const size_t h0 = f.history();
  f.d.press("Return");
  f.d.step();
  CHECK(f.history() == h0 + 1);
  CHECK(f.track(f.drums).clips.empty());
  const doc::Track& t = f.track(f.other);
  REQUIRE(t.clips.size() == 1);
  CHECK(t.clips[0].audio->start == 6 * kBar);
}

// ---- SP.2: a sidebar on Tab -------------------------------------------------------------------------------------------

TEST_CASE("sample picker (SP.2, real dispatch): a click plays a row whatever the preview switch, again stops it; the "
          "strip shows its waveform and scrubs; nothing is placed") {
  Fixture f("audition");
  f.focusArrangement(f.other, 0);
  SamplePicker* m = f.openAndType(f.at(f.other, 3 * kBar), "");
  f.clickFolder("Drums");  // BR17.D: Drums, Kick Deep, Kick Tight, Snare, Loops
  REQUIRE(m->rows().size() == 5);
  f.ctx.library().setPreviewOn(false);  // the switch off: the keys only load, a click still plays
  const size_t h0 = f.history(), played0 = f.preview.played.size();
  f.d.tree().layoutNow();
  const IRect r1 = m->rowRect(1);
  const Vec2 p1{static_cast<float>(r1.x + r1.w / 3), static_cast<float>(r1.y + r1.h / 2)};
  f.d.click(p1);
  f.d.step();
  REQUIRE(f.picker() == m);  // still open
  CHECK(f.history() == h0);   // nothing placed
  REQUIRE(f.preview.played.size() == played0 + 1);
  CHECK(f.preview.played.back().path == f.index->path(m->rows()[1].entry));
  CHECK(f.preview.isPlaying);
  CHECK(m->highlighted() == 1);
  CHECK(m->auditioned() == 1);
  // The strip: the waveform of that sample arrives (its loader posts through the UI poster).
  REQUIRE(f.pumpUntil([&] { return m->previewOverview() != nullptr; }));
  CHECK(m->previewLength() > 0.0);
  const IRect wave = m->strip().find("waveform")->rect();
  REQUIRE_FALSE(wave.empty());
  CHECK(wave.y >= m->listRectForTests().bottom());  // below the list
  f.d.click({static_cast<float>(wave.x + wave.w / 2), static_cast<float>(wave.y + wave.h / 2)});
  REQUIRE_FALSE(f.preview.scrubs.empty());
  CHECK(f.preview.scrubs.back() == doctest::Approx(m->previewLength() * 0.5).epsilon(0.05));
  // The playing row again: stops.
  const int stops0 = f.preview.stops;
  f.d.click(p1);
  f.d.step();
  CHECK(f.preview.stops == stops0 + 1);
  CHECK_FALSE(f.preview.isPlaying);
  // Another row: plays that one.
  const IRect r2 = m->rowRect(2);
  f.d.click({static_cast<float>(r2.x + r2.w / 3), static_cast<float>(r2.y + r2.h / 2)});
  CHECK(f.preview.played.back().path == f.index->path(m->rows()[2].entry));
  CHECK(f.history() == h0);
  f.ctx.library().setPreviewOn(true);
  CHECK(f.d.press("Escape") == KeyResult::Widget);
  f.d.step();
  CHECK_FALSE(f.preview.isPlaying);
}

TEST_CASE("sample picker (SP.2, real dispatch): the right / bottom edges resize it (remembered); a long name is shortened in "
          "the middle and whole in the tooltip; a row dragged onto a lane places it") {
  Fixture f("resize");
  makeWav(f.dir / "lib" / "Loops" / "An Extremely Long Sample Name For A Field Recording Of Heavy Rain On A Corrugated Tin Roof In The Middle Of A Stormy Night Take 7.wav", 0.2);
  {
    library::ScanRequest req;
    req.places = {{u8(f.dir / "lib"), library::PlaceKind::Folder, "Lib"}};
    library::DiskSource disk;
    f.index = library::rebuild(nullptr, req, disk, {}).index;
    f.ctx.library().setIndex(f.index);
  }
  f.focusArrangement(f.other, 0);
  SamplePicker* m = f.openAndType(f.at(f.other, 3 * kBar), "rain");
  REQUIRE(m->rows().size() == 2);  // Loops, the sample
  f.d.step();
  f.d.tree().layoutNow();
  (void)f.d.render();  // a paint: the name is measured against its row
  CHECK(m->nameCut(1));
  // The tooltip: the whole name, when the pointer is on the row.
  const IRect r0 = m->rowRect(1);
  f.d.move({static_cast<float>(r0.x + r0.w / 2), static_cast<float>(r0.y + r0.h / 2)});
  CHECK(std::string(m->tooltip()).find("Stormy Night Take 7") != std::string::npos);
  // The right edge dragged 400 px wider: the whole name fits; the width remembered.
  const IRect r = m->rect();
  const float w0 = m->logicalWidth();
  f.d.drag({static_cast<float>(r.right() - 2), static_cast<float>(r.y + r.h / 2)}, {static_cast<float>(r.right() + 398), static_cast<float>(r.y + r.h / 2)}, 6);
  f.d.step();
  f.d.tree().layoutNow();
  CHECK(m->logicalWidth() == doctest::Approx(w0 + 400.0f).epsilon(0.01));
  CHECK(m->rect().w > r.w + 300);
  CHECK(f.ctx.viewPrefs().samplePickerWidth == doctest::Approx(m->logicalWidth()));
  (void)f.d.render();
  CHECK_FALSE(m->nameCut(1));
  // The bottom edge: taller.
  const IRect rb = m->rect();
  f.d.drag({static_cast<float>(rb.x + rb.w / 3), static_cast<float>(rb.bottom() - 2)}, {static_cast<float>(rb.x + rb.w / 3), static_cast<float>(rb.bottom() + 60)}, 6);
  f.d.tree().layoutNow();
  CHECK(m->rect().h > rb.h);
  CHECK(f.ctx.viewPrefs().samplePickerHeight == doctest::Approx(m->logicalHeight()));
  // A new picker opens at the remembered size.
  CHECK(f.d.press("Escape") == KeyResult::Widget);
  f.d.step();
  SamplePicker* m2 = f.openAndType(f.at(f.other, 3 * kBar), "rain");
  CHECK(m2->logicalWidth() == doctest::Approx(w0 + 400.0f).epsilon(0.01));
  // Drag the row out onto the Drums lane, where the picker does not cover it: placed there (the browser's drop through
  // the overlay layer), one undo step.
  f.d.tree().layoutNow();
  const IRect row = m2->rowRect(1);
  const size_t h0 = f.history();
  Vec2 to{-1.0f, -1.0f};
  for (Ticks t = 0; t < 6 * kBar && to.x < 0.0f; t += kBar / 2)
    if (const Vec2 p = f.at(f.drums, t); !m2->rect().contains(p)) to = p;
  REQUIRE(to.x >= 0.0f);
  f.d.move({static_cast<float>(row.x + 40), static_cast<float>(row.y + row.h / 2)});
  f.d.down({static_cast<float>(row.x + 40), static_cast<float>(row.y + row.h / 2)});
  f.d.move({static_cast<float>(row.x + 80), static_cast<float>(row.y + row.h / 2)});  // past the slop: the drag starts
  CHECK(f.d.tree().dragging());
  // Over the lane (each move lets the lane probe the file, its answer through the UI poster), then the release.
  for (int k = 1; k <= 10; ++k) {
    const float u = static_cast<float>(k) / 10.0f;
    f.d.move({static_cast<float>(row.x + 80) + (to.x - static_cast<float>(row.x + 80)) * u,
              static_cast<float>(row.y + row.h / 2) + (to.y - static_cast<float>(row.y + row.h / 2)) * u});
    f.qp.pump();
  }
  REQUIRE(f.pumpUntil([&] { f.d.move(to); return f.d.tree().dropTarget() != nullptr; }));
  f.d.up(to);
  REQUIRE(f.pumpUntil([&] { return f.history() == h0 + 1; }));
  CHECK(f.history() == h0 + 1);
  REQUIRE(f.track(f.drums).clips.size() == 1);
  CHECK(f.track(f.drums).clips[0].audio != nullptr);
}

// ---- SP.3: the places switch and the filter chips -------------------------------------------------------------------

namespace {
Vec2 mid(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }
}  // namespace

TEST_CASE("sample picker (SP.3, real dispatch): the browser's filter chips narrow the list — duration steps by clicks, a "
          "right-click back to Any, a tag chip; the most used list (no text) filtered alike") {
  Fixture f("chips");
  // Snare tagged "crisp" (the browser's tag store), and the kicks used once (so the no-text list starts with them).
  f.ctx.library().tags().addTag(library::tagKeyOf(*f.index, f.entry("Snare.wav")), "crisp");
  f.ctx.library().tagsChanged();
  f.focusArrangement(f.other, 0);
  SamplePicker* m = f.openAndType(f.at(f.other, 3 * kBar), "");
  f.clickFolder("Drums");  // BR17.D: the tree, both folders open
  f.clickFolder("Loops");
  REQUIRE(f.samples().size() == 4);
  auto& chips = static_cast<browser::FilterChips&>(m->filterChips());
  f.d.tree().layoutNow();
  REQUIRE(m->allTags() == std::vector<std::string>{"crisp"});
  const IRect dur = chips.chipRect(0);
  REQUIRE_FALSE(dur.empty());
  CHECK(dur.y >= m->rect().y);
  CHECK(dur.bottom() <= m->listRectForTests().y);  // above the list, under the header
  auto names = [&] {
    std::vector<std::string> v = f.samples();
    std::sort(v.begin(), v.end());
    return v;
  };
  // (BR17.D: a folder with no sample passing the chips leaves the tree.)
  f.d.click(mid(dur));  // < 1 s: the long Break goes, and its Loops folder
  REQUIRE(f.pumpUntil([&] { return f.samples().size() == 3; }));
  CHECK(m->filters().duration == 1);
  CHECK(f.rowNamed("Loops") < 0);
  f.d.click(mid(chips.chipRect(0)));  // 1–10 s: only the Break
  REQUIRE(f.pumpUntil([&] { return f.samples().size() == 1; }));
  CHECK(names() == std::vector<std::string>{"Break.wav"});
  CHECK(f.rowNamed("Drums") < 0);
  f.d.click(mid(chips.chipRect(0)), mod::kNone, PointerButton::Right);  // back to Any
  REQUIRE(f.pumpUntil([&] { return f.samples().size() == 4; }));
  CHECK(m->filters().duration == 0);
  // The tag chip: only the tagged Snare.
  const IRect tag = chips.chipRect(4);
  REQUIRE_FALSE(tag.empty());
  f.d.click(mid(tag));
  REQUIRE(f.pumpUntil([&] { return f.samples().size() == 1; }));
  CHECK(names() == std::vector<std::string>{"Snare.wav"});
  CHECK(f.picker() == m);  // the chips never close the picker
}

// BR17.D (ticket 2026-12-17_18-34-22): the places dropdown became the browser's sidebar.
TEST_CASE("sample picker (BR17.D, real dispatch): the sidebar (the browser's: Collections, Places, no Categories) chooses "
          "the place; the list is its folder tree (Right / Left, Enter fold; folders without samples left out); text "
          "narrows it") {
  Fixture f("places");
  makeWav(f.dir / "lib" / "Drums" / "Toms" / "Tom Low.wav", 0.3);
  std::error_code ec;
  fs::create_directories(f.dir / "lib" / "Empty" / "Nothing", ec);  // a folder with no sample: not listed
  {  // Two places: the library (Drums, Loops, Empty) and the Loops folder on its own.
    library::ScanRequest req;
    req.places = {{u8(f.dir / "lib"), library::PlaceKind::Folder, "Lib"},
                  {u8(f.dir / "lib" / "Loops"), library::PlaceKind::Folder, "Loops Only"}};
    library::DiskSource disk;
    f.index = library::rebuild(nullptr, req, disk, {}).index;
    f.ctx.library().setIndex(f.index);
  }
  f.focusArrangement(f.other, 0);
  SamplePicker* m = f.openAndType(f.at(f.other, 3 * kBar), "");
  f.d.tree().layoutNow();
  // The sidebar: the browser's (its widget), left of the list, Collections and Places, no Categories.
  auto& side = static_cast<browser::Sidebar&>(m->sidebar());
  CHECK(side.rect().right() <= m->listRectForTests().x);
  std::vector<std::string> labels;
  for (const browser::Sidebar::Item& it : side.items()) labels.push_back(it.label);
  CHECK(std::find(labels.begin(), labels.end(), "PLACES") != labels.end());
  CHECK(std::find(labels.begin(), labels.end(), "COLLECTIONS") != labels.end());
  CHECK(std::find(labels.begin(), labels.end(), "CATEGORIES") == labels.end());
  CHECK(m->source() == BrowserSource{BrowserSource::Kind::Place, 0});
  // The tree of Lib: its folders that hold samples (Empty is left out), closed.
  CHECK(f.names() == std::vector<std::string>{"Drums", "Loops"});
  // Right opens the highlighted folder; the subfolder first, then its samples; Left closes it again.
  CHECK(m->highlighted() == 0);
  CHECK(f.d.press("Right") == KeyResult::Widget);
  CHECK(f.names() == std::vector<std::string>{"Drums", "Toms", "Kick Deep.wav", "Kick Tight.wav", "Snare.wav", "Loops"});
  CHECK(m->rows()[1].depth == 1);
  CHECK(f.d.press("Down") == KeyResult::Widget);  // Toms
  CHECK(f.d.press("Return") == KeyResult::Widget);  // Enter on a folder opens it (no placement)
  CHECK(f.picker() == m);
  CHECK(f.names() == std::vector<std::string>{"Drums", "Toms", "Tom Low.wav", "Kick Deep.wav", "Kick Tight.wav", "Snare.wav", "Loops"});
  CHECK(f.d.press("Down") == KeyResult::Widget);  // Tom Low
  CHECK(f.d.press("Left") == KeyResult::Widget);  // a sample: to its folder
  CHECK(m->rowName(m->highlighted()) == "Toms");
  CHECK(f.d.press("Left") == KeyResult::Widget);  // the open folder: closed
  CHECK(f.names() == std::vector<std::string>{"Drums", "Toms", "Kick Deep.wav", "Kick Tight.wav", "Snare.wav", "Loops"});
  // A click on the other place in the sidebar: its tree (its samples at its root).
  int32_t loopsItem = -1;
  for (size_t i = 0; i < side.items().size(); ++i)
    if (side.items()[i].label == "Loops Only") loopsItem = static_cast<int32_t>(i);
  REQUIRE(loopsItem >= 0);
  f.d.click(mid(side.itemRect(static_cast<size_t>(loopsItem))));
  f.d.step();
  REQUIRE(f.picker() == m);
  CHECK(f.d.tree().focus() == m);  // the search keeps the keys
  CHECK(m->source() == BrowserSource{BrowserSource::Kind::Place, 1});
  REQUIRE(f.pumpUntil([&] { return f.names() == std::vector<std::string>{"Break.wav"}; }));
  // Typing searches within it (no kick here).
  REQUIRE(f.d.type("kick"));
  REQUIRE(f.pumpUntil([&] { return m->query() == "kick" && m->rows().empty(); }));
  CHECK(m->treeShown());
  // Back in Lib: the folder with the kicks.
  f.d.click(mid(side.itemRect(static_cast<size_t>(loopsItem - 1))));
  REQUIRE(f.pumpUntil([&] { return f.names() == std::vector<std::string>{"Drums"}; }));
}

TEST_CASE("sample picker (SP.4, real dispatch): a search keeps the folders — one found by its name shows all it holds, another "
          "only what matches in it; the folders of the unsearched tree stay as they were") {
  Fixture f("folders");
  const fs::path lib = f.dir / "lib";
  makeWav(lib / "Packs" / "Paleac" / "Pad.wav", 0.2);
  makeWav(lib / "Packs" / "Paleac" / "Hits" / "Boom.wav", 0.2);
  makeWav(lib / "Packs" / "Other" / "Thing.wav", 0.2);
  makeWav(lib / "Mixed" / "Paleac Bell.wav", 0.2);
  makeWav(lib / "Mixed" / "Paleac Kick.wav", 0.2);
  makeWav(lib / "Mixed" / "Unrelated.wav", 0.2);
  {
    library::ScanRequest req;
    req.places = {{u8(lib), library::PlaceKind::Folder, "Lib"}};
    library::DiskSource disk;
    f.index = library::rebuild(nullptr, req, disk, {}).index;
    f.ctx.library().setIndex(f.index);
  }
  using Names = std::vector<std::string>;
  f.focusArrangement(f.other, 0);
  SamplePicker* m = f.openAndType(f.at(f.other, 3 * kBar), "", "Drums");
  const Names before = f.names();
  REQUIRE(before == Names{"Drums", "Kick Deep.wav", "Kick Tight.wav", "Snare.wav", "Loops", "Mixed", "Packs"});
  // The folder Paleac (what is above it opened, itself closed) and the folder with samples of that name.
  REQUIRE(f.d.type("paleac"));
  REQUIRE(f.pumpUntil([&] { return Fixture::delivered(*m, "paleac"); }));
  CHECK(f.names() == Names{"Mixed", "Packs", "Paleac"});
  CHECK(m->rows()[2].depth == 1);
  CHECK(m->highlighted() == 0);
  f.clickFolder("Mixed");
  CHECK(f.names() == Names{"Mixed", "Paleac Bell.wav", "Paleac Kick.wav", "Packs", "Paleac"});
  f.clickFolder("Paleac");  // found by its name: everything in it, its subfolders too
  CHECK(f.names() == Names{"Mixed", "Paleac Bell.wav", "Paleac Kick.wav", "Packs", "Paleac", "Hits", "Pad.wav"});
  f.clickFolder("Hits");
  CHECK(f.samples() == Names{"Paleac Bell.wav", "Paleac Kick.wav", "Boom.wav", "Pad.wav"});
  // Left belongs to the text after typing, to the tree after an arrow key.
  REQUIRE(f.d.type(" "));
  const int32_t rows = static_cast<int32_t>(m->rows().size());
  f.d.press("Left");
  CHECK(static_cast<int32_t>(m->rows().size()) == rows);
  f.d.press("End");
  // A second word: in the folder's name or the sample's, either way round.
  REQUIRE(f.d.type("kick"));
  REQUIRE(f.pumpUntil([&] { return Fixture::delivered(*m, "paleac kick"); }));
  CHECK(f.names() == Names{"Mixed", "Paleac Kick.wav"});
  CHECK(m->highlighted() == 1);
  // The text gone: the tree as it was left.
  f.d.press("Ctrl+A");
  f.d.press("Backspace");
  REQUIRE(f.pumpUntil([&] { return Fixture::delivered(*m, ""); }));
  CHECK(f.names() == before);
  // Nothing holds "kckdp" whole: letters in order still find the sample.
  REQUIRE(f.d.type("kckdp"));
  REQUIRE(f.pumpUntil([&] { return Fixture::delivered(*m, "kckdp"); }));
  CHECK(f.samples() == Names{"Kick Deep.wav"});
  f.d.press("Escape");
  f.d.step();
}

TEST_CASE("sample picker (SP.4, real dispatch): All in the left column gives one list over every place, best match first; it is "
          "remembered; a place gives its folders again; a collection lists only its own samples") {
  Fixture f("all");
  f.ctx.library().tags().setCollection(library::tagKeyOf(*f.index, f.entry("Snare.wav")), 0, true);
  f.ctx.library().tagsChanged();
  f.focusArrangement(f.other, 0);
  SamplePicker* m = f.openAndType(f.at(f.drums, 2 * kBar), "kick");
  CHECK(f.names() == std::vector<std::string>{"Drums"});
  const auto click = [&](BrowserSource s) {
    f.d.tree().layoutNow();
    auto& side = static_cast<browser::Sidebar&>(m->sidebar());
    for (size_t i = 0; i < side.items().size(); ++i)
      if (!side.items()[i].header && side.items()[i].source == s) {
        f.d.click(mid(side.itemRect(i)));
        f.d.step();
        return;
      }
    FAIL("no such item");
  };
  CHECK(static_cast<browser::Sidebar&>(m->sidebar()).items()[0].label == "All");
  click({BrowserSource::Kind::All, 0});
  REQUIRE(f.pumpUntil([&] { return f.names() == std::vector<std::string>{"Kick Deep.wav", "Kick Tight.wav"}; }));
  CHECK_FALSE(m->treeShown());
  CHECK(m->query() == "kick");  // the text stays
  CHECK(m->rowDetail(0).find("Lib / Drums") == 0);
  CHECK(f.ctx.viewPrefs().samplePickerAll);
  // Type, Down, Enter: placed.
  f.d.press("Down");
  f.d.press("Return");
  f.d.step();
  REQUIRE(f.track(f.drums).clips.size() == 1);
  CHECK(f.track(f.drums).clips[0].audio->name == "Kick Tight");
  // The next one opens on All; with no text the most used first, then the rest.
  m = f.openAndType(f.at(f.drums, 4 * kBar), "");
  CHECK(m->source() == BrowserSource{BrowserSource::Kind::All, 0});
  REQUIRE(f.names().size() == 4);
  CHECK(f.names()[0] == "Kick Tight.wav");
  // A collection: only what is in it (the used kick is not).
  click({BrowserSource::Kind::Collection, 0});
  REQUIRE(f.pumpUntil([&] { return f.names() == std::vector<std::string>{"Snare.wav"}; }));
  CHECK(f.ctx.viewPrefs().samplePickerAll);
  // The place: its folders, remembered too.
  click({BrowserSource::Kind::Place, 0});
  REQUIRE(f.pumpUntil([&] { return f.names() == std::vector<std::string>{"Drums", "Loops"}; }));
  CHECK_FALSE(f.ctx.viewPrefs().samplePickerAll);
  f.d.press("Escape");
  f.d.step();
}
