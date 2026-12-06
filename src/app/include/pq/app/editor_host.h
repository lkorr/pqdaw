#pragma once

// VP.6: the plugin devices' editors (docs/plans/VP.md "Editors (VP.6)"; ARCHITECTURE "Plugin hosting" → "Editors"). The
// app's views::PluginEditors: it follows the view state's modes (doc::ViewState::pluginEditors) for the devices whose
// instances the link's PluginPool holds.
//
//   Window   the editor in a top-level window OWNED by the main window (above it, never behind; its own title bar, in the
//            taskbar with pqdaw), resizable when the editor is; its place is the view state's (x, y), saved with the
//            project. Closing it sets the mode to Off.
//   Node     the editor attached to a HIDDEN HOST WINDOW — a layered (alpha 1 of 255), click-through, no-activate,
//            topmost WS_POPUP tool window off the virtual desktop (what Windows.Graphics.Capture still captures, GDI and
//            GPU editors alike: pq/app/editor_capture.h has the measurements) — and captured while its node is on screen
//            (the face's setShown): no session while off screen, frames only when the editor redraws, a frame copied to
//            the GPU only when one arrived (picture()). The face draws the frame as one textured quad (mip-mapped).
//            INPUT: a pointer event in the editor's world units → client px (× the editor's scale) → the deepest child
//            window there (ChildWindowFromPointEx descent) → WM_MOUSEMOVE / buttons (double-clicks where the class takes
//            them) / WM_MOUSEWHEEL, with the drag's target kept until the button is released; WM_SETCURSOR, its cursor
//            reported to the face.
//            PB.3 HIT SCOPE: while the editor handles a forwarded event the host is not click-through (WindowFromPoint
//            skips click-through and alpha-0 layered windows; hence alpha 1 and topmost): editors that check the screen
//            under an event (JUCE's ComponentPeer::contains → WindowFromPoint; Pigments ignored every click without it)
//            find themselves there.
//            PRESS-FOLLOW: during a press — and for a wheel step (JUCE places it at GetMessagePos) — the host window is
//            moved so the client point lies where the node shows it on the screen, i.e. under the physical cursor (still
//            invisible and click-through), so editors that read the cursor themselves (GetCursorPos, or real mouse input
//            after SetCapture) see consistent positions; it goes back off screen when the press ends. PB.5: it is placed
//            at the press and stays put until the release, so a drag counts through the zoom (JUCE measures it from the
//            press's screen point through the window's live position: a host following the cursor made it screen px).
//            PB.3 CAPTURE: real mouse input the system sends to a node editor's window (it took the capture on a press:
//            JUCE, VSTGUI) is handed to the main window instead (a WH_GETMESSAGE hook on this thread: msg.pt → the main
//            window's client px), so the node's drag goes on through the face; a WM_MOUSELEAVE the system posts there is
//            dropped (the face sends its own).
//            PB.3 ACTIVATION: an editor that activates its host (SetFocus at open, at show, on a click) while its node
//            does not hold the keys gives the activation back to the main window; while it holds them (KB.2: keys button) the
//            host may stay active (native text entry), and the click on the main window that takes it back is a click,
//            not only an activation (Config::clickThrough).
//            KEYS (Q?-VP-l, KB.2): what the face sends (every key while its keys button is on, otherwise those the app
//            left unused) is sent to the child that took the focus (WM_KEYDOWN / WM_KEYUP / WM_CHAR).
//            If the editor took the Win32 focus itself, the keys reach it directly; keys it sends to its parent (ours:
//            not consumed) go back to the app (Config::appKey). POPUPS: a top-level window of this thread shown while an
//            editor is open (SetWinEventHook EVENT_OBJECT_SHOW) — owned by a host window, or a menu / window placed over
//            one — is moved to the screen point the node shows its position at.
//            SHARPNESS: zoomSettled asks the editor to draw at the zoom (CLAP gui.set_scale / VST3 content scale, capped
//            at 2 × the display scale): more texels, the same world size.
//   Size     the editor's resize requests resize its window and node (the views lay out again); the node's handle asks
//            the editor for a size (its constraints win).
//   New      PB.4: a plugin device ADDED to the document (a command, not an undo / redo or a load) with an editor and no
//            mode of its own opens In Node (Window when the plugin is "always in a window"), so its block shows its editor
//            at once (Config::openAdded). Its mode is set once its instance exists.
//   Raise    setMode(Window) on an editor already in its Window brings that window to the front (the plugin face's
//            "Show editor window").
//   Lifetime an editor is closed and its windows destroyed before its instance goes (PluginPool::setBeforeShutdown: the
//            device deleted, its track deleted, a project closed or opened) and when its mode changes.
//
// Main thread only, except Config::wake (any thread).

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/app/editor_capture.h"
#include "pq/app/gl_capture.h"
#include "pq/views/plugin_editors.h"

namespace pq::doc {
class DocumentStore;
}
namespace pq::plugins {
class PluginInstance;
}

namespace pq::app {

class PluginPool;

class EditorHost final : public views::PluginEditors {
public:
  struct Config {
    void* mainWindow = nullptr;  // HWND: the Window-mode windows' owner, the window keys return to
    float displayScale = 1.0f;   // the main window's (physical px per logical px)
    // The main window's device px → screen px (its client origin). Unset: identity.
    std::function<ui::Vec2(ui::Vec2)> toScreen;
    // The physical cursor (screen px). Unset: GetCursorPos.
    std::function<ui::Vec2()> cursor;
    // Any thread: a frame arrived, a mode to apply, a popup to place: the loop calls pump() soon.
    std::function<void()> wake;
    // A key the editor did not consume (it sent it to its parent): the app handles it.
    std::function<void(const ui::KeyEvent&)> appKey;
    // PB.3: on while the main window takes the activation back from a node editor's host (the click that does it is a
    // click, not only an activation: SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH), off again right after.
    std::function<void(bool on)> clickThrough;
    // The plugin's "always in a window" flag by descriptor key ("<format>:<uid>"): the scan cache's
    // (plugins::windowEditorFlag / setWindowEditor). Unset: never.
    std::function<bool(const std::string& key)> windowOnly;
    std::function<void(const std::string& key, bool on)> setWindowOnly;
    const uint8_t* adapterLuid = nullptr;  // the renderer's adapter (8 bytes; null: the default adapter)
    // VP.6b: a node editor must show it draws within `probeSeconds` of capture (while shown): a frame that is not one
    // flat colour, or kLiveFrames frames arriving (an editor redrawing a flat picture: a meter with no signal); and
    // within that time no child window of it may have a pixel format (OpenGL: nothing drawn with it reaches a hidden
    // host). Else it opens in a Window, the plugin's "always in a window" flag is set (setWindowOnly) and `status`
    // gets a short message.
    double probeSeconds = 3.0;
    std::function<void(const std::string& message)> status;
    bool pressFollow = true;  // tests: off (no window under the user's cursor)
    bool printWindow = false; // capture by PrintWindow instead of WGC (the fallback; tests)
    bool gpuPath = true;      // false: the CPU readback path even with interop (tests, measurements)
    bool openAdded = true;    // PB.4: a plugin device added by a command opens its editor In Node (New above)
  };
  EditorHost(doc::DocumentStore& store, PluginPool& pool, Config c);
  ~EditorHost() override;
  EditorHost(const EditorHost&) = delete;
  EditorHost& operator=(const EditorHost&) = delete;

  // Main thread: applies the view state's modes, the editors' resize requests, new frames (listeners), the press end.
  void pump();
  // PB.5: whether this thread's active window is a node editor's hidden host (an editor took the activation with the
  // keyboard focus on a forwarded press): the main window's focus loss then cancels no drag (the press goes on).
  bool nodeHostActive() const noexcept;
  // Whether the loop must call pump() on a short timer (a press is being followed, a PrintWindow capture is shown).
  bool wantsTick() const noexcept;

  // ---- views::PluginEditors ----
  bool hasEditor(doc::DeviceId d) override;
  void setMode(doc::DeviceId d, doc::PluginEditorMode m) override;
  bool windowOnly(doc::DeviceId d) override;
  void setWindowOnly(doc::DeviceId d, bool on) override;
  std::optional<ui::Vec2> nodeSize(doc::DeviceId d) override;
  void setLayoutListener(const void* key, std::function<void()> fn) override;
  std::optional<Picture> picture(doc::DeviceId d, ui::TexturePool& pool) override;
  void setShown(doc::DeviceId d, bool shown) override;
  void setPlacement(doc::DeviceId d, ui::Rect windowPx) override;
  void setFrameListener(doc::DeviceId d, const void* key, std::function<void()> fn) override;
  bool framePending(doc::DeviceId d) override;
  bool pointer(doc::DeviceId d, const Pointer& e) override;
  ui::Cursor cursor(doc::DeviceId d) override;
  bool key(doc::DeviceId d, const ui::KeyEvent& e) override;
  bool text(doc::DeviceId d, std::string_view utf8) override;
  void focus(doc::DeviceId d, bool focused) override;
  void zoomSettled(doc::DeviceId d, float pxPerUnit) override;
  ui::Vec2 resize(doc::DeviceId d, ui::Vec2 world, bool done) override;
  bool canResize(doc::DeviceId d) override;

  // ---- tests, stats ----
  void setGpuPath(bool on) noexcept;  // measurements: the CPU readback path even with interop (OpenGL frames too)
  std::optional<GlTap::Stats> glStats(doc::DeviceId d) const;  // VP.6c: the node editor's OpenGL tap (none: no tap)
  void* hostWindow(doc::DeviceId d) const;  // Node: the hidden host; Window: the owned window; null: none
  bool capturing(doc::DeviceId d) const;    // a capture session runs
  float editorScale(doc::DeviceId d) const;  // the scale the editor draws at (physical px per world unit)
  // VP.6b: whether the node editor showed that it draws (the probe passed).
  bool drawn(doc::DeviceId d) const;
  static constexpr uint64_t kLiveFrames = 4;
  static constexpr double kScaleAnswerSeconds = 1.0;  // PB.5: resize requests this soon after a scale change answer it
  static constexpr uint32_t kMaxFollowsPerSecond = 30;  // PB.6: an editor's own size requests followed per second
  static constexpr double kAskInterval = 1.0 / 60.0;     // PB.6: the grip asks a resizable editor at most this often
  static uint32_t liveWindows() noexcept;    // host / editor windows that exist (every EditorHost)
  struct Stats {
    uint64_t framesTaken = 0;     // frames copied for a picture
    uint64_t gpuFrames = 0;       // ... on the GPU (shared texture)
    uint64_t cpuBytes = 0;        // ... bytes uploaded on the CPU path
    uint64_t popupsMoved = 0;
    uint64_t probeFrames = 0;     // VP.6b: frames looked at on the CPU while probing
    uint64_t probesFailed = 0;    // node editors sent to a Window
    uint64_t openGlFound = 0;     // ... of them because of an OpenGL child (VP.6c: no hooks, or no frame from it)
    uint64_t glEditors = 0;       // VP.6c: node editors found with an OpenGL child
    uint64_t editorsFaulted = 0;  // PB.6: editors detached after a crash or a hang
    double lastIntoMicros = 0.0;  // the last capture → texture call (CPU µs)
  };
  const Stats& stats() const noexcept { return stats_; }
  // The screen position the last moved popup was given.
  ui::Vec2 lastPopupAt() const noexcept { return lastPopupAt_; }

  struct Entry;

private:
  plugins::PluginInstance* instanceOf(doc::DeviceId d) const;
  std::string keyOf(doc::DeviceId d) const;  // the plugin's descriptor key ("" not a plugin device)
  void open(uint32_t device, Entry& e, doc::PluginEditorMode m);
  void probeFailed(uint32_t device, Entry& e, bool openGl);
  void close(uint32_t device, Entry& e);
  void applyModes();
  void notifyLayout();
  void applyResize(uint32_t device, Entry& e, uint32_t w, uint32_t h, bool fromEditor);
  ui::Vec2 userSize(uint32_t device) const;    // PB.5: Device::editorW / H (0 x 0: none)
  void syncSize(uint32_t device, Entry& e);    // PB.5: a resizable node editor asked for its node's size
  void placeHost(Entry& e, bool followCursor, bool wheel = false);
  void endPress(Entry& e);
  void saveWindowPlace(uint32_t device, Entry& e);
  bool ensureDevice();
  void startCapture(Entry& e);
  void startTap(Entry& e);
  void stopCapture(Entry& e);
  void dropTexture(Entry& e);
  void relocatePopup(void* hwnd);
  bool checkFault(Entry& e);      // PB.6: the editor crashed or hung: detached (true)
  void abandonWindows(Entry& e);  // PB.6: its windows hidden, kept, never running plugin code again
  void send(Entry& e, void* target, uint32_t msg, uintptr_t wp, intptr_t lp);  // PB.6: a guarded SendMessage
  static void __stdcall winEvent(void* hook, unsigned long event, void* hwnd, long idObject, long idChild, unsigned long thread,
                                 unsigned long time);
  static intptr_t __stdcall getMessageHook(int code, uintptr_t wp, intptr_t lp);  // PB.3: CAPTURE (above)
  bool reroute(void* msg);  // MSG*: a node editor's real mouse input → the main window (true: changed)
  friend struct HostWindowProc;

  doc::DocumentStore& store_;
  PluginPool& pool_;
  Config cfg_;
  std::map<uint32_t, std::unique_ptr<Entry>> entries_;
  std::map<const void*, std::function<void()>> layoutListeners_;
  std::unique_ptr<CaptureDevice> device_;
  bool deviceFailed_ = false;
  uint8_t wantLuid_[8] = {};  // the renderer's adapter, from the pool the faces paint with
  bool haveLuid_ = false;
  void* winEventHook_ = nullptr;
  void* msgHook_ = nullptr;  // PB.3: WH_GETMESSAGE (with a main window)
  uint64_t storeSub_ = 0;
  bool modesDirty_ = true;
  uint32_t lastPressed_ = 0;  // the device of the last press (a menu it opens is its popup)
  double lastPressAt_ = 0.0;
  Stats stats_;
  ui::Vec2 lastPopupAt_{0.0f, 0.0f};
  uint32_t slotCounter_ = 0;  // host windows' places off the desktop (one row each)
  std::vector<void*> abandoned_;  // PB.6: hosts of detached editors (never destroyed)
  int keyEcho_ = 0;               // PB.6: a key the editor passed back is being handled by the app (key() refuses it)
  std::vector<uint32_t> added_;  // PB.4: plugin devices added by commands whose editor mode is still to set (New above)
};

}  // namespace pq::app
