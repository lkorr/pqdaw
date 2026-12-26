// DR.4 (docs/plans/DR.md "DR.4"; pq/document/note_devices.h the Drum Sequencer's panel; views panel/
// drum_seq_elements.cpp): the Drum Sequencer's device panel — the Feel menu and seven knobs in one row, the setup row,
// and the pattern view of the bar (doc::drumPattern: the stage's own functions offline). Goldens drawn standalone (the
// default bar; a 3L 5s groove section with the phrase's fill bar playing, a step lit; no kit; 2x). Real dispatch through
// the shell's Device view (window → chain → panel host → face → element): a Density knob drag changes the pattern view
// (one undo step, a param write: not structural), a Feel picked from its menu, the bar chip stepping through the phrase
// (view state: no undo step). The pattern is recomputed only when its inputs change. Every control carries its help line.
// The preset: "Drum Machine" placed on a MIDI track is a Drum Sequencer before a Drum Sampler whose pads have roles.
// DS.3: the selected drum's values (drummix) behind a chevron, closed by default; real dispatch opens it, picks a drum
// by its name and drags its sliders / clicks its cells. DF.2: they open BELOW the grid (closed: the top row alone, the
// size it had; open: taller, as wide), and the grid follows the track's groove as it is edited (GL.7 lanes too).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../document/groove_util.h"
#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/core/note_stage_status.h"
#include "pq/document/devices.h"
#include "pq/document/drum_kit.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/groove.h"
#include "pq/document/main_path.h"
#include "pq/document/note_devices.h"
#include "pq/document/note_pattern.h"
#include "pq/core/meter_grouping.h"
#include "pq/ui/controls.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/block_frame.h"
#include "pq/views/panel/drum_seq_elements.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

void checkImage(const std::string& name, const Image& img) {
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
  if (!ref) {
    (void)writePng(name + ".actual.png", img);
    FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
    return;
  }
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, img, *ref, true, &d));
  MESSAGE(name << ": " << pq::ui::test::describe(d));
}

void run(doc::DocumentStore& st, const doc::ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(st.dispatch(e->command).ok());
}

// A MIDI track "Drums" with the Drum Machine preset: a Drum Sequencer before a Drum Sampler with roles on its pads.
struct Project {
  doc::TrackId track;
  doc::DeviceId seq, drums;
};
// `load`: the pads given a sample (a table entry; no file is read here), so their roles count.
Project makeProject(ViewContext& ctx, const std::vector<uint32_t>& load = {0, 1, 2, 3, 4, 5, 6, 7}) {
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  Project p;
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Drums");
  run(st, t);
  p.track = t->tracks.at(0);
  run(st, doc::ops::addDevice(*st.current(), st.ids(), p.track, std::string(doc::kModuleItemPrefix) + "drum_machine",
                              doc::DeviceKind::Instrument));
  const doc::MainPath path = doc::mainPath(*st.current(), *doc::findTrackPtr(*st.current(), p.track));
  REQUIRE(path.blocks.size() == 2);
  p.seq = path.blocks[0]->id;
  p.drums = path.blocks[1]->id;
  REQUIRE(doc::isNoteDevice(*path.blocks[0]));
  for (const uint32_t k : load) {
    doc::SampleRef s;
    s.id = st.ids().sample();
    s.path = "C:/samples/pad" + std::to_string(k) + ".wav";
    s.size = 19244;
    s.frames = 9600;
    s.rate = 48000.0;
    s.channels = 1;
    s.displayName = "pad" + std::to_string(k);
    REQUIRE(st.dispatch(doc::Command{doc::AddSample{s}}).ok());
    const std::optional<doc::DrumKit> kit = doc::drumKitOf(*st.current(), p.drums);
    REQUIRE(kit.has_value());
    run(st, doc::ops::setSamplerSample(*st.current(), kit->pads.at(k).sampler, s.id, std::nullopt, {}));
  }
  return p;
}

const doc::NoteParamSpec& spec(std::string_view name) {
  const doc::NoteDeviceType* t = doc::findNoteDeviceType("drum_sequencer");
  REQUIRE(t != nullptr);
  const doc::NoteParamSpec* s = t->param(name);
  REQUIRE(s != nullptr);
  return *s;
}
void setValue(ViewContext& ctx, doc::DeviceId seq, std::string_view name, double value) {
  run(ctx.store(), doc::ops::setDeviceParam(*ctx.doc(), seq, std::string(name), doc::noteParamPosition(spec(name), value)));
}
double valueOf(const ViewContext& ctx, doc::DeviceId seq, std::string_view name) {
  const doc::Device* d = doc::findDevice(*ctx.doc(), seq).device;
  REQUIRE(d != nullptr);
  return doc::noteDeviceValue(*d, spec(name));
}
// The bar in 8 as 3L 5s at hardness `h`, over 16 bars of the track.
void groove(ViewContext& ctx, doc::TrackId track, float h = 1.0f / 3.0f) {
  const doc::Groove g = doc::grooveSetHardness(doc::grooveSetMos(doc::grooveDivide(kTicksPerWhole, 8), 3, 5), h);
  (void)groove_test::trackGroove(ctx.store(), track, {doc::GrooveSection{{0, 16 * kTicksPerWhole}, doc::GrooveLayers{g, doc::Groove{}}}});  // GL.5
}

int32_t findElement(const panel::GroupPanelFace& f, std::string_view kind, std::string_view what = {}) {
  for (size_t i = 0; i < f.elementCount(); ++i) {
    const doc::PanelElement& e = f.element(i).desc();
    if (e.kind != kind) continue;
    if (what.empty()) return static_cast<int32_t>(i);
    if (const doc::Binding* b = e.binding(); b != nullptr && b->name == what) return static_cast<int32_t>(i);
  }
  return -1;
}

// DS.3: the id of the panel's fold (the drum values' chevron), 0: none.
uint32_t valuesFold(const doc::Panel& p) {
  for (const doc::PanelElement& e : p.elements)
    if (e.kind == doc::kFoldKind && e.text("look", "") == "chevron") return e.id;
  return 0;
}

// What the stage writes while it plays step `step` of bar `bar` of the phrase.
std::shared_ptr<NoteStageStatus> playing(int32_t step, int32_t bar, float phase) {
  auto st = std::make_shared<NoteStageStatus>();
  const int32_t lanes[1] = {bar};
  st->writePulse(0, step, phase);
  st->writeStep(lanes, 1, step, 0);
  return st;
}

// The panel standalone (a PanelHost over the document's target), the driver its size.
struct Standalone {
  FakeTransport port;
  ViewContext ctx{port};
  Project pr;
  std::shared_ptr<NoteStageStatus> status;
  std::unique_ptr<TestDriver> d;
  panel::PanelHost* host = nullptr;
  explicit Standalone(const std::vector<uint32_t>& load = {0, 1, 2, 3, 4, 5, 6, 7}) { pr = makeProject(ctx, load); }
  ~Standalone() {
    if (d) d->tree().setRoot(std::make_unique<Widget>());
  }
  // `values`: the drum values' fold open (DS.3; the driver is the panel's shown size either way).
  void build(float scale = 1.0f, bool values = false) {
    const doc::Device* dev = doc::findDevice(*ctx.doc(), pr.seq).device;
    REQUIRE(dev != nullptr);
    auto p = std::make_shared<const doc::Panel>(doc::noteDevicePanel(*dev));
    REQUIRE_FALSE(p->empty());
    CHECK(doc::checkPanel(*p).ok());
    doc::PanelWindowView& pv = ctx.store().view().panelWindows[pr.seq.value];
    REQUIRE(valuesFold(*p) != 0);
    if (values) pv.setFoldOpen(valuesFold(*p), true);
    const doc::FoldLayout fl = panel::viewFoldLayout(*p, &pv);
    if (status) ctx.setNoteStatusSource([s = status](doc::DeviceId) { return std::shared_ptr<const NoteStageStatus>(s); });
    d = std::make_unique<TestDriver>(static_cast<uint32_t>(fl.width * scale), static_cast<uint32_t>(std::ceil(fl.height * scale)), scale);
    auto face = std::make_unique<panel::GroupPanelFace>([p]() -> doc::PanelPtr { return p; },
                                                        panel::makeDocPanelTarget(ctx, pr.seq, [this]() -> Widget* { return host; }));
    host = &d->setRoot<panel::PanelHost>("panel", std::move(face));
    d->tree().layoutNow();
  }
  panel::GroupPanelFace& face() const { return static_cast<panel::GroupPanelFace&>(host->face()); }
  panel::Element& pattern() const {
    const int32_t i = findElement(face(), "drumpattern");
    REQUIRE(i >= 0);
    return face().element(static_cast<size_t>(i));
  }
  void select(std::string_view role) {  // DS.3: as a click on its name would
    static constexpr std::string_view kRoles[] = {"Kick", "Snare", "Hat", "OpenHat", "Ride", "Bell", "Tom", "Perc", "Perc2", "Shaker", "Crash"};
    for (size_t r = 0; r < std::size(kRoles); ++r)
      if (kRoles[r] == role) panel::test::drumSelectRole(face().target(), static_cast<int32_t>(r));
  }
  const doc::DrumPattern& bar() const {
    const doc::DrumPattern* p = panel::test::drumPatternOf(pattern(), face().target());
    REQUIRE(p != nullptr);
    return *p;
  }
  Image render() {
    REQUIRE(d->enableGpu().ok());
    host->wake();
    d->advance(0.1);
    auto img = d->render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
};

// The shell over the project, its Device view showing the Drums track.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 1200};
  std::unique_ptr<Shell> shell;
  Project pr;
  Ui() {
    pr = makeProject(ctx);
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    dynamic_cast<Splitter&>(*d.find("main/body")).setPosition(200.0f);
    ctx.setSelectedTrack(pr.track);
    ctx.setDetailVisible(true);
    ctx.setDetailMode(DetailMode::Device);
    d.tree().layoutNow();
    d.step();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }
  panel::PanelHost& host() {
    d.tree().layoutNow();
    DeviceChainView* v = findDeviceChain(*shell);
    REQUIRE(v != nullptr);
    panel::BlockFrame* f = v->panelOf(pr.seq);
    REQUIRE(f != nullptr);
    return f->host();
  }
  panel::GroupPanelFace& face() {
    panel::GroupPanelFace* g = host().panelFace();
    REQUIRE(g != nullptr);
    (void)g->sync();
    return *g;
  }
  int32_t index(std::string_view kind, std::string_view what = {}) {
    const int32_t i = findElement(face(), kind, what);
    REQUIRE_MESSAGE(i >= 0, "no " << kind << " " << what);
    return i;
  }
  Vec2 at(int32_t i, float fx, float fy) {
    const Rect r = face().element(static_cast<size_t>(i)).rect();
    return host().transform().map({r.x0 + (r.x1 - r.x0) * fx, r.y0 + (r.y1 - r.y0) * fy});
  }
  Vec2 atLocal(int32_t i, Vec2 l) {
    const Rect r = face().element(static_cast<size_t>(i)).rect();
    return host().transform().map({r.x0 + l.x, r.y0 + l.y});
  }
  const doc::DrumPattern& bar() {
    const doc::DrumPattern* p = panel::test::drumPatternOf(face().element(static_cast<size_t>(index("drumpattern"))), face().target());
    REQUIRE(p != nullptr);
    return *p;
  }
  Menu* lastMenu() {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<Menu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  size_t history() const { return ctx.store().history().cursor(); }
};

size_t hitsOf(const doc::DrumPattern& p, std::string_view row) {
  for (const doc::DrumPatternRow& r : p.rows)
    if (r.name == row) return r.hits.size();
  return 0;
}

}  // namespace

// ---- the bar (doc::drumPattern) ----------------------------------------------------------------------------------------

// OPT K: the Drum Sequencer is shelved (pq/views/shelved.h): in no tier, by hand with --test-suite=shelved.
TEST_SUITE_BEGIN("shelved");

TEST_CASE("drum seq panel (DR.4): the pattern is the stage's bar — rows = the roles with a pad, steps at their played "
          "places, the fill in the phrase's last bar") {
  FakeTransport port;
  ViewContext ctx{port};
  const Project pr = makeProject(ctx);
  setValue(ctx, pr.seq, "humanise", 0.0);
  setValue(ctx, pr.seq, "flam", 0.0);
  doc::DrumPattern p = doc::drumPattern(*ctx.doc(), pr.seq, 0, 0);
  REQUIRE(p.valid);
  CHECK(p.kit);
  // pads 1 … 8 of the Drum Machine: Kick, Snare, Hat, Open Hat, three Toms, Crash — top to bottom
  std::vector<std::string> names;
  for (const doc::DrumPatternRow& r : p.rows) names.push_back(r.name);
  CHECK(names == std::vector<std::string>{"Crash", "Open", "Hat", "Tom 1", "Tom 2", "Tom 3", "Snare", "Kick"});
  CHECK(p.rows.back().key == 36);
  CHECK(p.rows[3].key == 40);  // the FIRST Tom pad is the highest tom (DR.6: pad order, not the highest key)
  REQUIRE(p.steps.size() == 16);  // no groove section: straight 16ths
  for (size_t k = 0; k < 16; ++k) CHECK(p.steps[k] == doctest::Approx(static_cast<double>(k) / 16.0));
  CHECK(p.beats == 4);
  CHECK(p.phrase == 4);
  CHECK(p.bar == 0);
  CHECK_FALSE(p.fill);
  CHECK(hitsOf(p, "Kick") >= 2);
  CHECK(hitsOf(p, "Snare") >= 2);
  CHECK(hitsOf(p, "Hat") >= 8);
  CHECK(hitsOf(p, "Crash") == 1);  // the phrase's first bar
  // every note of a step sits at that step's place
  for (const doc::DrumPatternRow& r : p.rows)
    for (const doc::DrumPatternHit& h : r.hits)
      if (h.step >= 0) CHECK(h.x == doctest::Approx(p.steps[static_cast<size_t>(h.step)]));
  // the phrase's last bar ends in a fill (tinted from its first note on); bar 1 has no crash
  const doc::DrumPattern last = doc::drumPattern(*ctx.doc(), pr.seq, 0, 3);
  CHECK(last.bar == 3);
  CHECK(last.fill);
  CHECK(last.fillFrom > 0.5f);
  CHECK(hitsOf(doc::drumPattern(*ctx.doc(), pr.seq, 0, 1), "Crash") == 0);
  // a 3L 5s section: 8 steps at the PLAYED places (L : s = 2 : 1 → the bar / 11), long and short classes
  groove(ctx, pr.track);
  p = doc::drumPattern(*ctx.doc(), pr.seq, 0, 0);
  REQUIRE(p.steps.size() == 8);
  int longs = 0;
  for (const uint8_t c : p.cls) longs += c == 0;
  CHECK(longs == 3);
  CHECK(p.steps[1] == doctest::Approx(p.cls[0] == 0 ? 2.0 / 11.0 : 1.0 / 11.0));
  CHECK(p.figure == "8 steps, long + short \xC2\xB7 8");  // GL.6: the meter (8 beats; twos are not named)
  // past the section the track is straight again
  CHECK(doc::drumPattern(*ctx.doc(), pr.seq, 20 * kTicksPerWhole, 0).steps.size() == 16);
  // Density 0: fewer notes; the velocity of the gate scales it too
  const uint32_t full = p.count;
  setValue(ctx, pr.seq, "density", 0.0);
  CHECK(doc::drumPattern(*ctx.doc(), pr.seq, 0, 0).count < full);
  setValue(ctx, pr.seq, "density", 1.0);
  CHECK(doc::drumPattern(*ctx.doc(), pr.seq, 0, 0, 0.2f).count < full);
  // hardness left of centre: the family that sounds is 5L 3s (the stored key stays 3L 5s) and the classes swap
  groove(ctx, pr.track, -1.0f / 3.0f);
  const doc::Groove& stored = doc::trackGroove(*ctx.doc(), pr.track)->sections.at(0).groove.bar;
  CHECK(doc::grooveMosLabel(stored.mos) == "3L 5s");
  CHECK(doc::grooveMosLabel(doc::grooveSoundingMos(stored)) == "5L 3s");
  CHECK(doc::grooveMosLabel(doc::grooveSoundingMos(doc::grooveSetHardness(stored, 0.5))) == "3L 5s");
  p = doc::drumPattern(*ctx.doc(), pr.seq, 0, 0);
  longs = 0;
  for (const uint8_t c : p.cls) longs += c == 0;
  CHECK(longs == 5);
  // not a Drum Sequencer: nothing
  CHECK_FALSE(doc::drumPattern(*ctx.doc(), pr.drums, 0, 0).valid);
}

TEST_CASE("drum seq panel (DR.4): Drum Machine on a MIDI track is a Drum Sequencer before a Drum Sampler with roles") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Drums");
  run(st, t);
  const doc::TrackId track = t->tracks.at(0);
  const size_t h0 = st.history().cursor();
  run(st, doc::ops::addDevice(*st.current(), st.ids(), track, "module:drum_machine", doc::DeviceKind::Instrument));
  CHECK(st.history().cursor() == h0 + 1);  // one undo step
  doc::MainPath path = doc::mainPath(*st.current(), *doc::findTrackPtr(*st.current(), track));
  REQUIRE(path.blocks.size() == 2);  // (the default instrument is replaced)
  const doc::NoteDeviceType* type = doc::noteDeviceTypeOf(*path.blocks[0]);
  REQUIRE(type != nullptr);
  CHECK(type->id == "drum_sequencer");
  const std::optional<doc::DrumKit> kit = doc::drumKitOf(*st.current(), path.blocks[1]->id);
  REQUIRE(kit.has_value());
  REQUIRE(kit->pads.size() == doc::kDrumPads);
  const doc::DrumRole want[16] = {doc::DrumRole::Kick,  doc::DrumRole::Snare, doc::DrumRole::Hat,  doc::DrumRole::OpenHat,
                                  doc::DrumRole::Tom,   doc::DrumRole::Tom,   doc::DrumRole::Tom,  doc::DrumRole::Crash,
                                  doc::DrumRole::Ride,  doc::DrumRole::Bell,  doc::DrumRole::Perc, doc::DrumRole::Perc,
                                  doc::DrumRole::Shaker, doc::DrumRole::None, doc::DrumRole::None, doc::DrumRole::None};
  for (size_t k = 0; k < 16; ++k) CHECK(kit->pads[k].role == want[k]);
  CHECK(kit->pads[2].choke == doc::kHatChokeGroup);
  CHECK(kit->pads[3].choke == doc::kHatChokeGroup);
  CHECK(kit->pads[0].choke == 0);
  // placed again: the kit is replaced, the sequencer stays (one of its type is enough)
  run(st, doc::ops::addDevice(*st.current(), st.ids(), track, "module:drum_machine", doc::DeviceKind::Instrument));
  path = doc::mainPath(*st.current(), *doc::findTrackPtr(*st.current(), track));
  CHECK(path.blocks.size() == 2);
  REQUIRE(st.undo());
  REQUIRE(st.undo());
  path = doc::mainPath(*st.current(), *doc::findTrackPtr(*st.current(), track));
  REQUIRE(path.blocks.size() == 1);
  CHECK_FALSE(doc::isNoteDevice(*path.blocks[0]));
  // the Drum Sampler alone has no roles and brings no sequencer
  run(st, doc::ops::addDevice(*st.current(), st.ids(), track, "module:drum_sampler", doc::DeviceKind::Instrument));
  path = doc::mainPath(*st.current(), *doc::findTrackPtr(*st.current(), track));
  REQUIRE(path.blocks.size() == 1);
  CHECK_FALSE(doc::drumKitOf(*st.current(), path.blocks[0]->id)->tagged());
  // refused on an audio track
  auto a = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio");
  run(st, a);
  CHECK_FALSE(doc::ops::addDevice(*st.current(), st.ids(), a->tracks.at(0), "module:drum_machine", doc::DeviceKind::Instrument).ok());
}

// ---- goldens ---------------------------------------------------------------------------------------------------------

TEST_CASE("render: drumseq-panel-default (DR.4: the Feel menu and seven knobs, the setup row, bar 1 of the phrase)") {
  Standalone s;
  s.build();
  const Image img = s.render();
  CHECK(s.bar().rows.size() == 8);
  CHECK(panel::test::drumPatternLit(s.pattern()) == -1);
  checkImage("drumseq-panel-default", img);
}

TEST_CASE("render: drumseq-panel-playing (DR.4: a 3L 5s section, Push, the phrase's fill bar playing — step 5 lit)") {
  Standalone s;
  groove(s.ctx, s.pr.track);
  setValue(s.ctx, s.pr.seq, "feel", 4.0 /* Push */);
  setValue(s.ctx, s.pr.seq, "density", 1.4);
  setValue(s.ctx, s.pr.seq, "fill", 2.0);
  s.status = playing(5, 3, 0.6f);
  s.build();
  const Image img = s.render();
  CHECK(panel::test::drumPatternLit(s.pattern()) == 5);
  CHECK(s.bar().bar == 3);  // the stage's bar of the phrase
  CHECK(s.bar().fill);
  CHECK(s.bar().steps.size() == 8);
  checkImage("drumseq-panel-playing", img);
}

TEST_CASE("render: drumseq-panel-nokit (DR.4: no pad has a sample — the view says what is missing)") {
  Standalone s({});
  s.build();
  const Image img = s.render();
  CHECK_FALSE(s.bar().kit);
  CHECK(s.bar().count == 0);
  checkImage("drumseq-panel-nokit", img);
}

TEST_CASE("render: drumseq-panel-2x (DR.4: the default at 2x)") {
  Standalone s;
  s.build(2.0f);
  checkImage("drumseq-panel-2x", s.render());
}

// DS.3: the values open, the Snare selected: its Density 1.6, Nudge -12 ms (Kick 0.4, Hat 0.5, Open 0: the grid shows the mix).
TEST_CASE("render: drumseq-panel-values-density (DS.3: the selected drum's values open, its Density mixed up)") {
  Standalone s;
  setValue(s.ctx, s.pr.seq, "mixKick", 0.4);
  setValue(s.ctx, s.pr.seq, "mixSnare", 1.6);
  setValue(s.ctx, s.pr.seq, "mixHat", 0.5);
  setValue(s.ctx, s.pr.seq, "mixOpenHat", 0.0);
  setValue(s.ctx, s.pr.seq, "nudgeSnare", -12.0);
  setValue(s.ctx, s.pr.seq, "pitchSnare", 700.0);  // DS.4: the pitch columns
  setValue(s.ctx, s.pr.seq, "pitchVarSnare", 150.0);
  setValue(s.ctx, s.pr.seq, "bendSnare", -600.0);
  s.build(1.0f, true);
  s.select("Snare");
  checkImage("drumseq-panel-values-density", s.render());
}
// DS.3: the Crash selected: on bar 1 of the phrase only; bar 4 playing.
TEST_CASE("render: drumseq-panel-values-bars (DS.3: the selected drum's bars of the phrase, bar 4 playing)") {
  Standalone s;
  setValue(s.ctx, s.pr.seq, "barsCrash", 1.0);
  setValue(s.ctx, s.pr.seq, "barsTom", 8.0);
  setValue(s.ctx, s.pr.seq, "barsOpenHat", 5.0);
  CHECK(valueOf(s.ctx, s.pr.seq, "barsCrash") == 1.0);
  CHECK(valueOf(s.ctx, s.pr.seq, "barsOpenHat") == 5.0);
  s.status = playing(2, 3, 0.2f);
  s.build(1.0f, true);
  s.select("Crash");
  checkImage("drumseq-panel-values-bars", s.render());
}

// ---- behaviour -------------------------------------------------------------------------------------------------------

TEST_CASE("drum seq panel (DR.4): the pattern recomputes only when its inputs change, not per frame; help per control") {
  Standalone s;
  s.build();
  (void)s.render();
  const uint64_t c0 = panel::test::drumPatternComputes(s.pattern());
  CHECK(c0 >= 1);
  for (int i = 0; i < 5; ++i) {
    s.host->wake();
    s.d->advance(0.05);
    (void)s.d->render();
  }
  CHECK(panel::test::drumPatternComputes(s.pattern()) == c0);
  setValue(s.ctx, s.pr.seq, "ghosts", 2.0);
  s.host->wake();
  s.d->advance(0.05);
  (void)s.d->render();
  CHECK(panel::test::drumPatternComputes(s.pattern()) == c0 + 1);
  // a groove section on the track: the figure follows
  groove(s.ctx, s.pr.track);
  CHECK(s.bar().steps.size() == 8);
  // every control explains itself: the engine table's help line first
  size_t controls = 0;
  for (size_t i = 0; i < s.face().elementCount(); ++i) {
    const panel::Element& e = s.face().element(i);
    const doc::Binding* b = e.desc().binding();
    if (b == nullptr || b->kind != doc::BindingKind::Control) continue;
    ++controls;
    std::string title, body;
    e.describe(s.face().target(), title, body);
    const std::string help(e.desc().text("help", ""));  // (the engine table's line: note_devices.cpp)
    CHECK_MESSAGE(help.size() > 20, b->name);
    CHECK_MESSAGE(body.starts_with(help + ". Now: "), b->name << ": " << body);
    CHECK_FALSE(title.empty());
  }
  // every param has its control: the knobs and menus, and (DS.2 / DS.3) the per-drum values of the selected drum
  CHECK(controls + 11 * 11 == doc::findNoteDeviceType("drum_sequencer")->params.size());  // DS.4: + five pitch rows
}

TEST_CASE("drum seq panel (DQ.1b): playing frames do no document lookups — the device resolves once per snapshot") {
  Standalone s;
  s.status = playing(0, 0, 0.0f);
  s.build();
  s.port.play(0);
  (void)s.render();
  const uint64_t r0 = panel::test::drumPatternResolves(s.pattern());
  const uint64_t c0 = panel::test::drumPatternComputes(s.pattern());
  CHECK(r0 >= 1);
  // a bar of 16th steps played: the song position moves every frame, the status every step (each lit, painted)
  for (int i = 1; i <= 12; ++i) {
    s.port.play(static_cast<Ticks>(i) * kTicksPerWhole / 16);
    const int32_t lanes[1] = {0};
    s.status->writeStep(lanes, 1, i % 8, 0);
    s.host->wake();
    s.d->advance(1.0 / 60.0);
    (void)s.d->render();
  }
  CHECK(panel::test::drumPatternLit(s.pattern()) == 12 % 8);
  CHECK(panel::test::drumPatternResolves(s.pattern()) == r0);
  CHECK(panel::test::drumPatternComputes(s.pattern()) == c0);  // the same bar: the pattern is not recomputed either
  // an edit (a new snapshot): resolved again, once, and the pattern follows it
  setValue(s.ctx, s.pr.seq, "ghosts", 2.0);
  for (int i = 0; i < 3; ++i) {
    s.host->wake();
    s.d->advance(1.0 / 60.0);
    (void)s.d->render();
  }
  CHECK(panel::test::drumPatternResolves(s.pattern()) == r0 + 1);
  CHECK(panel::test::drumPatternComputes(s.pattern()) == c0 + 1);
  // the next bar under the playhead: recomputed (the figure follows the bar there), still no lookup
  s.port.play(kTicksPerWhole + kTicksPerWhole / 16);
  s.host->wake();
  s.d->advance(1.0 / 60.0);
  (void)s.d->render();
  CHECK(panel::test::drumPatternResolves(s.pattern()) == r0 + 1);
}

TEST_CASE("drum seq panel (DR.4, real dispatch): a Density knob drag changes the pattern view (one undo step, a param "
          "write); the Feel menu picks a feel; the bar chip steps through the phrase (view state)") {
  Ui u;
  const uint32_t before = u.bar().count;
  REQUIRE(before > 8);
  const size_t h0 = u.history();
  // Density: drag the knob up.
  const int32_t knob = u.index("knob", "density");
  const Vec2 c = u.at(knob, 0.5f, 0.4f);
  u.d.drag(c, {c.x, c.y - 120.0f}, 8);
  u.d.step();
  CHECK(valueOf(u.ctx, u.pr.seq, "density") > 1.3);
  REQUIRE(u.history() == h0 + 1);
  CHECK_FALSE(u.ctx.store().history().entries()[h0].changes.structural());  // a runtime param: a slot write
  const uint32_t busy = u.bar().count;
  CHECK(busy > before);
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(u.bar().count == before);
  // Feel: its menu, "Timeline" (one kick, one snare, the perc carries it).
  const int32_t feel = u.index("menu", "feel");
  u.d.click(u.at(feel, 0.5f, 0.7f));
  Menu* m = u.lastMenu();
  REQUIRE(m != nullptr);
  REQUIRE(m->items().size() == 7);
  CHECK(m->items()[1].label == "Backbeat");
  CHECK(m->items()[1].checked);
  m->choose(6);  // Timeline
  u.d.step();
  CHECK(valueOf(u.ctx, u.pr.seq, "feel") == doctest::Approx(6.0));
  CHECK(u.history() == h0 + 1);
  CHECK(hitsOf(u.bar(), "Kick") <= 2);
  // The bar chip: bar 2, 3, 4 (the fill), then 1 again — no undo step.
  const int32_t pv = u.index("drumpattern");
  const std::optional<Vec2> chip = panel::test::drumPatternBarChip(u.face().element(static_cast<size_t>(pv)));
  REQUIRE(chip.has_value());
  CHECK(u.bar().bar == 0);
  for (const int want : {1, 2, 3}) {
    u.d.click(u.atLocal(pv, *chip));
    u.d.step();
    CHECK(u.bar().bar == want);
  }
  CHECK(u.bar().fill);
  u.d.click(u.atLocal(pv, *chip));
  u.d.step();
  CHECK(u.bar().bar == 0);
  CHECK(u.history() == h0 + 1);
  // Linear: its button (a param, one step)
  const int32_t linear = u.index("toggle", "linear");
  u.d.click(u.at(linear, 0.5f, 0.5f));
  u.d.step();
  CHECK(valueOf(u.ctx, u.pr.seq, "linear") == doctest::Approx(1.0));
  CHECK(u.history() == h0 + 2);
}

// ---- DR.6 ---------------------------------------------------------------------------------------------------------------

TEST_CASE("drum seq panel (DR.6): the whole panel shows at the Device view's default height — nothing is cut off") {
  Ui u;
  // the default detail height, held (no auto fit: the Drum Sampler beside it must not be what makes room)
  ViewPrefs prefs = u.ctx.viewPrefs();
  prefs.deviceViewHeight = kDetailHeight;
  u.ctx.setViewPrefs(prefs);
  Splitter& body = dynamic_cast<Splitter&>(*u.d.find("main/body"));
  body.setPosition(kDetailHeight);
  u.d.tree().layoutNow();
  u.d.step();
  u.d.step();
  REQUIRE(body.position() == doctest::Approx(kDetailHeight));
  DeviceChainView* v = findDeviceChain(*u.shell);
  REQUIRE(v != nullptr);
  const IRect vp = v->chainViewport();
  panel::BlockFrame* frame = v->panelOf(u.pr.seq);
  REQUIRE(frame != nullptr);
  const IRect fr = frame->rect();
  MESSAGE("Device view at " << kDetailHeight << ": chain viewport y " << vp.y << " h " << vp.h << "; Drum Sequencer frame y " << fr.y
          << " h " << fr.h << " (natural " << frame->logicalHeight() << ")");
  CHECK(u.host().transform().scale == doctest::Approx(u.d.tree().scale()).epsilon(1e-3));  // at 1:1
  // the frame's own height (title + panel) fits the viewport: no vertical scroll is needed for it
  CHECK(frame->logicalHeight() * u.d.tree().scale() <= static_cast<float>(vp.h));
  // every shown element of the panel — the pattern view, the setup rows — lies inside the visible chain (DF.2: the
  // drum values, folded by default, open below and grow the view)
  panel::GroupPanelFace& face = u.face();
  REQUIRE(face.elementCount() >= 14);
  for (size_t i = 0; i < face.elementCount(); ++i) {
    if (face.folds().hidden.at(i) != 0) continue;
    const Rect r = face.element(i).rect();
    const Vec2 top = u.host().transform().map({r.x0, r.y0}), bottom = u.host().transform().map({r.x1, r.y1});
    CAPTURE(face.element(i).desc().kind);
    CHECK(top.y >= static_cast<float>(vp.y));
    CHECK(bottom.y <= static_cast<float>(vp.y + vp.h));
  }
  // the document's panel: 32 units of frame (title, padding) + the panel fit the 210 the default height leaves; every
  // control is still there
  const doc::Panel p = doc::noteDevicePanel(*doc::findDevice(*u.ctx.doc(), u.pr.seq).device);
  CHECK(panel::viewFoldLayout(p, nullptr).height <= 178.0f);  // (DF.2: closed, as it opens)
  for (const char* name : {"feel", "density", "ghosts", "open", "subdivide", "fill", "flam", "humanise", "phrase", "grouping", "laneL",
                           "laneS", "linear", "seed"}) {
    bool found = false;
    for (const doc::PanelElement& e : p.elements) {
      const doc::Binding* b = e.binding();
      if (b == nullptr || b->name != name) continue;
      found = true;
      CHECK(e.y >= 0.0f);
      CHECK(e.y + e.h <= p.height);
      CHECK(e.x + e.w <= p.width);
    }
    CHECK_MESSAGE(found, name);
  }
  // each control of the top row's left part lies on its plate (Humanise's value stood below the plate's foot, on the frame)
  for (const doc::PanelElement& e : p.elements) {
    if (e.kind != "knob" && e.kind != "number" && e.kind != "menu" && e.kind != "toggle") continue;
    const bool on = std::any_of(p.elements.begin(), p.elements.end(), [&](const doc::PanelElement& s) {
      return s.kind == "shape" && e.x >= s.x && e.y >= s.y && e.x + e.w <= s.x + s.w && e.y + e.h <= s.y + s.h;
    });
    CHECK_MESSAGE(on, (e.binding() != nullptr ? e.binding()->name : e.kind));
    for (const doc::PanelElement& o : p.elements)  // ... and on no other knob
      if (o.kind == "knob" && o.id != e.id) CHECK((e.x + e.w <= o.x || o.x + o.w <= e.x || e.y + e.h <= o.y || o.y + o.h <= e.y));
  }
  for (const doc::PanelElement& e : p.elements)
    if (e.kind == "drumpattern") {
      CHECK(e.y + e.h <= p.height);
      CHECK(e.h >= 150.0f);  // (not shrunk to a strip: it moved beside the controls)
    }
}

TEST_CASE("drum seq panel (DR.6): a bar of more than 16 beats says so; 6/8 groups in threes; the help says where a "
          "knob does nothing") {
  FakeTransport port;
  ViewContext ctx{port};
  const Project pr = makeProject(ctx);
  doc::DrumPattern p = doc::drumPattern(*ctx.doc(), pr.seq, 0, 0);
  CHECK_FALSE(p.beatsCapped);
  CHECK(p.figure == "16 steps");
  // 17/4: the kernel reads 16 beats — the view's figure line says it (it was capped silently)
  REQUIRE(ctx.store().dispatch(doc::SetTimeSignatures{{{0, {17, 4}}}}).ok());
  p = doc::drumPattern(*ctx.doc(), pr.seq, 0, 0);
  CHECK(p.beatsCapped);
  CHECK(p.beats == 16);
  CHECK(p.figure.find("more than 16 beats") != std::string::npos);
  // 6/8: six beats in two groups of three — two kicks, on the 1 and on the second dotted beat
  REQUIRE(ctx.store().dispatch(doc::SetTimeSignatures{{{0, {6, 8}}}}).ok());
  p = doc::drumPattern(*ctx.doc(), pr.seq, 0, 1);  // (bar 2 of the phrase: no crash kick)
  CHECK_FALSE(p.beatsCapped);
  CHECK(p.beats == 6);
  REQUIRE(p.steps.size() == 12);
  std::vector<int32_t> kicks;
  for (const doc::DrumPatternRow& r : p.rows)
    if (r.name == "Kick")
      for (const doc::DrumPatternHit& h : r.hits) kicks.push_back(h.step);
  std::sort(kicks.begin(), kicks.end());
  CHECK(kicks == std::vector<int32_t>{0, 6});
  // GL.6: the Grouping menu names the groupings of the bar it plays: Auto (here threes), Vary, the list for 6
  CHECK(spec("grouping").choices.size() == static_cast<size_t>(2 + pq::kMaxGroupingChoices));
  CHECK(doc::drumGroupingChoices(*ctx.doc(), pr.seq) == std::vector<std::string>{"Auto \xC2\xB7 3+3", "Vary", "2+2+2", "3+3"});
  // help: where a control has no effect (what the info view shows for it)
  const doc::Panel panel = doc::noteDevicePanel(*doc::findDevice(*ctx.doc(), pr.seq).device);
  auto help = [&](std::string_view name) {
    for (const doc::PanelElement& e : panel.elements)
      if (const doc::Binding* b = e.binding(); b != nullptr && b->name == name) return std::string(e.text("help", ""));
    return std::string();
  };
  CHECK(help("ghosts").find("Even") != std::string::npos);
  CHECK(help("open").find("Even") != std::string::npos);
  CHECK(help("subdivide").find("even grid") != std::string::npos);
  CHECK(help("laneS").find("two step lengths") != std::string::npos);
  CHECK(help("flam").find("Linear") != std::string::npos);
  CHECK(help("density").find("knob") != std::string::npos);
}

TEST_CASE("drum seq panel (DS.3 / DF.2, real dispatch): the drum values: closed by default (the top row alone), the "
          "chevron opens them below the grid, a name picks the drum, its sliders and cells edit it") {
  Ui u;
  const int32_t pv = u.index("drumpattern"), mix = u.index("drummix");
  int32_t chevron = -1;
  for (size_t i = 0; i < u.face().elementCount(); ++i)
    if (u.face().element(i).desc().kind == doc::kFoldKind) chevron = static_cast<int32_t>(i);
  REQUIRE(chevron >= 0);
  panel::Element& e = u.face().element(static_cast<size_t>(pv));
  panel::Element& m = u.face().element(static_cast<size_t>(mix));
  auto rowOf = [&](std::string_view name) {
    const doc::DrumPattern& p = u.bar();
    for (size_t i = 0; i < p.rows.size(); ++i)
      if (p.rows[i].name == name) return i;
    FAIL("no row " << name);
    return size_t{0};
  };
  DeviceChainView* chain = findDeviceChain(*u.shell);
  REQUIRE(chain != nullptr);
  auto frameSize = [&] {
    u.d.tree().layoutNow();
    panel::BlockFrame* f = chain->panelOf(u.pr.seq);
    REQUIRE(f != nullptr);
    return Vec2{f->logicalWidth(), f->logicalHeight()};
  };
  const doc::Panel doc = doc::noteDevicePanel(*doc::findDevice(*u.ctx.doc(), u.pr.seq).device);
  // Closed by default: the values hidden, the device the top row alone (176 tall, as it was closed before DF.2); the
  // line says the Kick's values.
  CHECK(u.face().folds().hidden.at(static_cast<size_t>(mix)) == 1);
  const Vec2 closed = u.face().worldSize(), closedFrame = frameSize();
  CHECK(closed.x == doctest::Approx(doc.width));
  CHECK(closed.y == doctest::Approx(176.0f));
  CHECK(closed.y <= doc.height - 150.0f);
  CHECK(panel::test::drumSelectedRole(u.face().target()) == 0);  // Kick
  CHECK(panel::test::drumPatternSelectionLine(e, u.face().target()).find("Kick") == 0);
  // The chevron opens them (view state: no undo step): below the grid, as wide as the grid and the chevron's strip;
  // the device grows downward by them (as wide as before).
  size_t h = u.history();
  u.d.click(u.at(chevron, 0.5f, 0.5f));
  u.d.step();
  CHECK(u.face().folds().hidden.at(static_cast<size_t>(mix)) == 0);
  CHECK(u.face().worldSize().x == doctest::Approx(closed.x));
  CHECK(u.face().worldSize().y == doctest::Approx(doc.height));
  {
    const Rect g = e.rect(), v = m.rect(), c = u.face().element(static_cast<size_t>(chevron)).rect();
    CHECK(v.y0 >= g.y1);
    CHECK(v.y0 >= c.y1);
    CHECK(v.x0 == doctest::Approx(g.x0));
    CHECK(v.x1 == doctest::Approx(c.x1));
  }
  CHECK(frameSize().x == doctest::Approx(closedFrame.x));
  CHECK(frameSize().y >= closedFrame.y + 150.0f);
  CHECK(u.history() == h);
  // A click on the Snare's name picks it; its Density slider dragged to the top: mixSnare 2, one undo step.
  const size_t snare = rowOf("Snare");
  u.d.click(u.atLocal(pv, *panel::test::drumPatternRowName(e, snare)));
  u.d.step();
  CHECK(panel::test::drumSelectedRole(u.face().target()) == 1);
  CHECK(panel::test::drumPatternSelectionLine(e, u.face().target()).find("Snare") == 0);
  CHECK(u.history() == h);  // (picking edits nothing)
  const size_t density = static_cast<size_t>(panel::test::drumMixColumn("Density"));
  const Vec2 from = u.atLocal(mix, *panel::test::drumMixSlider(m, density, 0.5f));
  const Vec2 top = u.atLocal(mix, *panel::test::drumMixSlider(m, density, 1.0f));
  u.d.drag(from, {from.x, top.y - 6.0f}, 8);
  u.d.step();
  CHECK(valueOf(u.ctx, u.pr.seq, "mixSnare") == doctest::Approx(2.0));
  CHECK(valueOf(u.ctx, u.pr.seq, "mixKick") == doctest::Approx(1.0));
  CHECK(u.history() == ++h);
  CHECK(panel::test::drumPatternSelectionLine(e, u.face().target()).find("density 2.00") != std::string::npos);
  // The Kick: its Density to the bottom, the kick gone from the bar.
  REQUIRE(hitsOf(u.bar(), "Kick") > 0);
  u.d.click(u.atLocal(pv, *panel::test::drumPatternRowName(e, rowOf("Kick"))));
  u.d.step();
  CHECK(panel::test::drumSelectedRole(u.face().target()) == 0);
  const Vec2 bottom = u.atLocal(mix, *panel::test::drumMixSlider(m, density, 0.0f));
  u.d.drag(from, {from.x, bottom.y + 6.0f}, 8);
  u.d.step();
  CHECK(valueOf(u.ctx, u.pr.seq, "mixKick") == doctest::Approx(0.0));
  CHECK(u.history() == ++h);
  CHECK(hitsOf(u.bar(), "Kick") == 0);
  CHECK(hitsOf(u.bar(), "Snare") > 0);
  // Its Level slider to the top (2x).
  const size_t level = static_cast<size_t>(panel::test::drumMixColumn("Level"));
  const Vec2 lf = u.atLocal(mix, *panel::test::drumMixSlider(m, level, 0.5f));
  const Vec2 lt = u.atLocal(mix, *panel::test::drumMixSlider(m, level, 1.0f));
  u.d.drag(lf, {lf.x, lt.y - 6.0f}, 8);
  u.d.step();
  CHECK(valueOf(u.ctx, u.pr.seq, "levelKick") == doctest::Approx(2.0));
  CHECK(u.history() == ++h);
  // Its Follow switch: the top cell is Both.
  u.d.click(u.atLocal(mix, *panel::test::drumMixFollowCell(m, 0)));
  u.d.step();
  CHECK(valueOf(u.ctx, u.pr.seq, "followKick") == doctest::Approx(0.0));
  CHECK(u.history() == ++h);
  // The Crash: its bar 2 switched off (the phrase is 4 bars).
  u.d.click(u.atLocal(pv, *panel::test::drumPatternRowName(e, rowOf("Crash"))));
  u.d.step();
  CHECK(panel::test::drumSelectedRole(u.face().target()) == 10);
  u.d.click(u.atLocal(mix, *panel::test::drumMixBarCell(m, u.face().target(), 1)));
  u.d.step();
  CHECK(valueOf(u.ctx, u.pr.seq, "barsCrash") == doctest::Approx(65535.0 - 2.0));
  CHECK(u.history() == ++h);
  // Undo walks back one edit at a time.
  REQUIRE(u.ctx.undo());
  CHECK(valueOf(u.ctx, u.pr.seq, "barsCrash") == doctest::Approx(65535.0));
  REQUIRE(u.ctx.undo());
  CHECK(valueOf(u.ctx, u.pr.seq, "followKick") == doctest::Approx(1.0));
  // The chevron again: closed, as short as before.
  u.d.step();
  u.d.click(u.at(chevron, 0.5f, 0.5f));
  u.d.step();
  CHECK(u.face().folds().hidden.at(static_cast<size_t>(mix)) == 1);
  CHECK(u.face().worldSize().y == doctest::Approx(closed.y));
  CHECK(frameSize().y == doctest::Approx(closedFrame.y));
}

TEST_CASE("drum seq panel (DF.2): the grid follows the track's composed groove as it is edited (its layers' hardness, "
          "a GL.7 hardness lane on another track) and draws its beats where they play") {
  Ui u;
  panel::Element& e = u.face().element(static_cast<size_t>(u.index("drumpattern")));
  auto fresh = [&] { return doc::drumPattern(*u.ctx.doc(), u.pr.seq, 0, 0, 100.0f / 127.0f, 120.0); };
  auto same = [](const std::vector<float>& a, const std::vector<float>& b) {
    if (a.size() != b.size()) return false;
    for (size_t k = 0; k < a.size(); ++k)
      if (std::abs(a[k] - b[k]) > 1e-6f) return false;
    return true;
  };
  // Straight: the beats at b / beats exactly (the drawing as before).
  REQUIRE(u.bar().beatAt.size() == 5);
  for (size_t b = 0; b < 4; ++b) CHECK(u.bar().beatAt[b] == static_cast<float>(b) / 4.0f);
  CHECK(u.bar().beatAt[4] == 1.0f);
  // A 3L 5s bar layer (its groove made and assigned to the track).
  groove(u.ctx, u.pr.track, 1.0f / 3.0f);
  u.d.step();
  const std::vector<float> first = u.bar().steps;
  CHECK(same(first, fresh().steps));
  CHECK(same(u.bar().beatAt, fresh().beatAt));
  REQUIRE(u.bar().steps.size() == 8);
  for (size_t b = 0; b < 8; ++b) CHECK(u.bar().beatAt[b] == u.bar().steps[b]);  // the grid's beats are its steps
  // Its hardness edited (only the groove changes, not the track): the grid follows.
  const uint64_t before = panel::test::drumPatternComputes(e);
  groove(u.ctx, u.pr.track, 0.8f);
  u.d.step();
  CHECK_FALSE(same(u.bar().steps, first));
  CHECK(panel::test::drumPatternComputes(e) > before);
  CHECK(same(u.bar().steps, fresh().steps));
  const std::vector<float> second = u.bar().steps;
  // GL.7: a hardness lane on ANOTHER track (0.2 everywhere): the shown cycle plays 0.2, and the grid shows it.
  auto other = doc::ops::createTrack(*u.ctx.doc(), u.ctx.store().ids(), doc::TrackKind::Midi, {}, "Other");
  run(u.ctx.store(), other);
  const doc::GrooveId g = groove_test::ownGroove(u.ctx.store(), u.pr.track);
  auto lane = std::make_shared<doc::AutomationLane>();
  lane->id = u.ctx.store().ids().lane();
  lane->param = doc::ParamRef::groove(doc::ParamKind::GrooveHardness, g, doc::GrooveLayer::Bar);
  lane->points.push_back({0, 0.2f, 0.0f, u.ctx.store().ids().breakpoint()});
  REQUIRE(u.ctx.store().dispatch(doc::AddAutomationLane{other->tracks.at(0), lane}).ok());
  u.d.step();
  CHECK_FALSE(same(u.bar().steps, second));
  CHECK(same(u.bar().steps, fresh().steps));
}

TEST_CASE("drum seq panel (DS.2): the pattern view shows the pages' Level and Nudge as the stage plays them") {
  Ui u;
  const doc::DrumPattern before = u.bar();
  setValue(u.ctx, u.pr.seq, "levelHat", 0.5);
  setValue(u.ctx, u.pr.seq, "nudgeSnare", 30.0);
  u.d.step();
  const doc::DrumPattern& after = u.bar();
  REQUIRE(after.rows.size() == before.rows.size());
  for (size_t i = 0; i < after.rows.size(); ++i) {
    REQUIRE(after.rows[i].hits.size() == before.rows[i].hits.size());
    for (size_t k = 0; k < after.rows[i].hits.size(); ++k) {
      const doc::DrumPatternHit &a = after.rows[i].hits[k], &b = before.rows[i].hits[k];
      if (after.rows[i].name == "Hat") CHECK(a.velocity == doctest::Approx(b.velocity * 0.5f));
      else CHECK(a.velocity == doctest::Approx(b.velocity));
      if (after.rows[i].name == "Snare" && b.x < 0.9f) CHECK(a.x > b.x);
      if (after.rows[i].name != "Snare") CHECK(a.x == doctest::Approx(b.x));
    }
  }
}

TEST_CASE("drum seq panel (DS.4, real dispatch): a pitch column switches the kit's Pitch from notes on in the same undo "
          "step") {
  Ui u;
  const int32_t pv = u.index("drumpattern"), mix = u.index("drummix");
  int32_t chevron = -1;
  for (size_t i = 0; i < u.face().elementCount(); ++i)
    if (u.face().element(i).desc().kind == doc::kFoldKind) chevron = static_cast<int32_t>(i);
  REQUIRE(chevron >= 0);
  u.d.click(u.at(chevron, 0.5f, 0.5f));
  u.d.step();
  panel::Element& e = u.face().element(static_cast<size_t>(pv));
  panel::Element& m = u.face().element(static_cast<size_t>(mix));
  size_t snare = 0;
  for (size_t i = 0; i < u.bar().rows.size(); ++i)
    if (u.bar().rows[i].name == "Snare") snare = i;
  u.d.click(u.atLocal(pv, *panel::test::drumPatternRowName(e, snare)));
  u.d.step();
  auto pitchOn = [&] { return doc::drumKitOf(*u.ctx.doc(), u.pr.drums)->pitchFromNotes(); };
  REQUIRE_FALSE(pitchOn());
  // A click at the top of the Snare's Pitch slider: +2400 c and Pitch from notes on, one undo step.
  size_t h = u.history();
  const size_t pitch = static_cast<size_t>(panel::test::drumMixColumn("Pitch"));
  u.d.click(u.atLocal(mix, *panel::test::drumMixSlider(m, pitch, 1.0f)));
  u.d.step();
  CHECK(valueOf(u.ctx, u.pr.seq, "pitchSnare") == doctest::Approx(2400.0));
  CHECK(pitchOn());
  CHECK(u.history() == ++h);
  // Now on: a Bend drag is a plain value drag (one step, nothing else changes).
  const size_t bend = static_cast<size_t>(panel::test::drumMixColumn("Bend"));
  const Vec2 from = u.atLocal(mix, *panel::test::drumMixSlider(m, bend, 0.5f));
  const Vec2 low = u.atLocal(mix, *panel::test::drumMixSlider(m, bend, 0.0f));
  u.d.drag(from, {from.x, low.y + 6.0f}, 8);
  u.d.step();
  CHECK(valueOf(u.ctx, u.pr.seq, "bendSnare") == doctest::Approx(-2400.0));
  CHECK(u.history() == ++h);
  // Undo twice: the bend, then the pitch with the switch.
  REQUIRE(u.ctx.undo());
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(valueOf(u.ctx, u.pr.seq, "pitchSnare") == doctest::Approx(0.0));
  CHECK_FALSE(pitchOn());
  REQUIRE(u.ctx.redo());
  u.d.step();
  CHECK(pitchOn());
}

TEST_SUITE_END();
