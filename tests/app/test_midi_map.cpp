// VP.9: MIDI Map mode and control mappings in the app wiring (a ViewContext on the ProjectLink, the Shell, the Device
// view), by real dispatch: Ctrl+M, a click on a control, a controller message through the link's MIDI feed (as the MIDI
// callback hands it over) = learn; then the controller moves the param on the audio thread and the document follows
// (one undo step per gesture); the right-click menu's takeover; Delete removes the mapping; save / load keeps it.
#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "../support/blocks.h"
#include "../views/views_test_util.h"
#include "pq/app/project_link.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/groove.h"
#include "pq/document/lower.h"
#include "pq/ui/test_driver.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/mos_wheel/mos_circle.h"
#include "pq/views/mos_wheel/mos_wheel.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/tunings/tunings_panel.h"
#include "pq/views/view_context.h"
#include "../../src/views/src/common/groove_controls.h"
#include "../../src/views/src/project_patch/internal.h"
#include "../document/groove_util.h"

using namespace pq;

namespace {

engine::RawMidi midi(uint8_t status, uint8_t d1, uint8_t d2) {
  engine::RawMidi m;
  m.port = 0;
  m.status = status;
  m.d1 = d1;
  m.d2 = d2;
  return m;
}

struct MapApp {
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  ui::TestDriver d{2200, 900};
  std::unique_ptr<views::Shell> shell;
  doc::TrackId track;
  doc::DeviceId envelope;
  doc::Binding control;  // a mappable control shown in the Device view

  MapApp() {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    doc::IdSource ids;
    auto l = app::ProjectLink::create(c, doc::makeDefaultProject(ids));
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(*l);
    ctx = std::make_unique<views::ViewContext>(*link);
    link->attach(*ctx);
    ctx->setDeviceLibrary(&link->devices());
    doc::DocumentStore& st = ctx->store();
    auto t = doc::ops::createTrack(*ctx->doc(), st.ids(), doc::TrackKind::Midi, {}, "Synth");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    track = t->tracks[0];
    (void)test_blocks::addModule(st, track, "utility");  // (then the Envelope goes on the path, not into the instrument)
    auto env = doc::ops::addMetaDevice(*ctx->doc(), st.ids(), track, "envelope");
    REQUIRE(env.ok());
    REQUIRE(st.dispatch(env->command).ok());
    envelope = env->devices[0];
    link->setLivePorts({"Ctl"}, {2.0f});
    link->flush();
    ctx->setShelved(views::kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = views::Shell::create(d.tree(), *ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    dynamic_cast<ui::Splitter&>(*d.find("main/body")).setPosition(300.0f);
    ctx->setSelectedTrack(track);
    ctx->setDetailVisible(true);
    ctx->setDetailMode(views::DetailMode::Device);
    d.tree().layoutNow();
    REQUIRE(d.enableGpu().ok());
    d.step();
    frame();
    // An Envelope on the path: its face's Attack knob is the control mapped here.
    control = doc::controlBinding(envelope, "attack");
    views::DeviceChainView* v = views::findDeviceChain(*shell);
    REQUIRE(v != nullptr);
    REQUIRE_MESSAGE(v->controlRect(envelope, "attack").has_value(), "the Envelope's Attack is not shown");
  }
  ~MapApp() {
    d.tree().setRoot(std::make_unique<ui::Widget>());
    shell.reset();
    link->detach();
    ctx.reset();
    link.reset();
  }
  void frame() {
    link->flush();
    d.advance(0.1);
    d.tree().layoutNow();
    d.step();
  }
  ui::Vec2 controlCenter() {
    views::DeviceChainView* v = views::findDeviceChain(*shell);
    d.tree().layoutNow();
    const std::optional<ui::IRect> r = v->controlRect(control.device, control.name);
    REQUIRE(r.has_value());
    return {static_cast<float>(r->x) + 0.5f * static_cast<float>(r->w), static_cast<float>(r->y) + 0.5f * static_cast<float>(r->h)};
  }
  doc::ParamRef ref() const { return doc::ParamRef::device(control.device, control.name); }
  const doc::ControlMapping* mapping() const { return doc::findControlMapping(*ctx->doc(), ref()); }
  // The controller: the message reaches the engine's ring and the UI's feed (as MidiInputService::onMessage).
  void send(const engine::RawMidi& m) {
    REQUIRE(link->livePorts()->push(0, m));
    link->feedMidiNote(0, m);
  }
  // A learn message: the UI's feed only (the engine ring would play it into the mappings at the next block).
  void learn(const engine::RawMidi& m) {
    link->feedMidiNote(0, m);
    link->drainMidiNotes();
  }
  void block() {
    float l[64], r[64];
    float* outs[2] = {l, r};
    RtScope rt;
    link->engine().process(engine::AudioBlock{nullptr, 0, outs, 2, 64, 0, 0, 0});
  }
  double position() const {
    const doc::Device* dev = doc::findDevice(*ctx->doc(), control.device).device;
    const doc::DeviceValue* v = dev->param(control.name);
    return v != nullptr ? v->value : -1.0;
  }
};

}  // namespace

TEST_CASE("MIDI Map: Ctrl+M, click a control, move a controller = mapped; the controller then moves it (one undo step "
          "per gesture); takeover from the menu; Delete unmaps; save / load keeps mappings") {
  MapApp a;
  // Ctrl+M: map mode on; the Device view shows its overlay.
  a.d.press("Ctrl+M");
  REQUIRE(a.ctx->midiMapMode());
  a.frame();
  CHECK(a.d.find("main/body") != nullptr);
  // A click on the control picks it (the overlay takes the press: the knob does not move).
  const double before = a.position();
  a.d.click(a.controlCenter());
  a.frame();
  REQUIRE(a.ctx->midiMapTarget().has_value());
  CHECK(a.ctx->midiMapTarget()->ref == doc::ParamRef::device(a.control.device, a.control.name));  // MM.1: any ParamRef
  CHECK(a.ctx->midiMapTarget()->param == a.control.name);
  CHECK(a.position() == before);
  // A controller message: CC 21 on channel 2 of port "Ctl" maps it (one undo step).
  const size_t h0 = a.ctx->store().history().cursor();
  a.send(midi(0xB1, 21, 10));
  a.link->drainMidiNotes();
  REQUIRE(a.mapping() != nullptr);
  CHECK(a.mapping()->port == "Ctl");
  CHECK(a.mapping()->channel == 2);
  CHECK(a.mapping()->source == doc::ControlSourceKind::Cc);
  CHECK(a.mapping()->number == 21);
  CHECK(a.mapping()->takeover == doc::ControlTakeover::Pickup);
  CHECK(a.ctx->store().history().cursor() == h0 + 1);
  CHECK(a.link->controlMappingsRouted() == 1);

  // The right-click menu: Takeover > None (one step).
  a.d.click(a.controlCenter(), ui::mod::kNone, ui::PointerButton::Right);
  views::test::clickMenuItem(a.d, a.shell->overlay(), "Takeover");
  views::test::clickMenuItem(a.d, a.shell->overlay(), "None");
  REQUIRE(a.mapping() != nullptr);
  CHECK(a.mapping()->takeover == doc::ControlTakeover::None);
  CHECK(a.ctx->store().history().cursor() == h0 + 2);
  a.d.press("Ctrl+M");  // map mode off: controller messages play the mappings (in map mode they would remap)
  CHECK_FALSE(a.ctx->midiMapMode());
  a.frame();

  // The controller moves the param on the audio thread; the document follows when the feed is drained, and a run of
  // moves is one undo step.
  a.send(midi(0xB1, 21, 127));
  a.block();
  a.link->drainMidiNotes();
  CHECK(a.position() == doctest::Approx(1.0));
  const size_t h1 = a.ctx->store().history().cursor();
  CHECK(h1 == h0 + 3);
  a.send(midi(0xB1, 21, 0));
  a.block();
  a.send(midi(0xB1, 21, 64));
  a.block();
  a.link->drainMidiNotes();
  CHECK(a.position() == doctest::Approx(64.0 / 127.0));
  CHECK(a.ctx->store().history().cursor() == h1);  // joined the gesture's step
  a.send(midi(0xB0, 21, 127));  // another channel: not this mapping
  a.block();
  a.link->drainMidiNotes();
  CHECK(a.position() == doctest::Approx(64.0 / 127.0));
  REQUIRE(a.ctx->undo());
  CHECK(a.position() != doctest::Approx(64.0 / 127.0));  // the whole controller gesture undone at once

  // Save / load keeps the mapping.
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / "pq_vp9_midi_map";
  std::filesystem::remove_all(dir);
  REQUIRE(a.ctx->saveProjectAs(dir.string()).ok());
  const doc::ControlMapping saved = *a.mapping();
  a.ctx->newProject();
  CHECK(doc::controlMappingsOf(*a.ctx->doc()).empty());
  REQUIRE(a.ctx->openProject(dir.string()).ok());
  REQUIRE(a.mapping() != nullptr);
  CHECK(*a.mapping() == saved);
  a.frame();
  CHECK(a.link->controlMappingsRouted() == 1);

  // Delete (map mode, the control picked) removes the mapping, never the block.
  a.ctx->setDetailVisible(true);
  a.ctx->setDetailMode(views::DetailMode::Device);
  a.ctx->setSelectedTrack(a.track);
  a.frame();
  if (!a.ctx->midiMapMode()) a.d.press("Ctrl+M");
  REQUIRE(a.ctx->midiMapMode());
  a.frame();
  a.d.click(a.controlCenter());
  REQUIRE(a.ctx->midiMapTarget().has_value());
  a.d.press("Delete");
  CHECK(a.mapping() == nullptr);
  CHECK(doc::findDevice(*a.ctx->doc(), a.control.device).device != nullptr);
  // Ctrl+M again: off, the pick cleared; a controller message learns nothing.
  a.d.press("Ctrl+M");
  CHECK_FALSE(a.ctx->midiMapMode());
  a.send(midi(0xB1, 22, 5));
  a.link->drainMidiNotes();
  CHECK(doc::controlMappingsOf(*a.ctx->doc()).empty());
  std::filesystem::remove_all(dir);
}

TEST_CASE("VP.13b MIDI Map (VP review L12): takeover state is per mapping — the same param remapped to another "
          "controller picks up afresh") {
  MapApp a;
  doc::DocumentStore& st = a.ctx->store();
  doc::ControlMapping m = doc::controlMappingFor(a.control.device, a.control.name, "Ctl", 0, doc::ControlSourceKind::Cc, 21);
  REQUIRE(st.dispatch(doc::SetControlMapping{m}).ok());  // Pickup
  a.frame();
  REQUIRE(a.link->controlMappingsRouted() == 1);
  const double p0 = a.position();
  // CC 21 sweeps through the param's position: picked up, then it follows.
  const auto at = static_cast<uint8_t>(std::lround(std::clamp(p0, 0.0, 1.0) * 127.0));
  a.send(midi(0xB0, 21, at));
  a.block();
  a.send(midi(0xB0, 21, 127));
  a.block();
  a.link->drainMidiNotes();
  CHECK(a.position() == doctest::Approx(1.0));
  // Remapped to CC 22: a new mapping, not picked up yet — a far value does not jump the param.
  m.number = 22;
  REQUIRE(st.dispatch(doc::SetControlMapping{m}).ok());
  a.frame();
  a.send(midi(0xB0, 22, 0));
  a.block();
  a.link->drainMidiNotes();
  CHECK(a.position() == doctest::Approx(1.0));
  a.send(midi(0xB0, 22, 127));  // meets it: picked up from here
  a.block();
  a.send(midi(0xB0, 22, 64));
  a.block();
  a.link->drainMidiNotes();
  CHECK(a.position() == doctest::Approx(64.0 / 127.0));
}

// MM.1 (ticket 2026-12-16_17-10-24): every automatable param maps, not only device knobs — a track's volume (its
// slot written on the audio thread, the document following, on the fader's law), a tuning's generator (the MOS circle's
// hardness slider: across its MOS and sister), a groove's hardness (no runtime slot: the document alone); a learn onto a
// second target keeps the first (one controller drives both); a relative encoder is detected by its repeated steps and
// moves the param from where it is.
TEST_CASE("MM.1 MIDI Map: track volume, a MOS generator and a groove's hardness map and move; one CC drives two; a "
          "relative encoder is detected") {
  MapApp a;
  doc::DocumentStore& st = a.ctx->store();
  // A MOS tuning (5L 2s at 696 cents) as the project's default; a groove section on the master groove (3L 5s).
  const doc::TuningId tid = a.ctx->doc()->defaultTuning;
  {
    tuning::MosParams m;
    m.n = 7;
    m.generator = 696.0;
    doc::TuningDef def;
    def.system = m;
    def.referenceHz = doc::findTuning(*a.ctx->doc(), tid)->def.referenceHz;
    REQUIRE(st.dispatch(doc::SetTuningDef{tid, def}).ok());
    doc::GrooveSection sec;
    sec.range = {0, 8 * kTicksPerWhole};
    sec.groove.bar = doc::grooveSetMos(doc::grooveDivide(kTicksPerWhole, 8), 3, 5);
    auto e = doc::ops::addGrooveSection(*a.ctx->doc(), a.ctx->doc()->masterGroove, sec);
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
  }
  a.frame();
  const doc::ParamRef vol = doc::ParamRef::track(doc::ParamKind::TrackVolume, a.track);
  const doc::ParamRef gen = doc::ParamRef::tuning(doc::ParamKind::MosGenerator, tid);
  const doc::ParamRef hard = doc::ParamRef::groove(doc::ParamKind::GrooveHardness, a.ctx->doc()->masterGroove, doc::GrooveLayer::Bar);
  // Learn: map mode, pick (as a surface would), a controller. CC 30 → volume, then CC 30 again → generator: both kept.
  a.ctx->setMidiMapMode(true);
  a.ctx->setMidiMapTarget(views::ViewContext::MidiMapTarget{vol, {}});
  a.learn(midi(0xB0, 30, 40));
  a.ctx->setMidiMapTarget(views::ViewContext::MidiMapTarget{gen, {}});
  a.learn(midi(0xB0, 30, 41));
  a.ctx->setMidiMapTarget(views::ViewContext::MidiMapTarget{hard, {}});
  a.learn(midi(0xB0, 31, 5));
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), vol) != nullptr);
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), gen) != nullptr);
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), hard) != nullptr);
  CHECK(doc::findControlMapping(*a.ctx->doc(), vol)->number == 30);
  CHECK(doc::findControlMapping(*a.ctx->doc(), gen)->number == 30);
  CHECK(a.ctx->mappingTargetName(*doc::findControlMapping(*a.ctx->doc(), vol)).find("Volume") != std::string::npos);
  // Takeover None for all three, so a far value moves them at once.
  for (const doc::ParamRef& r : {vol, gen, hard}) {
    doc::ControlMapping m = *doc::findControlMapping(*a.ctx->doc(), r);
    m.takeover = doc::ControlTakeover::None;
    REQUIRE(st.dispatch(doc::SetControlMapping{m}).ok());
  }
  a.ctx->setMidiMapMode(false);
  a.frame();
  CHECK(a.link->controlMappingsRouted() == 3);
  // CC 30 at the top: volume at the fader's top (+6 dB), the generator at its span's high end (3\5 = 720 ¢, collapsed).
  a.send(midi(0xB0, 30, 127));
  a.block();
  a.link->drainMidiNotes();
  const doc::Track* t = doc::findTrackPtr(*a.ctx->doc(), a.track);
  CHECK(t->mixer.volumeDb == doctest::Approx(views::faderToVolume(1.0)).epsilon(1e-3));
  CHECK(doc::findTuning(*a.ctx->doc(), tid)->def.mos()->generator == doctest::Approx(720.0).epsilon(1e-3));
  // Low: the generator crosses equalized into the sister (2L 5s, below 4\7 = 685.7 ¢); the volume follows the fader.
  a.send(midi(0xB0, 30, 20));
  a.block();
  a.link->drainMidiNotes();
  CHECK(doc::findTuning(*a.ctx->doc(), tid)->def.mos()->generator < 685.0);
  CHECK(doc::findTuning(*a.ctx->doc(), tid)->def.mos()->generator > 600.0);
  CHECK(doc::findTrackPtr(*a.ctx->doc(), a.track)->mixer.volumeDb ==
        doctest::Approx(views::faderToVolume(20.0 / 127.0)).epsilon(0.02));
  // The groove's hardness (lane law −1 … 1): CC 31 at 127 → 1 (no runtime slot: the document alone).
  a.send(midi(0xB0, 31, 127));
  a.block();
  a.link->drainMidiNotes();
  CHECK(doc::findGroove(*a.ctx->doc(), a.ctx->doc()->masterGroove)->sections.front().groove.bar.hardness == doctest::Approx(1.0));

  // A relative encoder (two's complement: 1 up, 127 down, repeated): learnt as one; a step moves the volume up from
  // where it is.
  a.ctx->setMidiMapMode(true);
  a.ctx->setMidiMapTarget(views::ViewContext::MidiMapTarget{vol, {}});
  for (const int v : {1, 1, 1, 1}) a.learn(midi(0xB0, 40, static_cast<uint8_t>(v)));
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), vol) != nullptr);
  CHECK(doc::findControlMapping(*a.ctx->doc(), vol)->number == 40);
  CHECK(doc::findControlMapping(*a.ctx->doc(), vol)->encoding == doc::ControlEncoding::TwosComplement);
  a.ctx->setMidiMapMode(false);
  a.frame();
  const double before = views::volumeToFader(doc::findTrackPtr(*a.ctx->doc(), a.track)->mixer.volumeDb);
  for (int i = 0; i < 10; ++i) {
    a.send(midi(0xB0, 40, 1));
    a.block();
  }
  a.link->drainMidiNotes();
  const double after = views::volumeToFader(doc::findTrackPtr(*a.ctx->doc(), a.track)->mixer.volumeDb);
  CHECK(after == doctest::Approx(before + 10.0 / 127.0).epsilon(0.02));
  a.send(midi(0xB0, 40, 125));  // −3 steps
  a.block();
  a.link->drainMidiNotes();
  CHECK(views::volumeToFader(doc::findTrackPtr(*a.ctx->doc(), a.track)->mixer.volumeDb) ==
        doctest::Approx(after - 3.0 / 127.0).epsilon(0.02));

  // A mapping leaves with its owner: the tuning becomes an EDO (no generator) → the generator's mapping goes.
  REQUIRE(st.dispatch(doc::SetTuningDef{tid, doc::TuningDef{}}).ok());
  CHECK(doc::findControlMapping(*a.ctx->doc(), gen) == nullptr);
}

// MM.1: "MIDI Learn" without the mode — the next controller maps the param, then learning ends.
TEST_CASE("MM.1 MIDI Learn once: one controller message maps the param outside MIDI Map mode, then it stops listening") {
  MapApp a;
  const doc::ParamRef pan = doc::ParamRef::track(doc::ParamKind::TrackPan, a.track);
  a.ctx->learnOnce(views::ViewContext::MidiMapTarget{pan, {}});
  CHECK(a.ctx->learningOnce());
  CHECK_FALSE(a.ctx->midiMapMode());
  a.learn(midi(0xE0, 0, 64));  // the pitch wheel: one message is enough
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), pan) != nullptr);
  CHECK(doc::findControlMapping(*a.ctx->doc(), pan)->source == doc::ControlSourceKind::PitchBend);
  CHECK_FALSE(a.ctx->learningOnce());
  a.learn(midi(0xB0, 50, 3));  // not listening any more
  CHECK(doc::controlMappingsOf(*a.ctx->doc()).size() == 1);
}

TEST_CASE("AQ.15 MIDI Map: a mapping finds its device when the port's number changed; Remote off neither moves nor learns") {
  MapApp a;
  doc::ControlMapping m;
  m.target = a.ref();
  m.param = a.control.name;
  m.port = "Ctl 3";
  m.source = doc::ControlSourceKind::Cc;
  m.number = 21;
  m.takeover = doc::ControlTakeover::None;
  REQUIRE(a.ctx->store().dispatch(doc::SetControlMapping{m}).ok());
  a.frame();
  CHECK(a.link->controlMappingsRouted() == 1);
  a.send(midi(0xB0, 21, 127));
  a.block();
  a.link->drainMidiNotes();
  CHECK(a.position() == doctest::Approx(1.0));
  a.link->setLivePorts({"Ctl"}, {2.0f}, {}, 1u, 0u);  // Track on, Remote off
  a.send(midi(0xB0, 21, 0));
  a.block();
  a.link->drainMidiNotes();
  CHECK(a.position() == doctest::Approx(1.0));
  const doc::ParamRef pan = doc::ParamRef::track(doc::ParamKind::TrackPan, a.track);
  a.ctx->learnOnce(views::ViewContext::MidiMapTarget{pan, {}});
  a.learn(midi(0xE0, 0, 64));
  CHECK(doc::findControlMapping(*a.ctx->doc(), pan) == nullptr);
  CHECK(a.ctx->learningOnce());
  a.link->setLivePorts({"Ctl"}, {2.0f}, {}, 0u, 1u);  // Track off, Remote on
  a.learn(midi(0xE0, 0, 64));
  CHECK(doc::findControlMapping(*a.ctx->doc(), pan) != nullptr);
}

TEST_CASE("AQ.15 MIDI Map: a pad that is learned or mapped is no note without a track") {
  MapApp a;
  a.link->setLivePorts({"Ctl"}, {2.0f}, {}, 0u, 1u, 1u);  // Track off, and its first note is told
  auto told = [&] { return a.ctx->status().find("no track plays") != std::string::npos; };
  const doc::ParamRef pan = doc::ParamRef::track(doc::ParamKind::TrackPan, a.track);
  a.ctx->learnOnce(views::ViewContext::MidiMapTarget{pan, {}});
  a.learn(midi(0x90, 36, 100));
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), pan) != nullptr);
  CHECK_FALSE(told());
  a.frame();
  CHECK(a.link->controlMappingsRouted() == 1);
  a.learn(midi(0x90, 36, 90));
  CHECK_FALSE(told());
  a.learn(midi(0x90, 37, 90));  // the pad beside it
  CHECK(told());
}

// ---- MM.2: the Tuning block, the tunings panel and the groove controls, end to end ----------------------------------
// Each surface by real dispatch on the shell: a right-click → MIDI Learn (outside the mode; Esc cancels one) or Ctrl+M +
// a click (the pick: nothing moves), a controller message through the link's feed (the learn), then a CC through the
// live input (the engine's ring, a block, the drain) moves the param — and the control the user sees shows it.

namespace {

namespace pp = views::project_patch;

// The circuit view in the track area (the detail panel cut to 150 px); `node` framed at the top left at zoom 1.
struct PatchSurface {
  MapApp& a;
  pp::ProjectPatchView* v = nullptr;
  explicit PatchSurface(MapApp& app) : a(app) {
    dynamic_cast<ui::Splitter&>(*a.d.find("main/body")).setPosition(150.0f);  // (the detail panel short: the canvas gets the rest)
    v = views::findProjectPatch(*a.shell);
    REQUIRE(v != nullptr);
    v->setShown(true, false);
    a.d.tree().layoutNow();
    a.frame();
  }
  const pp::Band& band() const {
    const uint32_t b = v->patch().bandOf(a.track);
    REQUIRE(b != pp::kNone);
    return v->patch().bands[b];
  }
  void frameNode(uint32_t node) {
    REQUIRE(node != pp::kNone);
    const pp::Node& n = v->patch().nodes[node];
    views::circuit::CircuitCanvas::View cv;
    cv.zoom = 1.0;
    cv.x = static_cast<double>(n.x) - 20.0;
    cv.y = static_cast<double>(n.y) - 20.0;
    v->canvas().setView(cv);
    a.d.tree().layoutNow();
    a.frame();
    a.frame();
  }
  auto* face(uint32_t node) const {
    const uint32_t sn = node < v->scene().sceneNode.size() ? v->scene().sceneNode[node] : pp::kNone;
    REQUIRE(sn != pp::kNone);
    return v->canvas().panelOn(sn);
  }
  // Device point of block px `p` of `node`'s opened face.
  ui::Vec2 onBlock(uint32_t node, ui::Vec2 p) const {
    const pp::Node& n = v->patch().nodes[node];
    const ui::Vec2 o = v->canvas().toDevice({n.x, n.y});
    return {std::round(o.x) + p.x, std::round(o.y) + p.y};
  }
  ui::Vec2 centreOn(uint32_t node, const ui::IRect& r) const {
    return onBlock(node, {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
  }
  // The opened tuning block's circle (fetched anew: a document change may rebuild the face).
  views::MosCircle& circle() {
    auto* f = face(band().tuning);
    REQUIRE(f != nullptr);
    views::MosCircle* c = pp::tuningFaceCircle(*f);
    REQUIRE(c != nullptr);
    return *c;
  }
  ui::Vec2 sliderAt(double ratio) {
    views::MosCircle& c = circle();
    const views::MosCircle::Geometry& g = c.geometry();
    return onBlock(band().tuning, {c.sliderXOfHardness(ratio), static_cast<float>(g.slider.y) + 0.5f * static_cast<float>(g.slider.h)});
  }
  ui::Widget& grooveWidget(std::string_view name) {
    auto* f = face(band().groove);
    REQUIRE(f != nullptr);
    ui::Widget* w = pp::grooveFaceWidget(*f, name);
    REQUIRE_MESSAGE(w != nullptr, std::string(name));
    return *w;
  }
};

// The track's tuning made a MOS (5L 2s at 696 ¢): the slider is the Generator's view. Its id.
doc::TuningId mosTuning(MapApp& a) {
  const views::TuningTarget target = views::TuningTarget::forTrack(a.track);
  const doc::TuningId tid = views::targetTuningId(*a.ctx->doc(), target);
  tuning::MosParams m;
  m.n = 7;
  m.generator = 696.0;
  doc::TuningDef def;
  def.system = m;
  def.referenceHz = views::targetTuning(*a.ctx->doc(), target)->referenceHz;
  REQUIRE(a.ctx->store().dispatch(doc::SetTuningDef{tid, def}).ok());
  a.frame();
  return tid;
}

void takeoverNone(MapApp& a, const doc::ParamRef& r) {
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), r) != nullptr);
  doc::ControlMapping m = *doc::findControlMapping(*a.ctx->doc(), r);
  m.takeover = doc::ControlTakeover::None;
  REQUIRE(a.ctx->store().dispatch(doc::SetControlMapping{m}).ok());
}

// A controller message played (not learnt): the engine's ring, a block, the drain, a UI frame.
void play(MapApp& a, const engine::RawMidi& m) {
  a.send(m);
  a.block();
  a.link->drainMidiNotes();
  a.frame();
}

double generatorOf(MapApp& a, doc::TuningId tid) { return doc::findTuning(*a.ctx->doc(), tid)->def.mos()->generator; }

ui::Vec2 midOf(const ui::Widget& w) {
  const ui::IRect r = w.rect();
  return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)};
}

}  // namespace

TEST_CASE("MM.2 the Tuning block's slider: Ctrl+M + a click picks the Generator (nothing moves), a controller maps it, "
          "Esc ends the mode; the CC then moves the circle") {
  MapApp a;
  const doc::TuningId tid = mosTuning(a);
  PatchSurface s(a);
  s.v->setTuningOpen(a.track, true);
  s.frameNode(s.band().tuning);
  const doc::ParamRef gen = doc::ParamRef::tuning(doc::ParamKind::MosGenerator, tid);
  const size_t h0 = a.ctx->store().history().cursor();
  a.d.press("Ctrl+M");
  REQUIRE(a.ctx->midiMapMode());
  a.frame();
  a.d.click(s.sliderAt(2.0));
  a.frame();
  REQUIRE(a.ctx->midiMapTarget().has_value());
  CHECK(a.ctx->midiMapTarget()->ref == gen);
  CHECK(generatorOf(a, tid) == 696.0);  // picked, not dragged
  CHECK(a.ctx->store().history().cursor() == h0);
  a.learn(midi(0xB0, 21, 64));
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), gen) != nullptr);
  CHECK(doc::findControlMapping(*a.ctx->doc(), gen)->number == 21);
  a.d.press("Escape");  // no learn pending: Esc ends the mode (Live's)
  CHECK_FALSE(a.ctx->midiMapMode());
  takeoverNone(a, gen);
  a.frame();
  play(a, midi(0xB0, 21, 127));  // the span's top: 3\5 = 720 ¢ (collapsed)
  CHECK(generatorOf(a, tid) == doctest::Approx(720.0).epsilon(1e-3));
  REQUIRE(s.circle().selection().has_value());
  CHECK(s.circle().selection()->generatorCents == doctest::Approx(720.0).epsilon(1e-3));
  play(a, midi(0xB0, 21, 20));  // low: across equalized into the sister (2L 5s)
  REQUIRE(s.circle().selection().has_value());
  CHECK(s.circle().selection()->generatorCents == doctest::Approx(generatorOf(a, tid)).epsilon(1e-6));
  CHECK(s.circle().selection()->perPeriodKey == tuning::MosKey{2, 5});
}

TEST_CASE("MM.2 the Tuning block's slider: right-click MIDI Learn (Esc cancels it); a relative encoder is detected outside "
          "the mode and steps the circle") {
  MapApp a;
  const doc::TuningId tid = mosTuning(a);
  PatchSurface s(a);
  s.v->setTuningOpen(a.track, true);
  s.frameNode(s.band().tuning);
  const doc::ParamRef gen = doc::ParamRef::tuning(doc::ParamKind::MosGenerator, tid);
  // Learn, then Esc: cancelled — a controller then maps nothing.
  a.d.click(s.sliderAt(2.0), ui::mod::kNone, ui::PointerButton::Right);
  a.d.step();
  views::test::clickMenuItem(a.d, a.shell->overlay(), "MIDI Learn");
  REQUIRE(a.ctx->learningOnce());
  CHECK(a.ctx->midiMapTarget()->ref == gen);
  a.d.press("Escape");
  CHECK_FALSE(a.ctx->learningOnce());
  CHECK_FALSE(a.ctx->midiMapMode());
  a.learn(midi(0xB0, 21, 10));
  CHECK(doc::controlMappingsOf(*a.ctx->doc()).empty());
  CHECK(generatorOf(a, tid) == 696.0);
  // Learn again; an encoder turned up (two's complement: 1, 1, 1, 1): a relative mapping, and the learn ends.
  a.d.click(s.sliderAt(2.0), ui::mod::kNone, ui::PointerButton::Right);
  a.d.step();
  views::test::clickMenuItem(a.d, a.shell->overlay(), "MIDI Learn");
  REQUIRE(a.ctx->learningOnce());
  for (int i = 0; i < 4; ++i) a.learn(midi(0xB0, 22, 1));
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), gen) != nullptr);
  CHECK(doc::findControlMapping(*a.ctx->doc(), gen)->number == 22);
  CHECK(doc::findControlMapping(*a.ctx->doc(), gen)->encoding == doc::ControlEncoding::TwosComplement);
  CHECK_FALSE(a.ctx->learningOnce());
  a.frame();
  // Turned down 5 steps (127 = −1): the generator falls from where it is, and the circle shows it.
  for (int i = 0; i < 5; ++i) {
    a.send(midi(0xB0, 22, 127));
    a.block();
  }
  a.link->drainMidiNotes();
  a.frame();
  CHECK(generatorOf(a, tid) < 696.0);
  REQUIRE(s.circle().selection().has_value());
  CHECK(s.circle().selection()->generatorCents == doctest::Approx(generatorOf(a, tid)).epsilon(1e-6));
}

TEST_CASE("MM.2 the tunings panel: in the mode a click on a row's value picks it; right-click → MIDI Learn, the CC moves "
          "the value shown") {
  MapApp a;
  const doc::TuningId tid = mosTuning(a);
  a.ctx->setTuningsVisible(true);
  a.d.tree().layoutNow();
  a.frame();
  auto* panel = dynamic_cast<views::TuningsPanel*>(a.shell->slot(views::ShellSlot::Tunings).find("tunings-panel"));
  REQUIRE(panel != nullptr);
  REQUIRE(panel->card(tid) != nullptr);
  views::TuningParamRow* row = panel->card(tid)->row(doc::ParamKind::MosGenerator);
  REQUIRE(row != nullptr);
  const doc::ParamRef gen = doc::ParamRef::tuning(doc::ParamKind::MosGenerator, tid);
  // Map mode: a click on the value picks it (the value does not move).
  a.d.press("Ctrl+M");
  a.frame();
  a.d.click(midOf(row->box()));
  a.frame();
  REQUIRE(a.ctx->midiMapTarget().has_value());
  CHECK(a.ctx->midiMapTarget()->ref == gen);
  CHECK(generatorOf(a, tid) == 696.0);
  a.d.press("Escape");
  REQUIRE_FALSE(a.ctx->midiMapMode());
  a.frame();
  // Right-click → MIDI Learn → a knob (absolute: four values end the learn).
  row = panel->card(tid)->row(doc::ParamKind::MosGenerator);
  a.d.click(midOf(row->box()), ui::mod::kNone, ui::PointerButton::Right);
  a.d.step();
  views::test::clickMenuItem(a.d, a.shell->overlay(), "MIDI Learn");
  REQUIRE(a.ctx->learningOnce());
  for (const int v : {10, 12, 14, 16}) a.learn(midi(0xB0, 23, static_cast<uint8_t>(v)));
  CHECK_FALSE(a.ctx->learningOnce());
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), gen) != nullptr);
  CHECK(doc::findControlMapping(*a.ctx->doc(), gen)->encoding == doc::ControlEncoding::Absolute);
  takeoverNone(a, gen);
  a.frame();
  play(a, midi(0xB0, 23, 127));
  CHECK(generatorOf(a, tid) == doctest::Approx(720.0).epsilon(1e-3));
  row = panel->card(tid)->row(doc::ParamKind::MosGenerator);
  REQUIRE(row != nullptr);
  CHECK(row->box().value() == doctest::Approx(720.0).epsilon(1e-3));
}

TEST_CASE("MM.2 the groove block's controls: Ctrl+M + a click on Swing picks it (nothing moves); right-click Hardness → "
          "MIDI Learn, the CC moves the slider") {
  MapApp a;
  {
    doc::GrooveSection sec;
    sec.range = {0, 8 * kTicksPerWhole};
    sec.groove.bar = doc::grooveSetMos(doc::grooveDivide(kTicksPerWhole, 8), 3, 5);
    auto e = doc::ops::addGrooveSection(*a.ctx->doc(), groove_test::ownGroove(a.ctx->store(), a.track), sec);
    REQUIRE(e.ok());
    REQUIRE(a.ctx->store().dispatch(e->command).ok());
  }
  const doc::GrooveId g = doc::trackGroove(*a.ctx->doc(), a.track)->id;
  a.ctx->setGrooveLayer(g, doc::GrooveLayer::Bar);
  PatchSurface s(a);
  s.v->setGrooveOpen(a.track, true);
  s.frameNode(s.band().groove);
  const uint32_t node = s.band().groove;
  const doc::ParamRef swing = doc::ParamRef::groove(doc::ParamKind::GrooveSwing, g, doc::GrooveLayer::Bar);
  const doc::ParamRef hard = doc::ParamRef::groove(doc::ParamKind::GrooveHardness, g, doc::GrooveLayer::Bar);
  auto hardness = [&] { return doc::trackGroove(*a.ctx->doc(), a.track)->sections.front().groove.bar.hardness; };
  const float h0 = hardness();
  const doc::Snapshot before = a.ctx->doc();
  a.d.press("Ctrl+M");
  a.frame();
  a.d.click(s.centreOn(node, s.grooveWidget("swing").rect()));
  a.frame();
  REQUIRE(a.ctx->midiMapTarget().has_value());
  CHECK(a.ctx->midiMapTarget()->ref == swing);
  CHECK(a.ctx->doc() == before);  // picked, not moved
  a.learn(midi(0xB0, 30, 64));
  CHECK(doc::findControlMapping(*a.ctx->doc(), swing) != nullptr);
  a.d.press("Ctrl+M");
  REQUIRE_FALSE(a.ctx->midiMapMode());
  a.frame();
  // Right-click Hardness → MIDI Learn → a knob.
  a.d.click(s.centreOn(node, s.grooveWidget("hardness").rect()), ui::mod::kNone, ui::PointerButton::Right);
  a.d.step();
  views::test::clickMenuItem(a.d, a.shell->overlay(), "MIDI Learn");
  REQUIRE(a.ctx->learningOnce());
  CHECK(a.ctx->midiMapTarget()->ref == hard);
  for (const int v : {40, 42, 44, 46}) a.learn(midi(0xB0, 31, static_cast<uint8_t>(v)));
  CHECK_FALSE(a.ctx->learningOnce());
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), hard) != nullptr);
  CHECK(hardness() == h0);  // learning moves nothing
  takeoverNone(a, hard);
  a.frame();
  play(a, midi(0xB0, 31, 127));
  CHECK(hardness() == doctest::Approx(1.0));
  auto* slider = dynamic_cast<views::groove::HardnessSlider*>(&s.grooveWidget("hardness"));
  REQUIRE(slider != nullptr);
  CHECK(slider->value() == doctest::Approx(1.0));
}

// BR21.F (ticket 2026-12-21_08-29-01): a MIDI-learned MOS generator with the default takeover (Pickup) and an absolute
// CC swept 0 … 127 and back, as a hand turns a knob (a few values per engine block, the UI draining every few blocks):
// once picked up it follows the controller over the WHOLE span (600 … 720 cents for 5L 2s / 2L 5s), both ways — it
// used to move a few percent and stall ("locked").
TEST_CASE("BR21.F MIDI Map: a Pickup-mapped generator follows an absolute CC over its whole span, both ways") {
  MapApp a;
  const doc::TuningId tid = mosTuning(a);
  double spanLo = 600.0, spanHi = 720.0;
  SUBCASE("5L 2s at 696") {}
  SUBCASE("the ticket's 7L 5s at 699.75, its region hint 4|7 to 7|12") {
    tuning::MosParams m;
    m.n = 12;
    m.generator = 699.7525303704398;
    m.rotation = 2;
    m.region = tuning::RegionHint{12, 685.7142857142858, 700.0};
    doc::TuningDef def;
    def.system = m;
    def.referenceHz = doc::findTuning(*a.ctx->doc(), tid)->def.referenceHz;
    REQUIRE(a.ctx->store().dispatch(doc::SetTuningDef{tid, def}).ok());
    a.frame();
    spanLo = 1200.0 * 4.0 / 7.0;
    spanHi = 720.0;
  }
  const doc::ParamRef gen = doc::ParamRef::tuning(doc::ParamKind::MosGenerator, tid);
  a.ctx->setMidiMapMode(true);
  a.ctx->setMidiMapTarget(views::ViewContext::MidiMapTarget{gen, {}});
  a.learn(midi(0xB0, 21, 0));
  REQUIRE(doc::findControlMapping(*a.ctx->doc(), gen) != nullptr);
  CHECK(doc::findControlMapping(*a.ctx->doc(), gen)->takeover == doc::ControlTakeover::Pickup);
  a.ctx->setMidiMapMode(false);
  a.frame();
  double lo = 1e9, hi = -1e9;
  // A hand turning a knob fast: the controller skips values (3 apart).
  auto sweep = [&](int from, int to) {
    const int step = from < to ? 3 : -3;
    int n = 0;
    for (int v = from;; v += step) {
      if ((step > 0 && v > to) || (step < 0 && v < to)) v = to;
      a.send(midi(0xB0, 21, static_cast<uint8_t>(v)));
      if (++n % 2 == 0) a.block();  // two values per block
      if (n % 6 == 0) {             // the UI follows every third block …
        a.link->drainMidiNotes();
        lo = std::min(lo, generatorOf(a, tid));
        hi = std::max(hi, generatorOf(a, tid));
      }
      if (n % 6 == 4) a.frame();  // … and its link publishes in between (a region hint that moved: a new table, a
                                  // republished route), while the controller has moved on

      if (v == to) break;
    }
    a.block();
    a.link->drainMidiNotes();
    a.frame();
    lo = std::min(lo, generatorOf(a, tid));
    hi = std::max(hi, generatorOf(a, tid));
  };
  const uint64_t rearms0 = a.link->controlRearms();
  sweep(0, 127);  // picked up where the generator is, then to the top
  CHECK(generatorOf(a, tid) == doctest::Approx(spanHi).epsilon(1e-4));
  sweep(127, 0);  // down through equalized into the sister, to the bottom
  CHECK(generatorOf(a, tid) == doctest::Approx(spanLo).epsilon(1e-4));
  sweep(0, 64);
  CHECK(generatorOf(a, tid) == doctest::Approx(spanLo + (spanHi - spanLo) * 64.0 / 127.0).epsilon(1e-4));
  CHECK(lo == doctest::Approx(spanLo).epsilon(1e-4));
  CHECK(hi == doctest::Approx(spanHi).epsilon(1e-4));
  // The controller's own moves never re-armed its takeover (each tuning write republishes the routes: the cause of the
  // ticket's lock); a move elsewhere (the slider dragged, here its command) does, once.
  CHECK(a.link->controlRearms() == rearms0);
  REQUIRE(a.ctx->store().dispatch(doc::SetTuningParam{tid, doc::ParamKind::MosGenerator, spanLo + 0.25 * (spanHi - spanLo)}).ok());
  a.frame();
  CHECK(a.link->controlRearms() == rearms0 + 1);
}
