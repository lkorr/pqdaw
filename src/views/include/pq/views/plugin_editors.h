#pragma once

// VP.6 (docs/plans/VP.md "Editors (VP.6)"; ARCHITECTURE "Plugin hosting" → "Editors"): what the views see of the
// plugin devices' own editors. The app implements it (pq/app/editor_host.h: the hidden host windows, the capture, the
// input forwarding, the owned windows); the views ask it through ViewContext::pluginEditors() (null: no editors, e.g. a
// test without plugins). Where an editor is shown is view state (doc::ViewState::pluginEditors: Off / Window / Node);
// the views change it with setMode.
//
// A NODE editor is drawn by the device's block in the project patch view as a face (the editor's picture over the
// block, project_patch/editor_face.cpp) in WORLD UNITS: the editor's size at its display scale (logical px at zoom 1).
// The face passes pointer events in face-local world units (`at`, the editor's own area: its top-left at 0, 0) and
// the keys while it holds the canvas's key focus; the host maps them to the editor's client pixels.
//
// UI thread only.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "pq/document/ids.h"
#include "pq/document/store.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/input.h"

namespace pq::ui {
class TexturePool;
}

namespace pq::views {

class PluginEditors {
public:
  virtual ~PluginEditors() = default;

  // Whether the device's instance has an editor at all (false: a missing plugin, no GUI, not a plugin).
  virtual bool hasEditor(doc::DeviceId d) = 0;
  // BR.S: the device's plugin is still being created (it was just added: its block is painted first, then the plugin
  // loads). A face that paints its "Loading …" plate asks this while painting: the host takes the call as "the
  // placeholder is on screen" and lets the load start.
  virtual bool loading(doc::DeviceId /*d*/) { return false; }
  // BIGSET-1: the device is switched off and its plugin was never created: hasEditor is what is known of it, setMode creates it.
  virtual bool asleep(doc::DeviceId /*d*/) { return false; }
  // BR.S: the plugin's own text for a normalised value of its param ("-12.0 dB", "Saw"; "": none, format the number),
  // the param's name as the plugin reports it now ("": the document's), and a counter that moves when the plugin says
  // its names changed (a face compares it and reads the names again).
  virtual std::string paramText(doc::DeviceId /*d*/, uint32_t /*param*/, double /*normalised*/) { return {}; }
  virtual std::string paramName(doc::DeviceId /*d*/, uint32_t /*param*/) { return {}; }
  virtual uint32_t paramInfoSerial(doc::DeviceId /*d*/) { return 0; }
  // SS.2: nothing will ever come: where its picture goes the plate has the plugin's name (a song's picture, song_picture.h).
  virtual bool plateOnly() const { return false; }
  // Sets the device's editor mode in the view state and opens / closes its window or node at once.
  virtual void setMode(doc::DeviceId d, doc::PluginEditorMode m) = 0;
  // The plugin's "always in a window" flag (kept in the plugin scan cache, for every device of that plugin): an editor
  // that misbehaves projected into a node (it reads the cursor in ways the press-follow cannot serve) opens in a
  // Window when Node is asked for.
  virtual bool windowOnly(doc::DeviceId d) = 0;
  virtual void setWindowOnly(doc::DeviceId d, bool on) = 0;

  // ---- node editors ----
  // The editor's size in world units while it is shown as a node (nullopt: not in Node mode, or it failed to open: the
  // block is the plugin face). BR.S: an editor still to open (its plugin loading, its node not shown yet) has a size
  // already — the node's own (Device::editorW / H), else the size this plugin's editor had the last time it was open
  // in this session, else a default — so its block is the editor's plate from its first frame on.
  virtual std::optional<ui::Vec2> nodeSize(doc::DeviceId d) = 0;
  // Called (UI thread) when a node's size changed or a node opened / closed: the views lay out again. One per key.
  virtual void setLayoutListener(const void* key, std::function<void()> fn) = 0;  // empty fn: removed

  // The picture to draw: a texture of `pool` (created and refreshed on demand: the newest captured frame goes to the
  // GPU here, nothing when no frame arrived), and the part of it the editor covers (uv 0 … uv1). nullopt: no picture
  // yet (the face draws its plate).
  struct Picture {
    ui::TextureId texture = 0;
    ui::Vec2 uv1{1.0f, 1.0f};
    // BR.S: the last frame of this device's editor from before it was closed (Window <-> Node, Off and on again),
    // shown until the reopened editor's first frame arrives (the face dims it).
    bool stale = false;
  };
  virtual std::optional<Picture> picture(doc::DeviceId d, ui::TexturePool& pool) = 0;
  // Whether the node is on screen (its face inside the canvas's viewport): the capture runs only while it is.
  virtual void setShown(doc::DeviceId d, bool shown) = 0;
  // IS.9: canvas `key` zooms (a flight, the wheel), or stands again. An editor opens on this thread, up to a second of it: those a zoom only
  // passes do not, and those on screen when it stands do then.
  virtual void setMoving(const void* /*key*/, bool /*moving*/) {}
  // Where the face was last drawn: its editor area in the main window's device px (popups the editor opens are moved
  // to where the node shows the point they open at; the press-follow places the hidden window under the cursor).
  virtual void setPlacement(doc::DeviceId d, ui::Rect windowPx) = 0;
  // The face's listener: a new frame arrived (repaint). Empty fn: removed.
  virtual void setFrameListener(doc::DeviceId d, const void* key, std::function<void()> fn) = 0;
  // Whether a frame arrived since the last picture() (the face's update()).
  virtual bool framePending(doc::DeviceId d) = 0;

  struct Pointer {
    enum class Kind : uint8_t { Down, Move, Up, Wheel, Leave } kind = Kind::Move;
    ui::Vec2 at{0.0f, 0.0f};  // world units from the editor's top-left
    ui::PointerButton button = ui::PointerButton::Left;
    uint8_t clicks = 1;
    ui::Mods mods = ui::mod::kNone;
    ui::Vec2 wheel{0.0f, 0.0f};  // notches
  };
  // A pointer event over the editor (Down … Up: the target child keeps the drag, wherever it goes). True: delivered.
  virtual bool pointer(doc::DeviceId d, const Pointer& e) = 0;
  // The cursor the editor set for the last pointer position.
  virtual ui::Cursor cursor(doc::DeviceId d) = 0;
  // A key / text for the editor (KB.2: the face sends every key while its keys button is on, otherwise the keys the app
  // left). False: not delivered.
  virtual bool key(doc::DeviceId d, const ui::KeyEvent& e) = 0;
  virtual bool text(doc::DeviceId d, std::string_view utf8) = 0;
  // KB.2: the editor has / no longer has every key (the face's keys button; Esc, a press elsewhere). While it has them
  // it may hold the Win32 focus (native text entry); otherwise an activation it takes is given back to the app.
  virtual void focus(doc::DeviceId d, bool focused) = 0;
  // The canvas's zoom settled at `pxPerUnit` device px per world unit: the editor is asked to draw at that scale
  // (capped at 2 × the display scale) when it can, so a zoomed-in node stays sharp.
  virtual void zoomSettled(doc::DeviceId d, float pxPerUnit) = 0;
  // The node's resize handle: asks the editor for `world` (world units); returns the size it took. The node is laid
  // out again at `done` (the drag's end: its face is rebuilt at the new size), the editor follows every step.
  virtual ui::Vec2 resize(doc::DeviceId d, ui::Vec2 world, bool done) = 0;
  virtual bool canResize(doc::DeviceId d) = 0;
};

}  // namespace pq::views

namespace pq::ui {
struct MenuItem;
}

namespace pq::views {
class ViewContext;
// VP.6: the device menus' "Editor" submenu of a plugin device (Off / Window / Node, the current one checked; disabled
// without an editor host or when the plugin has no editor).
ui::MenuItem pluginEditorMenu(ViewContext& ctx, doc::DeviceId d);
// The next mode of the title-bar button: Off → Node → Window → Off.
doc::PluginEditorMode nextEditorMode(doc::PluginEditorMode m) noexcept;
}  // namespace pq::views
