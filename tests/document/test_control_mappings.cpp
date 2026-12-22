// VP.9: control mappings in the document (model.h "Control mappings"): SetControlMapping / RemoveControlMapping (one per
// target, replace, Meta, checks), the mapping leaving with its device (and coming back on undo), the file round trip and
// its errors, the source labels.

#include <doctest/doctest.h>

#include <string>

#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

using namespace pq::doc;

namespace {

struct Fx {
  DocumentStore store;
  TrackId track;
  DeviceId a{9001}, b{9002};
  Fx() {
    auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi);
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    track = e->tracks.at(0);
    store.ids().reserveThrough(9100);
    REQUIRE(store.dispatch(AddDevice{track, makeDevice(a, std::string(kValueDevice), DeviceKind::AudioEffect)}).ok());
    REQUIRE(store.dispatch(AddDevice{track, makeDevice(b, std::string(kValueDevice), DeviceKind::AudioEffect)}).ok());
  }
  const ControlMappingList& list() const { return controlMappingsOf(*store.current()); }
};

}  // namespace

TEST_CASE("control mappings: add, replace per target, remove; Meta; one undo step each") {
  Fx f;
  CHECK(f.list().empty());
  ControlMapping m = controlMappingFor(f.b, kValueParam, "Launch Control", 2, ControlSourceKind::Cc, 21);
  REQUIRE(f.store.dispatch(SetControlMapping{m}).ok());
  CHECK(f.store.lastChanges().has(kChangeMeta));
  CHECK_FALSE(f.store.lastChanges().structural());
  ControlMapping n = controlMappingFor(f.a, kValueParam, "", 0, ControlSourceKind::PitchBend, 0);
  n.takeover = ControlTakeover::Scale;
  n.min = 0.25;
  n.max = 0.0;  // inverted
  REQUIRE(f.store.dispatch(SetControlMapping{n}).ok());
  REQUIRE(f.list().size() == 2);
  CHECK(f.list()[0].target < f.list()[1].target);  // sorted by target
  REQUIRE(findControlMapping(*f.store.current(), ParamRef::device(f.b, kValueParam)) != nullptr);
  CHECK(*findControlMapping(*f.store.current(), ParamRef::device(f.b, kValueParam)) == m);
  // A new learn of the same target replaces it; the same mapping again is a no-op.
  const size_t h = f.store.history().cursor();
  REQUIRE(f.store.dispatch(SetControlMapping{m}).ok());
  CHECK(f.store.history().cursor() == h);
  ControlMapping m2 = m;
  m2.source = ControlSourceKind::NoteVelocity;
  m2.number = 60;
  REQUIRE(f.store.dispatch(SetControlMapping{m2}).ok());
  CHECK(f.list().size() == 2);
  CHECK(findControlMapping(*f.store.current(), m.target)->source == ControlSourceKind::NoteVelocity);
  REQUIRE(f.store.dispatch(RemoveControlMapping{m.target}).ok());
  CHECK(f.list().size() == 1);
  REQUIRE(f.store.dispatch(RemoveControlMapping{m.target}).ok());  // none: a no-op
  REQUIRE(f.store.undo());
  CHECK(f.list().size() == 2);
}

TEST_CASE("control mappings: checks refuse what cannot play") {
  Fx f;
  auto refused = [&](ControlMapping m) { CHECK_FALSE(f.store.dispatch(SetControlMapping{std::move(m)}).ok()); };
  ControlMapping ok = controlMappingFor(f.a, kValueParam, "", 0, ControlSourceKind::Cc, 7);
  ControlMapping m = ok;
  m.target.target ^= 1;  // a hash that is not the param's
  refused(m);
  m = controlMappingFor(DeviceId{777}, kValueParam, "", 0, ControlSourceKind::Cc, 7);  // no such device
  refused(m);
  m = ok;
  m.channel = 17;
  refused(m);
  m = ok;
  m.number = 128;
  refused(m);
  m = ok;
  m.source = ControlSourceKind::PitchBend;  // bend with a number
  refused(m);
  m = ok;
  m.max = 1.5;
  refused(m);
  m = ok;
  m.port = "two\nlines";
  refused(m);
  // MM.1: any automatable param maps — but not solo (not automatable), not a missing track, no name on a non-device
  // param, no relative encoding on a non-CC.
  m = controlMappingFor(ParamRef::track(ParamKind::TrackSolo, f.track), "", "", 0, ControlSourceKind::Cc, 7);
  refused(m);
  m = controlMappingFor(ParamRef::track(ParamKind::TrackVolume, TrackId{4242}), "", "", 0, ControlSourceKind::Cc, 7);
  refused(m);
  m = controlMappingFor(ParamRef::track(ParamKind::TrackVolume, f.track), "", "", 0, ControlSourceKind::Cc, 7);
  m.param = "volume";
  refused(m);
  m = controlMappingFor(ParamRef::track(ParamKind::TrackVolume, f.track), "", "", 0, ControlSourceKind::PitchBend, 0);
  m.encoding = ControlEncoding::TwosComplement;
  refused(m);
  CHECK(f.list().empty());
}

// MM.1: every automatable param is a target — a track's volume, a tuning's generator, a groove's hardness, a wire's
// amount — with its encoding; the file keeps them; one leaves with its owner (the tuning stops being a MOS).
TEST_CASE("control mappings (MM.1): any automatable param; relative encodings; the file; a mapping leaves with its owner") {
  Fx f;
  const ParamRef vol = ParamRef::track(ParamKind::TrackVolume, f.track);
  const TuningId tid = f.store.current()->defaultTuning;
  {
    pq::tuning::MosParams mos;
    mos.n = 7;
    mos.generator = 700.0;
    TuningDef def;
    def.system = mos;
    REQUIRE(f.store.dispatch(SetTuningDef{tid, def}).ok());
  }
  const ParamRef gen = ParamRef::tuning(ParamKind::MosGenerator, tid);
  ControlMapping a = controlMappingFor(vol, "", "Ctl", 0, ControlSourceKind::Cc, 7);
  a.encoding = ControlEncoding::BinaryOffset;
  ControlMapping b = controlMappingFor(gen, "", "", 1, ControlSourceKind::Cc, 7);  // the same CC: both kept
  REQUIRE(f.store.dispatch(SetControlMapping{a}).ok());
  REQUIRE(f.store.dispatch(SetControlMapping{b}).ok());
  REQUIRE(f.list().size() == 2);
  CHECK(paramTargetExists(*f.store.current(), gen));
  auto text = serializeProject(*f.store.current());
  REQUIRE(text.ok());
  CHECK(text->find("\"binaryOffset\"") != std::string::npos);
  auto back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(controlMappingsOf(*back->project) == f.list());
  // An EDO again: no generator, so its mapping goes in the same step; undo brings it back.
  REQUIRE(f.store.dispatch(SetTuningDef{tid, TuningDef{}}).ok());
  CHECK(findControlMapping(*f.store.current(), gen) == nullptr);
  CHECK(findControlMapping(*f.store.current(), vol) != nullptr);
  REQUIRE(f.store.undo());
  CHECK(findControlMapping(*f.store.current(), gen) != nullptr);
}

TEST_CASE("control mappings: a deleted device takes its mapping along; undo brings both back") {
  Fx f;
  REQUIRE(f.store.dispatch(SetControlMapping{controlMappingFor(f.a, kValueParam, "", 0, ControlSourceKind::Cc, 1)}).ok());
  REQUIRE(f.store.dispatch(SetControlMapping{controlMappingFor(f.b, kValueParam, "", 0, ControlSourceKind::Cc, 2)}).ok());
  const size_t h = f.store.history().cursor();
  REQUIRE(f.store.dispatch(RemoveDevice{f.a}).ok());
  CHECK(f.store.history().cursor() == h + 1);  // one step
  REQUIRE(f.list().size() == 1);
  CHECK(f.list()[0].target.owner == f.b.value);
  REQUIRE(f.store.undo());
  CHECK(f.list().size() == 2);
}

TEST_CASE("control mappings: file round trip; errors name the mapping") {
  Fx f;
  ControlMapping m = controlMappingFor(f.a, kValueParam, "Launch Control XL", 16, ControlSourceKind::NoteVelocity, 36);
  m.min = 0.1;
  m.max = 0.9;
  m.takeover = ControlTakeover::None;
  REQUIRE(f.store.dispatch(SetControlMapping{m}).ok());
  REQUIRE(f.store.dispatch(SetControlMapping{controlMappingFor(f.b, kValueParam, "", 0, ControlSourceKind::ChannelPressure, 0)}).ok());
  auto text = serializeProject(*f.store.current());
  REQUIRE(text.ok());
  CHECK(text->find("\"controlMappings\"") != std::string::npos);
  auto back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(controlMappingsOf(*back->project) == f.list());
  CHECK(*back->project == *f.store.current());

  // Without mappings the key is not written.
  DocumentStore empty;
  auto none = serializeProject(*empty.current());
  REQUIRE(none.ok());
  CHECK(none->find("controlMappings") == std::string::npos);

  // A mapping of a device the file does not have is an error at that mapping.
  std::string bad = *text;
  const size_t sec = bad.find("controlMappings");
  const size_t key = bad.find("\"owner\"", sec);
  REQUIRE(key != std::string::npos);
  const size_t num = bad.find(std::to_string(f.a.value), key);
  REQUIRE(num != std::string::npos);
  bad.replace(num, std::to_string(f.a.value).size(), "123456");
  auto err = parseProject(bad);
  REQUIRE_FALSE(err.ok());
  CHECK(err.error().message.find("controlMappings") != std::string::npos);
}

TEST_CASE("control mappings: source labels") {
  ControlMapping m;
  m.source = ControlSourceKind::Cc;
  m.number = 21;
  CHECK(controlSourceLabel(m) == "CC 21");
  m.channel = 2;
  CHECK(controlSourceLabel(m) == "CC 21 \xC2\xB7 ch 2");
  m = {};
  m.source = ControlSourceKind::NoteVelocity;
  m.number = 60;
  CHECK(controlSourceLabel(m) == "Note C3 (60)");
  m.source = ControlSourceKind::PitchBend;
  m.number = 0;
  CHECK(controlSourceLabel(m) == "Pitch Bend");
}
