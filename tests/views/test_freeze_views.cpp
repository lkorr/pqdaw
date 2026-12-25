// FZ.4: Flatten (offered once the render plays), Bounce to New Track and Ctrl+J over audio clips start the app's render
// edits (a fake RenderEditPort records the jobs) through the same real dispatch.
// FZ.3 (docs/plans/RB.md FZ.3): the freeze UI through real window dispatch over the mixer fixture — the track menu's
// Freeze Track / Unfreeze Track (one undo step each; a group's freezes its members; freezing disarms; the arm button is
// disabled on a frozen track), a drag on a frozen track's clip does nothing and the status line explains with an
// Unfreeze button, the header's rendering progress / failure read from the freeze source only when its generation
// moves; the Device view's veil over a frozen track (a click explains, a kept block is marked running); goldens
// tracks-frozen and device-frozen.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/document/commands.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lower.h"
#include "pq/graph/types.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/render_edit_port.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
#include "pq/views/view_scenes.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr const char* kArr = "main/body/top/track-area/arrangement";

// A scripted freeze source: statuses by track, a generation the test moves, and how often the context read them.
struct FakeFreeze {
  std::vector<std::pair<doc::TrackId, FreezeView>> status;
  uint64_t gen = 1;
  int reads = 0;
  void set(doc::TrackId t, FreezeView::State s, float progress = 0.0f, std::string error = {}) {
    FreezeView v;
    v.state = s;
    v.progress = progress;
    v.error = std::move(error);
    for (auto& [id, old] : status)
      if (id == t) {
        old = v;
        ++gen;
        return;
      }
    status.emplace_back(t, v);
    ++gen;
  }
  FreezeSource source() {
    return {[this] { return gen; },
            [this](doc::TrackId t) {
              ++reads;
              for (const auto& [id, v] : status)
                if (id == t) return v;
              return FreezeView{};
            },
            [](doc::TrackId) { return graph::kNone; }};
  }
};

struct Fx {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;

  Fx() {
    REQUIRE(ctx.openProject(views::test::fixtureDir("mixer")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    d.tree().layoutNow();
  }
  ~Fx() { d.tree().setRoot(std::make_unique<Widget>()); }

  size_t history() const { return ctx.store().history().cursor(); }
  const doc::Track& track(std::string_view name) const {
    const doc::Track* found = nullptr;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (!found && t.name == name) found = &t;
    });
    REQUIRE_MESSAGE(found != nullptr, name);
    return *found;
  }
  TrackHeader& header(std::string_view name) {
    TrackHeader* h = arr->header(track(name).id);
    REQUIRE(h != nullptr);
    return *h;
  }
  Vec2 title(std::string_view name) {
    d.tree().layoutNow();
    const IRect t = header(name).titleRect();
    return {static_cast<float>(t.x + t.w / 3), static_cast<float>(t.y + t.h / 2)};
  }
  OverlayLayer& layer() {
    OverlayLayer* l = OverlayLayer::of(*arr);
    REQUIRE(l != nullptr);
    return *l;
  }
  // Right-click the track's title and pick `item` from the track menu.
  void menu(std::string_view name, std::string_view item) {
    d.click(title(name), mod::kNone, PointerButton::Right);
    d.step();
    REQUIRE(layer().openCount() >= 1);
    views::test::clickMenuItem(d, layer(), item);
  }
  Control* arm(std::string_view name) {
    Widget& sec = header(name).mixerSection();
    REQUIRE(sec.childCount() == 1);
    return dynamic_cast<Control*>(sec.child(0).find("arm"));
  }
  Button* statusAction() { return dynamic_cast<Button*>(d.find("main/status-bar/status-action")); }
};

}  // namespace

TEST_CASE("freeze UI: the track menu freezes (one step, disarmed, arm disabled) and unfreezes the track") {
  Fx f;
  REQUIRE(f.track("Bass").mixer.arm);
  Control* arm = f.arm("Bass");
  REQUIRE(arm != nullptr);
  CHECK(arm->enabled());
  const size_t h = f.history();
  f.menu("Bass", "Freeze Track");
  CHECK(f.track("Bass").frozen);
  CHECK_FALSE(f.track("Bass").mixer.arm);  // disarmed in the same step: a frozen track records nothing
  CHECK(f.history() == h + 1);
  CHECK(f.ctx.store().history().entries()[h].label == "Freeze Track");
  CHECK(f.header("Bass").frozen());
  CHECK_FALSE(f.header("Bass").freezeBadgeRect().empty());
  CHECK_FALSE(f.arm("Bass")->enabled());
  // A click on the disabled arm does nothing.
  {
    const IRect r = f.arm("Bass")->rect();
    f.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
    CHECK_FALSE(f.track("Bass").mixer.arm);
    CHECK(f.history() == h + 1);
  }
  // The menu now offers Unfreeze Track; Flatten is disabled until the track plays its render (no source here: never).
  f.d.click(f.title("Bass"), mod::kNone, PointerButton::Right);
  f.d.step();
  auto* m = dynamic_cast<Menu*>(f.layer().top());
  REQUIRE(m != nullptr);
  bool flatten = false, freeze = false;
  for (size_t i = 0; i < m->items().size(); ++i) {
    if (m->items()[i].label == "Flatten") flatten = !m->selectable(static_cast<int32_t>(i));
    if (m->items()[i].label == "Freeze Track") freeze = true;
  }
  CHECK(flatten);
  CHECK_FALSE(freeze);
  views::test::clickMenuItem(f.d, f.layer(), "Unfreeze Track");
  CHECK_FALSE(f.track("Bass").frozen);
  CHECK(f.history() == h + 2);
  CHECK(f.arm("Bass")->enabled());
  CHECK_FALSE(f.header("Bass").frozen());
  // Undo: frozen again (and Ctrl+Z once more: armed and unfrozen).
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);
  CHECK(f.track("Bass").frozen);
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Action);
  CHECK_FALSE(f.track("Bass").frozen);
  CHECK(f.track("Bass").mixer.arm);
}

TEST_CASE("freeze UI: a group's menu freezes its MIDI members (one step); returns cannot be frozen") {
  Fx f;
  const size_t h = f.history();
  f.menu("Keys", "Freeze Track");
  CHECK(f.track("Piano").frozen);
  CHECK(f.track("Pad").frozen);
  CHECK_FALSE(f.track("Keys").frozen);  // a group is a container: its members are frozen
  CHECK_FALSE(f.track("Drums").frozen);
  CHECK(f.history() == h + 1);
  CHECK(f.header("Piano").frozen());
  // The group's menu now unfreezes them (every member frozen).
  f.menu("Keys", "Unfreeze Track");
  CHECK_FALSE(f.track("Piano").frozen);
  CHECK_FALSE(f.track("Pad").frozen);
  // A return's menu offers Freeze Track disabled.
  f.d.click(f.title("A Reverb"), mod::kNone, PointerButton::Right);
  f.d.step();
  auto* m = dynamic_cast<Menu*>(f.layer().top());
  REQUIRE(m != nullptr);
  bool found = false;
  for (size_t i = 0; i < m->items().size(); ++i)
    if (m->items()[i].label == "Freeze Track") {
      found = true;
      CHECK_FALSE(m->selectable(static_cast<int32_t>(i)));
    }
  CHECK(found);
}

TEST_CASE("freeze UI: a drag on a frozen clip does nothing; the status line explains and its Unfreeze unfreezes") {
  Fx f;
  const doc::Track& drums = f.track("Drums");
  REQUIRE_FALSE(drums.clips.empty());
  const doc::ClipRef beat{drums.id, drums.clips[0].id};
  const Ticks start0 = drums.clips[0].start();
  f.menu("Drums", "Freeze Track");
  REQUIRE(f.track("Drums").frozen);
  const size_t h = f.history();
  f.d.tree().layoutNow();
  const IRect box = f.arr->clipRect(beat);
  REQUIRE_FALSE(box.empty());
  const Vec2 grab{static_cast<float>(box.x) + 20.0f, static_cast<float>(box.y) + 6.0f};  // the title strip: a move
  f.d.drag(grab, {grab.x + 120.0f, grab.y}, 6);
  CHECK(f.history() == h);
  CHECK(f.track("Drums").clips[0].start() == start0);
  CHECK(f.ctx.status() == doc::kFrozenRefusal);
  CHECK(f.arr->clipSelected(beat.clip));  // the press still selects (view state)
  // The status line offers Unfreeze: a click unfreezes the track (one step); then the same drag moves the clip.
  f.d.step();
  f.d.tree().layoutNow();
  Button* act = f.statusAction();
  REQUIRE(act != nullptr);
  REQUIRE(act->visible());
  CHECK(act->text() == "Unfreeze");
  const IRect ar = act->rect();
  f.d.click({static_cast<float>(ar.x + ar.w / 2), static_cast<float>(ar.y + ar.h / 2)});
  CHECK_FALSE(f.track("Drums").frozen);
  CHECK(f.history() == h + 1);
  f.d.step();
  f.d.tree().layoutNow();
  CHECK_FALSE(f.statusAction()->visible());
  f.d.drag(grab, {grab.x + 120.0f, grab.y}, 6);
  CHECK(f.track("Drums").clips[0].start() != start0);
  // A refused key edit (Delete on the frozen clip) names the selected frozen track and offers Unfreeze too.
  REQUIRE(f.ctx.store().undo());
  REQUIRE(f.ctx.store().dispatch(doc::SetTrackFrozen{drums.id, true}).ok());
  f.arr->selectClips(std::vector<doc::ClipRef>{beat}, false);
  f.ctx.setSelectedTrack(drums.id);
  const size_t h2 = f.history();
  (void)f.arr->deleteSelection();
  CHECK(f.history() == h2);
  CHECK(f.ctx.status().find(doc::kFrozenRefusal) != std::string::npos);
  CHECK(static_cast<bool>(f.ctx.statusAction()));
}

TEST_CASE("freeze UI: the header shows rendering progress and a failure from the source, read only when its generation moves") {
  Fx f;
  FakeFreeze src;
  f.ctx.setFreezeSource(src.source());
  const doc::TrackId bass = f.track("Bass").id;
  f.menu("Bass", "Freeze Track");
  src.set(bass, FreezeView::State::Rendering, 0.25f);
  f.d.advance(0.3);  // the arrangement polls at 10 Hz while a render is not final
  CHECK(f.header("Bass").freezeShown().state == FreezeView::State::Rendering);
  CHECK(f.header("Bass").freezeShown().progress == doctest::Approx(0.25f));
  CHECK(std::string(f.header("Bass").tooltip()).find("25 %") != std::string::npos);
  // Nothing moves: the source is not read again (one atomic read of the generation per poll).
  const int reads = src.reads;
  f.d.advance(0.5);
  CHECK(src.reads == reads);
  src.set(bass, FreezeView::State::Rendering, 0.75f);
  f.d.advance(0.2);
  CHECK(f.header("Bass").freezeShown().progress == doctest::Approx(0.75f));
  src.set(bass, FreezeView::State::Failed, 0.0f, "disk full");
  f.d.advance(0.2);
  CHECK(f.header("Bass").freezeShown().state == FreezeView::State::Failed);
  CHECK(std::string(f.header("Bass").tooltip()) == "Freeze failed: disk full (the track plays live)");
  // Final: the polling stops (no timer, no reads).
  CHECK_FALSE(f.ctx.freezeBusy());
  const int r2 = src.reads;
  src.gen += 0;  // unchanged
  f.d.advance(1.0);
  CHECK(src.reads == r2);
  // The link reports a result itself (ProjectLink calls pollFreeze): Ready shows at once.
  src.set(bass, FreezeView::State::Ready, 1.0f);
  CHECK(f.ctx.pollFreeze());
  CHECK(f.header("Bass").freezeShown().state == FreezeView::State::Ready);
  CHECK(std::string(f.header("Bass").tooltip()).find("plays its render") != std::string::npos);
  // No frozen track: no slot function (the cable views lower as unfrozen).
  CHECK(static_cast<bool>(f.ctx.frozenSlotOf()));
  REQUIRE(f.ctx.store().dispatch(doc::SetTrackFrozen{bass, false}).ok());
  (void)f.ctx.pollFreeze();
  CHECK_FALSE(static_cast<bool>(f.ctx.frozenSlotOf()));
  CHECK(f.header("Bass").freezeShown().state == FreezeView::State::None);
}

namespace {

// FZ.4: records the render edits the views ask for.
struct FakeRenderEdits final : RenderEditPort {
  std::vector<RenderEditJob> jobs;
  bool start(const RenderEditJob& j) override {
    jobs.push_back(j);
    return true;
  }
  bool busy() const override { return false; }
  void cancel() override {}
};

bool itemEnabled(Fx& f, std::string_view track, std::string_view label) {
  f.d.click(f.title(track), mod::kNone, PointerButton::Right);
  f.d.step();
  auto* m = dynamic_cast<Menu*>(f.layer().top());
  REQUIRE(m != nullptr);
  bool enabled = false, found = false;
  for (size_t i = 0; i < m->items().size(); ++i)
    if (m->items()[i].label == label) {
      found = true;
      enabled = m->selectable(static_cast<int32_t>(i));
    }
  REQUIRE_MESSAGE(found, label);
  f.d.press("Escape");
  f.d.step();
  return enabled;
}

}  // namespace

TEST_CASE("render edits: Flatten is offered once the frozen track plays its render; Bounce to New Track from the menu") {
  Fx f;
  FakeRenderEdits port;
  FakeFreeze src;
  f.ctx.setFreezeSource(src.source());
  const doc::TrackId bass = f.track("Bass").id;
  // Without a port: the status line says why, nothing changes.
  const size_t h0 = f.history();
  f.menu("Drums", "Bounce to New Track");
  CHECK(f.ctx.status().find("needs the audio engine") != std::string::npos);
  CHECK(f.history() == h0);
  f.ctx.setRenderEditPort(&port);
  CHECK_FALSE(itemEnabled(f, "Bass", "Flatten"));  // not frozen
  f.menu("Bass", "Freeze Track");
  src.set(bass, FreezeView::State::Rendering, 0.5f);
  (void)f.ctx.pollFreeze();
  CHECK_FALSE(itemEnabled(f, "Bass", "Flatten"));  // frozen, still rendering
  src.set(bass, FreezeView::State::Ready, 1.0f);
  (void)f.ctx.pollFreeze();
  REQUIRE(itemEnabled(f, "Bass", "Flatten"));
  const size_t h = f.history();
  f.menu("Bass", "Flatten");
  REQUIRE(port.jobs.size() == 1);
  CHECK(port.jobs[0].kind == RenderEditJob::Kind::Flatten);
  CHECK(port.jobs[0].tracks == std::vector<doc::TrackId>{bass});
  CHECK(f.history() == h);  // the edit lands when the app's render is done
  // Bounce to New Track: the whole track (no time selection); a group bounces its members.
  f.menu("Drums", "Bounce to New Track");
  REQUIRE(port.jobs.size() == 2);
  CHECK(port.jobs[1].kind == RenderEditJob::Kind::Bounce);
  CHECK(port.jobs[1].tracks == std::vector<doc::TrackId>{f.track("Drums").id});
  CHECK_FALSE(port.jobs[1].range);
  f.menu("Keys", "Bounce to New Track");
  REQUIRE(port.jobs.size() == 3);
  CHECK(port.jobs[2].tracks == std::vector<doc::TrackId>{f.track("Piano").id, f.track("Pad").id});
  f.ctx.setRenderEditPort(nullptr);
}

TEST_CASE("TA.1: 0 brings a deactivated track back") {
  Fx f;
  const doc::TrackId bass = f.track("Bass").id;
  REQUIRE(f.ctx.store().dispatch(doc::SetTrackActive{bass, false}).ok());
  f.d.step();
  f.d.click(f.title("Bass"));
  f.d.step();
  const size_t h = f.history();
  CHECK(f.d.press("0") == KeyResult::Action);
  CHECK(f.track("Bass").active);
  CHECK_FALSE(f.track("Bass").mixer.mute);
  CHECK(f.history() == h + 1);
}

TEST_CASE("render edits: Ctrl+J over a time selection on an audio track asks for its consolidation render") {
  Fx f;
  FakeRenderEdits port;
  f.ctx.setRenderEditPort(&port);
  // An audio track with one clip (the file is never read: the port is a fake).
  doc::IdSource& ids = f.ctx.store().ids();
  auto tr = doc::ops::createTrack(*f.ctx.doc(), ids, doc::TrackKind::Audio, f.track("Drums").id, "Vox");
  REQUIRE(tr.ok());
  REQUIRE(f.ctx.store().dispatch(tr->command).ok());
  const doc::TrackId vox = tr->tracks.at(0);
  doc::SampleRef s;
  s.id = ids.sample();
  s.path = "samples/vox.wav";
  s.frames = 8 * 48000;
  s.channels = 1;
  s.displayName = "vox";
  const doc::ops::NewAudioClip nc{vox, 0, s.id, {}};
  auto add = doc::ops::addAudioClips(*f.ctx.doc(), ids, std::span<const doc::SampleRef>(&s, 1),
                                     std::span<const doc::ops::NewAudioClip>(&nc, 1));
  REQUIRE(add.ok());
  REQUIRE(f.ctx.store().dispatch(add->command).ok());
  f.d.step();
  f.d.tree().layoutNow();
  const doc::ClipRef clip{vox, f.track("Vox").clips.at(0).id};
  const IRect box = f.arr->clipRect(clip);
  REQUIRE_FALSE(box.empty());
  // A range drag in the clip's body, then Ctrl+J.
  const float y = static_cast<float>(box.y) + 0.75f * static_cast<float>(box.h);
  f.d.drag({static_cast<float>(box.x) + 0.2f * static_cast<float>(box.w), y},
           {static_cast<float>(box.x) + 0.6f * static_cast<float>(box.w), y}, 6);
  REQUIRE(f.arr->selection().range);
  REQUIRE(f.arr->selection().time.has_value());
  const size_t h = f.history();
  CHECK(f.d.press("Ctrl+J") == KeyResult::Action);
  REQUIRE(port.jobs.size() == 1);
  CHECK(port.jobs[0].kind == RenderEditJob::Kind::Consolidate);
  CHECK(port.jobs[0].tracks == std::vector<doc::TrackId>{vox});
  CHECK(port.jobs[0].range);
  CHECK(port.jobs[0].from == f.arr->selection().time->start);
  CHECK(port.jobs[0].to == f.arr->selection().time->end);
  CHECK(f.history() == h);  // no MIDI track in the range: nothing else changed
  // A frozen audio track is refused at once (status line with Unfreeze).
  REQUIRE(f.ctx.store().dispatch(doc::SetTrackFrozen{vox, true}).ok());
  CHECK(f.d.press("Ctrl+J") == KeyResult::Action);
  CHECK(port.jobs.size() == 1);
  CHECK(f.ctx.status().find(doc::kFrozenRefusal) != std::string::npos);
  f.ctx.setRenderEditPort(nullptr);
}

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

void checkGolden(const char* scene, const char* fixture, const doc::DeviceLibrary* lib = nullptr) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, fixture != nullptr ? views::test::fixtureDir(fixture) : std::string(), w, h, {}, o, lib);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + scene + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(scene) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(scene, *img, *ref, true, &d));
  MESSAGE(std::string(scene) << ": " << pq::ui::test::describe(d));
}

}  // namespace

TEST_CASE("freeze UI: the Device view veils a frozen track's blocks; a click explains; a kept block is marked running" * doctest::test_suite("shelved")) {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&library());
  TestDriver d{2200, 800};
  ctx.setShelved(kNothingShelved);
  auto built = buildViewScene("device-frozen", d.tree(), ctx);
  REQUIRE_MESSAGE(built.ok(), (built.ok() ? "" : built.error().message));
  std::unique_ptr<Shell> shell = std::move(*built);
  d.tree().layoutNow();
  DeviceChainView* v = findDeviceChain(*shell);
  REQUIRE(v != nullptr);
  const doc::Track* keys = nullptr;
  doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (t.name == "Keys") keys = &t;
  });
  REQUIRE(keys != nullptr);
  REQUIRE(keys->frozen);
  REQUIRE(v->track() == keys->id);
  // The kept blocks: the Saturator (cabled into Mod) and the instrument feeding it; the Utility after it is not.
  const doc::FrozenKeep keep = doc::frozenKeep(*ctx.doc(), *keys);
  const std::vector<doc::DeviceId> order = v->shownOrder();
  REQUIRE(order.size() >= 3);
  const doc::DeviceId util = order.back();
  CHECK(std::find(keep.blocks.begin(), keep.blocks.end(), order[order.size() - 2]) != keep.blocks.end());
  CHECK(std::find(keep.blocks.begin(), keep.blocks.end(), util) == keep.blocks.end());
  Widget* veil = v->find("scroll/chain/frozen-veil");
  REQUIRE(veil != nullptr);
  CHECK(veil->visible());
  // A click on the Utility's frame reaches the veil, not the panel: nothing changes, the status line explains.
  const size_t h = ctx.store().history().cursor();
  Widget* uf = v->frameOf(util);
  REQUIRE(uf != nullptr);
  const IRect ur = uf->rect();
  REQUIRE(ur.right() <= v->chainViewport().right());  // in view
  d.click({static_cast<float>(ur.x + ur.w / 2), static_cast<float>(ur.y + ur.h / 2)});
  CHECK(ctx.status() == doc::kFrozenRefusal);
  d.press("Delete");  // the Device view's Delete: refused by the apply rule (nothing selected to delete, or refused)
  CHECK(ctx.store().history().cursor() == h);
  CHECK(ctx.status().find(doc::kFrozenRefusal) != std::string::npos);
  REQUIRE(static_cast<bool>(ctx.statusAction()));
  ctx.runStatusAction();  // Unfreeze: the veil goes, the blocks are editable again
  CHECK_FALSE(doc::findTrackPtr(*ctx.doc(), keys->id)->frozen);
  d.step();
  d.tree().layoutNow();
  CHECK(v->find("scroll/chain/frozen-veil") == nullptr);
  d.tree().setRoot(std::make_unique<Widget>());
}

TEST_CASE("VS.53 circuit: a frozen track's cables and blocks are inactive while its render plays, whoever lowered the project") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&library());
  TestDriver d{1600, 900};
  ctx.setShelved(kNothingShelved);  // SV.1: the scene that makes this project shows it in the Device view
  auto built = buildViewScene("device-frozen", d.tree(), ctx);  // (Keys: instrument -> Saturator, which plays on into Mod -> Utility)
  REQUIRE_MESSAGE(built.ok(), (built.ok() ? "" : built.error().message));
  std::unique_ptr<Shell> shell = std::move(*built);
  doc::TrackId keys;
  doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (t.name == "Keys") keys = t.id;
  });
  REQUIRE(keys.valid());
  uint64_t gen = 100;
  uint32_t slot = graph::kNone;  // none: still rendering, the track plays live
  float progress = 0.1f;
  ctx.setFreezeSource({[&] { return gen; },
                       [&](doc::TrackId t) {
                         FreezeView v;
                         if (t != keys) return v;
                         v.state = slot == graph::kNone ? FreezeView::State::Rendering : FreezeView::State::Ready;
                         v.progress = slot == graph::kNone ? progress : 1.0f;
                         return v;
                       },
                       [&](doc::TrackId t) { return t == keys ? slot : graph::kNone; }});
  const auto slotOf = [&](doc::TrackId t) { return t == keys ? slot : graph::kNone; };
  const auto compiled = [&](uint32_t with) {  // the link's lowering, its render in slot `with`
    doc::LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.frozenSlotOf = [&, with](doc::TrackId t) { return t == keys ? with : graph::kNone; };
    auto low = doc::lower(*ctx.doc(), lo);
    REQUIRE(low.ok());
    return std::make_shared<const doc::LoweredProject>(std::move(*low));
  };
  project_patch::ProjectPatchView* v = findProjectPatch(*shell);
  REQUIRE(v != nullptr);
  // What is drawn as replaced: the cables that the playback's lowering has no more and the live one has, and nothing else; and the blocks.
  struct Dim {
    size_t cables = 0, blocks = 0;
    bool operator==(const Dim&) const = default;
  };
  const auto drawn = [&](const char* when) {
    INFO(when);
    d.tree().layoutNow();
    Dim n;
    const auto stateIn = [](const std::vector<doc::WireState>& in, doc::WireId w) {
      const auto it = std::find_if(in.begin(), in.end(), [&](const doc::WireState& s) { return s.id == w; });
      REQUIRE(it != in.end());
      return it->status;
    };
    const std::vector<doc::WireState> plays = doc::wireStates(*ctx.doc(), library(), slotOf), live = doc::wireStates(*ctx.doc(), library());
    const project_patch::ProjectPatch& pp = v->patch();
    for (const project_patch::Edge& e : pp.edges) {
      if (!e.wire.valid()) continue;
      INFO("wire " << e.wire.value);
      CHECK(e.frozen == (stateIn(plays, e.wire) == doc::WireStatus::Inactive && stateIn(live, e.wire) != doc::WireStatus::Inactive));
    }
    const project_patch::ProjectScene& sc = v->scene();
    for (size_t w = 0; w < sc.modelEdge.size(); ++w) {
      if (sc.modelEdge[w] == graph::kNone || !pp.edges[sc.modelEdge[w]].frozen) continue;
      CHECK(sc.scene->wires[w].style.rate == circuit::WireRate::Const);
      ++n.cables;
    }
    for (const project_patch::Node& b : pp.nodes) {
      if (!b.frozen) continue;
      CHECK(pp.bands[b.band].track == keys);
      ++n.blocks;
    }
    CHECK(project_patch::checkAgainstGraph(pp, *ctx.doc(), *v->lowered()) == "");
    return n;
  };
  const auto picture = [&](const char* name) {
    if (const char* dir = std::getenv("PQ_FREEZE_PICTURES"); dir != nullptr && *dir != '\0') {  // to look at
      auto img = d.render();
      if (img.ok()) (void)writePng(std::string(dir) + "/circuit_" + name + ".png", *img);
    }
  };
  // How the canvas draws the track: each block veiled or not and with which word (canvas.cpp), each cable's rate in the scene and its marks.
  const auto look = [&] {
    d.tree().layoutNow();
    const project_patch::ProjectPatch& pp = v->patch();
    const project_patch::ProjectScene& sc = v->scene();
    const auto ours = [&](uint32_t node) { return pp.nodes[node].band < pp.bands.size() && pp.bands[pp.nodes[node].band].track == keys; };
    std::vector<std::string> lines;
    for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
      const project_patch::Node& b = pp.nodes[i];
      if (b.kind != project_patch::NodeKind::Device || !ours(i)) continue;
      const bool veiled = (!b.lowered && !b.noteStage) || !b.active || !pp.bands[b.band].active || b.frozen;
      std::string line = "block " + std::to_string(b.device.value) + ": ";
      line += !veiled ? "plays" : b.missing ? "missing" : !b.active ? "off" : b.frozen ? "frozen" : "inactive";
      for (const project_patch::Port& p : b.inputs) line += p.notesRefused ? " !" : "";
      lines.push_back(std::move(line));
    }
    for (size_t w = 0; w < sc.modelEdge.size(); ++w) {
      if (sc.modelEdge[w] == graph::kNone) continue;
      const project_patch::Edge& e = pp.edges[sc.modelEdge[w]];
      if (!ours(e.from) && !ours(e.to)) continue;
      lines.push_back("cable " + std::to_string(e.wire.value) + "." + std::to_string(e.hop) + ": rate " +
                      std::to_string(static_cast<int>(sc.scene->wires[w].style.rate)) + (e.delayed ? " z1" : "") + (e.notesRefused ? " !" : ""));
    }
    std::sort(lines.begin(), lines.end());
    std::string all;
    for (const std::string& l : lines) all += l + "\n";
    return all;
  };
  v->setShown(true, false);
  const Dim live = drawn("still rendering: live");
  const std::string liveLook = look();
  picture("rendering");
  // Its progress alone lowers nothing here.
  const uint64_t shared0 = v->stats().sharedLowerings;
  const doc::LoweredProject* was = v->lowered();
  progress = 0.6f, ++gen;
  REQUIRE(ctx.pollFreeze());
  CHECK(v->lowered() == was);
  // The render plays: without an edit, and without a lowering, the circuit shows it.
  slot = 7, ++gen;
  REQUIRE(ctx.pollFreeze());
  const Dim frozen = drawn("its render plays");
  const std::string frozenLook = look();
  CHECK(frozenLook != liveLook);
  picture("playing");
  CHECK(v->lowered() == was);
  CHECK(live == Dim{});
  CHECK(frozen == Dim{2, 1});  // (Saturator -> Utility -> the mixer, and the Utility: the others feed Mod)
  // Hidden, edited and shown again, with the link's lowering of this very document at hand: with the render in it or from before there was
  // one, the picture is the same.
  const auto hiddenEdit = [&](const char* name) {
    v->setShown(false, false);
    REQUIRE(ctx.store().dispatch(doc::RenameTrack{keys, name}).ok());
    const auto t = doc::ops::createTrack(*ctx.doc(), ctx.store().ids(), doc::TrackKind::Midi, {}, name);
    REQUIRE(t.ok());
    REQUIRE(ctx.store().dispatch(t->command).ok());
  };
  ctx.setLoweringProvided(true);
  hiddenEdit("Keys 2");
  ctx.setLowering(ctx.docSerial(), ctx.doc(), compiled(slot));
  v->setShown(true, false);
  CHECK(v->stats().sharedLowerings == shared0 + 1);
  CHECK(drawn("the link's lowering, the render playing") == frozen);
  CHECK(look() == frozenLook);
  // The render falls away while that lowering is the one that is shown, the document as it was: it has none of these blocks, so it is of no
  // use now, neither as the one the circuit has nor as the link's nor as the one all circuits share.
  slot = graph::kNone, ++gen;
  REQUIRE(ctx.pollFreeze());
  CHECK(drawn("the render fell away under the link's lowering") == live);
  CHECK(look() == liveLook);
  CHECK(v->stats().sharedLowerings == shared0 + 1);
  slot = 7, ++gen;
  REQUIRE(ctx.pollFreeze());
  CHECK(drawn("the render plays again") == frozen);
  CHECK(look() == frozenLook);
  hiddenEdit("Keys 3");
  ctx.setLowering(ctx.docSerial(), ctx.doc(), compiled(graph::kNone));
  v->setShown(true, false);
  CHECK(v->stats().sharedLowerings == shared0 + 2);
  CHECK(drawn("the link's lowering is from before the render") == frozen);
  CHECK(look() == frozenLook);
  // With a render that plays no more it is not taken.
  hiddenEdit("Keys 4");
  ctx.setLowering(ctx.docSerial(), ctx.doc(), compiled(slot + 1));
  v->setShown(true, false);
  CHECK(v->stats().sharedLowerings == shared0 + 2);
  CHECK(drawn("the link's lowering has another render") == frozen);
  CHECK(look() == frozenLook);
  // Unfrozen: all of it is back, with the source still naming the slot.
  const doc::TrackId one[1] = {keys};
  REQUIRE(ctx.setTracksFrozen(one, false));
  (void)ctx.pollFreeze();
  slot = graph::kNone;
  CHECK(drawn("unfrozen") == live);
  CHECK(look() == liveLook);
  d.tree().setRoot(std::make_unique<Widget>());
}

// The marks that only a lowering with the track live has: the z^-1 of a cable that closes a loop, the "!" of one that carries no note signal.
TEST_CASE("VS.53 circuit: a frozen track's cables have no mark of the live track, whoever lowered the project") {
  doc::DocumentStore store;
  const auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId pad = run(doc::ops::createTrack(*store.current(), store.ids(), doc::TrackKind::Midi, {}, "Pad")).tracks.at(0);
  const doc::DeviceId vca = run(doc::ops::addDevice(*store.current(), store.ids(), pad, "module:vca", doc::DeviceKind::AudioEffect)).devices.at(0);
  doc::DeviceId synth;
  std::vector<doc::DeviceId> closed;  // (every group but the instrument, which shows its inside)
  for (const doc::DevicePtr& b : doc::findTrackPtr(*store.current(), pad)->devices) {
    if (!doc::isGroupDevice(*b)) continue;
    if (doc::isInstrumentGroup(*store.current(), b->id)) synth = b->id;
    else closed.push_back(b->id);
  }
  REQUIRE(synth.valid());
  doc::Wire loop, deaf;
  loop.id = store.ids().wire(), loop.from = vca, loop.to = vca;
  deaf.id = store.ids().wire(), deaf.from = synth, deaf.port = std::string(doc::kGroupInPort);
  deaf.to = test_blocks::member(*store.current(), synth, "Envelope");
  REQUIRE(store.dispatch(doc::AddWire{loop}).ok());
  REQUIRE(store.dispatch(doc::AddWire{deaf}).ok());
  REQUIRE(store.dispatch(doc::SetTrackFrozen{pad, true}).ok());
  const doc::Project& p = *store.current();
  const auto lowered = [&](const std::function<uint32_t(doc::TrackId)>& slots) {
    doc::LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.frozenSlotOf = slots;
    auto low = doc::lower(p, lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    return std::move(*low);
  };
  const std::function<uint32_t(doc::TrackId)> slots = [&](doc::TrackId t) { return t == pad ? 7u : graph::kNone; };
  const doc::LoweredProject own = lowered({}), links = lowered(slots);
  const doc::FrozenParts parts = doc::frozenParts(p, slots), nothing{};
  size_t frozen = 0;  // cables of the last one that are
  const auto marks = [&](const doc::LoweredProject& low, const doc::FrozenParts& replaced) {
    project_patch::LayoutOptions o;
    o.closedGroups = closed;
    o.frozen = &replaced;
    const project_patch::ProjectPatch pp = project_patch::buildProjectPatch(p, low, &library(), o);
    CHECK(project_patch::checkAgainstGraph(pp, p, low) == "");
    size_t delayed = 0, refused = 0, inputs = 0;
    frozen = 0;
    for (const project_patch::Edge& e : pp.edges) delayed += e.delayed ? 1 : 0, refused += e.notesRefused ? 1 : 0, frozen += e.frozen ? 1 : 0;
    for (const project_patch::Node& n : pp.nodes)
      for (const project_patch::Port& in : n.inputs) inputs += in.notesRefused ? 1 : 0;
    return "delayed " + std::to_string(delayed) + ", no notes " + std::to_string(refused) + " at " + std::to_string(inputs) + " inputs";
  };
  CHECK(marks(own, nothing) == "delayed 1, no notes 1 at 1 inputs");  // live: both are there
  CHECK(frozen == 0);
  CHECK(marks(own, parts) == "delayed 0, no notes 0 at 0 inputs");
  const size_t mine = frozen;
  CHECK(mine > 2);
  CHECK(marks(links, parts) == "delayed 0, no notes 0 at 0 inputs");
  CHECK(frozen == mine);
}

TEST_CASE("render: tracks-frozen over tests/views/fixtures/mixer matches the golden image") { checkGolden("tracks-frozen", "mixer"); }

TEST_CASE("render: device-frozen matches the golden image" * doctest::test_suite("shelved")) { checkGolden("device-frozen", nullptr, &library()); }
