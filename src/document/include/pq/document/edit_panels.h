#pragma once

// Edit builders (BS.4: one part of the edit operations; what they are, their rules: edit_core.h).

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/document/panel.h"

namespace pq::doc {
class DeviceLibrary;  // devices.h
}

namespace pq::doc::ops {

// ---- GU.3: group panels (pq/document/panel.h) -----------------------------------------------------------------------
// Each one Meta step ("Edit Panel"; a panel is never lowered). Refused: `group` not a group, a panel failing
// checkPanel, a binding outside the group. An unchanged panel is an empty edit.
// The whole panel (null / empty: none).
EditResult setGroupPanel(const Project& p, DeviceId group, PanelPtr panel);
// `elements` appended (on top): an element with id 0 gets a fresh one (Panel::nextId onwards; `added`, optional, gets
// the ids in order), a non-zero id must be free. The panel grows to hold them (its size becomes at least each
// element's right / bottom edge + kPanelMargin); an empty panel starts at that size.
inline constexpr float kPanelMargin = 8.0f;
EditResult addPanelElements(const Project& p, DeviceId group, std::vector<PanelElement> elements,
                            std::vector<uint32_t>* added = nullptr);
// Element `element.id` replaced (its rect, style, bindings, condition).
EditResult setPanelElement(const Project& p, DeviceId group, PanelElement element);
// VS.45: fold `fold` (an element's id) of `group`'s panel open or folded as the user wants it, kept on the panel (panel.h
// kFoldChosenField). One step, "Show ..." / "Fold ..." with the fold's title.
EditResult setPanelFold(const Project& p, DeviceId group, uint32_t fold, bool open);
// VS.45: the strips of items (item_strip.h: an EQ's bands) on the panels of `groups` folded or open, all in one step "Fold ..." /
// "Show ...". An EQ whose panel is from before its bands were a strip (a song saved then) gets the strip with it; what has none, or
// one item only, stays as it is. Nothing changes: an empty edit.
EditResult foldItems(const Project& p, std::span<const DeviceId> groups, bool open);
// What foldItems would fold on `group`'s panel: its title ("Bands") and whether it is open now. nullopt: nothing.
struct ItemsFold {
  std::string title;
  bool open = true;
};
std::optional<ItemsFold> itemsFold(const Project& p, DeviceId group);
// The elements removed (unknown ids ignored); conditions naming them dropped. The last one gone: no panel.
EditResult removePanelElements(const Project& p, DeviceId group, std::span<const uint32_t> elements);
// GU.6: BREAK APART — each of `elements` that embeds a child group's panel (panel.h kEmbedKind, a Panel binding) is
// replaced, at its place in the paint order, by copies of the child panel's elements: the same bindings, kinds, styles,
// rects mapped through the embed's fit (embedFit: nothing moves on screen), fresh ids (`added`, optional, gets them in
// order), visibility conditions among them renumbered (one naming an element not copied dropped). An embed inside the
// child stays an embed (one level at a time). Ids that are not embeds are ignored; a child without a panel just
// leaves. The panel grows to hold the copies. One step.
EditResult breakApartPanelElements(const Project& p, DeviceId group, std::span<const uint32_t> elements,
                                   std::vector<uint32_t>* added = nullptr);
// The panel's size (w, h > 0).
EditResult setPanelSize(const Project& p, DeviceId group, float width, float height);
// One param's knob position in [0, 1] (GU.1: what a param stores; a rack's macro or selector: its value 0 … 127;
// nullopt: back to the default — a value block's Device::defaultPosition where set, else the patch's). A drag is several of these inside one store gesture.
EditResult setDeviceParam(const Project& p, DeviceId device, std::string param, std::optional<double> position);
// GU.1: a param set by a value in its units (a typed value, a preset's, a script's): the knob position that gives it
// through the param's curve (the device's own, else the declared one: dsp::curvePosition — on a curve that goes up and
// back down the one nearest the knob's current position; a value the curve never reaches snaps to the nearest it
// does). A rack's params take the value itself. NotFound: no such device or param.
EditResult setDeviceParamValue(const Project& p, const DeviceLibrary& lib, DeviceId device, std::string param, double value);
// BR22.B: group `group`'s Mix (model.h kGroupMixSetting) at `position` (0 … 1): its Mix block's knob, the block made
// first (default 100 %) when there is none — nothing at all for 100 %, which a group without one plays.
// addGroupMix makes that block at `position` whatever it is (a cable or a MIDI map onto the bar needs one).
EditResult addGroupMix(const Project& p, IdSource& ids, DeviceId group, double position);
EditResult setGroupMix(const Project& p, IdSource& ids, DeviceId group, double position);
// One structural setting (nullopt: the default).
EditResult setDeviceSetting(const Project& p, DeviceId device, std::string setting, std::optional<double> value);
// RD.1 (docs/plans/RD.md "RD.1"): RESET TO DEFAULT — module group `group` back to what a freshly placed module of its
// kind has. Its definition (model.h Device::module, modules.h moduleDefinition) is the OUTERMOST group around it
// (itself included) with one that holds it: a module made inside another (the Wavetable Synth's Envelope, an EQ's band)
// goes back to what a fresh enclosing module has there; one the enclosing definition does not hold (a band added
// later, a module the user put inside) to its own. Blocks are matched to the definition's by their place: under each
// matched group, children of one patch, name and definition key in list order, then the rest by patch and key (a
// renamed block). Matched blocks KEEP THEIR IDS — every cable, automation lane, mapping and position naming them stays —
// and take the definition's block whole: params, settings, curves, meta-module state (a Wavetable's table, a Sampler's
// sample, a Math circuit), panel, name, activation. Blocks the definition lacks go (with their cables); blocks it has
// that are missing come back with fresh ids. The group keeps its id, name, activation, kind, outer group and place.
// The cables inside become the definition's (one the group already has, by its ends, keeps its id and route); cables to
// the outside stay while their inside end does. One undo step "Reset to Default": only param writes when nothing but
// knobs moved (no compile), else one structural change (one compile). Already at its defaults: an empty edit.
// Errors: NotFound, InvalidArgument (not a group, or no definition holds it — canResetModule).
// canResetModule: whether resetModule can (a stamped group: one lookup; a group without a key inside a module: the
// enclosing definitions are built and matched).
bool canResetModule(const Project& p, DeviceId group) noexcept;
EditResult resetModule(const Project& p, IdSource& ids, DeviceId group);
// AQ.7: HOT-SWAP of a module: module group `group` becomes the preset `with` (a block set, its first device a group of the
// same module: library_files.h PresetFile::blocks), as resetModule makes it its definition: matched blocks keep their ids,
// the group its id, name, activation and place, and the cables from outside stay while their inside end does. One undo
// step "Hot-Swap Preset" (only param writes when only knobs differ). Errors: NotFound, InvalidArgument (not a module,
// another module's preset). What an EQ brush painted on an EQ stays: its strokes are the song's (edit_eq_brush.h). resetModule takes them
// away with the bands it adds to an EQ's own. An EQ whose strokes differ between left and right, or mid and side, keeps its mode with a
// preset in Stereo, which it then has on both sides; `also`: a sentence for the user about that, or about strokes that no side was left for.
EditResult swapModule(const Project& p, IdSource& ids, DeviceId group, BlockSet with, std::string* also = nullptr);
// T4.17 (Live: Ctrl+R): the device's own name (Device::name; "" = the patch's default name). One Meta step; an unchanged
// name is an empty edit.
EditResult renameDevice(const Project& p, DeviceId device, std::string name);

// ---- User library (T5.11; pq/document/library_files.h) -----------------------------------------------------------
// Hot-swap: `with` (a preset's device) replaces `device` in place: the same position and id (so wires, mappings and the
// engine's state key follow it); everything inside `with` (a rack's chains, mappings, inner devices) gets fresh ids.
// Wires into params the new device still has (`params`: its patch's params; a rack's macros and selector) and every
// wire out of it are kept, as are the mappings of the racks around it onto those params and (T4.18) the automation
// lanes of those params; the rest go. The kinds must match. One undo step ("Hot-Swap Preset").
EditResult replaceDevice(const Project& p, IdSource& ids, DeviceId device, const Device& with,
                         std::span<const std::string> params);
// A library clip placed at `start` on `track` (note clips on MIDI tracks, audio clips on audio tracks) with fresh ids,
// overwriting what lies under it (an audio clip's warp-Off length re-derived there; no crossfade). `newSample`: the
// audio clip's sample is new to the project (its id drawn by the caller) and is added in the same step; else the clip's
// own sample id must be in the table. Edit::clips = the new clip.
EditResult placeClip(const Project& p, IdSource& ids, TrackId track, const ClipSlot& clip, Ticks start,
                     const std::optional<SampleRef>& newSample = std::nullopt);

}  // namespace pq::doc::ops
