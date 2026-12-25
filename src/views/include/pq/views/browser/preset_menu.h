#pragma once

// PS.1: the presets of a module where it stands (the circuit view, a panel window): what its title shows, the list a click on it
// opens, and the name field of "Save Preset…". As Live's hot-swap: the list holds the built-in presets, then the user's; Up / Down
// put the next one in place while it plays, Enter (or a click) keeps it, Esc or a click elsewhere puts back what was there. One
// undo step whatever was tried. A swap is hotSwapDevice's: the module keeps its id, its cables and automation where the control is
// still there.
//
// The list is made when it is opened (factoryPresets, Library::userPresets from the library's index); nothing runs while it is not.
// UI thread only.

#include <string>
#include <vector>

#include "pq/document/ids.h"
#include "pq/ui/draw_list.h"

namespace pq::ui {
class Menu;
class TextEdit;
class Widget;
struct MenuItem;
}  // namespace pq::ui

namespace pq::views {

class ViewContext;

// A built-in module, a plugin, a native engine or a note device: what has presets of its own. (A rack, a user's own group, an atom
// or a value block: none.)
bool hasPresets(const ViewContext& ctx, doc::DeviceId device);
// What a built-in module's title shows: its preset's name ("Vocal Level", changed since: "Vocal Level*"), "Presets" without one;
// "" for everything else. Cheap: for a paint.
std::string presetSlotText(ViewContext& ctx, doc::DeviceId device);

// The list at device point `at` of host's tree (null: no presets, or nowhere to open it).
ui::Menu* openPresetMenu(ViewContext& ctx, ui::Widget& host, ui::Vec2 at, doc::DeviceId device);
// A block's context menu entries: Presets…, Save Preset…, Save as Default Preset, Show Presets in Browser. Empty: it has none.
std::vector<ui::MenuItem> presetMenuItems(ViewContext& ctx, ui::Widget& host, ui::Vec2 at, doc::DeviceId device);

// The name field of "Save Preset…": Enter (or Save) writes the user's preset of that name; one that is there already is replaced
// only by a second Enter (the button then reads Replace). Esc or a click elsewhere: nothing saved. Null: not opened.
ui::TextEdit* openSavePreset(ViewContext& ctx, ui::Widget& host, ui::Vec2 at, doc::DeviceId device);
bool saveDefaultPreset(ViewContext& ctx, doc::DeviceId device);
bool showPresetsInBrowser(ViewContext& ctx, doc::DeviceId device);

}  // namespace pq::views
