// PS.1 (pq/document/module_presets.h):
//   the table    every row fits its module (every name found, every value taken as given), names unique and fit for a file
//   errors       a control or a structure the module does not have, a value out of range: refused, never skipped
//   the mark     a swap leaves the module "not modified"; a knob turned: modified; turned back or undone: not; Reset: no preset
#include <doctest/doctest.h>

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include "../support/blocks.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/module_presets.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/store.h"

using namespace pq::doc;

TEST_CASE("PS.1 factory presets: every one builds its module completely, with a name of its own that can be a file's") {
  std::set<std::pair<std::string, std::string>> seen;
  for (const FactoryPreset& f : factoryPresets()) {
    CAPTURE(f.module);
    CAPTURE(f.name);
    CHECK(seen.emplace(f.module, f.name).second);
    CHECK_FALSE(f.name.empty());
    CHECK(f.name.find_first_of("./\\:*?\"<>|") == std::string::npos);
    CHECK(f.name != "Default");  // (the list's own first entry)
    CHECK_FALSE(f.description.empty());
    CHECK_FALSE((f.controls.empty() && f.structure.empty()));
    CHECK(findFactoryPreset(f.module, f.name) == &f);
    const ModuleInfo* m = findModule(f.module);
    REQUIRE(m != nullptr);
    const auto blocks = factoryPresetBlocks(f);
    CHECK_MESSAGE(blocks.ok(), (blocks.ok() ? std::string() : blocks.error().message));
    if (!blocks) continue;
    REQUIRE_FALSE(blocks->devices.empty());
    CHECK(blocks->devices.front()->module == f.module);
    CHECK_FALSE(blocks->devices.front()->group.valid());
  }
  CHECK(findFactoryPreset("compressor", "nothing") == nullptr);
}

TEST_CASE("PS.1 factory presets: what the module does not have is an error, not skipped") {
  const auto fails = [](FactoryPreset f, const char* names) {
    const auto r = factoryPresetBlocks(f);
    REQUIRE_FALSE(r.ok());
    CHECK_MESSAGE(r.error().message.find(names) != std::string::npos, r.error().message);
  };
  fails({"compressor", "X", "x", {}, {{"Treshold", -20}}}, "Treshold");
  fails({"compressor", "X", "x", {}, {{"Threshold", -20}, {"Threshold", 1e6}}}, "Threshold");
  fails({"compressor", "X", "x", {{"bands", 3}}, {}}, "bands");
  fails({"no_such_module", "X", "x", {}, {{"Threshold", -20}}}, "no_such_module");
}

TEST_CASE("PS.1 the preset a module has: kept by a swap, modified while a value differs, gone after Reset to Default") {
  DocumentStore store;
  auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "Audio");
  REQUIRE(t.ok());
  REQUIRE(store.dispatch(t->command).ok());
  const TrackId track = t->tracks.at(0);
  const DeviceId comp = test_blocks::addModule(store, track, "compressor");
  const auto state = [&]() -> std::optional<PresetState> {
    const auto all = presetStates(findTrackPtr(*store.current(), track)->devices);
    const auto it = all.find(comp.value);
    return it == all.end() ? std::nullopt : std::optional<PresetState>(it->second);
  };
  CHECK_FALSE(state().has_value());
  const FactoryPreset* f = findFactoryPreset("compressor", "Vocal Level");
  REQUIRE(f != nullptr);
  auto blocks = factoryPresetBlocks(*f);
  REQUIRE(blocks.ok());
  auto root = std::make_shared<Device>(*blocks->devices.front());
  root->preset = presetMarkText({f->name, true, presetContent(blocks->devices, root->id)});
  blocks->devices.front() = root;
  auto swap = ops::swapModule(*store.current(), store.ids(), comp, std::move(*blocks), nullptr);
  REQUIRE(swap.ok());
  const size_t h0 = store.history().cursor();
  REQUIRE(store.dispatch(swap->command).ok());
  CHECK(store.history().cursor() == h0 + 1);
  REQUIRE(state().has_value());
  CHECK(state()->name == "Vocal Level");
  CHECK(state()->factory);
  CHECK_FALSE(state()->modified);
  const DeviceId threshold = test_blocks::member(*store.current(), comp, "Threshold");
  CHECK(valueBlockUnits(*findDevice(*store.current(), threshold).device) == doctest::Approx(-24.0).epsilon(1e-4));
  auto turn = ops::setDeviceParam(*store.current(), threshold, std::string(kValueParam), 0.9);
  REQUIRE(turn.ok());
  REQUIRE(store.dispatch(turn->command).ok());
  CHECK(state()->modified);
  REQUIRE(store.undo());
  CHECK_FALSE(state()->modified);
  auto reset = ops::resetModule(*store.current(), store.ids(), comp);
  REQUIRE(reset.ok());
  REQUIRE(store.dispatch(reset->command).ok());
  CHECK_FALSE(state().has_value());
}
