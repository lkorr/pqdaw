// TX.node-menu (SPEC §15 2026-11-02 "cables and the node menu"): the project patch view's node placements — spawn at the
// pointer (free blocks, wired from a cable), insert on a cable, Z (a VCA at 1), dissolve — each composed
// from the document's edit builders on a scratch snapshot and dispatched as ONE Batch (one undo step); and the push-apart
// of blocks after a spawn (view state). See pq/views/project_patch/project_patch_view.h "node menu".

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "internal.h"
#include "saved_places.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/document/library_files.h"
#include "pq/document/math_expr.h"
#include "pq/document/note_devices.h"
#include "pq/document/plugin_devices.h"
#include "pq/meta/registry.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

using ui::Vec2;

namespace {

// The edit that adds `c`'s device to `track` at list position `index`. `plain`: no default preset. Its Edit::devices
// holds the new device first (a module: its group).
doc::ops::EditResult addChoice(ViewContext& ctx, const doc::Project& p, doc::IdSource& ids, const ProjectPatchView::NodeChoice& c,
                               doc::TrackId track, uint32_t index, bool plain) {
  auto paste = [&](doc::DevicePtr d) { return doc::ops::pasteDevices(p, ids, track, doc::ops::singleDevice(std::move(d)), index); };
  auto meta = [&](std::string_view id) -> doc::ops::EditResult {
    const meta::Type* t = meta::findType(id);
    if (t == nullptr) return Error{ErrorCode::NotFound, "no module '" + std::string(id) + "'", {}};
    const std::string patch = std::string(doc::kMetaDevicePrefix) + std::string(id);
    if (!plain)
      if (doc::DevicePtr def = ctx.library().defaultPreset(deviceDisplayName(ctx, patch), patch); def && def->patch == patch) {
        auto k = doc::ops::metaDeviceKindAt(p, *t, track, index);
        if (!k) return std::move(k).error();
        auto d = std::make_shared<doc::Device>(*def);
        d->kind = *k;
        return paste(d);
      }
    return doc::ops::addMetaDevice(p, ids, track, id, index);
  };
  switch (c.item) {
    case circuit::NodeItem::Meta: return meta(c.id);
    case circuit::NodeItem::Device: {  // the value block
      // BR17.K: a bus node starts on the first return track (its menu's Bus chooses another), named after it.
      if (c.id == doc::kBusSendDevice || c.id == doc::kBusReturnDevice) {
        auto d = std::make_shared<doc::Device>();
        d->patch = c.id;
        d->kind = doc::DeviceKind::AudioEffect;
        if (!p.returns.empty()) {
          d->settings.push_back({std::string(doc::kBusSetting), static_cast<double>(p.returns.front()->id.value)});
          d->name = std::string(c.id == doc::kBusSendDevice ? "Send " : "Return ") + p.returns.front()->name;
        }
        return paste(d);
      }
      if (!plain)
        if (doc::DevicePtr def = ctx.library().defaultPreset(deviceDisplayName(ctx, c.id), c.id); def && def->patch == c.id) return paste(def);
      return doc::ops::addDevice(p, ids, track, c.id, doc::DeviceKind::AudioEffect, index);
    }
    case circuit::NodeItem::Rack:
      return doc::ops::addDevice(p, ids, track, c.id, c.id == doc::kInstrumentRack ? doc::DeviceKind::Instrument : doc::DeviceKind::AudioEffect, index);
    case circuit::NodeItem::Module: {  // GU.4: a built-in module: its group preset, pasted (fresh ids, off the path)
      const doc::ModuleInfo* m = doc::findModule(c.id);
      if (m == nullptr) return Error{ErrorCode::NotFound, "no module '" + c.id + "'", {}};
      // GU.8: an instrument at the notes; AQ.7: its default preset (`plain`: as built)
      const doc::BlockSet blocks = plain ? doc::moduleBlocks(m->kind) : newModuleBlocks(ctx, *m);
      return m->instrument ? doc::ops::pasteBlocksAtNotes(p, ids, track, blocks) : doc::ops::pasteBlocks(p, ids, track, blocks);
    }
    case circuit::NodeItem::LibraryFile: {
      // GU.2: a group preset spawns as a paste of its blocks (fresh ids), off the path (the view places it).
      if (auto blocks = libraryBlocksOf(c.id); blocks && !blocks->empty()) return doc::ops::pasteBlocks(p, ids, track, *blocks);
      auto d = libraryDeviceOf(c.id);
      if (!d) return std::move(d).error();
      if (doc::isMetaDevice(**d))
        if (const meta::Type* t = meta::findType(doc::metaDeviceType(**d))) {
          auto k = doc::ops::metaDeviceKindAt(p, *t, track, index);
          if (!k) return std::move(k).error();
          auto m = std::make_shared<doc::Device>(**d);
          m->kind = *k;
          *d = std::move(m);
        }
      return paste(*d);
    }
    case circuit::NodeItem::Plugin:  // PB.2 / PB.3: spawnNode / insertImpl place it as a browser drop does (loadDeviceItem)
      return Error{ErrorCode::InvalidArgument, "a plugin goes on the track's chain: add it with Tab on empty space", {}};
    case circuit::NodeItem::Atom:
      // GU.2: an atom is an atom block ("atom:<name>": the atom itself, no generated text) when it can be one.
      if (doc::atomBlockPatch(c.id) != nullptr)
        return doc::ops::addDevice(p, ids, track, std::string(doc::kAtomDevicePrefix) + c.id, doc::DeviceKind::AudioEffect, index);
      [[fallthrough]];
    case circuit::NodeItem::Spec: {
      // A typed `meta_<type>` is that meta module (its face), not a device around a call.
      if (c.item == circuit::NodeItem::Spec && c.id.starts_with(meta::kCallPrefix))
        if (meta::findType(std::string_view(c.id).substr(meta::kCallPrefix.size())) != nullptr)
          return meta(std::string_view(c.id).substr(meta::kCallPrefix.size()));
      auto block = circuit::specBlockPatch(c.id);  // GU.11: one atom block (no patch text of its own)
      if (!block) return std::move(block).error();
      return doc::ops::addDevice(p, ids, track, *block, doc::DeviceKind::AudioEffect, index);
    }
  }
  return Error{ErrorCode::InvalidArgument, "nothing to place", {}};
}

// bug-wire-cut: Z on a port puts the VCA's output this far (world units) out from the port.
constexpr float kVcaGap = 40.0f;

// BR22.H: a preset that brings its note device (DR.4: the Drum Machine, a Drum Sequencer before the kit): two blocks on
// the track's path, never a lone block off it.
bool choiceIsWhole(const ProjectPatchView::NodeChoice& c) {
  if (c.item != circuit::NodeItem::Module) return false;
  const doc::ModuleInfo* m = doc::findModule(c.id);
  return m != nullptr && m->instrument && !m->noteDevice.empty();
}

bool choiceIsInstrument(ViewContext& ctx, const ProjectPatchView::NodeChoice& c) {
  if (choiceIsWhole(c)) return true;
  if (c.item == circuit::NodeItem::Rack) return c.id == doc::kInstrumentRack;
  if (c.item == circuit::NodeItem::Plugin) {  // PB.3: the scanned plugin's own description
    const std::string_view patch = catalogPatchOf(c.id);
    const auto catalog = ctx.pluginCatalog();
    for (const doc::PluginRef& r : *catalog)
      if (doc::pluginDevicePatch(r.format, r.uid) == patch) return doc::pluginRefIsInstrument(r);
    return false;
  }
  if (c.item == circuit::NodeItem::LibraryFile)
    if (auto d = libraryDeviceOf(c.id); d && !doc::isMetaDevice(**d)) return (*d)->kind == doc::DeviceKind::Instrument;
  return false;
}

// Wires `from`.`port` (or track `notes`'s source: kMainPort its own signal, else a note output) → `to`.`param` in the
// composition; TX.all-free: two main ports by name are written as kMainPort (doc::canonicalWire).
bool wire(Composer& k, const doc::DeviceLibrary* lib, doc::DeviceId from, doc::TrackId notes, const std::string& port,
          doc::DeviceId to, const std::string& param, std::optional<float> tap = {}) {
  doc::Wire w;
  w.from = notes.valid() ? doc::DeviceId{} : from;
  w.noteSource = notes;
  if (notes.valid()) w.tap = tap;  // TL.1: where its cable leaves the lane
  w.port = port;
  w.to = to;
  w.param = param;
  return k.add(doc::ops::connect(k.doc(), k.ids(), doc::canonicalWire(k.doc(), std::move(w), lib)));
}

}  // namespace

ProjectPatchView::NodeChoice ProjectPatchView::choiceOf(const circuit::NodeEntry& e) { return {e.item, e.id, e.name}; }
ProjectPatchView::NodeChoice ProjectPatchView::specChoice(std::string spec) {
  NodeChoice c;
  c.item = circuit::NodeItem::Spec;
  c.name = spec;
  c.id = std::move(spec);
  return c;
}

// CB.2: `z<n>` with an optional `^`, an optional minus (ASCII or the superscript ⁻), digits ASCII or superscript.
uint32_t ProjectPatchView::delayQuery(std::string_view q) noexcept {
  while (!q.empty() && q.front() == ' ') q.remove_prefix(1);
  while (!q.empty() && q.back() == ' ') q.remove_suffix(1);
  if (q.size() < 2 || (q[0] != 'z' && q[0] != 'Z')) return 0;
  q.remove_prefix(1);
  const bool power = q.front() == '^';  // (z^5 would be an advance: a power needs its minus)
  if (power) q.remove_prefix(1);
  if (q.starts_with("-")) q.remove_prefix(1);
  else if (q.starts_with("\xE2\x81\xBB")) q.remove_prefix(3);  // ⁻
  else if (power) return 0;
  if (q.empty()) return 0;
  uint64_t n = 0;
  while (!q.empty()) {
    int digit = -1;
    if (q[0] >= '0' && q[0] <= '9') {
      digit = q[0] - '0';
      q.remove_prefix(1);
    } else if (q.starts_with("\xC2\xB9")) {  // ¹
      digit = 1, q.remove_prefix(2);
    } else if (q.starts_with("\xC2\xB2") || q.starts_with("\xC2\xB3")) {  // ² ³
      digit = q[1] == '\xB2' ? 2 : 3, q.remove_prefix(2);
    } else if (q.size() >= 3 && q[0] == '\xE2' && q[1] == '\x81' && (q[2] == '\xB0' || (q[2] >= '\xB4' && q[2] <= '\xB9'))) {  // ⁰ ⁴ … ⁹
      digit = q[2] == '\xB0' ? 0 : 4 + (static_cast<unsigned char>(q[2]) - 0xB4), q.remove_prefix(3);
    }
    if (digit < 0) return 0;
    n = n * 10 + static_cast<uint64_t>(digit);
    if (n > doc::kMathMaxDelay) return 0;
  }
  return static_cast<uint32_t>(n);
}

ProjectPatchView::NodeChoice ProjectPatchView::delayChoice(uint32_t samples) {
  NodeChoice c;
  c.item = circuit::NodeItem::Module;
  c.id = "math";
  c.name = "Delay z^-" + std::to_string(samples);
  c.equation = "A[-" + std::to_string(samples) + "]";
  return c;
}

std::string ProjectPatchView::mathQuery(std::string_view q) {
  size_t i = 0;
  while (i < q.size() && q[i] == ' ') ++i;
  if (i >= q.size() || q[i] != 'y') return {};
  size_t j = i + 1;
  while (j < q.size() && q[j] == ' ') ++j;
  if (j >= q.size() || q[j] != '=' || (j + 1 < q.size() && q[j + 1] == '=')) return {};  // (`y == …` is a comparison)
  const std::optional<doc::MathScript> s = doc::parseMathScript(q.substr(i));
  return s ? doc::mathScriptText(*s) : std::string();
}

ProjectPatchView::NodeChoice ProjectPatchView::mathChoice(std::string equation) {
  NodeChoice c;
  c.item = circuit::NodeItem::Module;
  c.id = "math";
  c.name = "Math: " + equation;
  c.equation = std::move(equation);
  return c;
}

namespace {
// CB.2: the node menu's typed offer for a delay query, and what choosing it places (`place`: the menu's own way —
// spawned at the pointer, or inserted into the cable it was opened over). BR17.F: and for `y=<expr>`, a Math module.
void offerDelay(circuit::NodeMenuOptions& o, std::function<void(const ProjectPatchView::NodeChoice&)> place) {
  o.typed = [](const std::string& q) -> std::optional<circuit::NodeMenuOptions::TypedOffer> {
    if (const std::string eq = ProjectPatchView::mathQuery(q); !eq.empty()) {
      circuit::NodeMenuOptions::TypedOffer t;
      t.label = "Math: " + eq;
      t.chip = "MATH";
      t.description = "A Math module set to " + eq + ": every letter it uses is an input. Over a cable it goes into that cable.";
      return t;
    }
    const uint32_t n = ProjectPatchView::delayQuery(q);
    if (n == 0) return std::nullopt;
    circuit::NodeMenuOptions::TypedOffer t;
    t.label = "Delay z^-" + std::to_string(n) + " (" + std::to_string(n) + (n == 1 ? " sample)" : " samples)");
    t.chip = "DELAY";
    t.description = "A Math module whose equation is A[-" + std::to_string(n) + "]: its input " + std::to_string(n) +
                    (n == 1 ? " sample" : " samples") + " late. Over a cable it goes into that cable.";
    return t;
  };
  o.onTyped = [place = std::move(place)](const std::string& q) {
    if (std::string eq = ProjectPatchView::mathQuery(q); !eq.empty()) {
      place(ProjectPatchView::mathChoice(std::move(eq)));
      return;
    }
    if (const uint32_t n = ProjectPatchView::delayQuery(q); n != 0) place(ProjectPatchView::delayChoice(n));
  };
}
}  // namespace

circuit::MainPorts ProjectPatchView::mainPorts(doc::DeviceId device) const {
  const doc::Device* d = ctx_.findDevice(device).device;
  return d != nullptr ? doc::mainPortsOf(*d, ctx_.deviceLibrary()) : circuit::MainPorts{};
}

bool ProjectPatchView::dispatchSteps(const char* label, std::vector<doc::Command> steps) {
  if (steps.empty()) return false;
  return dispatch(doc::Batch{label, std::move(steps)}, label);
}

// ---- spawn ---------------------------------------------------------------------------------------------------------

bool ProjectPatchView::placeTarget(graph::Point2 at, doc::TrackId& track, doc::DeviceId& group, uint32_t& band) const {
  const doc::Project& p = *ctx_.doc();
  // Where: the free rack's track, the group panel's group, else the band under the point (the nearest one) and an opened
  // capsule of it under the point (GU.2: the innermost one: nested capsules come after their parent).
  track = {};
  group = {};
  band = kNone;
  if (freeRack_) track = rackTrack_;
  if (scope_.valid()) {
    group = scope_;
    if (const doc::Track* t = doc::findDevice(p, scope_).track) track = t->id;
  }
  if (!track.valid()) {
    band = takerOf(canvas_->bandNear(at), at);
    if (band == kNone) return false;
    track = patch_.bands[band].track;
  } else {
    band = patch_.bandOf(track);
  }
  // (the innermost: nested capsules and circuit areas come after what holds them)
  const double zoom = canvas_->view().zoom;
  for (const Node& n : patch_.nodes) {
    if (!(band == kNone || n.band == band) || n.folded) continue;
    if (scope_.valid() && n.device != scope_ && !doc::groupContains(doc::findTrackPtr(p, track)->devices, scope_, n.device)) continue;
    if (n.group && n.groupOpen && at.x >= n.x && at.x <= n.x + n.w && at.y >= n.y && at.y <= n.y + n.h) group = n.device;
    // MX.11: into a circuit area under the pointer while its inside is editable (its blocks take the pointer there).
    if (n.circuit && zoom * static_cast<double>(n.areaScale) >= static_cast<double>(metrics::kAreaEditZoom) && at.x >= n.areaX &&
        at.x <= n.areaX + n.areaW && at.y >= n.areaY && at.y <= n.areaY + n.areaH && zoom >= static_cast<double>(n.minZoom))
      group = n.device;
  }
  return true;
}

doc::DeviceId ProjectPatchView::spawnNode(const NodeChoice& c, graph::Point2 at, const SpawnLink& link) {
  sync();
  const doc::Snapshot start = ctx_.doc();
  const doc::Project& p = *start;
  doc::TrackId track;
  doc::DeviceId group;
  uint32_t band = kNone;
  if (!placeTarget(at, track, group, band)) {
    ctx_.setStatus("Add: there is no track to place it on");
    return {};
  }
  // TX.all-free (SPEC §15 2026-11-03 "everything is free"): every node spawns as a free block at the pointer, unwired
  // (doc::ops::kOffPath) but for the cable it was dropped from; into the capsule under it, in a group panel into the
  // group. (A stock instrument plays once the notes reach it: a cable from the track's notes into its main input.)
  if (choiceIsInstrument(ctx_, c) && group.valid()) {
    ctx_.setStatus("Add: " + c.name + " takes the notes: place it on the band, not inside a group");
    return {};
  }
  const std::vector<Place> before = places();  // bug-spawn-resize
  const std::string label = "Add " + c.name;
  // CD.1: put down on a block, a mixer or a cable, or close to one cable, it goes into the path there.
  const bool intoPath = link.kind == SpawnLink::Kind::None && !link.loose;
  const SeriesDrop pointed = intoPath ? canvas_->pointedPlace(canvas_->toDevice(at), {}) : SeriesDrop{};
  PlaceStep step = placeStep(std::span<const doc::TrackId>(&track, 1));
  const bool plugin = c.item == circuit::NodeItem::Plugin;
  if (plugin && (choiceIsInstrument(ctx_, c) || (link.kind == SpawnLink::Kind::None && !group.valid()))) {
    // PB.2: a plugin is added exactly as a drop from the browser adds it (loadDeviceItem at the end of the track's chain:
    // its default preset, an instrument at the notes; one undo step), then shown at the pointer.
    auto r = loadDeviceItem(ctx_, c.id, DeviceSlot{track, doc::kAppend, {}});
    if (!r) {
      ctx_.setStatus("Could not add " + c.name + ": " + r.error().message);
      return {};
    }
    ctx_.setStatus(c.name + (link.kind != SpawnLink::Kind::None ? " added to the track's chain (unwired)" : " added"));
    finishSpawn(before, *r, at, {}, {});
    return *r;
  }
  // PB.3: an effect plugin from a cable or into a group: as any effect (free, wired from the cable), one undo step.
  StoreGesture gesture(ctx_.store(), label);
  std::optional<Composer> composed;
  doc::DeviceId id;
  if (plugin) {
    auto r = loadDeviceItem(ctx_, c.id, DeviceSlot{track, doc::ops::kOffPath, {}});
    if (!r) {
      ctx_.setStatus("Could not add " + c.name + ": " + r.error().message);
      return {};
    }
    id = *r;
    composed.emplace(ctx_.doc(), ctx_.store().ids());
  } else {
    composed.emplace(start, ctx_.store().ids());
    // (from a cable: the kit alone, wired by that cable below; on a track without notes of its own too: another
    // track's notes reach it by a cable)
    const doc::Track* home = doc::findTrackPtr(p, track);
    const bool ownNotes = home != nullptr && home->kind == doc::TrackKind::Midi;
    doc::ops::EditResult add = choiceIsWhole(c) && ownNotes && link.kind == SpawnLink::Kind::None
                                   ? doc::ops::addDevice(p, composed->ids(), track, std::string(doc::kModuleItemPrefix) + c.id,
                                                         doc::DeviceKind::Instrument, doc::kAppend)
                                   : addChoice(ctx_, p, composed->ids(), c, track, doc::ops::kOffPath, false);
    if (!add || add->devices.empty()) {
      ctx_.setStatus(label + ": " + (add ? std::string("nothing was added") : add.error().message));
      return {};
    }
    id = add->devices.front();
    if (!composed->add(add)) {
      ctx_.setStatus(label + ": " + composed->why);
      return {};
    }
    // CB.2: a Math module placed with its equation (the delay a `z5` query names), in the same step.
    if (!c.equation.empty() && !composed->add(doc::ops::setMathEquation(composed->doc(), composed->ids(), id, c.equation))) {
      ctx_.setStatus(label + ": " + composed->why);
      return {};
    }
  }
  Composer& k = *composed;
  if (group.valid() && doc::findDevice(k.doc(), id).device != nullptr && !k.add(doc::SetDeviceGroup{id, group})) {
    ctx_.setStatus(label + ": " + k.why);
    return {};
  }
  // (Taken after the step above: every step makes a new document, and a block of the one before may be gone with it.)
  const doc::Device* made = doc::findDevice(k.doc(), id).device;
  // Wired from the cable it was dropped from: into its main input, or its main output into the param (TX.all-free: by
  // kMainPort, so a cable from a main output joins the paths the way it was drawn).
  std::string note, inAt, outAt;
  const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
  if (link.kind != SpawnLink::Kind::None && made != nullptr) {
    const circuit::MainPorts mp = doc::mainPortsOf(*made, lib);
    const bool takesNotes = made->kind == doc::DeviceKind::Instrument && !doc::isMetaDevice(*made);
    if (link.kind == SpawnLink::Kind::FromOutput) {
      if (mp.in.empty() && !takesNotes) note = c.name + " has no input: placed unwired";
      else if (!wire(k, lib, link.device, link.notes, link.port, id, std::string(doc::kMainPort), link.tap)) note = "Wire: " + k.why;
      else inAt = mp.in.empty() ? std::string("notes") : mp.in;
    } else {
      if (mp.out.empty()) note = c.name + " has no output: placed unwired";
      else if (!wire(k, lib, id, {}, std::string(doc::kMainPort), link.device, link.port)) note = "Wire: " + k.why;
      else outAt = mp.out;
    }
  }
  setSpawnScale(id);   // bug-spawn-resize: its size on screen as at zoom 1 (the dispatch's re-layout has it)
  settleHeld_ = true;  // the overlap rule once it is placed (finishSpawn)
  // (a plugin is already in: nothing more to compose — no group, nothing wired — is fine)
  if ((!plugin || !k.steps.empty()) && !dispatchSteps(label.c_str(), std::move(k.steps))) {
    settleHeld_ = false;
    saved().drop(id.value);
    return {};
  }
  if (!note.empty()) ctx_.setStatus(note);
  placeSpawn(before, id, at, inAt, outAt);
  const bool wired = intoPath && wirePlaced(std::span<const doc::DeviceId>(&id, 1), pointed, at, step);
  gesture.commit();
  if (wired) keepPlaceStep(std::move(step));
  focusSpawn(id);
  return id;
}

float ProjectPatchView::spawnScale() const noexcept {
  if (wholeSong()) return 1.0f;  // IS.5: among the others, laid out as they are: their size
  const double z = canvas_->view().zoom;
  if (!(z > 0.0) || !std::isfinite(z)) return 1.0f;
  return clampBlockScale(static_cast<float>(kSpawnRefZoom / z), false);
}

void ProjectPatchView::setSpawnScale(doc::DeviceId device) {
  const float k = spawnScale();
  if (k == 1.0f || !device.valid()) return;
  saved().at(device.value).scale = k;  // (a fresh id: a fresh entry)
}

void ProjectPatchView::placeSpawn(const std::vector<Place>& before, doc::DeviceId device, graph::Point2 at,
                                  std::string_view inPort, std::string_view outPort) {
  settleHeld_ = true;
  (void)keepPlaces(before);
  placeAt(device, at, inPort, outPort, true);
  settleHeld_ = false;
  (void)settleOverlaps();  // what is left (a capsule the block went into grown into its neighbours)
}

void ProjectPatchView::focusSpawn(doc::DeviceId device) {
  // MX.24: a new block whose face has a text field to fill first (a new Math module's equation box) takes the keys with
  // that text selected: typing replaces it.
  sync();
  if (const uint32_t n = patch_.nodeOf(device); n != kNone && n < scene_.sceneNode.size() && scene_.sceneNode[n] != kNone)
    (void)canvas_->focusFaceText(scene_.sceneNode[n], 0);
  reveal({&device, 1});  // IS.5
}

void ProjectPatchView::placeAt(doc::DeviceId device, graph::Point2 at, std::string_view inPort, std::string_view outPort,
                               bool freeSpot) {
  sync();
  const uint32_t n = patch_.nodeOf(device);
  if (n == kNone) return;
  const Node& nd = patch_.nodes[n];
  float dx = at.x - (nd.x + nd.w * 0.5f), dy = at.y - (nd.y + nd.h * 0.5f);
  // TX.node-menu-fix1: a node spawned from a dropped cable meets it where it was dropped — its input pin there (a cable
  // from an output), or its output pin (a backwards cable into a param); an anchored input (a face's control) or an
  // unknown port: its centre.
  if (const int32_t k = inPort.empty() ? -1 : nd.input(inPort); k >= 0 && !nd.inputs[static_cast<size_t>(k)].anchored) {
    const graph::Point2 pin = inPortPoint(nd, static_cast<size_t>(k));  // TX.orbit-ports: where its port settled
    dx = at.x - pin.x, dy = at.y - pin.y;
  } else if (const int32_t o = outPort.empty() ? -1 : nd.output(outPort); o >= 0) {
    const graph::Point2 pin = outPortPoint(nd, static_cast<size_t>(o));
    dx = at.x - pin.x, dy = at.y - pin.y;
  }
  // Never above its band's title strip (the band grows down and right to hold it, never up). BR.H: inside groups, low
  // enough that their frames (which fit it with their margins) stay under it too: else the wall pushed the whole group
  // (every block in it) down.
  if (nd.band < patch_.bands.size() && patch_.islands.empty()) {
    float top = patch_.bands[nd.band].y + metrics::kTitle;
    for (uint32_t c = nd.capsule; c < patch_.nodes.size(); c = patch_.nodes[c].capsule) top += patch_.nodes[c].fitT;
    if (nd.y + dy < top) dy = top - nd.y;
  }
  const bool orbiting = nd.orbitIn.on || nd.orbitOut.on;
  nudge(device.value, dx, dy);
  // TX.orbit-ports: an orbiting port turns toward its cable where the block now is: a step or two more puts it on the
  // drop point (the turn shrinks with each step; whole units, as nudges are).
  for (int step = 0; orbiting && step < 3; ++step) {
    const uint32_t m = patch_.nodeOf(device);
    if (m == kNone) return;
    const Node& b = patch_.nodes[m];
    graph::Point2 pin;
    if (const int32_t k = inPort.empty() ? -1 : b.input(inPort); k >= 0 && !b.inputs[static_cast<size_t>(k)].anchored) pin = inPortPoint(b, static_cast<size_t>(k));
    else if (const int32_t o = outPort.empty() ? -1 : b.output(outPort); o >= 0) pin = outPortPoint(b, static_cast<size_t>(o));
    else break;
    const float rx = at.x - pin.x, ry = at.y - pin.y;
    if (std::fabs(rx) < 0.75f && std::fabs(ry) < 0.75f) break;
    nudge(device.value, rx, ry);
  }
  if (!freeSpot) return;
  // bug-spawn-resize: overlapping a block there, it goes to the nearest free spot (nothing else moves for it).
  sync();
  const uint32_t m = patch_.nodeOf(device);
  if (m == kNone) return;
  const graph::Point2 to = freeSpotFor(m);
  const float ex = to.x - patch_.nodes[m].x, ey = to.y - patch_.nodes[m].y;
  if (std::fabs(ex) >= 0.5f || std::fabs(ey) >= 0.5f) nudge(device.value, ex, ey);
}

graph::Point2 ProjectPatchView::freeSpotFor(uint32_t node) const {
  const Node& nd = patch_.nodes[node];
  const graph::Point2 at{nd.x, nd.y};
  if (nd.band >= patch_.bands.size()) return at;
  const uint32_t level = nd.band * 65536u + (nd.capsule == kNone ? 65535u : std::min<uint32_t>(nd.capsule, 65534u));
  float minY = leastY(patch_, patch_.bands[nd.band]);
  for (uint32_t c = nd.capsule; !patch_.scoped && c < patch_.nodes.size(); c = patch_.nodes[c].capsule) minY += patch_.nodes[c].fitT;  // BR.H
  const doc::DeviceId self[] = {nd.device};
  return freeSpotRect(level, minY, at, nd.w, nd.h, self);
}

graph::Point2 ProjectPatchView::freeSpotRect(uint32_t level, float minY, graph::Point2 at, float w, float h,
                                             std::span<const doc::DeviceId> skip) const {
  std::vector<Push::Body> all;
  collectBodies(all, false);
  struct Rect {
    float x, y, w, h;
  };
  std::vector<Rect> others;
  for (const Push::Body& b : all)
    if (b.level == level && !(b.device.valid() && std::find(skip.begin(), skip.end(), b.device) != skip.end())) others.push_back({b.x, b.y, b.w, b.h});
  auto clear = [&](float x, float y) {
    if (y < minY - 0.5f) return false;
    for (const Rect& o : others)
      if (x < o.x + o.w && o.x < x + w && y < o.y + o.h && o.y < y + h) return false;
    return true;
  };
  if (clear(at.x, at.y)) return at;
  std::vector<float> xs{at.x}, ys{std::max(at.y, minY)};
  for (const Rect& o : others) {
    xs.push_back(o.x - w - kPushGap);
    xs.push_back(o.x + o.w + kPushGap);
    ys.push_back(o.y - h - kPushGap);
    ys.push_back(o.y + o.h + kPushGap);
  }
  struct Spot {
    float d2;
    graph::Point2 p;
  };
  std::vector<Spot> spots;
  spots.reserve(xs.size() * ys.size());
  for (const float x : xs)
    for (const float y : ys)
      if (y >= minY - 0.5f) spots.push_back({(x - at.x) * (x - at.x) + (y - at.y) * (y - at.y), {x, y}});
  std::sort(spots.begin(), spots.end(), [](const Spot& a, const Spot& b) { return a.d2 < b.d2; });
  for (const Spot& s : spots)
    if (clear(s.p.x, s.p.y)) return s.p;
  float bottom = minY;  // (unreachable: below every body is free)
  for (const Rect& o : others) bottom = std::max(bottom, o.y + o.h + kPushGap);
  return {at.x, bottom};
}

// ---- push-apart (TX.block-drag: blocks never overlap) -----------------------------------------------------------------

namespace {
bool closer(const float* a, const float* b, float gap) noexcept {  // rects {x, y, w, h} nearer than `gap` (0: overlapping)
  return a[0] < b[0] + b[2] + gap && b[0] < a[0] + a[2] + gap && a[1] < b[1] + b[3] + gap && b[1] < a[1] + a[3] + gap;
}
}  // namespace

bool ProjectPatchView::blockGestureRunning() const noexcept {
  const ProjectCanvas::Drag d = canvas_->drag();
  return d == ProjectCanvas::Drag::MoveDevice || d == ProjectCanvas::Drag::Nudge || d == ProjectCanvas::Drag::MoveMixer || d == ProjectCanvas::Drag::MoveTrack || d == ProjectCanvas::Drag::MoveRow ||
         d == ProjectCanvas::Drag::Resize || d == ProjectCanvas::Drag::Stretch;  // DT.3
}

// Every level's bodies: a band's blocks outside capsules (its source, mixer and Out standing, its title strip a wall)
// and each opened capsule's members (its terminals standing). With `onlyOverlapping`, only the levels where two bodies
// (one of them movable) are closer than kPushDetect, or a movable one is above its wall.
void ProjectPatchView::collectBodies(std::vector<Push::Body>& out, bool onlyOverlapping) const {
  out.clear();
  const SavedPlaces nudges = saved();
  auto listed = [](const std::vector<uint32_t>& v, uint32_t id) { return std::find(v.begin(), v.end(), id) != v.end(); };
  for (uint32_t i = 0; i < patch_.nodes.size(); ++i) {
    const Node& n = patch_.nodes[i];
    if (n.band >= patch_.bands.size()) continue;
    const bool device = n.kind == NodeKind::Device;
    const bool standing = n.kind == NodeKind::Sum || n.kind == NodeKind::Mixer || n.kind == NodeKind::Output || n.kind == NodeKind::Terminal;
    if (!device && !standing) continue;
    if (n.folded) continue;  // TL.1: hidden on a folded band (a lane is no body)
    if (n.capsule == kNone && !patch_.nudged) continue;  // IS.4: the layout keeps those apart
    if (n.w <= 0.0f || n.h <= 0.0f) continue;
    Push::Body b;
    b.device = device ? n.device : doc::DeviceId{};
    b.x = n.x, b.y = n.y, b.w = n.w, b.h = n.h;
    b.level = n.band * 65536u + (n.capsule == kNone ? 65535u : std::min<uint32_t>(n.capsule, 65534u));
    // The band's title strip is a wall (a group's panel, the free rack and an island have none: their band is only the
    // room around their blocks).
    b.minY = n.capsule == kNone ? leastY(patch_, patch_.bands[n.band]) : -1e9f;
    b.movable = device;
    if (device) {
      b.mass = std::max(1.0f, n.w * n.h);
      if (listed(moved_, n.device.value)) b.mass *= 0.25f;   // the one just placed gives way most
      // A resized one holds its place: only what it comes to overlap makes room (bug-spawn-resize; ×4 before).
      if (listed(resized_, n.device.value) || listed(turnHolds_, n.device.value)) b.mass *= kResizedMass;
      if (const doc::PatchNudge* e = nudges.find(n.device.value)) b.base = *e;
      b.unit = n.frameScale > 0.0f ? n.frameScale : 1.0f;
    } else {
      b.mass = 0.0f;
    }
    out.push_back(b);
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const Push::Body& a, const Push::Body& b) { return a.level != b.level ? a.level < b.level : a.x < b.x; });
  if (!onlyOverlapping) return;
  // Per level (sorted by x): a sweep finds the pairs nearer than kPushDetect.
  std::vector<Push::Body> keep;
  for (size_t l0 = 0; l0 < out.size();) {
    size_t l1 = l0;
    while (l1 < out.size() && out[l1].level == out[l0].level) ++l1;
    bool hit = false;
    for (size_t i = l0; i < l1 && !hit; ++i) {
      const Push::Body& a = out[i];
      if (a.movable && a.y < a.minY - 0.5f) hit = true;
      const float ra[4] = {a.x, a.y, a.w, a.h};
      for (size_t j = i + 1; j < l1 && !hit && out[j].x < a.x + a.w + kPushDetect; ++j) {
        const Push::Body& b = out[j];
        if (!a.movable && !b.movable) continue;
        const float rb[4] = {b.x, b.y, b.w, b.h};
        hit = closer(ra, rb, kPushDetect);
      }
    }
    if (hit) keep.insert(keep.end(), out.begin() + static_cast<std::ptrdiff_t>(l0), out.begin() + static_cast<std::ptrdiff_t>(l1));
    l0 = l1;
  }
  out.swap(keep);
}

std::vector<std::pair<doc::DeviceId, doc::DeviceId>> ProjectPatchView::overlappingBlocks() const {
  std::vector<std::pair<doc::DeviceId, doc::DeviceId>> pairs;
  std::vector<Push::Body> all;
  collectBodies(all, false);
  for (size_t i = 0; i < all.size(); ++i)
    for (size_t j = i + 1; j < all.size() && all[j].level == all[i].level; ++j) {
      const Push::Body &a = all[i], &b = all[j];
      if (!a.movable && !b.movable) continue;
      const float ra[4] = {a.x, a.y, a.w, a.h}, rb[4] = {b.x, b.y, b.w, b.h};
      if (closer(ra, rb, kPushDetect)) pairs.emplace_back(a.device, b.device);
    }
  return pairs;
}

bool ProjectPatchView::settleOverlaps() {
  if (pushing() || blockGestureRunning()) return false;
  sync();
  if (pushing()) return true;  // the sync's re-layout found one
  const bool pushed = startPush();
  moved_.clear();
  resized_.clear();
  return pushed;
}

void ProjectPatchView::landPush() {
  for (uint32_t i = 0; pushing() && i < 64; ++i) finishPushNow();  // (each level's rounds are bounded)
}

uint32_t ProjectPatchView::levelKey(uint32_t level) const noexcept {
  const uint32_t capsule = level % 65536u;
  return capsule != 65535u ? patch_.nodes[capsule].device.value : patch_.bands[level / 65536u].track.value | kTopLevel;
}

uint64_t ProjectPatchView::levelShape(std::span<const Push::Body> bodies) noexcept {
  uint64_t h = 1469598103934665603ull;
  const auto mix = [&h](int64_t v) { h = (h ^ static_cast<uint64_t>(v)) * 1099511628211ull; };
  for (const Push::Body& b : bodies) {  // (from the first one: a whole group elsewhere is the same)
    mix(b.device.value);
    for (const float v : {b.x - bodies.front().x, b.y - bodies.front().y, b.w, b.h}) mix(std::lround(0.5f * v));
  }
  return h;
}

void ProjectPatchView::makeRoom(std::span<Push::Body> level) const {
  const auto was = [&](const Push::Body& b) -> const ui::Rect* {
    const auto it = b.device.valid() ? turnFrom_.find(b.device.value) : turnFrom_.end();
    return it != turnFrom_.end() ? &it->second : nullptr;
  };
  const auto held = std::find_if(level.begin(), level.end(), [&](const Push::Body& b) { return b.device.valid() && std::find(turnHolds_.begin(), turnHolds_.end(), b.device.value) != turnHolds_.end(); });
  if (held == level.end() || was(*held) == nullptr) return;
  const ui::Rect from = *was(*held);
  enum Way { Right, Left, Down, Up };
  const auto wayOf = [&](const ui::Rect& r) {
    return r.x0 >= from.x1 - 0.5f ? Right : r.x1 <= from.x0 + 0.5f ? Left : 0.5f * (r.y0 + r.y1) >= 0.5f * (from.y0 + from.y1) ? Down : Up;
  };
  // Along `way` from the group: where a block begins and ends; how it lies across it.
  const auto begins = [](const Push::Body& b, Way way) {
    return way == Right ? b.x + b.tx : way == Left ? -(b.x + b.tx + b.w) : way == Down ? b.y + b.ty : -(b.y + b.ty + b.h);
  };
  const auto across = [](const Push::Body& a, const Push::Body& b, Way way) {
    return way == Right || way == Left ? std::min(a.y + a.ty + a.h - b.y - b.ty, b.y + b.ty + b.h - a.y - a.ty) : std::min(a.x + a.tx + a.w - b.x - b.tx, b.x + b.tx + b.w - a.x - a.tx);
  };
  std::vector<Push::Body*> there;
  for (const Way way : {Right, Left, Down, Up}) {
    there.clear();
    for (Push::Body& b : level)
      if (const ui::Rect* r = was(b); r != nullptr && b.movable && &b != &*held && wayOf(*r) == way) there.push_back(&b);
    // (From the nearest: by their left / top edges, so that of two that lie over each other the one the signal comes from stays first.)
    std::sort(there.begin(), there.end(), [&](const Push::Body* a, const Push::Body* b) {
      const float u = way == Right || way == Left ? a->x : a->y, v = way == Right || way == Left ? b->x : b->y;
      return way == Right || way == Down ? u < v : u > v;
    });
    for (size_t i = 0; i < there.size(); ++i) {
      Push::Body& b = *there[i];
      float by = 0.0f;
      const auto clear = [&](const Push::Body& p) {
        if ((p.tx == 0.0f && p.ty == 0.0f && &p != &*held) || across(p, b, way) <= 0.0f) return;  // (one that has not moved is in nobody's way)
        const float end = begins(p, way) + (way == Right || way == Left ? p.w : p.h);
        if (const float at = begins(b, way); at < end + kPushGap) by = std::max(by, end + kPushGap - at);
      };
      clear(*held);
      for (size_t j = 0; j < i; ++j) clear(*there[j]);
      if (way == Right) b.tx += by;
      else if (way == Left) b.tx -= by;
      else if (way == Down) b.ty += by;
      else b.ty -= by;
    }
  }
}

bool ProjectPatchView::startPush(bool goesOn) {
  if (!goesOn && !turning_.valid()) turnFrom_.clear(), turnHolds_.clear();
  std::vector<Push::Body> bs;
  collectBodies(bs, true);
  if (bs.empty()) {
    if (!goesOn) rounds_.clear();
    return false;
  }
  // IS.8c: each level by itself: one that kPushCascade rounds did not settle stays as it is until something in it changes.
  std::vector<uint32_t> levels;  // the keys of those that are pushed now
  for (size_t l0 = 0; l0 < bs.size();) {
    size_t l1 = l0;
    while (l1 < bs.size() && bs[l1].level == bs[l0].level) ++l1;
    const uint32_t key = levelKey(bs[l0].level);
    const uint64_t shape = levelShape(std::span(bs).subspan(l0, l1 - l0));
    Rounds& r = rounds_[key];
    if (!goesOn && (r.pushed < kPushCascade || r.shape != shape)) r.pushed = 0;
    if (r.pushed < kPushCascade) {
      ++r.pushed;
      levels.push_back(key);
      l0 = l1;
      continue;
    }
    r.shape = shape;
    bs.erase(bs.begin() + static_cast<std::ptrdiff_t>(l0), bs.begin() + static_cast<std::ptrdiff_t>(l1));
  }
  if (bs.empty()) return false;
  if (!pendingPlaces_.empty()) {  // BR.H: a push moves blocks from where they are shown (their places stored first)
    std::vector<uint32_t> groups;
    for (const uint32_t k : levels) groups.push_back((k & kTopLevel) != 0 ? 0u : k);
    commitPlaces(groups);
    std::vector<Push::Body> now;
    collectBodies(now, true);
    std::erase_if(now, [&](const Push::Body& b) { return std::find(levels.begin(), levels.end(), levelKey(b.level)) == levels.end(); });
    bs.swap(now);
  }
  // Where they end: overlapping pairs (their rects share area: closer than kPushDetect) are separated to kPushGap along
  // their axis of least overlap - shared by mass between two blocks, all of it on the block against a standing body -
  // until none overlaps (the band's title strip is a wall: a pair it blocks vertically separates sideways). Each pass
  // walks each level's pairs. bug-spawn-resize: only blocks in contact move — a pair is separated when it overlaps, or
  // when both were pushed and are nearer than the gap (they part as a pushed pair does); a block nearer than the gap to
  // one but apart stays where it is (and the pushed one may end that near it). Before, every pair of a level nearer
  // than the gap was pushed apart once anything at that level overlapped.
  for (Push::Body& b : bs) b.ty = b.movable ? std::max(0.0f, b.minY - b.y) : 0.0f;
  auto pushed = [](const Push::Body& b) noexcept { return b.tx != 0.0f || b.ty != 0.0f; };
  if (!turnHolds_.empty())
    for (size_t l0 = 0, l1 = 0; l0 < bs.size(); l0 = l1) {
      while (l1 < bs.size() && bs[l1].level == bs[l0].level) ++l1;
      makeRoom(std::span(bs).subspan(l0, l1 - l0));
    }
  for (int iter = 0; iter < 256; ++iter) {
    bool overlap = false;
    for (size_t i = 0; i < bs.size(); ++i)
      for (size_t j = i + 1; j < bs.size() && bs[j].level == bs[i].level; ++j) {
        Push::Body& u = bs[i];
        Push::Body& v = bs[j];
        if (!u.movable && !v.movable) continue;
        const float ux = u.x + u.tx, uy = u.y + u.ty, vx = v.x + v.tx, vy = v.y + v.ty;
        const float rx = std::min(ux + u.w - vx, vx + v.w - ux), ry = std::min(uy + u.h - vy, vy + v.h - uy);
        const float ox = rx + kPushGap, oy = ry + kPushGap;
        if (ox <= 0.0f || oy <= 0.0f) continue;
        const bool contact = rx > kPushDetect && ry > kPushDetect;
        if (!contact && !(u.movable && v.movable && pushed(u) && pushed(v))) continue;  // near, apart: both stay
        overlap = true;
        float su = 0.0f, sv = 0.0f;  // each one's share of the separation
        if (u.movable && v.movable) {
          su = v.mass / (u.mass + v.mass);
          sv = 1.0f - su;
        } else {
          su = u.movable ? 1.0f : 0.0f;
          sv = v.movable ? 1.0f : 0.0f;
        }
        const bool uFirst = (ux + u.w * 0.5f) <= (vx + v.w * 0.5f);  // u left of v (sideways) ...
        const bool uAbove = (uy + u.h * 0.5f) <= (vy + v.h * 0.5f);  // ... u above v (vertically)
        Push::Body& up = uAbove ? u : v;
        Push::Body& low = uAbove ? v : u;
        float upShare = uAbove ? su : sv, lowShare = uAbove ? sv : su;
        if (iter >= 64) {
          // Not settled sideways (blocks squeezed between standing ones): from here every overlap is resolved downwards
          // (bands grow down: always room there), which ends.
          // The lighter one goes below the other (a just-resized block holds its place here too).
          if (low.movable && (!up.movable || low.mass <= up.mass)) low.ty += oy + 0.5f;
          else up.ty += (low.y + low.ty + low.h + kPushGap) - (up.y + up.ty) + 0.5f;
        } else {
          bool vertical = oy < ox;
          if (vertical && up.movable && upShare > 0.0f && up.y + up.ty - (oy + 0.5f) * upShare < up.minY) {
            // The wall (the band's title strip) stops the upper one: the lower one takes it all, else sideways.
            if (low.movable) upShare = 0.0f, lowShare = 1.0f;
            else vertical = false;
          }
          if (vertical) {
            const float d = oy + 0.5f;
            up.ty -= d * upShare;
            low.ty += d * lowShare;
          } else {
            const float d = ox + 0.5f;
            u.tx += (uFirst ? -d : d) * su;
            v.tx += (uFirst ? d : -d) * sv;
          }
        }
        if (u.movable) u.ty = std::max(u.ty, u.minY - u.y);
        if (v.movable) v.ty = std::max(v.ty, v.minY - v.y);
      }
    if (!overlap) break;
  }
  // Only the blocks that move glide (the standing bodies and the blocks left where they are drop out).
  std::erase_if(bs, [](const Push::Body& b) { return !b.movable || (std::fabs(b.tx) < 0.5f && std::fabs(b.ty) < 0.5f); });
  if (bs.empty()) return false;
  glide(std::move(bs), !moved_.empty() || !resized_.empty());
  return true;
}

void ProjectPatchView::glide(std::vector<Push::Body> bodies, bool user) {
  push_.bodies = std::move(bodies);
  push_.last = -1.0;
  push_.frames = 0;
  ++push_.count;
  push_.user = user;
  if (!pushAnimated_ || !shown()) finishPushNow();
  else requestFrame();
}

bool ProjectPatchView::stepPush(double seconds) {
  // Each moving block approaches its solved place (startPush) as a critically damped spring (no overshoot, ≈ 0.3 s):
  // a'' = ω²·(target − x) − 2ω·x'. Fixed sub-steps: the same path at any frame rate. Settled: within half a unit and
  // slower than 4 units / s (then exactly at the target).
  constexpr double kStep = 1.0 / 240.0;
  constexpr float kOmega = 24.0f;
  const int steps = std::clamp(static_cast<int>(std::ceil(seconds / kStep)), 1, 240);
  const float dt = static_cast<float>(kStep);
  bool moving = false;
  for (Push::Body& b : push_.bodies) {
    if (!b.movable) continue;
    for (int s = 0; s < steps; ++s) {
      b.vx += (kOmega * kOmega * (b.tx - b.dx) - 2.0f * kOmega * b.vx) * dt;
      b.vy += (kOmega * kOmega * (b.ty - b.dy) - 2.0f * kOmega * b.vy) * dt;
      b.dx += b.vx * dt;
      b.dy += b.vy * dt;
    }
    if (std::fabs(b.tx - b.dx) < 0.5f && std::fabs(b.ty - b.dy) < 0.5f && std::fabs(b.vx) < 4.0f && std::fabs(b.vy) < 4.0f) {
      b.dx = b.tx, b.dy = b.ty, b.vx = b.vy = 0.0f;
    } else {
      moving = true;
    }
  }
  return moving;
}

void ProjectPatchView::applyPush() {
  SavedPlaces nudges = saved();
  bool changed = false;
  for (const Push::Body& b : push_.bodies) {
    if (!b.movable) continue;
    const doc::PatchNudge now = nudges.copy(b.device.value).value_or(doc::PatchNudge{});
    // Only its place: the rest of its entry as it is now (bug-spawn-resize: a scale set while the push glides — a
    // resize, the next block's — was put back to the push's start).
    doc::PatchNudge n = now;
    n.dx = b.base.dx;
    n.dy = b.base.dy;
    SavedPlaces::add(n, b.dx, b.dy, b.unit);  // BR.H: in its group's units
    if (now == n) continue;
    changed = true;
    nudges.putBack(b.device.value, n);
    nudges.tidy(b.device.value);
  }
  if (!changed) return;
  if (push_.user) ctx_.viewStateChanged();
  settleHeld_ = true;
  relayout();
  settleHeld_ = false;
}

void ProjectPatchView::finishPushNow() {
  for (Push::Body& b : push_.bodies) b.dx = b.tx, b.dy = b.ty;
  applyPush();
  push_.bodies.clear();
  // A capsule or band the push grew may meet others now: the next round (bounded; only on a model laid out again — a
  // hidden view re-lays out when it is shown, and its rebuild checks then).
  if (!stale_) (void)startPush(true);
}

// ---- inserting on a cable ------------------------------------------------------------------------------------------

bool ProjectPatchView::insertOnEdge(uint32_t edge, const NodeChoice& c, std::optional<graph::Point2> at) {
  return insertImpl(edge, c, false, at);
}

bool ProjectPatchView::insertImpl(uint32_t edge, const NodeChoice& c, bool vca, std::optional<graph::Point2> at,
                                  const SpawnLink* merge) {
  sync();
  if (edge >= patch_.edges.size()) return false;
  const Edge e = patch_.edges[edge];
  const doc::Snapshot start = ctx_.doc();
  const doc::Project& p = *start;
  const std::string& name = c.name;
  const std::string label = "Insert " + name;
  // bug-spawn-resize: where Tab / Z was pressed on the cable (before: the middle between its ends, far from the pointer
  // on a long cable); without a point, that middle.
  graph::Point2 mid{0.0f, 0.0f};
  if (at && std::isfinite(at->x) && std::isfinite(at->y)) {
    mid = *at;
  } else if (!e.points.empty()) {
    const graph::Point2& a = e.points.front();
    const graph::Point2& b = e.points.back();
    mid = {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
  }
  const std::vector<Place> before = places();
  // TX.all-free: every cable between blocks is a document wire (the main path's links too); routes and sends are buses.
  const doc::Wire* w = e.wire.valid() ? doc::findWire(p, e.wire) : nullptr;
  if (w == nullptr || e.kind == EdgeKind::Route || e.kind == EdgeKind::Send) {
    ctx_.setStatus("Insert: a route or a send is a bus into a mix (insert on a cable between blocks)");
    return false;
  }
  const doc::Wire old = *w;
  if (choiceIsInstrument(ctx_, c) && !(old.fromNoteSource() && old.port.empty())) {
    ctx_.setStatus(label + ": an instrument takes the notes (insert it on the cable from the track's notes)");
    return false;
  }
  // TX.insert-group: the block goes where the cable is drawn — the innermost group holding both its ends (a cable from
  // outside into a module's control or its main input stays outside the module; one between two blocks of a group, or
  // into its Out terminal, is inside it).
  const doc::WireContainer place = doc::wireContainer(p, old);
  if (!place.track.valid()) {
    ctx_.setStatus(label + ": the wire's target is gone");
    return false;
  }
  const doc::TrackId track = place.track;
  const doc::DeviceId group = place.group;
  // AR.1: a note device into a notes cable that is a link of its track's main path: the edit the browser drop makes
  // (ops::addDevice at the link's slot — a rack's feed stays one feed); any other cable: spliced into it below (the
  // document's notes rule refuses a cable that is not a notes cable).
  uint32_t slot = doc::ops::kOffPath;
  if (e.kind == EdgeKind::Notes && c.item == circuit::NodeItem::Device && doc::isNoteDevicePatch(c.id) && !group.valid())
    if (const doc::Track* t = doc::findTrackPtr(p, track)) {
      const doc::MainPath path = doc::mainPath(p, *t);
      for (uint32_t i = 0; i < path.links.size(); ++i)
        if (path.links[i] == old.id) slot = i;
    }
  const bool onPath = slot != doc::ops::kOffPath;
  // PB.3: an effect plugin goes onto the cable as any effect does: added as a browser drop adds it (its default preset,
  // its state), off the path, then spliced in below; one undo step (StoreGesture). An instrument plugin goes on the
  // track's chain (Tab on empty space): an instrument's place there is the notes.
  const bool plugin = c.item == circuit::NodeItem::Plugin;
  if (plugin && choiceIsInstrument(ctx_, c)) {
    ctx_.setStatus(label + ": an instrument plugin goes on the track's chain (Tab on empty space)");
    return false;
  }
  StoreGesture gesture(ctx_.store(), label);
  std::optional<Composer> composed;
  doc::DeviceId id;
  if (plugin) {
    auto r = loadDeviceItem(ctx_, c.id, DeviceSlot{track, doc::ops::kOffPath, {}});
    if (!r) {
      ctx_.setStatus(label + ": " + r.error().message);
      return false;
    }
    id = *r;
    composed.emplace(ctx_.doc(), ctx_.store().ids());
  } else {
    composed.emplace(start, ctx_.store().ids());
    doc::ops::EditResult add = addChoice(ctx_, p, composed->ids(), c, track, slot, vca);
    if (!add || add->devices.empty()) {
      ctx_.setStatus(label + ": " + (add ? std::string("nothing was added") : add.error().message));
      return false;
    }
    id = add->devices.front();
    if (!composed->add(add)) {
      ctx_.setStatus(label + ": " + composed->why);
      return false;
    }
    if (!c.equation.empty() && !composed->add(doc::ops::setMathEquation(composed->doc(), composed->ids(), id, c.equation))) {  // CB.2
      ctx_.setStatus(label + ": " + composed->why);
      return false;
    }
  }
  Composer& k = *composed;
  if (group.valid() && !k.add(doc::SetDeviceGroup{id, group})) {
    ctx_.setStatus(label + ": " + k.why);
    return false;
  }
  // The cable becomes its source → the block's main input, the block's main output → its target (a link of the main
  // path stays a path: the block is on it). A block without an input or an output connects only what it has.
  const doc::Device* made = doc::findDevice(k.doc(), id).device;
  const circuit::MainPorts mp = doc::mainPortsOf(*made, ctx_.deviceLibrary());
  const bool hasIn = !mp.in.empty() || made->kind == doc::DeviceKind::Instrument;
  const bool hasOut = !mp.out.empty();
  // BR25.E: into a cable of a signal path goes only what lets the sound there out again; the cable stays as it is, the block beside it.
  std::optional<doc::ops::EditResult> splice;
  if (!onPath) splice = doc::ops::spliceIntoWire(k.doc(), k.ids(), ctx_.deviceLibrary(), id, old.id);
  const bool beside = splice && splice->ok() && !(*splice)->beside.empty();
  if (onPath) {
    // (wired by the add)
  } else if ((hasIn && hasOut) || beside) {
    if (!k.add(*splice)) {
      ctx_.setStatus(label + ": " + k.why);
      return false;
    }
  } else {
    const doc::WireId gone[1] = {old.id};
    if (!k.add(doc::ops::deleteWires(k.doc(), gone))) {
      ctx_.setStatus(label + ": " + k.why);
      return false;
    }
    if (hasIn && !wire(k, ctx_.deviceLibrary(), old.from, old.noteSource, old.port, id, std::string(doc::kMainPort), old.tap)) {
      ctx_.setStatus(label + ": " + k.why);
      return false;
    }
    if (hasOut) {
      doc::Wire nw;
      nw.from = id;
      nw.to = old.to;
      nw.mixer = old.mixer;
      nw.param = old.param;
      nw.reducer = old.reducer;
      if (!k.add(doc::ops::connect(k.doc(), k.ids(), nw))) {
        ctx_.setStatus(label + ": " + k.why);
        return false;
      }
    }
  }
  // BR.AC (correcting BR.AB): a cable dropped on the cable MERGES into it — the dropped output wired into the VCA's main
  // input too, where cables sum: the VCA's In = the cable's signal + the dropped one, its gain knob at the default × 1.
  if (merge != nullptr && !(hasIn && hasOut)) {
    ctx_.setStatus(label + ": the VCA has no input to merge into");
    return false;
  }
  if (merge != nullptr && !wire(k, ctx_.deviceLibrary(), merge->device, merge->notes, merge->port, id, std::string(doc::kMainPort), merge->tap)) {
    ctx_.setStatus(label + ": " + k.why);
    return false;
  }
  setSpawnScale(id);  // bug-spawn-resize
  settleHeld_ = true;
  if (!dispatchSteps(label.c_str(), std::move(k.steps))) {
    settleHeld_ = false;
    saved().drop(id.value);
    return false;
  }
  gesture.commit();
  if (beside) ctx_.setStatus(besideNote(ctx_, id));
  else if (!hasIn || !hasOut) ctx_.setStatus(name + (!hasIn ? " has no input: only its output is wired" : " has no output: only its input is wired"));
  if (onPath) {
    // AR.1: a note device on the notes link — the cable out of the tuning block is short and at the band's left end, and
    // the block is wide: inside its band's left edge (it hung out over the tuning block), then the free spot as ever.
    sync();
    if (const uint32_t n = patch_.nodeOf(id); n != kNone && patch_.nodes[n].band < patch_.bands.size() && !patch_.scoped)
      mid.x = std::max(mid.x, patch_.bands[patch_.nodes[n].band].x0 + 8.0f + patch_.nodes[n].w * 0.5f);
  }
  finishSpawn(before, id, mid, {}, {});
  saved().byHand(id.value, false);  // IS.8c: (its place comes from the cable)
  return true;
}

bool ProjectPatchView::insertVca(uint32_t edge, std::optional<graph::Point2> at) {
  NodeChoice c;
  c.item = circuit::NodeItem::Module;  // GU.4: the VCA module (its knob at 0.7: × 1)
  c.id = "vca";
  c.name = "VCA";
  return insertImpl(edge, c, true, at);
}

bool ProjectPatchView::insertVcaMerge(uint32_t edge, const SpawnLink& merge, graph::Point2 at) {
  NodeChoice c;
  c.item = circuit::NodeItem::Module;  // its knob at 0.7: × 1 — the VCA sums its inputs and passes the sum
  c.id = "vca";
  c.name = "VCA";
  return insertImpl(edge, c, true, at, &merge);
}

std::vector<doc::WireId> ProjectPatchView::cablesInto(uint32_t node, uint32_t port) const {
  std::vector<doc::WireId> out;
  for (const Edge& e : patch_.edges) {
    if (e.to != node || e.toPort != port || !e.wire.valid() || (e.kind != EdgeKind::Chain && e.kind != EdgeKind::Modulation)) continue;
    if (std::find(out.begin(), out.end(), e.wire) == out.end()) out.push_back(e.wire);  // (one wire may be drawn in stretches)
  }
  return out;
}

bool ProjectPatchView::insertVcaAtPort(uint32_t node, uint32_t port) {
  sync();
  if (node >= patch_.nodes.size() || port >= patch_.nodes[node].inputs.size()) return false;
  const Node target = patch_.nodes[node];
  const std::vector<doc::WireId> ids = cablesInto(node, port);
  const std::string portName = target.inputs[port].label.empty() ? target.inputs[port].name : target.inputs[port].label;
  if (ids.empty()) {
    ctx_.setStatus("Z: no cable goes into " + portName);
    return false;
  }
  const doc::Snapshot start = ctx_.doc();
  const doc::Project& p = *start;
  const std::vector<Place> before = places();  // bug-spawn-resize
  std::vector<doc::Wire> olds;
  for (const doc::WireId id : ids)
    if (const doc::Wire* w = doc::findWire(p, id)) olds.push_back(*w);
  if (olds.empty()) return false;
  // Where the VCA goes: the innermost group holding every one of those cables (each one's doc::wireContainer, as an
  // insert on it would go; they share the target, so its track).
  const doc::WireContainer first = doc::wireContainer(p, olds.front());
  if (!first.track.valid()) {
    ctx_.setStatus("Insert VCA: the port's track is gone");
    return false;
  }
  const doc::TrackId track = first.track;
  const doc::Track* tp = doc::findTrackPtr(p, track);
  if (tp == nullptr) return false;
  auto holds = [&](doc::DeviceId outer, doc::DeviceId inner) {  // the track's top level holds everything
    return !outer.valid() || outer == inner || (inner.valid() && doc::groupContains(tp->devices, outer, inner));
  };
  std::vector<doc::DeviceId> groups;
  for (const doc::Wire& w : olds) {
    const doc::WireContainer c = doc::wireContainer(p, w);
    groups.push_back(c.track == track ? c.group : doc::DeviceId{});
  }
  doc::DeviceId group = groups.front();
  for (uint32_t guard = 0; group.valid() && guard <= doc::kMaxGroupDepth; ++guard) {
    if (std::all_of(groups.begin(), groups.end(), [&](doc::DeviceId g) { return holds(group, g); })) break;
    const doc::Device* d = doc::findDevice(p, group).device;
    group = d != nullptr ? d->group : doc::DeviceId{};  // outwards until it holds them all
  }
  NodeChoice c;
  c.item = circuit::NodeItem::Module;  // GU.4: the VCA module (its knob at 0.7: × 1), as Z on a cable
  c.id = "vca";
  c.name = "VCA";
  const std::string label = "Insert VCA";
  Composer k(start, ctx_.store().ids());
  doc::ops::EditResult add = addChoice(ctx_, p, k.ids(), c, track, doc::ops::kOffPath, true);
  if (!add || add->devices.empty()) {
    ctx_.setStatus(label + ": " + (add ? std::string("nothing was added") : add.error().message));
    return false;
  }
  const doc::DeviceId id = add->devices.front();
  if (!k.add(add) || (group.valid() && !k.add(doc::SetDeviceGroup{id, group}))) {
    ctx_.setStatus(label + ": " + k.why);
    return false;
  }
  // One cable is spliced (its source → the VCA → the port: a main-path link stays a path, through the VCA), the others
  // go into the VCA's main input instead of the port.
  size_t spliced = 0;
  for (size_t i = 0; i < olds.size(); ++i)
    if (olds[i].chain || (olds[i].param.empty() && !olds[i].toMixer())) {
      spliced = i;
      break;
    }
  if (!k.add(doc::ops::spliceIntoWire(k.doc(), k.ids(), ctx_.deviceLibrary(), id, olds[spliced].id))) {
    ctx_.setStatus(label + ": " + k.why);
    return false;
  }
  for (size_t i = 0; i < olds.size(); ++i) {
    if (i == spliced) continue;
    const doc::Wire& o = olds[i];
    const doc::WireId gone[1] = {o.id};
    if (!k.add(doc::ops::deleteWires(k.doc(), gone)) ||
        !wire(k, ctx_.deviceLibrary(), o.from, o.noteSource, o.port, id, std::string(doc::kMainPort), o.tap)) {
      ctx_.setStatus(label + ": " + k.why);
      return false;
    }
  }
  setSpawnScale(id);  // bug-spawn-resize
  settleHeld_ = true;
  if (!dispatchSteps(label.c_str(), std::move(k.steps))) {
    settleHeld_ = false;
    saved().drop(id.value);
    return false;
  }
  // Beside the port on its input side: the VCA's output a little way out from the port (an orbiting port: along its
  // direction from its block's centre; else to its left; the gap at the VCA's scale); if a block is there, the nearest
  // free spot (bug-spawn-resize: the blocks that were there kept in place first).
  (void)keepPlaces(before);
  const uint32_t n = patch_.nodeOf(id);
  const float gap = kVcaGap * spawnScale();
  graph::Point2 at{target.x - gap, target.y + target.h * 0.5f};
  if (const ProjectCanvas::PinHit t = [&] {  // the port again, by identity (the rebuild renumbered the nodes)
        for (uint32_t i = 0; i < patch_.nodes.size(); ++i)
          if (patch_.nodes[i].kind == target.kind && patch_.nodes[i].device == target.device && patch_.nodes[i].band == target.band) {
            const int32_t q = patch_.nodes[i].input(target.inputs[port].name);
            if (q >= 0) return ProjectCanvas::PinHit{i, static_cast<uint32_t>(q), true};
          }
        return ProjectCanvas::PinHit{};
      }();
      t.valid()) {
    const Node& tnode = patch_.nodes[t.node];
    const graph::Point2 pw = canvas_->portWorld(t.node, t.port, true);
    if (portOrbits(tnode, t.port, true)) {
      const float cx = tnode.x + tnode.w * 0.5f, cy = tnode.y + tnode.h * 0.5f;
      const float dx = pw.x - cx, dy = pw.y - cy, len = std::max(1e-3f, std::hypot(dx, dy));
      at = {pw.x + dx / len * gap, pw.y + dy / len * gap};
    } else {
      at = {std::min(pw.x, tnode.x) - gap, pw.y};
    }
  }
  if (n != kNone) finishSpawn({}, id, at, {}, mainPorts(id).out);
  else settleHeld_ = false;
  return true;
}

// ---- splice, dissolve -------------------------------------------------------------------------------------------------

bool ProjectPatchView::dissolve(doc::DeviceId device) {
  const doc::Project& p = *ctx_.doc();
  const doc::DeviceLoc loc = doc::findDevice(p, device);
  if (loc.device == nullptr || loc.track == nullptr) return false;
  // TX.all-free: doc::ops::dissolveDevices — it goes, what fed its main input is wired to what its main output fed (the
  // main path through it stays connected). One undo step.
  return apply(doc::ops::dissolveDevices(p, ctx_.store().ids(), ctx_.deviceLibrary(), std::span<const doc::DeviceId>(&device, 1)),
               "Delete");
}

// ---- the menus -------------------------------------------------------------------------------------------------------

void ProjectPatchView::placeSampleAt(const std::string& path, graph::Point2 at) {
  // As a sample dropped on the canvas there (sampleDragOver's rules: the main view's bands, not inside a scoped view).
  doc::TrackId track;
  doc::DeviceId group;
  uint32_t band = kNone;
  if (patch_.scoped || embedded() || !placeTarget(at, track, group, band)) {
    ctx_.setStatus("Samples: place them on the circuit view's canvas (or drop them on a Sampler or a pad)");
    return;
  }
  loadSampleFiles({path}, at, track, {});
}

circuit::NodeMenu* ProjectPatchView::openSpawnMenu(Vec2 at, const SpawnLink& link) {
  circuit::NodeMenuOptions o;
  o.catalog = circuit::nodeCatalog(circuit::NodeCatalog::Scope::Project, ctx_);
  // AR.1: a cable out of a notes output offers what takes notes (a MIDI track's notes: any main input; an output
  // declared Notes: the document's notes rule), any other output never a Notes input.
  auto fromOutput = [&] {
    const doc::Project& p = *ctx_.doc();
    if (link.notes.valid()) {
      const doc::Track* t = doc::findTrackPtr(p, link.notes);
      return link.port.empty() && t != nullptr && t->kind == doc::TrackKind::Midi ? circuit::NodeFilter::FromNotes
                                                                                  : circuit::NodeFilter::WithInput;
    }
    const doc::Device* d = doc::findDevice(p, link.device).device;
    const bool notes = d != nullptr && doc::declaredMainSignals(*d).out == doc::ChainSignal::Notes &&
                       (link.port.empty() || link.port == doc::mainPortsOf(*d, ctx_.deviceLibrary()).out);
    return notes ? circuit::NodeFilter::TakesNotes : circuit::NodeFilter::WithInput;
  };
  o.filter = link.kind == SpawnLink::Kind::FromOutput ? fromOutput()
             : link.kind == SpawnLink::Kind::IntoParam ? circuit::NodeFilter::WithOutput
                                                       : circuit::NodeFilter::None;
  o.title = link.kind == SpawnLink::Kind::FromOutput ? "Connect from" : link.kind == SpawnLink::Kind::IntoParam ? "Drive " + link.port : "Add";
  if (link.kind == SpawnLink::Kind::FromOutput) o.title += " " + link.port;
  const graph::Point2 world = canvas_->toWorld(at);
  std::weak_ptr<int> alive = alive_;
  o.onPick = [this, alive, world, link](const circuit::NodeEntry& e) {
    if (alive.expired()) return;
    if (e.item == circuit::NodeItem::Sample) placeSampleAt(e.id, world);  // BR.AF: the Samples tab
    else (void)spawnNode(choiceOf(e), world, link);
  };
  o.onSpec = [this, alive, world, link](const std::string& s) {
    if (!alive.expired()) (void)spawnNode(specChoice(s), world, link);
  };
  offerDelay(o, [this, alive, world, link](const NodeChoice& c) {  // CB.2: `z5`
    if (!alive.expired()) (void)spawnNode(c, world, link);
  });
  // TX.node-menu-fix1: a cable dropped here hangs from its port to the menu until it closes; the spawned node's cable
  // then takes its motion over (the drop runs before the pick, the cable goes at the next frame).
  o.onClosed = [this, alive] {
    if (alive.expired()) return;
    canvas_->dropLooseCable();
    spawnMark_.reset();
    canvas_->markDirty();
  };
  circuit::NodeMenu* m = circuit::openNodeMenu(*canvas_, at, std::move(o));
  if (m != nullptr) {
    spawnMark_ = world;
    canvas_->markDirty();
  }
  return m;
}

circuit::NodeMenu* ProjectPatchView::openInsertMenu(uint32_t edge, Vec2 at) {
  if (edge >= patch_.edges.size()) return nullptr;
  const Edge e = patch_.edges[edge];
  if (!e.wire.valid() || e.kind == EdgeKind::Route || e.kind == EdgeKind::Send) {
    ctx_.setStatus("Insert: routes and sends are buses (Tab over a cable between blocks)");
    return nullptr;
  }
  // The cable by what it joins (indices change with every rebuild while the menu is open).
  const doc::WireId wireId = e.wire;
  const doc::DeviceId fromDev = patch_.nodes[e.from].device, toDev = patch_.nodes[e.to].device;
  const NodeKind fromKind = patch_.nodes[e.from].kind, toKind = patch_.nodes[e.to].kind;
  const uint32_t band = patch_.nodes[e.from].band;
  const doc::TrackId track = band < patch_.bands.size() ? patch_.bands[band].track : doc::TrackId{};
  const EdgeKind kind = e.kind;
  std::weak_ptr<int> alive = alive_;
  auto resolve = [this, wireId, fromDev, toDev, fromKind, toKind, track, kind]() -> uint32_t {
    sync();
    for (uint32_t i = 0; i < patch_.edges.size(); ++i) {
      const Edge& x = patch_.edges[i];
      if (x.kind != kind) continue;
      if (kind == EdgeKind::Modulation || kind == EdgeKind::Notes) {  // (AR.1: a notes cable by its wire)
        if (x.wire == wireId) return i;
        continue;
      }
      const Node& a = patch_.nodes[x.from];
      const Node& b = patch_.nodes[x.to];
      if (a.kind == fromKind && b.kind == toKind && a.device == fromDev && b.device == toDev && a.band < patch_.bands.size() &&
          patch_.bands[a.band].track == track)
        return i;
    }
    return kNone;
  };
  circuit::NodeMenuOptions o;
  o.catalog = circuit::nodeCatalog(circuit::NodeCatalog::Scope::Project, ctx_);
  // AR.1: into a notes cable goes a node whose main input and output are Notes (a note effect).
  o.filter = kind == EdgeKind::Notes ? circuit::NodeFilter::NotesThrough : circuit::NodeFilter::WithBoth;
  o.title = "Insert";
  // TX.node-menu-fix1: the cable it goes into is shown selected while the menu is open (the selection comes back when
  // it closes, before a choice rebuilds the scene); the point on it marked.
  const circuit::CircuitCanvas::Selection keep = canvas_->selection();
  for (uint32_t w = 0; w < scene_.modelEdge.size(); ++w)
    if (scene_.modelEdge[w] == edge) {
      const uint32_t one[1] = {w};
      canvas_->select({}, one);
      break;
    }
  o.onClosed = [this, alive, keep] {
    if (alive.expired()) return;
    spawnMark_.reset();
    const uint32_t nn = canvas_->scene() ? static_cast<uint32_t>(canvas_->scene()->nodes.size()) : 0u;
    const uint32_t nw = canvas_->scene() ? static_cast<uint32_t>(canvas_->scene()->wires.size()) : 0u;
    std::vector<uint32_t> nodes, wires;
    for (const uint32_t n : keep.nodes)
      if (n < nn) nodes.push_back(n);
    for (const uint32_t w : keep.wires)
      if (w < nw) wires.push_back(w);
    canvas_->select(nodes, wires);
    canvas_->markDirty();
  };
  const graph::Point2 world = canvas_->toWorld(at);  // bug-spawn-resize: the node goes where Tab was pressed
  spawnMark_ = world;
  o.onPick = [this, alive, resolve, world](const circuit::NodeEntry& en) {
    if (alive.expired()) return;
    if (en.item == circuit::NodeItem::Sample) return placeSampleAt(en.id, world);  // BR.AF: a Sampler, unwired
    if (const uint32_t i = resolve(); i != kNone) (void)insertOnEdge(i, choiceOf(en), world);
  };
  o.onSpec = [this, alive, resolve, world](const std::string& s) {
    if (alive.expired()) return;
    if (const uint32_t i = resolve(); i != kNone) (void)insertOnEdge(i, specChoice(s), world);
  };
  // CB.2: `z5` over a cable: the delay goes into it (not a notes cable: a Math module takes no notes).
  if (kind != EdgeKind::Notes)
    offerDelay(o, [this, alive, resolve, world](const NodeChoice& c) {
      if (alive.expired()) return;
      if (const uint32_t i = resolve(); i != kNone) (void)insertOnEdge(i, c, world);
    });
  circuit::NodeMenu* m = circuit::openNodeMenu(*canvas_, at, std::move(o));
  if (m == nullptr) {  // no overlay: nothing to show it in
    spawnMark_.reset();
    canvas_->select(keep.nodes, keep.wires);
  }
  canvas_->markDirty();
  return m;
}

}  // namespace pq::views::project_patch
