// TB.9 (pq/document/carry.h): what copied blocks take into another project.

#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "pq/document/carry.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_instruments.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/region_groove.h"
#include "pq/document/store.h"

using namespace pq::doc;
using pq::Result;

namespace {

SampleRef sample(uint32_t id, std::string path, uint64_t hash, uint64_t size = 100) {
  SampleRef r;
  r.id = SampleId{id};
  r.displayName = path;
  r.path = std::move(path);
  r.contentHash = hash;
  r.size = size;
  return r;
}
SampleResolution at(uint32_t id, std::string path) { return {SampleId{id}, std::move(path), std::nullopt}; }
Result<std::string> noTake(const std::string&) { return pq::Error{pq::ErrorCode::Io, "asked for a take", {}}; }

std::vector<uint32_t> samplesIn(const BlockSet& s) {
  std::vector<uint32_t> out;
  for (const DevicePtr& d : s.devices) metaSamplesOf(*d, out);
  return out;
}

// A lane of `r` with points (tick, value, curve) on the project's first track.
void automate(DocumentStore& s, const ParamRef& r, const std::vector<Breakpoint>& points) {
  auto l = std::make_shared<AutomationLane>();
  l->id = s.ids().lane();
  l->param = r;
  l->points = points;
  for (Breakpoint& b : l->points) b.id = s.ids().breakpoint();
  REQUIRE(s.dispatch(AddAutomationLane{s.current()->tracks.front()->id, l}).ok());
}
TrackId newTrack(DocumentStore& s) {
  const ops::EditResult e = ops::createTrack(*s.current(), s.ids(), TrackKind::Midi, {}, "Keys");
  REQUIRE(e.ok());
  REQUIRE(s.dispatch(e->command).ok());
  return e->tracks.at(0);
}

}  // namespace

TEST_CASE("carry (TB.9): samples are taken along with the path they have now, and found again by content, then by file, else added") {
  DocumentStore from;
  for (const SampleRef& r : {sample(1, "samples/kick.wav", 11), sample(2, "D:/x/snare.wav", 22), sample(3, "D:/x/gone.wav", 33)})
    REQUIRE(from.dispatch(AddSample{r}).ok());
  const std::vector<SampleResolution> there = {at(1, "C:/a/samples/kick.wav"), at(2, "E:/moved/snare.wav"), at(3, "")};
  const uint32_t ids[] = {3, 1, 2, 1, 9};
  const std::vector<CarriedSample> c = carrySamples(*from.current(), ids, there, "C:/a");
  REQUIRE(c.size() == 3);
  CHECK(c[0].ref.path == "D:/x/gone.wav");
  CHECK(c[1].ref.path == "C:/a/samples/kick.wav");
  CHECK(c[2].ref.path == "E:/moved/snare.wav");

  DocumentStore to;
  for (const SampleRef& r : {sample(1, "D:/stems/fx.wav", 11), sample(2, "samples/Kick.wav", 11), sample(3, "E:/MOVED/Snare.wav", 0), sample(4, "D:/x/gone.wav", 33)})
    REQUIRE(to.dispatch(AddSample{r}).ok());
  to.ids().reserveThrough(4);  // (as loading a project does)
  const std::vector<SampleResolution> here = {at(1, "D:/stems/fx.wav"), at(2, "C:/b/samples/Kick.wav"), at(3, "E:/MOVED/Snare.wav"), at(4, "")};
  const Result<AdoptedSamples> a = adoptSamples(*to.current(), to.ids(), c, here, "C:/b", noTake);
  REQUIRE(a.ok());
  // kick: the same name and content, not the stem of the same length that is silent where the hash looks; snare: the same
  // file (its hash not known here); the missing one: a new entry (the one here is missing as well, and may be found again
  // elsewhere).
  REQUIRE(a->ids.size() == 3);
  REQUIRE(a->added.size() == 1);
  CHECK(a->ids[0] == std::pair<uint32_t, uint32_t>{3, a->added[0].id.value});
  CHECK(a->ids[1] == std::pair<uint32_t, uint32_t>{1, 2});
  CHECK(a->ids[2] == std::pair<uint32_t, uint32_t>{2, 3});
  CHECK(findSample(*to.current(), a->added[0].id) == nullptr);  // a fresh id
  CHECK(a->added[0].path == "D:/x/gone.wav");

  // Takes are placed in the target's folder, and only when they are new there.
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / "pq_test_carry";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "clip");
  std::filesystem::create_directories(dir / "b");
  std::ofstream(dir / "clip" / "known.wav") << "a take";
  std::ofstream(dir / "b" / "Take 1.wav") << "a look";
  std::filesystem::create_hard_link(dir / "clip" / "known.wav", dir / "b" / "known (2).wav");  // as an earlier paste left it
  const std::vector<SampleResolution> linked = {at(1, (dir / "b" / "known (2).wav").generic_string()), at(2, (dir / "b" / "Take 1.wav").generic_string())};
  std::vector<CarriedSample> takes = {{sample(5, "C:/clip/Take 1.wav", 11), true},  // another one of that name, length and hash
                                      {sample(6, (dir / "clip" / "known.wav").generic_string(), 11), true},
                                      {sample(7, "C:/clip/take 1.wav", 11), true}};  // (the first again)
  std::vector<std::string> placed;
  const Result<AdoptedSamples> t = adoptSamples(*to.current(), to.ids(), takes, linked, "C:/b", [&](const std::string& p) -> Result<std::string> {
    placed.push_back(p);
    return std::string("C:/b/samples/recorded/take.wav");
  });
  REQUIRE(t.ok());
  CHECK(placed == std::vector<std::string>{"C:/clip/Take 1.wav"});
  REQUIRE(t->added.size() == 1);
  CHECK(t->added[0].path == "samples/recorded/take.wav");  // inside the project: relative
  CHECK(t->ids[1] == std::pair<uint32_t, uint32_t>{6, 1});
  CHECK(t->ids[2] == std::pair<uint32_t, uint32_t>{7, t->added[0].id.value});
  CHECK_FALSE(adoptSamples(*to.current(), to.ids(), takes, linked, "C:/b", noTake).ok());
  std::filesystem::remove_all(dir);
}

TEST_CASE("carry (TB.9): blocks for another project: samples replaced, no return track, no saved plugin state; one undo step") {
  IdSource there;
  SamplerOptions o;
  o.sample = 7;
  BlockSet set = samplerBlocks(there, o);
  const size_t n = set.devices.size();
  auto send = std::make_shared<Device>();
  send->id = there.device();
  send->patch = std::string(kBusSendDevice);
  send->settings.push_back({std::string(kBusSetting), 3.0});
  set.devices.push_back(send);
  auto plug = std::make_shared<Device>();
  plug->id = there.device();
  plug->plugin = std::make_shared<PluginRef>(PluginRef{.format = "clap", .uid = "x", .state = "0123456789abcdef"});
  set.devices.push_back(plug);
  uint32_t unbound = 0;
  const BlockSet out = rehomeBlocks(set, {{7, 7000}}, &unbound);
  CHECK(unbound == 1);
  CHECK(samplesIn(out) == std::vector<uint32_t>{7000});
  CHECK_FALSE(busOf(*out.devices[n]).valid());
  CHECK(out.devices[n + 1]->plugin->state.empty());
  CHECK(out.wires == set.wires);
  for (size_t i = 0; i < out.devices.size(); ++i) CHECK(out.devices[i]->id == set.devices[i]->id);
  CHECK(samplesIn(set) == std::vector<uint32_t>{7});  // the copy itself is as it was
  CHECK(samplesIn(rehomeBlocks(set, {}, nullptr)).empty());  // not in its own table either

  DocumentStore to;
  const auto keys = ops::createTrack(*to.current(), to.ids(), TrackKind::Midi);
  REQUIRE(keys.ok());
  REQUIRE(to.dispatch(keys->command).ok());
  const Snapshot before = to.current();
  SampleRef r = sample(0, "D:/x/kick.wav", 11);
  r.id = to.ids().sample();
  const std::vector<SampleRef> added = {r};
  const Result<Snapshot> with = withSamples(before, added);
  REQUIRE(with.ok());
  const BlockSet mine = rehomeBlocks(samplerBlocks(there, o), {{7, r.id.value}}, nullptr);
  auto paste = ops::pasteBlocks(**with, to.ids(), keys->tracks.at(0), mine, {});
  REQUIRE(paste.ok());
  const size_t undo = to.history().cursor();
  REQUIRE(to.dispatch(ops::withSamplesFirst(*paste, added).command).ok());
  CHECK(to.history().cursor() == undo + 1);
  CHECK(findSample(*to.current(), r.id) != nullptr);
  std::vector<uint32_t> played;
  for (const DevicePtr& d : findTrackPtr(*to.current(), keys->tracks.at(0))->devices) metaSamplesOf(*d, played);
  CHECK(played == std::vector<uint32_t>{r.id.value});
  REQUIRE(to.undo());
  CHECK(findSample(*to.current(), r.id) == nullptr);
}

TEST_CASE("carry (TB.10): a tuning of another project is the one with its definition here, else a new one under a name that is free") {
  DocumentStore to;
  const TuningSlot& first = *to.current()->tunings->front();
  TuningSlot t = first;
  t.id = TuningId{77};
  t.name = "Elsewhere";
  AdoptedTuning a = adoptTuning(*to.current(), to.ids(), t, {});
  CHECK(a.id == first.id);
  CHECK_FALSE(a.added);
  t.def.referenceHz = 250.0;  // the same steps from another reference sound different
  t.name = first.name;
  a = adoptTuning(*to.current(), to.ids(), t, {});
  REQUIRE(a.added);
  CHECK(a.id == a.added->id);
  CHECK(a.added->name == first.name + " (2)");
  REQUIRE(to.dispatch(AddTuning{*a.added}).ok());
  CHECK(adoptTuning(*to.current(), to.ids(), t, {}).id == a.id);
  // Two with the definition: the one of its name.
  TuningSlot twin = *a.added;
  twin.id = to.ids().tuning();
  twin.name = "Twin";
  REQUIRE(to.dispatch(AddTuning{twin}).ok());
  t.name = "Twin";
  CHECK(adoptTuning(*to.current(), to.ids(), t, {}).id == twin.id);
}

TEST_CASE("carry: a tuning comes with its own automation, and only one whose automation is the same stands for it") {
  DocumentStore from, to;
  (void)newTrack(from);
  const TrackId keys = newTrack(to);
  const TuningSlot t = *from.current()->tunings->front();
  const ParamRef hz = ParamRef::tuning(ParamKind::TuningReference, t.id);
  automate(from, hz, {{0, 440.0f, 0.5f, {}}, {4 * pq::kTicksPerWhole, 220.0f, 0.0f, {}}, {4 * pq::kTicksPerWhole, 330.0f, 0.0f, {}}});
  const std::vector<LanePtr> curves = curvesOf(*from.current(), t.id);
  REQUIRE(curves.size() == 1);
  // The same steps, played straight here: another tuning.
  CHECK_FALSE(playsAs(*to.current(), to.current()->defaultTuning, t, curves));
  AdoptedTuning a = adoptTuning(*to.current(), to.ids(), t, curves);
  REQUIRE(a.added);
  REQUIRE(to.dispatch(AddTuning{*a.added}).ok());
  for (const Command& c : curvesAgain(to.ids(), curves, a.id.value, keys)) REQUIRE(to.dispatch(c).ok());
  const std::vector<LanePtr> now = curvesOf(*to.current(), a.id);
  CHECK(equalCurves(now, curves));
  REQUIRE(now.size() == 1);
  CHECK(now[0]->param == ParamRef::tuning(ParamKind::TuningReference, a.id));
  CHECK(now[0]->points.at(0).curve == 0.5f);
  // Again: that one. Without the automation: the straight one.
  CHECK(adoptTuning(*to.current(), to.ids(), t, curves).id == a.id);
  CHECK(adoptTuning(*to.current(), to.ids(), t, {}).id != a.id);
  CHECK_FALSE(adoptTuning(*to.current(), to.ids(), t, {}).added);
}

TEST_CASE("carry: a groove comes with its over-time curves; one here with the same sections and other curves is not linked") {
  using pq::kPpq;
  DocumentStore from, to;
  (void)newTrack(from);
  const TrackId keys = newTrack(to), one[1] = {keys};
  GrooveSection sec;
  sec.range = {0, 8 * kPpq};
  sec.groove.beat = grooveSwing(grooveDivide(kPpq, 2), 0.2);
  const GrooveId there = from.current()->masterGroove;
  const ops::EditResult add = ops::addGrooveSection(*from.current(), there, sec);
  REQUIRE(add.ok());
  REQUIRE(from.dispatch(add->command).ok());
  const GrooveSlot g = *findGroove(*from.current(), there);
  automate(from, ParamRef::groove(ParamKind::GrooveSwing, there, GrooveLayer::Beat), {{0, 0.0f, -0.4f, {}}, {7 * kPpq, 0.5f, 0.0f, {}}});
  const std::vector<LanePtr> curves = curvesOf(*from.current(), there);
  REQUIRE(curves.size() == 1);

  // The same sections, straight through, are here already.
  const ops::EditResult plain = ops::adoptGroove(*to.current(), to.ids(), g, {}, one, true, "Paste Groove");
  REQUIRE(plain.ok());
  REQUIRE(to.dispatch(plain->command).ok());
  const GrooveId flat = trackGroove(*to.current(), keys)->id;
  const size_t undo = to.history().cursor(), n = to.current()->grooves->size();
  const ops::EditResult e = ops::adoptGroove(*to.current(), to.ids(), g, curves, one, true, "Paste Groove");
  REQUIRE(e.ok());
  REQUIRE(to.dispatch(e->command).ok());
  CHECK(to.history().cursor() == undo + 1);
  CHECK(to.current()->grooves->size() == n + 1);
  const GrooveId now = trackGroove(*to.current(), keys)->id;
  CHECK(now != flat);
  CHECK(equalCurves(curvesOf(*to.current(), now), curves));
  CHECK(curvesOf(*to.current(), flat).empty());
  // Linked: each to its own.
  const ops::EditResult again = ops::adoptGroove(*to.current(), to.ids(), g, curves, one, true, "Paste Groove");
  REQUIRE(again.ok());
  CHECK(again->empty());
  const ops::EditResult back = ops::adoptGroove(*to.current(), to.ids(), g, {}, one, true, "Paste Groove");
  REQUIRE(back.ok());
  REQUIRE(to.dispatch(back->command).ok());
  CHECK(trackGroove(*to.current(), keys)->id == flat);
}
