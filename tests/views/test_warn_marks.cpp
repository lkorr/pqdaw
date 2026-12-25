// IS.8d: what is wrong with a block is seen from afar too, in the islands and in Classic (project_patch/warnings.cpp): the "!" at a
// port where audio stops, at an input whose cable was refused, over a plugin that is not there; the snowflake on a frozen block.
// The song is made wrong through the document, the marks are read off the screen and by the pointer.

#include "islands_ui.h"
#include "pq/ui/theme.h"

using namespace islands_ui;
using Mark = ProjectCanvas::WarnMark;

namespace pq::views {
std::vector<doc::PluginRef> demoPluginCatalog();  // pq/views/browser/demo_index.h (not included: its `library` namespace)
}

namespace {

struct Wrong : Ui {
  explicit Wrong(bool islands = true) : Ui(islands) {
    header(keys);
    open();
    const doc::DeviceId two[2] = {a, b};
    REQUIRE(view().groupDevices(two));  // nothing in it reads its In: audio stops there
    group = doc::findDevice(now(), a).device->group;
    std::vector<doc::WireId> in;
    for (const doc::Wire& w : doc::wiresOf(now()))
      if (!w.fromNoteSource() && w.from == group && w.port == doc::kGroupInPort) in.push_back(w.id);
    REQUIRE_FALSE(in.empty());
    run(doc::ops::deleteWires(now(), in));
    for (const doc::PluginRef& r : demoPluginCatalog())
      if (r.name == "Tape Echo") plugin = run(doc::ops::addPluginDevice(now(), ctx.store().ids(), keys, r, false, doc::kAppend)).devices.at(0);
    REQUIRE(plugin.valid());
    rest();
  }
  void refuse() {  // the cable into the last gain
    for (const doc::Wire& w : doc::wiresOf(now()))
      if (w.to == c && w.param.empty()) ctx.setWireErrors({{w.id, "4 lanes into 8"}});
    rest();
  }
  void lose() {
    ctx.setPluginProblem([this](doc::DeviceId of) { return of == plugin ? std::string("Not installed or did not load") : std::string(); });
  }
  void freeze(doc::TrackId track) {
    ctx.setFreezeSource({[] { return uint64_t{1}; },
                         [=](doc::TrackId t) {
                           FreezeView v;
                           if (t == track) v.state = FreezeView::State::Ready, v.progress = 1.0f;
                           return v;
                         },
                         [=](doc::TrackId t) { return t == track ? 3u : graph::kNone; }});
    REQUIRE(ctx.store().dispatch(doc::SetTrackFrozen{track}).ok());
    (void)ctx.pollFreeze();
    rest();
  }
  void look(doc::DeviceId id, double zoom) {
    const Node& n = node(id);
    const IRect cv = canvas().rect();
    const double k = 1.0 / (zoom * canvas().deviceScale() / canvas().view().zoom);  // world per device px then
    canvas().setView({n.x + 0.5 * n.w - 0.5 * cv.w * k, n.y + 0.5 * n.h - 0.5 * cv.h * k, zoom});
    d.move({static_cast<float>(cv.x) + 3.0f, static_cast<float>(cv.bottom()) - 3.0f});
    d.advance(0.5);
  }
  std::vector<Mark> marks(Mark::Kind kind) const {
    std::vector<Mark> all, out;
    canvas().warnMarks(all, 1.0f);
    for (const Mark& m : all)
      if (m.kind == kind) out.push_back(m);
    return out;
  }
  // The pixels of a colour in a box on the screen.
  uint32_t coloured(const IRect& box, Rgba col) {
    const auto image = d.render();
    REQUIRE(image.ok());
    uint32_t n = 0;
    for (int32_t y = box.y; y < box.bottom(); ++y)
      for (int32_t x = box.x; x < box.right(); ++x) {
        const uint8_t* p = image->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        n += std::abs(p[0] - static_cast<int>(redOf(col))) + std::abs(p[1] - static_cast<int>(greenOf(col))) + std::abs(p[2] - static_cast<int>(blueOf(col))) < 40;
      }
    return n;
  }
  doc::DeviceId group, plugin;
};

}  // namespace

TEST_CASE("warning marks (IS.8d): a dead end, a refused cable and a missing plugin are marked at every zoom, each says why under the pointer") {
  for (const bool islands : {true, false}) {
    CAPTURE(islands);
    Wrong u(islands);
    u.lose();
    u.refuse();
    const Theme& th = *u.d.resources().theme;
    const struct {
      Mark::Kind kind;
      doc::DeviceId at;
      Rgba col;
      const char* says;
    } what[] = {{Mark::Kind::DeadEnd, u.group, th.code.warning, "Dead end"}, {Mark::Kind::Refused, u.c, th.code.error, "4 lanes into 8"}, {Mark::Kind::Plugin, u.plugin, th.code.error, "Not installed"}};
    for (const auto& w : what) {
      CAPTURE(w.says);
      int32_t last = 100;
      for (const double zoom : {1.0, 0.76, 0.74, 0.5, 0.31, 0.2, 0.1}) {
        CAPTURE(zoom);
        u.look(w.at, zoom);
        const std::vector<Mark> m = u.marks(w.kind);
        REQUIRE(m.size() == 1);
        const IRect r = m[0].box;
        CHECK(r.w >= 6);
        CHECK(r.h >= 7);
        CHECK(r.h <= last);  // (never larger further out)
        last = r.h;
        REQUIRE(u.canvas().rect().contains(Vec2{static_cast<float>(r.x), static_cast<float>(r.y)}));
        CHECK(u.coloured(r, w.col) >= 8);
        u.d.move({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
        u.d.step();
        CHECK(u.canvas().warnTipShown().find(w.says) != std::string::npos);
      }
    }
  }
}

TEST_CASE("warning marks (IS.8d): a plugin is marked when its load fails later, and no more when it is there") {
  Wrong u;
  CHECK(u.marks(Mark::Kind::Plugin).empty());
  const auto loaded = [&] {  // what the playback link does after each load: a lowering of the document as it is
    doc::LowerOptions o;
    o.library = &islands_ui::library().library();
    o.devices = &islands_ui::library();
    auto low = doc::lower(u.now(), o);
    REQUIRE(low.ok());
    u.ctx.setLowering(u.ctx.docSerial(), u.ctx.doc(), std::make_shared<const doc::LoweredProject>(std::move(*low)));
    u.d.step();
  };
  u.lose();
  loaded();
  CHECK(u.marks(Mark::Kind::Plugin).size() == 1);
  u.ctx.setPluginProblem({});
  loaded();
  CHECK(u.marks(Mark::Kind::Plugin).empty());
}

TEST_CASE("warning marks (IS.8d): a plugin that plays wrong has an amber mark, one that only may has none") {
  Wrong u;
  using Trouble = ViewContext::PluginTrouble;
  Trouble::Kind kind = Trouble::Kind::Note;
  u.ctx.setPluginProblem([&](doc::DeviceId of) { return of == u.plugin ? Trouble{"MTS-ESP master is off", kind} : Trouble{}; });
  u.ctx.responsesArrived();
  u.d.step();
  CHECK(u.marks(Mark::Kind::PluginWarning).empty());
  kind = Trouble::Kind::Warning;
  u.ctx.responsesArrived();
  u.look(u.plugin, 0.5);
  CHECK(u.marks(Mark::Kind::Plugin).empty());
  const std::vector<Mark> m = u.marks(Mark::Kind::PluginWarning);
  REQUIRE(m.size() == 1);
  CHECK(u.coloured(m[0].box, u.d.resources().theme->code.warning) >= 8);
  u.d.move({static_cast<float>(m[0].box.x) + 3.0f, static_cast<float>(m[0].box.y) + 3.0f});
  u.d.step();
  CHECK(u.canvas().warnTipShown().find("master is off") != std::string::npos);
}

TEST_CASE("warning marks (IS.8d): a frozen block has the snowflake where the word is too small, one that plays has none") {
  for (const bool islands : {true, false}) {
    CAPTURE(islands);
    Wrong u(islands);
    const Rgba ice = u.d.resources().theme->track.frozen;
    const doc::DeviceId id = u.synth;
    const auto middle = [&] {
      const Vec2 p = u.at(id);
      return IRect{static_cast<int32_t>(p.x) - 8, static_cast<int32_t>(p.y) - 8, 16, 16};
    };
    u.view().setGroupOpen(id, false);
    u.rest();
    u.look(id, 0.5);
    const uint32_t plays = u.coloured(middle(), ice);
    u.freeze(u.keys);
    REQUIRE(u.node(id).frozen);
    for (const double zoom : {0.74, 0.5, 0.31, 0.2}) {
      CAPTURE(zoom);
      u.look(id, zoom);
      CHECK(u.coloured(middle(), ice) > plays + 3);
    }
    // Opened, its blocks have one each, the group none between them.
    u.view().setGroupOpen(id, true);
    u.rest();
    u.look(id, 0.5);
    const Vec2 mid = u.at(id);
    for (const Node& n : u.pp().nodes)
      if (n.capsule == u.pp().nodeOf(id) && n.kind == NodeKind::Device) {
        const Vec2 own = u.dev({n.x + 0.5f * n.w, n.y + 0.5f * n.h});
        REQUIRE(std::hypot(own.x - mid.x, own.y - mid.y) > 18.0f);  // (none of theirs is in the way)
        CHECK(n.frozen);
      }
    CHECK(u.coloured(middle(), ice) <= plays);
  }
}
