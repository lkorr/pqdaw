#pragma once

// TF.1: the note transform menu (Live 12's MIDI Transformations, tuning-aware; the ops: pq/document/edit_transform.h).
//
//   Ctrl+Q (pianoroll.transform / arrangement.transform) or the clip box's Transform button: a radial menu (ui::RadialMenu
//   rings) of the transforms, centred on the pointer; the last one applied is marked. Every entry describes itself in the
//   Info view while it is highlighted (BR17.A).
//   BR17.A: the INNER RING holds the one-shot actions that have no controls — ×2, ÷2, Legato, Reverse, Invert. A click
//   applies one at once (one undo step each) and the menu STAYS OPEN, so it can be clicked again and again; no popover.
//   Picking a transform of the outer ring opens its POPOVER: a small band menu (ui::RadialMenu bands) hugging the notes it acts on (`around`, so
//   it never covers them) with that transform's controls (chips, knobs, a seed and Re-roll for the random ones) and Apply
//   / Cancel. The transform shows at once and every change of a control re-previews it on the notes: the edit is rebuilt
//   from the snapshot at the popover's open and dispatched with DocumentStore::dispatchReplacing inside ONE store gesture
//   (so sounding notes follow). A transform that cannot act on the notes (Arpeggiate / Strum without a chord — notes that
//   overlap in time) says why on a line under the controls. Apply / Enter / Q commits that gesture: ONE undo step named after the transform. Esc, Cancel
//   or a press outside the popover cancels it: the document exactly as before, the editor's selection restored.
//   BR17.A2: neither the ring nor a popover covers the notes they act on (TransformHost::around): the ring is centred
//   above them (else below / beside), the popover's rows sit above them (else below / beside). Space / Shift+Space play
//   and stop while either is open (ui::RadialMenuOptions::keyHook), so the preview can be heard.
//   Every transform's settings are remembered for the session (ViewContext::transformMemorySlot), and Ctrl+Shift+Q
//   (pianoroll.transformRepeat / arrangement.transformRepeat) applies the last transform again with them (one undo step).
//
// CPU: the menu is built once per open; a preview runs only when a control's value changes (every value is an integer
// step), costing one transform build (O(notes) plus resolving the clip's pitches once) and one dispatch. Nothing runs
// while the popover sits idle.
//
// UI thread only.

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/core/grid.h"
#include "pq/document/edit_transform.h"
#include "pq/ui/radial_menu.h"
#include "pq/views/view_context.h"
#include "pq/document/edit_core.h"

namespace pq::views {

// The session memory (per ViewContext).
struct TransformMemory {
  doc::ops::TransformParams params;              // every transform's last settings
  std::optional<doc::ops::TransformKind> last;  // the transform applied last (Ctrl+Shift+Q)
};
TransformMemory& transformMemory(ViewContext& ctx);

// One clip a transform acts on.
struct TransformScope {
  doc::ClipRef clip;
  std::vector<doc::NoteKey> notes;  // empty: every note of the clip
  Ticks gridOrigin = 0;             // doc::ops::TransformContext::gridOrigin
};

// What the editor that opens the menu provides.
struct TransformHost {
  std::vector<TransformScope> targets;
  std::function<std::optional<Grid>()> grid;          // the editor's grid now (rate / grid "Grid"); unset: none
  std::function<void(const doc::ops::Edit&)> adopt;  // after each preview and a repeat: select the result (optional)
  std::function<void()> restore;                      // after a cancel: the selection as at the open (optional)
  ui::IRect around;                                   // the notes, device px in the opener's tree (the popover hugs it)
  std::string what;                                   // the centre's second line: "3 notes", "whole clip", "2 clips"
  std::function<bool()> alive;                        // the opener still exists (unset: always; false: nothing more opens)
};

// The radial of transforms centred on `at` (device px in from's tree). nullptr: no overlay layer or no targets.
ui::RadialMenu* openTransformMenu(ViewContext& ctx, ui::Widget& from, ui::Vec2 at, TransformHost host);
// One transform's popover directly (what picking it in the menu opens), centred on x `atX` (from's px).
ui::RadialMenu* openTransformPopover(ViewContext& ctx, ui::Widget& from, doc::ops::TransformKind kind, float atX, TransformHost host);
// Ctrl+Shift+Q: the last transform with its remembered settings, one undo step. False (and a status line) when there is
// none yet or it fails.
bool repeatTransform(ViewContext& ctx, const TransformHost& host);

// The menu item keys (tests): "arpeggiate", "strum", … (the names, lower case).
std::string transformKey(doc::ops::TransformKind k);

}  // namespace pq::views
