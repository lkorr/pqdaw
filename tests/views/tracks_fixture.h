#pragma once

// BR25.B: the real shell over a fixture project, and its tracks by name: headers, rows, strips; every click and key goes through the tree.

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
#include "views_test_util.h"

namespace pq::views::vtest {

struct TracksFixture {
  FakeTransport port;
  ViewContext ctx{port};
  ui::TestDriver d;
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;

  // "arrangement": Drums, Bass, Keys (Piano, Pads (Strings)), FX (Riser; folded), the master.
  // "mixer": Drums, Bass, Keys (Piano, Pad), Lead, the returns A Reverb and B Delay, the master.
  explicit TracksFixture(const char* project = "arrangement", uint32_t w = 1280, uint32_t h = 1100) : d(w, h) {
    REQUIRE(ctx.openProject(test::fixtureDir(project)).ok());
    ctx.setShelved(kNothingShelved);  // SV.1: the mixer view's strips are used here
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    REQUIRE(arr != nullptr);
    ctx.setDetailVisible(false);
    d.tree().layoutNow();
  }
  ~TracksFixture() { d.tree().setRoot(std::make_unique<ui::Widget>()); }  // widgets before the context they observe

  size_t history() const { return ctx.store().history().cursor(); }
  const doc::Track& track(std::string_view name) const {
    const doc::Track* found = nullptr;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (found == nullptr && t.name == name) found = &t;
    });
    REQUIRE_MESSAGE(found != nullptr, std::string(name));
    return *found;
  }
  doc::TrackId id(std::string_view name) const { return track(name).id; }
  int32_t row(std::string_view name) {
    const doc::TrackId t = id(name);
    const auto rows = arr->rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (rows[i].id == t) {
        arr->revealRow(static_cast<int32_t>(i));
        d.tree().layoutNow();
        return static_cast<int32_t>(i);
      }
    FAIL("no row " << name);
    return -1;
  }
  bool pinned(std::string_view name) const {
    const doc::TrackKind k = track(name).kind;
    return k == doc::TrackKind::Return || k == doc::TrackKind::Master;
  }
  TrackHeader& header(std::string_view name) {
    if (!pinned(name)) (void)row(name);
    TrackHeader* h = arr->header(id(name));
    REQUIRE(h != nullptr);
    return *h;
  }
  ui::Vec2 title(std::string_view name) {
    const ui::IRect r = header(name).titleRect();
    return {static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)};
  }
  void click(std::string_view name, ui::Mods m = ui::mod::kNone) {
    d.click(title(name), m);
    d.step();
  }
  // In the row's lane, below what lies in it.
  ui::Vec2 lane(std::string_view name, Ticks at) {
    const ui::IRect r = arr->rowLaneRect(row(name));
    return {arr->xOfTick(static_cast<double>(at)) + 0.5f, static_cast<float>(r.bottom() - 8)};
  }

  static std::string joined(const std::vector<std::string>& v) {
    std::string out;
    for (const std::string& s : v) out += (out.empty() ? "" : ", ") + s;
    return out;
  }
  std::string nameOf(doc::TrackId t) const {
    const doc::Track* x = doc::findTrackPtr(*ctx.doc(), t);
    return x != nullptr ? x->name : std::string("(gone)");
  }
  std::string selected() const {
    std::vector<std::string> v;
    for (const doc::TrackId t : arr->selection().tracks) v.push_back(nameOf(t));
    return joined(v);
  }
  // Every track but the master, in the order they are listed.
  std::string names() const {
    std::vector<std::string> v;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.kind != doc::TrackKind::Master) v.push_back(t.name);
    });
    return joined(v);
  }
};

}  // namespace pq::views::vtest
