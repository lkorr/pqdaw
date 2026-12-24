// VS.19: a solo that is only listened to (views::ViewContext::listen) on the playback link: heard as the mixer's solo, which a second
// link gets as edits, bit for bit, on the same block and with the same few writes; nothing is compiled. What is exported or saved
// meanwhile is the project.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "playback_fixture.h"
#include "pq/app/export_render.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/serialize.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kBlock = 64;
using Tracks = std::vector<TrackId>;

struct Side {  // the app's wiring, and what an audio device would do
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  int64_t time = 0;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  explicit Side(const Snapshot& s) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    auto made = app::ProjectLink::create(c, s);
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    ctx = std::make_unique<views::ViewContext>(*link);
    ctx->store().setDeviceLibrary(&playback_fixture::unitsLibrary());
    ctx->store().reset(s);
    link->attach(*ctx);
    link->flush();
  }
  ~Side() {
    link->detach();
    ctx.reset();
  }
  void edit(const Command& c) { REQUIRE(ctx->store().dispatch(c).ok()); }
  void solo(const Tracks& to) {  // in the project, one step
    Batch b{"Solo", {}};
    forEachTrack(*ctx->doc(), [&](const Track& t, const Track*) {
      const bool on = std::find(to.begin(), to.end(), t.id) != to.end();
      if (t.mixer.solo != on) b.commands.push_back(SetTrackSolo{t.id, on});
    });
    if (!b.commands.empty()) edit(b);
  }
  void block() {
    float* out[2] = {l.data(), r.data()};
    RtScope rt;
    DenormalGuard dg;
    link->engine().process(engine::AudioBlock{nullptr, 0, out, 2, kBlock, time});
    time += kBlock;
  }
};

struct Pair {
  playback_fixture::Fixture f;
  Side a{f.snap()}, b{f.snap()};  // a listens, b's mixer solos
  uint64_t compiles = 0;
  Pair() {
    for (Side* s : {&a, &b}) s->link->setLoop({0, kTicksPerWhole, true}), s->link->play(0);
    same(300, 0.01f);
    compiles = a.link->stats().compiles;
  }
  // Both on for `blocks`: every sample the same.
  void same(uint32_t blocks, float least) {
    float peak = 0.0f;
    uint32_t differ = 0;
    for (uint32_t k = 0; k < blocks; ++k) {
      a.block(), b.block();
      for (uint32_t i = 0; i < kBlock; ++i) {
        differ += a.l[i] != b.l[i] || a.r[i] != b.r[i] ? 1u : 0u;
        peak = std::max({peak, std::fabs(a.l[i]), std::fabs(a.r[i])});
      }
    }
    CHECK(differ == 0);
    CHECK(peak >= least);
  }
  void hear(const std::optional<Tracks>& to, const Tracks& project) {
    const uint64_t wa = a.link->stats().paramWrites, wb = b.link->stats().paramWrites;
    a.ctx->listen(to);
    b.solo(to.value_or(project));
    a.link->flush(), b.link->flush();
    CHECK(a.link->stats().paramWrites - wa == b.link->stats().paramWrites - wb);
  }
};

}  // namespace

TEST_CASE("VS.19 link: who is listened to sounds as soloed in the mixer, sample by sample; nothing is compiled") {
  Pair x;
  const TrackId lead = x.f.lead, mos = x.f.mos, grp = x.f.grp, echo = x.f.echo;
  for (const std::optional<Tracks>& to : std::vector<std::optional<Tracks>>{Tracks{mos}, Tracks{lead}, Tracks{lead, grp}, Tracks{echo}, Tracks{}, Tracks{mos}, std::nullopt}) {
    x.hear(to, {});
    x.same(250, to && to->size() == 1 && to->front() == echo ? 0.0f : 0.005f);
  }
  // With somebody soloed in the project already.
  x.a.solo({lead}), x.b.solo({lead});
  x.same(100, 0.0f);
  for (const std::optional<Tracks>& to : std::vector<std::optional<Tracks>>{Tracks{mos}, Tracks{}, std::nullopt}) {
    x.hear(to, {lead});
    x.same(250, 0.005f);
  }
  CHECK(x.a.link->stats().compiles == x.compiles);
  CHECK(x.b.link->stats().compiles == x.compiles);
}

TEST_CASE("VS.19 link: an edit that ends the listening is heard as the project has it, on the spot") {
  Pair x;
  const TrackId lead = x.f.lead, mos = x.f.mos;
  const auto both = [&](const Command& c) {
    x.a.edit(c), x.b.edit(c);
    x.a.link->flush(), x.b.link->flush();
  };
  x.hear(Tracks{lead}, {});
  x.same(100, 0.0f);
  both(SetTrackVolume{lead, -9.0f});  // (an edit that ends nothing)
  x.same(200, 0.005f);
  CHECK(x.a.ctx->listening() != nullptr);
  both(RemoveTrack{lead});
  CHECK(x.a.ctx->listening() == nullptr);
  x.same(400, 0.005f);
  x.a.solo({mos}), x.b.solo({mos});
  x.same(100, 0.0f);
  x.hear(Tracks{x.f.echo}, {mos});
  x.same(100, 0.0f);
  REQUIRE(x.a.ctx->undo());  // (Mos)
  CHECK(x.a.ctx->listening() == nullptr);
  x.b.solo({});
  x.same(900, 0.005f);  // (Mos rests in the second half of the loop)
}

// Two projects open (TB): one of them is parked while somebody is listened to in it, and shown again. Each pair is one project twice, as
// above: what its second link has as edits is what is to be heard. The user's own solos: Mos in the first project, Lead in the other.
TEST_CASE("VS.19 link: listened to in a project that is parked and shown again: heard there as before, and never in the other one") {
  Pair x, y;
  const Tracks mos{x.f.mos}, lead{x.f.lead}, other{y.f.lead};
  const auto change = [](Pair& from, Pair& to) {  // as ShellApp::activate has it
    for (Side* s : {&from.a, &from.b}) s->link->stop(), (void)s->ctx->settledDoc();
    for (Side* s : {&to.a, &to.b}) s->link->unpark();
    for (Side* s : {&from.a, &from.b}) s->link->park({});
    for (Side* s : {&to.a, &to.b}) s->link->play(0);
    CHECK(from.a.link->parked());
    CHECK_FALSE(to.a.link->parked());
  };
  const auto own = [](const Side& s) {
    Tracks out;
    forEachTrack(*s.ctx->doc(), [&](const Track& t, const Track*) { if (t.mixer.solo) out.push_back(t.id); });
    return out;
  };
  for (Side* s : {&y.a, &y.b}) s->solo(other), s->link->flush();
  y.same(100, 0.0f);
  change(y, x);
  for (Side* s : {&x.a, &x.b}) s->solo(mos), s->link->flush();
  x.same(300, 0.005f);
  x.hear(lead, mos);
  x.same(300, 0.005f);
  for (int round = 0; round < 2; ++round) {
    CAPTURE(round);
    change(x, y);
    CHECK(y.a.ctx->listening() == nullptr);
    CHECK(y.a.link->listening() == nullptr);
    CHECK(own(y.a) == other);
    y.same(300, 0.005f);
    if (round == 1) {  // somebody is listened to there, too: each has its own
      y.hear(Tracks{y.f.mos}, other);
      y.same(300, 0.005f);
    }
    change(y, x);
    REQUIRE(x.a.link->listening() != nullptr);
    CHECK(*x.a.link->listening() == lead);
    CHECK(own(x.a) == mos);
    x.same(300, 0.005f);
  }
  x.hear(std::nullopt, mos);  // the highlight goes: the user's own again
  x.same(300, 0.005f);
  change(x, y);
  REQUIRE(y.a.ctx->listening() != nullptr);
  CHECK(*y.a.ctx->listening() == Tracks{y.f.mos});
  y.same(300, 0.005f);
  y.hear(std::nullopt, other);
  y.same(300, 0.005f);
  CHECK(own(y.a) == other);
}

TEST_CASE("VS.19 link: an export and a save while somebody is listened to: the same bytes") {
  playback_fixture::Fixture f;
  Side s(f.snap());
  const fs::path dir = fs::temp_directory_path() / "pq_test_listening";
  fs::remove_all(dir);
  fs::create_directories(dir);
  const auto bytes = [](const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const auto written = [&](const std::string& name) {
    app::ExportRequest r;
    r.snapshot = s.ctx->doc();
    r.from = 0;
    r.to = kTicksPerWhole / 2;
    r.bits = app::ExportBits::Float32;
    r.folder = dir;
    r.baseName = name;
    r.jit = false;
    const auto rep = app::runExport(r);
    REQUIRE_MESSAGE(rep.ok(), (rep.ok() ? std::string() : rep.error().message));
    REQUIRE(s.ctx->saveProjectAs((dir / (name + "_project")).string()).ok());
    return std::pair{bytes(rep->files.at(0).path), bytes(dir / (name + "_project") / "project.pqd")};
  };
  const auto plain = written("plain");
  REQUIRE(plain.first.size() > 10000);
  REQUIRE(plain.second.size() > 1000);
  s.ctx->listen(Tracks{f.mos});
  const auto meanwhile = written("meanwhile");
  CHECK(meanwhile.first == plain.first);
  CHECK(meanwhile.second == plain.second);
  CHECK(s.ctx->listening() != nullptr);
  fs::remove_all(dir);
}
