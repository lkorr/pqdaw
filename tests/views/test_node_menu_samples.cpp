// The node menu's Samples tab (pq/views/circuit/node_menu.h, node_catalog.h "AQ.13"): the library's samples found in its
// index, listed, shown and placed; Recent; a large library. (The menu itself: test_node_menu.cpp.)

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "all_free_helpers.h"
#include "pq/document/edit_tracks.h"
#include "pq/library/index.h"
#include "pq/library/search.h"
#include "pq/ui/test_driver.h"
#include "pq/views/browser/demo_index.h"
#include "pq/views/browser/library.h"
#include "pq/views/circuit/node_catalog.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "../../src/views/src/shell/shell_widgets.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::circuit;
using namespace pq::views::project_patch;

namespace {

const doc::DeviceLibrary& deviceLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

std::string demoSamples() { return std::string(PQ_TEST_DATA_DIR) + "/views/fixtures/audio/samples"; }

// One MIDI track in the circuit view.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId keys;

  Ui() {
    clearRecentNodes();
    ctx.setDeviceLibrary(&deviceLib());
    doc::DocumentStore& st = ctx.store();
    const auto e = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys");
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    keys = e->tracks.at(0);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    view().focusBand(keys, false);
    d.tree().layoutNow();
    d.step();
    d.tree().setFocus(&view().canvas());
  }
  ~Ui() {
    d.tree().setRoot(std::make_unique<Widget>());
    clearRecentNodes();
  }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  // Canvas with nothing under it.
  Vec2 empty() const {
    const Band& b = view().patch().bands[view().patch().bandOf(keys)];
    const ui::IRect r = view().canvas().rect();
    for (float y = b.y + b.h - 40.0f; y > b.y; y -= 20.0f)
      for (float x = b.x0 + 200.0f; x < b.x1; x += 40.0f) {
        const Vec2 p = view().canvas().toDevice({x, y});
        if (r.contains(p) && view().canvas().nodeAt(p) == kNone && view().canvas().edgeAt(p) == kNone && !view().laneEditAt(p)) return p;
      }
    FAIL("no empty canvas");
    return {};
  }
  NodeMenu* menu() const {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<NodeMenu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  size_t history() const { return ctx.store().history().cursor(); }
  size_t blocks() const { return doc::findTrackPtr(*ctx.doc(), keys)->devices.size(); }
};

}  // namespace

// AQ.13: the library's samples were catalog entries: all of them made and sorted, on the UI thread, at the first menu after
// every change in a watched folder (0.3 to 0.7 s and 136 MB with the 123,000 of a real library).
TEST_CASE("AQ.13 node search: samples are found in the library's index — the best thousand, every match counted; no entry each") {
  clearRecentNodes();
  const std::shared_ptr<const library::Index> index = browserDemoIndex(demoSamples(), 5000);
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&deviceLib());
  ctx.library().setIndex(index);
  const auto c = nodeCatalog(NodeCatalog::Scope::Project, ctx);
  const std::shared_ptr<const NodeSamples> lib = c->samples.lock();
  REQUIRE(static_cast<const void*>(lib.get()) == index.get());
  CHECK(std::none_of(c->entries.begin(), c->entries.end(), [](const NodeEntry& e) { return e.category == NodeCategory::Samples; }));
  std::vector<uint32_t> samples;
  for (uint32_t i = 0; i < index->entryCount(); ++i)
    if (index->kind(i) == library::ItemKind::Sample) samples.push_back(i);
  REQUIRE(samples.size() > 5000);
  uint32_t total = 0;
  auto find = [&](std::string_view q, NodeFilter f = NodeFilter::None) { return searchNodes(*c, q, NodeTab::Samples, f, {}, lib.get(), &total); };
  // No query: the first thousand by name, of all of them.
  const auto all = find("");
  CHECK(total == samples.size());
  REQUIRE(all.size() == kMaxSampleHits);
  std::vector<uint32_t> byName = samples;
  std::stable_sort(byName.begin(), byName.end(), [&](uint32_t a, uint32_t b) { return library::compareFolded(index->stem(a), index->stem(b)) < 0; });
  bool same = true;
  for (size_t i = 0; i < all.size(); ++i) same = same && all[i].sample && all[i].entry == byName[i];
  CHECK(same);
  // By the file's name, its folder's, its place's; best first.
  auto first = [&](std::string_view q) {
    const auto h = find(q);
    REQUIRE_MESSAGE(!h.empty(), std::string(q));
    return std::string(index->stem(h.front().entry));
  };
  CHECK(first("snare") == "Snare Tight");
  CHECK(first("kick drums") == "Kick 01");
  CHECK(first("roof field") == "Rain on Roof");
  CHECK(find("no such file").empty());
  CHECK(total == 0);
  // Every match is counted, and only matches: as each entry's own words say.
  std::vector<int32_t> scratch;
  for (const std::string_view q : {"gen", "drums", "sample", "a 1", "chop"}) {
    uint32_t want = 0;
    for (const uint32_t i : samples) {
      const NodeEntry e = sampleEntry(*lib, i);
      bool ok = true;
      for (size_t at = 0; at <= q.size();) {
        const size_t to = std::min(q.find(' ', at), q.size());
        const std::string_view term = q.substr(at, to - at);
        ok = ok && (library::fuzzyScore(term, e.name, scratch) != library::kNoMatch || library::fuzzyScore(term, e.aliases, scratch) != library::kNoMatch);
        at = to + 1;
      }
      want += ok;
    }
    const auto h = find(q);
    CHECK_MESSAGE(total == want, std::string(q));
    CHECK(h.size() == std::min(total, kMaxSampleHits));
  }
  // To a cable a sample is its Sampler: an output, no audio input, and it takes notes.
  for (const NodeFilter f : {NodeFilter::WithInput, NodeFilter::WithOutput, NodeFilter::TakesNotes, NodeFilter::NotesThrough}) {
    const auto h = find("snare", f);
    REQUIRE_FALSE(h.empty());
    CHECK(h.front().compatible == compatible(sampleEntry(*lib, h.front().entry), f));
  }
  // Other tabs hold none; Recent the ones placed that are still there, in their order.
  CHECK(std::none_of(all.begin(), all.end(), [](const NodeHit& h) { return !h.sample; }));
  for (const NodeHit& h : searchNodes(*c, "snare", NodeTab::All, NodeFilter::None, {}, lib.get())) CHECK_FALSE(h.sample);
  const std::string snare = sampleEntry(*lib, find("snare").front().entry).key;
  const std::vector<std::string> recent{"sample:C:\\gone\\away.wav", snare, "module:utility"};
  const auto r = searchNodes(*c, "", NodeTab::Recent, NodeFilter::None, recent, lib.get());
  REQUIRE(r.size() == 2);
  CHECK((r[0].sample && index->stem(r[0].entry) == "Snare Tight"));
  CHECK((!r[1].sample && c->entries[r[1].entry].key == "module:utility"));
  CHECK(searchNodes(*c, "util", NodeTab::Recent, NodeFilter::None, recent, lib.get()).size() == 1);
  // No library: none.
  CHECK(searchNodes(*c, "", NodeTab::Samples, NodeFilter::None).empty());
}

TEST_CASE("AQ.13 node menu (real dispatch): the Samples tab lists the library, makes the entries it shows, places a Sampler; Recent has it") {
  Ui u;
  REQUIRE(u.d.enableGpu().ok());  // (its rows are drawn)
  const std::shared_ptr<const library::Index> index = browserDemoIndex(demoSamples(), 3000);
  u.ctx.library().setIndex(index);
  const Vec2 at = u.empty();
  auto open = [&] {
    u.d.move(at);
    u.d.step();
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.d.step();
    NodeMenu* m = u.menu();
    REQUIRE(m != nullptr);
    m->finishOpening();
    return m;
  };
  auto tab = [&](NodeMenu* m, NodeTab t) {
    const ui::IRect r = m->tabRect(t);
    u.d.click({static_cast<float>(r.x + 20), static_cast<float>(r.y + 8)});
    u.d.step();
    REQUIRE(m->tab() == t);
  };
  NodeMenu* m = open();
  CHECK(m->sampleEntriesMade() == 0);
  tab(m, NodeTab::Samples);
  CHECK(m->sampleTotal() > 3000);
  REQUIRE(m->rows().size() == kMaxSampleHits + 1);  // (a header)
  CHECK(m->rows()[1].kind == NodeMenu::Row::Kind::Sample);
  // Only the rows in view have an entry; a page further, those.
  const size_t shown = m->sampleEntriesMade();
  CHECK(shown > 5);
  CHECK(shown < 40);
  const ui::IRect row = m->rowRect(3);
  u.d.wheel({static_cast<float>(row.x + 20), static_cast<float>(row.y + 4)}, -6.0f);
  u.d.step();
  CHECK(m->sampleEntriesMade() > shown);
  CHECK(m->sampleEntriesMade() < 3 * shown);
  // The row under the pointer is highlighted, also far down the list.
  int32_t in = 1;
  while (m->rowRect(in).y < m->rowRect(3).y + 6 * 3 * m->rowRect(3).h + m->rowRect(3).h) ++in;
  const ui::IRect under = m->rowRect(in);
  u.d.move({static_cast<float>(under.x + 30), static_cast<float>(under.y + under.h / 2)});
  CHECK(m->highlighted() == in);
  // The library is read again while the menu is open: it keeps what it shows.
  u.ctx.library().setIndex(browserDemoIndex(demoSamples(), 0));
  u.d.step();
  REQUIRE(u.d.type("beat"));
  u.d.step();
  REQUIRE(m->highlightedEntry() != nullptr);
  CHECK(m->highlightedEntry()->name == "beat");
  const std::string key = m->highlightedEntry()->key;
  const size_t h0 = u.history(), blocks = u.blocks();
  u.d.press("Return");
  u.d.step();
  CAPTURE(u.ctx.status());
  CHECK(u.menu() == nullptr);
  CHECK(u.history() == h0 + 1);
  CHECK(u.blocks() > blocks);
  REQUIRE_FALSE(recentNodes().empty());
  CHECK(recentNodes().front() == key);
  m = open();
  tab(m, NodeTab::Recent);
  REQUIRE(m->rows().size() == 1);
  CHECK(m->rows()[0].kind == NodeMenu::Row::Kind::Sample);
  REQUIRE(m->highlightedEntry() != nullptr);
  CHECK(m->highlightedEntry()->key == key);
  u.d.press("Escape");
  u.d.step();
}

// (How long it takes with a large library: the first menu after its index changed, then the tab and a query.)
TEST_CASE("AQ.13 node menu: a library of 120,000 samples does not hold up the menu" * doctest::test_suite("perf")) {
  Ui u;
  auto ms = [](auto&& f) {
    const auto t0 = std::chrono::steady_clock::now();
    f();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  };
  u.ctx.library().setIndex(browserDemoIndex(demoSamples(), 120000));
  const Vec2 at = u.empty();
  NodeMenu* m = nullptr;
  const double open = ms([&] { m = u.view().openSpawnMenu(at); });
  REQUIRE(m != nullptr);
  const double tab = ms([&] { m->setTab(NodeTab::Samples); });
  const double query = ms([&] { m->setQuery("gen 1234"); });
  MESSAGE("120,000 samples: menu " << open << " ms, Samples tab " << tab << " ms, a query " << query << " ms");
#if PQ_OPTIMIZED
  CHECK(open <= 16.0);
  CHECK(tab <= 50.0);
  CHECK(query <= 50.0);
#endif
}
