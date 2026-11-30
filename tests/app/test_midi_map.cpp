// VP.9: MIDI Map mode and control mappings in the app wiring (a ViewContext on the ProjectLink, the Shell, the Device
// view), by real dispatch: Ctrl+M, a click on a control, a controller message through the link's MIDI feed (as the MIDI
// callback hands it over) = learn; then the controller moves the param on the audio thread and the document follows
// (one undo step per gesture); the right-click menu's takeover; Delete removes the mapping; save / load keeps it.
#include <doctest/doctest.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "../support/blocks.h"
#include "../views/views_test_util.h"
#include "pq/app/project_link.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_ops.h"
#include "pq/document/lower.h"
#include "pq/ui/test_driver.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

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
  CHECK(a.ctx->midiMapTarget()->device == a.control.device);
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
