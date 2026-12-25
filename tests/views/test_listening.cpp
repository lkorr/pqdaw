// VS.19: a solo that is a way of listening and no edit (ViewContext::listen, pressSolo): what the mixers' S buttons show and do, by
// real dispatch; the document, its history and what is saved know nothing of it; what ends it; random steps against a model.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "../../src/views/src/mixer/internal.h"
#include "mixer_fixture.h"
#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/serialize.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using pq::views::mixer::LiveToggle;

namespace {

using Tracks = std::vector<doc::TrackId>;

std::string soloed(const doc::Project& p) {
  std::string out;
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) { if (t.mixer.solo) out += (out.empty() ? "" : " ") + t.name; });
  return out;
}

// Drums, Bass, Keys (Piano, Pad), Lead, A Reverb, B Delay: Lead is soloed in the project (mixer_fixture.h).
struct Rig {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  MixerView* mixer = nullptr;
  uint32_t told = 0;
  ViewContext::Subscription sub;
  Rig() {
    REQUIRE(ctx.openProject(views::test::fixtureDir("mixer")).ok());
    ctx.setShelved(kNothingShelved);  // SV.1: the mixer view's strips are used here
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    mixer = findMixer(*shell);
    REQUIRE(arr != nullptr);
    REQUIRE(mixer != nullptr);
    d.tree().layoutNow();
    sub = ctx.observe([this](uint32_t bits) { told += (bits & view_change::kKeyboard) != 0 ? 1u : 0u; });
  }
  ~Rig() {
    sub = {};
    d.tree().setRoot(std::make_unique<Widget>());
  }
  doc::TrackId id(std::string_view name) const {
    doc::TrackId out;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) { if (t.name == name) out = t.id; });
    REQUIRE_MESSAGE(out.valid(), name);
    return out;
  }
  Tracks ids(std::initializer_list<const char*> names) const {
    Tracks out;
    for (const char* n : names) out.push_back(id(n));
    return out;
  }
  std::string heard() const {
    std::string out;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) { if (ctx.soloHeard(t)) out += (out.empty() ? "" : " ") + t.name; });
    return out;
  }
  std::string own() const { return soloed(*ctx.doc()); }
  size_t steps() const { return ctx.store().history().cursor(); }
  void edit(const doc::Command& c) { REQUIRE(ctx.store().dispatch(c).ok()); }
  LiveToggle& button(const char* track) const {
    Widget& sec = arr->header(id(track))->mixerSection();
    REQUIRE(sec.childCount() == 1);
    return static_cast<LiveToggle&>(*static_cast<MixerStrip&>(sec.child(0)).solo());
  }
  // The S in the track's header, by hand.
  void press(const char* track, Mods m = mod::kNone) {
    const IRect r = button(track).rect();
    REQUIRE_FALSE(r.empty());
    d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}, m);
  }
  // Who is lit, in the headers and in the mixer alike.
  std::string lit() {
    std::string out;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.kind == doc::TrackKind::Master) return;
      TrackHeader* h = arr->header(t.id);
      if (h == nullptr || h->mixerSection().childCount() != 1) return;
      const bool on = static_cast<MixerStrip&>(h->mixerSection().child(0)).solo()->on();
      if (const MixerStrip* s = mixer->strip(t.id); s != nullptr) CHECK(s->solo()->on() == on);
      if (on) out += (out.empty() ? "" : " ") + t.name;
    });
    return out;
  }
};

}  // namespace

TEST_CASE("VS.19 listening: heard as if soloed; the document is the very same, before, meanwhile and after") {
  Rig x;
  const doc::Snapshot was = x.ctx.doc();
  const size_t steps = x.steps();
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.heard() == "Lead");
  x.ctx.listen(x.ids({"Drums", "Pad"}));
  REQUIRE(x.ctx.listening() != nullptr);
  CHECK(x.heard() == "Drums Pad");
  CHECK(x.lit() == "Drums Pad");
  CHECK(x.told == 1);
  x.ctx.listen(x.ids({"Drums", "Pad"}));
  CHECK(x.told == 1);  // (the same: nobody is told)
  x.ctx.listen(Tracks{});  // to everybody
  CHECK(x.heard().empty());
  CHECK(x.lit().empty());
  CHECK(x.ctx.doc() == was);
  CHECK_FALSE(x.ctx.dirty());
  CHECK(x.steps() == steps);
  x.ctx.listen(std::nullopt);
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.lit() == "Lead");
  CHECK(x.ctx.doc() == was);
}

TEST_CASE("VS.19 listening: a save meanwhile writes the same bytes") {
  Rig x;
  const auto text = [](const std::string& dir) {
    std::ifstream f(dir + "/project.pqd", std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
  };
  const std::string dir = views::test::tempDir("listening");
  REQUIRE(x.ctx.saveProjectAs(dir).ok());
  const std::string plain = text(dir);
  REQUIRE(plain.size() > 1000);
  x.ctx.listen(x.ids({"Drums", "Pad"}));
  REQUIRE(x.ctx.saveProject().ok());
  CHECK(text(dir) == plain);
  x.ctx.listen(Tracks{});
  REQUIRE(x.ctx.saveProject().ok());
  CHECK(text(dir) == plain);
}

TEST_CASE("VS.19 listening: the mixer's S puts out who is but listened to, without a step; with the last the project's solo is back") {
  Rig x;
  const doc::Snapshot was = x.ctx.doc();
  const size_t steps = x.steps();
  x.ctx.listen(x.ids({"Drums", "Pad", "Bass"}));
  x.press("Drums");
  CHECK(x.lit() == "Bass Pad");
  x.press("Pad", mod::kCtrl);
  CHECK(x.lit() == "Bass");
  CHECK(x.ctx.listening() != nullptr);
  x.press("Bass");
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.lit() == "Lead");
  CHECK(x.ctx.doc() == was);
  CHECK(x.steps() == steps);
  // One of the project's own that is put out is an edit, as ever.
  x.ctx.listen(x.ids({"Lead", "Pad"}));
  x.press("Lead");
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.lit() == "Pad");
  CHECK(x.own() == "Pad");
  CHECK(x.steps() == steps + 1);
  REQUIRE(x.ctx.undo());
  CHECK(x.lit() == "Lead");
  CHECK(x.ctx.doc() == was);
}

TEST_CASE("VS.19 listening: the mixer's S that solos somebody ends it: one step from the project's solo to what is heard") {
  Rig x;
  const size_t steps = x.steps();
  x.ctx.listen(x.ids({"Drums"}));
  x.press("Pad", mod::kCtrl);
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.own() == "Drums Pad");
  CHECK(x.lit() == "Drums Pad");
  CHECK(x.steps() == steps + 1);
  REQUIRE(x.ctx.undo());
  CHECK(x.lit() == "Lead");
  REQUIRE(x.ctx.redo());
  CHECK(x.lit() == "Drums Pad");
  REQUIRE(x.ctx.undo());
  x.ctx.listen(x.ids({"Drums"}));
  x.press("Pad");
  CHECK(x.own() == "Pad");
  REQUIRE(x.ctx.undo());
  // From Drums to Lead alone, as the project has it: nothing to do but to listen no more, and redo is still there.
  const doc::Snapshot was = x.ctx.doc();
  x.ctx.listen(x.ids({"Drums"}));
  x.press("Lead");
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.lit() == "Lead");
  CHECK(x.ctx.doc() == was);
  CHECK(x.steps() == steps);
  CHECK(x.ctx.store().history().canRedo());
}

TEST_CASE("VS.19 listening: the S key is the mixer's S for the selected tracks") {
  Rig x;
  const size_t steps = x.steps();
  x.ctx.setSelectedTrack(x.id("Pad"));
  x.ctx.listen(x.ids({"Drums", "Pad"}));
  x.d.press("S");
  CHECK(x.lit() == "Drums");  // put out: no step
  CHECK(x.steps() == steps);
  x.d.press("S");  // soloed, in the project
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.own() == "Pad");
  CHECK(x.steps() == steps + 1);
}

TEST_CASE("VS.19 listening: other edits, their undo and gestures go past it; a solo that is undone or redone ends it") {
  Rig x;
  const doc::TrackId pad = x.id("Pad");
  const auto volume = [&] { return doc::findTrackPtr(*x.ctx.doc(), pad)->mixer.volumeDb; };
  x.press("Bass");  // (a step: Lead → Bass)
  x.ctx.listen(x.ids({"Drums"}));
  x.edit(doc::SetTrackVolume{pad, -3.0f});
  REQUIRE(x.ctx.store().beginGesture("Turn").ok());
  REQUIRE(x.ctx.store().dispatchReplacing(doc::SetTrackVolume{pad, -4.0f}).ok());
  x.ctx.listen(x.ids({"Drums", "Pad"}));
  REQUIRE(x.ctx.store().dispatchReplacing(doc::SetTrackVolume{pad, -5.0f}).ok());
  REQUIRE(x.ctx.store().commitGesture().ok());
  CHECK(x.lit() == "Drums Pad");
  REQUIRE(x.ctx.undo());
  CHECK(volume() == -3.0f);
  REQUIRE(x.ctx.redo());
  CHECK(volume() == -5.0f);
  CHECK(x.lit() == "Drums Pad");
  REQUIRE(x.ctx.undo());
  REQUIRE(x.ctx.undo());
  CHECK(x.lit() == "Drums Pad");
  REQUIRE(x.ctx.undo());  // Bass → Lead
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.lit() == "Lead");
  x.ctx.listen(x.ids({"Drums"}));
  REQUIRE(x.ctx.redo());
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.lit() == "Bass");
  // A track that comes back soloed, too.
  x.edit(doc::RemoveTrack{x.id("Bass")});
  x.ctx.listen(x.ids({"Drums"}));
  REQUIRE(x.ctx.undo());
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.lit() == "Bass");
}

TEST_CASE("VS.19 listening: it ends with the last of its tracks, also inside a group and by a redo, and with another project") {
  Rig x;
  x.ctx.listen(x.ids({"Drums", "Pad"}));
  x.edit(doc::RemoveTrack{x.id("Drums")});
  CHECK(x.lit() == "Pad");
  CHECK(x.ctx.listening() != nullptr);
  x.edit(doc::RemoveTrack{x.id("Keys")});  // (Pad is in it)
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.lit() == "Lead");
  REQUIRE(x.ctx.undo());
  CHECK(x.lit() == "Lead");
  x.ctx.listen(x.ids({"Pad"}));
  REQUIRE(x.ctx.redo());
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.lit() == "Lead");
  x.ctx.listen(x.ids({"Bass"}));
  const doc::Snapshot same = x.ctx.doc();
  x.ctx.store().reset(same);
  CHECK(x.ctx.listening() == nullptr);
  CHECK(x.lit() == "Lead");
  x.ctx.listen(x.ids({"Bass"}));
  x.ctx.newProject();
  CHECK(x.ctx.listening() == nullptr);
}

TEST_CASE("VS.19 listening: the S button tells the project's solo, one that is but listened to, and one that waits meanwhile apart") {
  Rig x;
  REQUIRE(x.d.enableGpu().ok());
  const auto look = [&](const char* track) {
    x.d.leave();
    x.d.step();
    const auto shot = x.d.render();
    REQUIRE(shot.ok());
    const IRect r = x.button(track).rect();
    const auto at = [&](int32_t px, int32_t py) {
      const uint8_t* c = shot->pixel(static_cast<uint32_t>(px), static_cast<uint32_t>(py));
      return std::array<uint8_t, 3>{c[0], c[1], c[2]};
    };
    return std::pair{at(r.x, r.y + r.h / 2), at(r.x + 2, r.y + 2)};  // its edge, its fill
  };
  const auto own = look("Lead"), dark = look("Bass");
  x.ctx.listen(x.ids({"Bass"}));
  const auto waits = look("Lead"), listened = look("Bass");
  CHECK(listened.second != dark.second);
  CHECK(listened.second != own.second);
  CHECK(listened.first != dark.first);
  CHECK(listened.first != own.first);  // lit all round
  CHECK(waits.second != own.second);
  CHECK(waits.second != dark.second);
  CHECK(waits.second != listened.second);
  x.ctx.listen(x.ids({"Lead", "Bass"}));
  CHECK(look("Lead") == own);  // heard, and the project's: as ever
  x.ctx.listen(std::nullopt);
  CHECK(look("Lead") == own);
  CHECK(look("Bass") == dark);
}

// The model: who is soloed in the project, who is listened to, and what of it an event ends. A second document gets the same edits and
// is never listened to: it is the same one all the time.
TEST_CASE("VS.19 listening: random steps in the mixer, the card, undo and the tracks against a model") {
  using Set = std::set<uint32_t>;
  const auto env = [](const char* n, int d) { const char* v = std::getenv(n); return v != nullptr ? std::atoi(v) : d; };
  const int rounds = env("PQ_LISTEN_ROUNDS", 12), from = env("PQ_LISTEN_SEED", 1);
  for (int round = from; round < from + rounds; ++round) {
    CAPTURE(round);
    FakeTransport port;
    ViewContext ctx(port);
    doc::DocumentStore twin;
    {
      doc::DocumentStore made;
      views::test::buildMixerProject(made);
      ctx.store().reset(made.current());
      twin.reset(made.current());
    }
    std::mt19937 rng(static_cast<uint32_t>(round));
    const auto of = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    const auto soloes = [](const doc::Project& p) { Set s; doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) { if (t.mixer.solo) s.insert(t.id.value); }); return s; };
    const auto there = [](const doc::Project& p) { std::vector<uint32_t> s; doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) { if (t.kind != doc::TrackKind::Master) s.push_back(t.id.value); }); return s; };
    std::optional<Set> listened;  // the model's (also who is deleted: undo brings him back)
    bool open = false;
    for (int i = 0; i < 400; ++i) {
      CAPTURE(i);
      const std::vector<uint32_t> all = there(*twin.current());
      if (all.empty()) break;
      const uint32_t t = all[of(static_cast<uint32_t>(all.size()))], what = of(16);
      const doc::Snapshot before = twin.current();
      const Set had = soloes(*before);
      const auto both = [&](const doc::Command& c, bool replacing = false) {
        REQUIRE((replacing ? ctx.store().dispatchReplacing(c) : ctx.store().dispatch(c)).ok());
        REQUIRE((replacing ? twin.dispatchReplacing(c) : twin.dispatch(c)).ok());
      };
      CAPTURE(what);
      if (what < 5) {
        Set to;
        for (const uint32_t k : all)
          if (of(4) == 0) to.insert(k);
        listened = what == 0 ? std::nullopt : std::optional(to);
        Tracks list;
        for (const uint32_t k : to) list.push_back(doc::TrackId{k});
        ctx.listen(what == 0 ? std::nullopt : std::optional(list));
      } else if (what < 9 && !open) {
        const bool additive = of(2) == 0;
        Set want = listened.value_or(had);
        const bool lit = want.count(t) != 0;
        if (lit) want.erase(t);
        else {
          if (!additive) want.clear();
          want.insert(t);
        }
        const size_t steps = ctx.store().history().cursor();
        const doc::TrackId pressed{t};
        const doc::ops::EditResult e = ctx.pressSolo({&pressed, 1}, additive);
        REQUIRE(e.ok());
        const bool putOut = listened && lit && had.count(t) == 0;
        Set wanted;  // … of those that are there
        for (const uint32_t k : want)
          if (std::find(all.begin(), all.end(), k) != all.end()) wanted.insert(k);
        CHECK(e->empty() == (putOut || wanted == had));
        if (!e->empty()) both(e->command);
        if (putOut && !std::includes(had.begin(), had.end(), wanted.begin(), wanted.end())) listened = want;
        else listened = std::nullopt;
        if (!putOut) CHECK(soloes(*ctx.doc()) == wanted);
        CHECK(ctx.store().history().cursor() == steps + (e->empty() ? 0u : 1u));
      } else {
        if (what == 9 || what == 10) both(doc::SetTrackVolume{doc::TrackId{t}, -static_cast<float>(of(20))}, open && what == 9);
        else if (what == 11 && all.size() > 4) both(doc::RemoveTrack{doc::TrackId{t}}, open && of(2) == 0);
        else if (what == 12) {
          for (doc::DocumentStore* s : {&ctx.store(), &twin}) REQUIRE((!open ? s->beginGesture("G") : i % 3 == 0 ? s->cancelGesture() : s->commitGesture()).ok());
          open = !open;
        } else if (what == 13 && open) both(doc::SetTrackSolo{doc::TrackId{t}, had.count(t) == 0}, true);
        else if (what < 15 && !open) CHECK(ctx.undo() == twin.undo());
        else if (!open) CHECK(ctx.redo() == twin.redo());
        const std::vector<uint32_t> now = there(*twin.current());
        const Set has = soloes(*twin.current());
        const bool moved = std::any_of(now.begin(), now.end(), [&](uint32_t k) { return (has.count(k) != 0) != (had.count(k) != 0); });
        const bool left = listened && (listened->empty() || std::any_of(now.begin(), now.end(), [&](uint32_t k) { return listened->count(k) != 0; }));
        if (twin.current() != before && (moved || !left)) listened = std::nullopt;
      }
      REQUIRE((ctx.listening() != nullptr) == listened.has_value());
      const Set want = listened.value_or(soloes(*twin.current()));
      doc::forEachTrack(*ctx.doc(), [&](const doc::Track& x, const doc::Track*) { CHECK(ctx.soloHeard(x) == (want.count(x.id.value) != 0)); });
      REQUIRE(*ctx.doc() == *twin.current());
      REQUIRE(ctx.store().history().cursor() == twin.history().cursor());
    }
    if (open) REQUIRE(ctx.store().cancelGesture().ok());
  }
}
