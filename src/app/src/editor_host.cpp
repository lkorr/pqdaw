// VP.6: the plugin devices' editors — owned windows and node editors (pq/app/editor_host.h).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "pq/app/editor_host.h"

#include "pq/app/editor_sizes.h"
#include "pq/app/gl_capture.h"
#include "pq/app/plugin_pool.h"
#include "pq/document/model.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/store.h"
#include "pq/plugins/hosted_plugin.h"
#include "pq/plugins/instance.h"
#include "pq/ui/renderer.h"
#include "pq/ui/texture_pool.h"

namespace pq::app {

namespace {

constexpr wchar_t kHostClass[] = L"pqdaw_editor_host";
constexpr wchar_t kWindowClass[] = L"pqdaw_editor_window";
std::atomic<uint32_t> gLiveWindows{0};
std::vector<EditorHost*> gHosts;  // main thread: the live hosts (the WinEvent hook finds them) // lint-static-ok: app UI thread
bool gClassesRegistered = false;  // lint-static-ok: app UI thread
// PB.3: posted to a node host: give the activation back to the main window / end the click-through.
constexpr UINT kMsgGiveBack = WM_APP + 0x51;
constexpr UINT kMsgClickThroughEnd = WM_APP + 0x52;

// PB.3: the host is hit-testable while a forwarded event is handled (not click-through; it is topmost, and its alpha is
// 1 of 255, not 0: WindowFromPoint skips an alpha-0 layered window as it skips a click-through one): editors that check
// the screen under an event (JUCE's ComponentPeer::contains calls WindowFromPoint) find themselves there. Measured before
// it: Pigments ignored every forwarded click. Restored on leaving the scope: the real mouse never meets the host.
// (Toggling only the style: ~30 us a forwarded event; toggling the alpha as well cost ~250 us.)
class HitScope {
public:
  explicit HitScope(HWND h) noexcept : h_(h), ex_(h != nullptr ? GetWindowLongPtrW(h, GWL_EXSTYLE) : 0) {
    if (h_ != nullptr) SetWindowLongPtrW(h_, GWL_EXSTYLE, ex_ & ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT));
  }
  ~HitScope() {
    if (h_ != nullptr && IsWindow(h_)) SetWindowLongPtrW(h_, GWL_EXSTYLE, ex_);
  }
  HitScope(const HitScope&) = delete;
  HitScope& operator=(const HitScope&) = delete;

private:
  HWND h_;
  LONG_PTR ex_;
};


double nowSeconds() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// BR.S: PQ_EDITOR_TIMING=1 prints how long each step of showing an editor took (stderr, "pqdaw: editor timing: ...").
bool timingOn() noexcept {
  static const bool on = std::getenv("PQ_EDITOR_TIMING") != nullptr;
  return on;
}
struct Lap {
  explicit Lap(const char* w) noexcept : what(w), t0(timingOn() ? nowSeconds() : 0.0) {}
  ~Lap() {
    if (timingOn()) std::fprintf(stderr, "pqdaw: editor timing: %s %.1f ms\n", what, (nowSeconds() - t0) * 1e3);
  }
  Lap(const Lap&) = delete;
  Lap& operator=(const Lap&) = delete;
  const char* what;
  double t0;
};

uint32_t vkOf(ui::Key k) noexcept {
  if (k >= 'a' && k <= 'z') return k - 'a' + 'A';
  if (k >= '0' && k <= '9') return k;
  switch (k) {
    case ui::key::kSpace: return VK_SPACE;
    case ui::key::kReturn: return VK_RETURN;
    case ui::key::kEscape: return VK_ESCAPE;
    case ui::key::kBackspace: return VK_BACK;
    case ui::key::kTab: return VK_TAB;
    case ui::key::kDelete: return VK_DELETE;
    case ui::key::kInsert: return VK_INSERT;
    case ui::key::kHome: return VK_HOME;
    case ui::key::kEnd: return VK_END;
    case ui::key::kPageUp: return VK_PRIOR;
    case ui::key::kPageDown: return VK_NEXT;
    case ui::key::kLeft: return VK_LEFT;
    case ui::key::kRight: return VK_RIGHT;
    case ui::key::kUp: return VK_UP;
    case ui::key::kDown: return VK_DOWN;
    case ui::key::kLShift: return VK_SHIFT;
    case ui::key::kLCtrl: return VK_CONTROL;
    case ui::key::kLAlt: return VK_MENU;
    default: break;
  }
  if (k >= ui::key::kF1 && k < ui::key::kF1 + 12) return VK_F1 + (k - ui::key::kF1);
  if (k > 0 && k < 0x80) {  // other printable keys: the layout's key for the character
    const SHORT s = VkKeyScanW(static_cast<WCHAR>(k));
    if (s != -1) return static_cast<uint32_t>(s & 0xFF);
  }
  return 0;
}

ui::Key keyOf(uint32_t vk) noexcept {
  if (vk >= 'A' && vk <= 'Z') return vk - 'A' + 'a';
  if (vk >= '0' && vk <= '9') return vk;
  switch (vk) {
    case VK_SPACE: return ui::key::kSpace;
    case VK_RETURN: return ui::key::kReturn;
    case VK_ESCAPE: return ui::key::kEscape;
    case VK_BACK: return ui::key::kBackspace;
    case VK_TAB: return ui::key::kTab;
    case VK_DELETE: return ui::key::kDelete;
    case VK_HOME: return ui::key::kHome;
    case VK_END: return ui::key::kEnd;
    case VK_PRIOR: return ui::key::kPageUp;
    case VK_NEXT: return ui::key::kPageDown;
    case VK_LEFT: return ui::key::kLeft;
    case VK_RIGHT: return ui::key::kRight;
    case VK_UP: return ui::key::kUp;
    case VK_DOWN: return ui::key::kDown;
    default: break;
  }
  if (vk >= VK_F1 && vk < VK_F1 + 12) return ui::key::kF1 + (vk - VK_F1);
  return ui::key::kUnknown;
}

ui::Mods modsNow() noexcept {
  ui::Mods m = ui::mod::kNone;
  if (GetKeyState(VK_SHIFT) < 0) m |= ui::mod::kShift;
  if (GetKeyState(VK_CONTROL) < 0) m |= ui::mod::kCtrl;
  if (GetKeyState(VK_MENU) < 0) m |= ui::mod::kAlt;
  return m;
}

uint32_t mkOf(ui::PointerButton b) noexcept {
  switch (b) {
    case ui::PointerButton::Left: return MK_LBUTTON;
    case ui::PointerButton::Right: return MK_RBUTTON;
    case ui::PointerButton::Middle: return MK_MBUTTON;
    case ui::PointerButton::X1: return MK_XBUTTON1;
    case ui::PointerButton::X2: return MK_XBUTTON2;
    default: return 0;
  }
}

bool inTree(HWND root, HWND w) noexcept { return root != nullptr && w != nullptr && (w == root || IsChild(root, w)); }

ui::Cursor cursorOf(HCURSOR h) noexcept {
  struct Known {
    HCURSOR handle;
    ui::Cursor c;
  };
  // BR.S (audit finding 10): the system cursors' handles are resolved once, not ten LoadCursor calls per pointer move.
  static const auto sys = [](int id) { return LoadCursorW(nullptr, MAKEINTRESOURCEW(id)); };
  static const Known kKnown[] = {{sys(32513), ui::Cursor::Text},       {sys(32649), ui::Cursor::Pointer},    {sys(32515), ui::Cursor::Crosshair},
                                 {sys(32646), ui::Cursor::Move},       {sys(32644), ui::Cursor::ResizeEW},   {sys(32645), ui::Cursor::ResizeNS},
                                 {sys(32642), ui::Cursor::ResizeNWSE}, {sys(32643), ui::Cursor::ResizeNESW}, {sys(32648), ui::Cursor::NotAllowed},
                                 {sys(32514), ui::Cursor::Wait}};
  for (const Known& k : kKnown)
    if (h == k.handle) return k.c;
  return ui::Cursor::Arrow;
}

// VP.6b: a captured frame that is one flat colour (a 24 x 24 grid of samples within 2 per channel): an editor that
// drew nothing into the host (OpenGL: black), nothing yet, or a flat picture.
bool flatFrame(const CapturedFrame& f) noexcept {
  if (f.width == 0 || f.height == 0 || f.rgba.size() < size_t(f.pitch) * f.height) return true;
  const uint8_t* first = f.rgba.data();
  for (uint32_t gy = 0; gy < 24; ++gy)
    for (uint32_t gx = 0; gx < 24; ++gx) {
      const uint32_t x = (2 * gx + 1) * f.width / 48, y = (2 * gy + 1) * f.height / 48;
      const uint8_t* p = f.rgba.data() + size_t(y) * f.pitch + size_t(x) * 4;
      for (int c = 0; c < 3; ++c)
        if (std::abs(int(p[c]) - int(first[c])) > 2) return false;
    }
  return true;
}

// VP.6b: a descendant window with a pixel format set: an OpenGL surface (WGL), whose drawing never reaches a hidden
// host (measured: layered, cloaked or plain under other windows, WGC and PrintWindow alike).
bool hasOpenGlChild(HWND root) noexcept {
  bool found = false;
  EnumChildWindows(root, [](HWND c, LPARAM p) -> BOOL {
    HDC dc = GetDC(c);
    if (dc == nullptr) return TRUE;
    const bool gl = GetPixelFormat(dc) != 0;
    ReleaseDC(c, dc);
    if (gl) *reinterpret_cast<bool*>(p) = true;
    return gl ? FALSE : TRUE;
  }, reinterpret_cast<LPARAM>(&found));
  return found;
}

}  // namespace

struct EditorHost::Entry {
  uint32_t device = 0;
  EditorHost* host = nullptr;
  doc::PluginEditorMode mode = doc::PluginEditorMode::Off;
  plugins::PluginInstance* inst = nullptr;
  HWND hwnd = nullptr;
  bool failed = false;           // the editor did not open (not retried until the instance or mode changes)
  uint32_t pw = 0, ph = 0;       // the editor's client size, physical px
  float scale = 1.0f;            // the scale the editor was asked to draw at (physical px per world unit)
  // PB.5: the editor's OWN size in world units (its px / the display scale when it opened; a node without a size of its
  // own, Device::editorW / H, is this big). A zoom never changes it: an editor's answers to a scale change (resize
  // requests at another scale, or within kScaleAnswerSeconds of one) leave it; the picture is scaled to the node.
  ui::Vec2 world{0.0f, 0.0f};
  double scaledAt = 0.0;         // PB.5: when the editor was last asked for another scale
  bool scaleSupported = true, resizable = false, internalSize = false;
  uint32_t resizeSerial = 0;
  uint32_t askedW = 0, askedH = 0;  // PB.5: the size syncSize / resize last asked for (not asked again)
  // PB.6: the editor's size requests followed in the current second (at most kMaxFollowsPerSecond; a held one is
  // followed when the second is over), the grip's last ask (one per kAskInterval while dragging)
  double followFrom = 0.0, lastAskAt = 0.0;
  uint32_t follows = 0;
  bool followHeld = false;
  bool faultSeen = false;  // PB.6: its crash / hang was handled (checkFault)
  POINT home{0, 0};              // the host window's place off the desktop (its node not shown)
  double probeSince = 0.0;       // VP.6b: the capture of an editor not drawn yet started (0: no probe running)
  double glCheckUntil = 0.0;     // OpenGL children looked for until then (from the first capture, probeSeconds)
  double lastGlCheck = 0.0;
  bool glChild = false;          // VP.6c: a child with a pixel format was found (its frames come from the tap)
  std::unique_ptr<GlTap> tap;    // VP.6c: the OpenGL presents into the host's windows (null: the hooks are unavailable)
  bool drawn = false;            // a frame not one flat colour (or kLiveFrames frames) came from the editor
  // node
  bool shown = false, placed = false;
  ui::Rect placement{};
  std::unique_ptr<EditorCapture> capture;
  std::shared_ptr<std::atomic<bool>> arrived = std::make_shared<std::atomic<bool>>(false);
  double lastPrint = 0.0;
  std::shared_ptr<ui::TexturePool> pool;
  ui::TextureId tex = 0;
  uint32_t texW = 0, texH = 0;
  bool texShared = false;
  void* texHandle = nullptr;
  ui::Vec2 uv1{1.0f, 1.0f};
  bool havePicture = false;
  // input
  HWND dragTarget = nullptr, hoverTarget = nullptr, focusTarget = nullptr;
  uint32_t buttons = 0;  // MK_* held
  POINT lastClient{0, 0};
  ui::Vec2 lastAt{0.0f, 0.0f};  // the last event's point (world units)
  bool followed = false, focused = false;
  bool giveBackDue = false;  // KB.2b: the editor activated its host during a press: given back at the release
  ui::Cursor cursor = ui::Cursor::Arrow;
  // ---- BR.S ----
  bool opened = false;       // open() ran for it (hwnd: it opened; failed: it did not). Before: its plate, at nodeSize
  bool eager = false;        // the user asked for it just now (a command's add, setMode): opens without being shown
  uint32_t pumps = 0;        // pumps since the entry was made (an eager one not shown opens at the third)
  double openedAt = 0.0;     // when open() returned (timing)
  bool pictureTimed = false; // its first picture's time was taken
  bool wantCapture = false;  // shown, its session still to start (no window yet, or the capture device is not ready)
  bool captureLive = false;  // its session reported ready (the probe's clock runs from then)
  double captureSince = 0.0; // ... since when
  double hiddenAt = 0.0;     // its node left the screen with the session kept (0: shown, or no session)
  bool tapDevice = false;    // its OpenGL tap was started with the capture device (else: restarted when it arrives)
  bool tapWanted = false;    // its OpenGL tap is still to start (the hooks' modules were not loaded yet)
  std::shared_ptr<std::atomic<bool>> shownFlag = std::make_shared<std::atomic<bool>>(false);  // the arrival wakes only then
  float wantZoom = 0.0f;     // a zoom to ask the editor's scale for (0: none)
  double zoomAt = 0.0;       // ... settled since
  double lastFrameAt = 0.0;  // the last frame arrival passed on to the faces
  bool frameHeld = false;    // an arrival held back by the rate cap (passed on when due)
  double activeAt = 0.0;     // the last pointer event over it (the rate cap is off while it is used)
  uint32_t infoSerial = 0;   // the instance's paramInfoSerial the faces were told
  bool hoverDue = false;     // a hover move waits for the pump (the latest wins)
  views::PluginEditors::Pointer hover;
  RECT hoverRect{0, 0, 0, 0};  // the hover target's rect (the host's client px): inside it the target stands
  double hoverRectAt = 0.0;    // ... found when (0: not valid)
  bool flatHeld = false;       // a flat first frame is in the texture, not shown yet (kFlatShowSeconds)
};

// BR.S: what the faces told about a device (editor_host.h).
struct EditorHost::FaceState {
  bool shown = false, placed = false;
  ui::Rect placement{};
  std::map<const void*, std::shared_ptr<std::function<void()>>> listeners;
};

// BR.S: a closed editor's last frame (its texture stays in the pool it was drawn with).
struct EditorHost::Kept {
  std::shared_ptr<ui::TexturePool> pool;
  ui::TextureId tex = 0;
  ui::Vec2 uv1{1.0f, 1.0f};
};

// ---- the windows' procedure ------------------------------------------------------------------------------------------

struct HostWindowProc {
  static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
      gLiveWindows.fetch_add(1, std::memory_order_relaxed);
    }
    auto* e = reinterpret_cast<EditorHost::Entry*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    switch (msg) {
      case WM_NCDESTROY:
        gLiveWindows.fetch_sub(1, std::memory_order_relaxed);
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        break;
      case WM_ERASEBKGND: return 1;
      case WM_MOUSEACTIVATE:
        if (e != nullptr && e->mode == doc::PluginEditorMode::Node) return MA_NOACTIVATE;
        break;
      case WM_ACTIVATE:
        // PB.3: an editor activated its host (SetFocus on a child: at open, at show, on a click). Unless its node holds
        // the keys (KB.2: its keys button: the editor may take text natively), the activation goes back to the main window
        // (after this message, not from inside the activation). Leaving it for the main window by a click: that click
        // is a click (Config::clickThrough), not only the activation SDL would eat.
        if (e != nullptr && e->mode == doc::PluginEditorMode::Node && e->host->cfg_.mainWindow != nullptr) {
          if (LOWORD(wp) != WA_INACTIVE) {
            // KB.2b (user 2026-12-05: "i cant click on or interact with vsts"): not while a forwarded press is held —
            // a JUCE editor deactivated between its button down and up drops the click; the release gives it back.
            if (!e->focused && e->buttons != 0) e->giveBackDue = true;
            else if (!e->focused) PostMessageW(h, kMsgGiveBack, 0, 0);
          } else if (reinterpret_cast<HWND>(lp) == static_cast<HWND>(e->host->cfg_.mainWindow) && e->host->cfg_.clickThrough) {
            e->host->cfg_.clickThrough(true);
            PostMessageW(h, kMsgClickThroughEnd, 0, 0);
          }
        }
        break;
      case kMsgGiveBack:
        if (e != nullptr) e->giveBackDue = false;
        if (e != nullptr && !e->focused && e->buttons == 0 && GetActiveWindow() == h && e->host->cfg_.mainWindow != nullptr)
          SetActiveWindow(static_cast<HWND>(e->host->cfg_.mainWindow));
        return 0;
      case kMsgClickThroughEnd:
        if (e != nullptr && e->host->cfg_.clickThrough) e->host->cfg_.clickThrough(false);
        return 0;
      case WM_KEYDOWN:
      case WM_KEYUP:
      case WM_SYSKEYDOWN:
      case WM_SYSKEYUP:
        // A key the editor passed to its parent (not consumed): the app's (Q?-VP-l).
        if (e != nullptr && e->host->cfg_.appKey) {
          ui::KeyEvent k;
          k.down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
          k.repeat = k.down && (lp & (1 << 30)) != 0;
          k.key = keyOf(static_cast<uint32_t>(wp));
          k.mods = modsNow();
          // PB.6 (the 2026-12-05 freeze): the app handles it, never the editor again. JUCE posts every key it does not
          // consume to its parent; while the node held the keys the app sent it straight back (EditorHost::key), the
          // editor posted it again, and the message queue never emptied: the UI stopped, "Responding", unclosable.
          if (k.key != ui::key::kUnknown) {
            // It waits for the pump, always (BR22.R): the app's handling may close this very editor (Delete, the undo of
            // adding the plugin), and `e` with it, inside this procedure; and a key SENT by the plugin's own window
            // procedure (from a call into the editor, BR.S finding 23, or from a message the loop dispatched to it)
            // would shut the plugin down under its own stack.
            e->host->queuedKeys_.push_back(k);
            if (e->host->cfg_.wake) e->host->cfg_.wake();
          }
          return 0;
        }
        break;
      case WM_CLOSE:
        if (e != nullptr && e->mode == doc::PluginEditorMode::Window) {  // the user closed it: Editor Off
          e->host->saveWindowPlace(e->device, *e);
          e->host->store_.view().pluginEditors[e->device].mode = doc::PluginEditorMode::Off;
          e->host->modesDirty_ = true;
          if (e->host->cfg_.wake) e->host->cfg_.wake();
          ShowWindow(h, SW_HIDE);
          return 0;
        }
        break;
      case WM_EXITSIZEMOVE:
        if (e != nullptr && e->mode == doc::PluginEditorMode::Window) e->host->saveWindowPlace(e->device, *e);
        break;
      case WM_SIZE:
        // The user resized a Window editor: the editor follows (its constraints win; the window then takes its size).
        if (e != nullptr && e->mode == doc::PluginEditorMode::Window && !e->internalSize && wp == SIZE_RESTORED && e->inst && e->resizable &&
            !plugins::PluginInstance::inEditorCall()) {  // (PB.6: not from inside the plugin's own call)
          const uint32_t w = LOWORD(lp), ht = HIWORD(lp);
          if (w != e->pw || ht != e->ph) {
            const plugins::EditorSize got = e->inst->setEditorSize(w, ht);
            if (e->host->checkFault(*e)) return 0;
            if (got.width != 0) e->host->applyResize(e->device, *e, got.width, got.height, true);
          }
        }
        break;
      default: break;
    }
    return DefWindowProcW(h, msg, wp, lp);
  }
};

namespace {

void registerClasses() {
  if (gClassesRegistered) return;
  WNDCLASSW wc{};
  wc.lpfnWndProc = HostWindowProc::proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  wc.lpszClassName = kHostClass;
  RegisterClassW(&wc);
  WNDCLASSW ww = wc;
  ww.lpszClassName = kWindowClass;
  ww.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
  RegisterClassW(&ww);
  gClassesRegistered = true;
}

std::wstring wide(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

}  // namespace

// ---- the host ------------------------------------------------------------------------------------------------------

EditorHost::EditorHost(doc::DocumentStore& store, PluginPool& pool, Config c) : store_(store), pool_(pool), cfg_(std::move(c)) {
  registerClasses();
  gHosts.push_back(this);
  winEventHook_ = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, reinterpret_cast<WINEVENTPROC>(&EditorHost::winEvent),
                                  GetCurrentProcessId(), GetCurrentThreadId(), WINEVENT_OUTOFCONTEXT);
  // PB.3: real mouse input captured by a node editor goes to the main window (getMessageHook). This thread only.
  if (cfg_.mainWindow != nullptr)
    msgHook_ = SetWindowsHookExW(WH_GETMESSAGE, reinterpret_cast<HOOKPROC>(&EditorHost::getMessageHook), nullptr, GetCurrentThreadId());
  storeSub_ = store_.subscribe([this](const doc::StoreEvent& ev) {
    // PB.4: plugin devices a command added (not an undo / redo, not a load: those keep the modes they have).
    // BR.S: their mode is set HERE, before their instance exists and before the views lay out for this change: the
    // block's first frame is the editor's plate (Window: the plugin's flag), not the plugin face one frame and the
    // editor the next. A plugin known to have no editor (Config::editorHint) keeps Off; one that turns out to have
    // none when it is asked (open) goes back to Off.
    if (cfg_.openAdded && ev.kind == doc::StoreEventKind::Dispatch && ev.after != nullptr)
      for (const doc::DeviceId id : ev.changes.devices) {
        const doc::Device* now = doc::findDevice(*ev.after, id).device;
        if (now == nullptr || !doc::isPluginDevice(*now) || now->plugin == nullptr) continue;
        if (ev.before != nullptr && doc::findDevice(*ev.before, id).device != nullptr) continue;
        if (store_.view().editorMode(id.value) != doc::PluginEditorMode::Off) continue;
        // BIGSET-1: switched off (an imported set's): it is not created for its editor unless that is asked for.
        if (const doc::DeviceLoc at = doc::findDevice(*ev.after, id); pluginSwitchedOff(*at.track, *at.device)) continue;
        const std::string key = now->plugin->format + ":" + now->plugin->uid;
        if (cfg_.editorHint)
          if (const std::optional<bool> has = cfg_.editorHint(key); has && !*has) continue;
        store_.view().pluginEditors[id.value].mode =
            cfg_.windowOnly && cfg_.windowOnly(key) ? doc::PluginEditorMode::Window : doc::PluginEditorMode::Node;
        if (std::find(added_.begin(), added_.end(), id.value) == added_.end()) added_.push_back(id.value);
        if (std::find(eager_.begin(), eager_.end(), id.value) == eager_.end()) eager_.push_back(id.value);
      }
    if (ev.kind == doc::StoreEventKind::Reset) {
      added_.clear();
      eager_.clear();
      while (!kept_.empty()) dropKept(kept_.begin()->first);  // (device ids restart per project)
      hasEditorOf_.clear();
    }
    modesDirty_ = true;
    if (cfg_.wake) cfg_.wake();
  });
  pool_.setBeforeShutdown([this](doc::DeviceId d) {
    if (auto it = entries_.find(d.value); it != entries_.end()) {
      close(d.value, *it->second);
      entries_.erase(it);
      modesDirty_ = true;  // a new instance (an undo) opens its editor again
    }
    dropKept(d.value);
    hasEditorOf_.erase(d.value);
  });
  if (pool_.size() > 0) warmDevice();  // BR.S: plugins exist already: the capture device is on its way
}

EditorHost::~EditorHost() {
  pool_.setBeforeShutdown({});
  store_.unsubscribe(static_cast<doc::ListenerId>(storeSub_));
  for (auto& [id, e] : entries_) close(id, *e);
  entries_.clear();
  while (!kept_.empty()) dropKept(kept_.begin()->first);
  if (warm_.valid()) (void)warm_.get();  // (its thread ends before the host)
  if (winEventHook_ != nullptr) UnhookWinEvent(static_cast<HWINEVENTHOOK>(winEventHook_));
  if (msgHook_ != nullptr) UnhookWindowsHookEx(static_cast<HHOOK>(msgHook_));
  std::erase(gHosts, this);
  GlTap::collect();
  if (gHosts.empty()) GlTap::shutdown();  // VP.6c: no hooks left behind the last host
}

uint32_t EditorHost::liveWindows() noexcept { return gLiveWindows.load(std::memory_order_relaxed); }

plugins::PluginInstance* EditorHost::instanceOf(doc::DeviceId d) const {
  plugins::HostedPlugin* h = pool_.find(d);
  return h != nullptr ? h->instance() : nullptr;
}

// BR.S (audit findings 7, 21): the faces ask at every paint. The answer is kept per device and instance; where the scan
// knows it (Config::editorHint) the plugin is not asked at all before its editor opens (asking is VST3's createView:
// the whole editor in some plugins, seconds in Pigments — it used to run at the first paint of every plugin block).
bool EditorHost::hasEditor(doc::DeviceId d) {
  plugins::PluginInstance* inst = instanceOf(d);
  if (inst == nullptr && pool_.asleep(d))  // BIGSET-1: opening it creates the plugin (setMode); unknown: it may have one
    return !cfg_.editorHint || cfg_.editorHint(keyOf(d)).value_or(true);
  if (inst == nullptr || inst->editorFault() != plugins::PluginInstance::EditorFault::None) return false;
  if (const auto it = hasEditorOf_.find(d.value); it != hasEditorOf_.end() && it->second.first == inst) return it->second.second;
  bool has = false;
  std::optional<bool> hint;
  if (cfg_.editorHint && !inst->editorOpen()) hint = cfg_.editorHint(keyOf(d));
  if (hint) has = *hint;
  else has = inst->hasEditor();
  hasEditorOf_[d.value] = {inst, has};
  return has;
}

bool EditorHost::asleep(doc::DeviceId d) { return pool_.asleep(d); }

bool EditorHost::loading(doc::DeviceId d) {
  if (!pool_.pending(d)) return false;
  pool_.placeholderShown(d);  // (its plate is being painted: the pool creates the plugin at its next pump)
  return true;
}

std::string EditorHost::paramText(doc::DeviceId d, uint32_t param, double normalised) {
  plugins::PluginInstance* inst = instanceOf(d);
  return inst != nullptr ? inst->paramText(param, normalised) : std::string();
}

std::string EditorHost::paramName(doc::DeviceId d, uint32_t param) {
  plugins::PluginInstance* inst = instanceOf(d);
  return inst != nullptr ? inst->paramName(param) : std::string();
}

uint32_t EditorHost::paramInfoSerial(doc::DeviceId d) {
  plugins::PluginInstance* inst = instanceOf(d);
  return inst != nullptr ? inst->paramInfoSerial() : 0u;
}

void EditorHost::setDisplayScale(float scale) {
  scale = std::max(0.5f, scale);
  if (std::fabs(scale - cfg_.displayScale) < 0.001f) return;
  cfg_.displayScale = scale;
  lastWorld_.clear();  // (sizes measured at the old scale)
  // The open node editors' scale follows at the next settled zoom; asked now for the one they were last given.
  for (auto& [id, e] : entries_)
    if (e->mode == doc::PluginEditorMode::Node && e->hwnd != nullptr && lastZoom_ > 0.0f) {
      e->wantZoom = lastZoom_;
      e->zoomAt = nowSeconds();
    }
  if (cfg_.wake) cfg_.wake();
}

std::string EditorHost::keyOf(doc::DeviceId d) const {
  const doc::Snapshot& s = store_.current();
  const doc::Device* dev = s ? doc::findDevice(*s, d).device : nullptr;
  return dev != nullptr && dev->plugin != nullptr ? dev->plugin->format + ":" + dev->plugin->uid : std::string();
}

bool EditorHost::windowOnly(doc::DeviceId d) {
  if (!cfg_.windowOnly) return false;
  const std::string k = keyOf(d);
  return !k.empty() && cfg_.windowOnly(k);
}

void EditorHost::setWindowOnly(doc::DeviceId d, bool on) {
  const std::string k = keyOf(d);
  if (k.empty() || !cfg_.setWindowOnly) return;
  cfg_.setWindowOnly(k, on);
  if (on && store_.view().editorMode(d.value) == doc::PluginEditorMode::Node) setMode(d, doc::PluginEditorMode::Window);
}

void EditorHost::setMode(doc::DeviceId d, doc::PluginEditorMode m) {
  if (m == doc::PluginEditorMode::Node && windowOnly(d)) m = doc::PluginEditorMode::Window;  // the plugin's flag
  std::erase(added_, d.value);  // (a mode of its own: not opened as a new device)
  if (m != doc::PluginEditorMode::Off && store_.current() != nullptr) pool_.need(d, *store_.current());  // BIGSET-1
  // BR.S: asked for now: it opens without waiting for its node to come on screen.
  if (m != doc::PluginEditorMode::Off && std::find(eager_.begin(), eager_.end(), d.value) == eager_.end()) eager_.push_back(d.value);
  // PB.4: its Window already open: to the front.
  if (m == doc::PluginEditorMode::Window)
    if (const auto it = entries_.find(d.value); it != entries_.end() && it->second->mode == m && it->second->hwnd != nullptr &&
                                                store_.view().editorMode(d.value) == m) {
      const HWND w = it->second->hwnd;
      if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
      SetWindowPos(w, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
      SetForegroundWindow(w);
      return;
    }
  auto& all = store_.view().pluginEditors;
  doc::PluginEditorView v = all.count(d.value) != 0 ? all[d.value] : doc::PluginEditorView{};
  v.mode = m;
  if (v.empty()) all.erase(d.value);
  else all[d.value] = v;
  modesDirty_ = true;
  update(false);  // (called from the views: keys that wait are the loop's pump's, never handled under a face's event)
}

void EditorHost::notifyLayout() {
  // (copied: a listener may unregister itself)
  std::vector<std::function<void()>> fns;
  for (const auto& [k, fn] : layoutListeners_) fns.push_back(fn);
  for (const auto& fn : fns)
    if (fn) fn();
}

void EditorHost::setLayoutListener(const void* key, std::function<void()> fn) {
  if (fn) layoutListeners_[key] = std::move(fn);
  else layoutListeners_.erase(key);
}

static POINT restOf(const EditorHost::Entry& e, void* mainWindow);

// The entries follow the view state's modes. BR.S: an entry is made for every device whose editor is wanted and whose
// plugin exists or is being created (PluginPool::pending); it OPENS later, at a pump (openDue). Until then its node is
// the editor's plate at nodeSize.
void EditorHost::applyModes() {
  modesDirty_ = false;
  {  // (devices that went: nothing of them is kept waiting)
    const doc::Snapshot& cur = store_.current();
    const auto gone = [&](uint32_t id) { return cur == nullptr || doc::findDevice(*cur, doc::DeviceId{id}).device == nullptr; };
    std::erase_if(added_, gone);
    std::erase_if(eager_, gone);
  }
  const doc::ViewState& v = store_.view();
  bool layout = false;
  for (auto it = entries_.begin(); it != entries_.end();) {
    Entry& e = *it->second;
    const doc::DeviceId d{it->first};
    const doc::PluginEditorMode want = v.editorMode(it->first);
    plugins::PluginInstance* inst = instanceOf(d);
    // Kept: the same mode and instance — or still waiting for its instance (being created, or just arrived).
    const bool waiting = e.inst == nullptr && !e.opened && (inst != nullptr || pool_.pending(d));
    if (want == e.mode && ((inst == e.inst && inst != nullptr) || waiting)) {
      ++it;
      continue;
    }
    layout = true;  // (PB.5: a Window closing too: the plugin face's button says "Open editor" again)
    close(it->first, e, want != doc::PluginEditorMode::Off || e.mode == doc::PluginEditorMode::Node);
    it = entries_.erase(it);
  }
  for (auto& [id, pev] : store_.view().pluginEditors) {
    if (pev.mode == doc::PluginEditorMode::Off || entries_.count(id) != 0) continue;
    const doc::DeviceId d{id};
    plugins::PluginInstance* inst = instanceOf(d);
    if (inst == nullptr && !pool_.pending(d)) continue;  // (a missing plugin, not a plugin: its plugin face)
    // (audit finding 1: only now the flag, so a missing plugin saved in Node mode asks nothing at every store event)
    if (pev.mode == doc::PluginEditorMode::Node && windowOnly(d)) pev.mode = doc::PluginEditorMode::Window;  // (a saved project)
    auto e = std::make_unique<Entry>();
    e->device = id;
    e->host = this;
    e->inst = inst;
    e->mode = pev.mode;
    e->eager = std::erase(eager_, id) != 0;
    if (const auto f = faces_.find(id); f != faces_.end()) {  // (its face is there already: the plate of a new device)
      e->shown = front_ && pev.mode == doc::PluginEditorMode::Node && f->second->shown;
      e->placed = f->second->placed;
      e->placement = f->second->placement;
    }
    warmDevice();
    layout = true;  // (a Window opening: the face's button says "Show editor window")
    entries_.emplace(id, std::move(e));
  }
  for (auto& [id, e] : entries_) syncSize(id, *e);  // PB.5: the node's size changed (set, undone, redone)
  if (layout) notifyLayout();
  if (cfg_.wake) cfg_.wake();  // (the entries to open: openDue at the next pump)
}

// BR.S: the entries due to open — a Window at once, a node when it is on screen (its face told setShown) or, asked for
// by the user just now and not on screen, at the third pump after it was asked — ONE per pump: the UI paints between
// two editors (a project with ten node editors used to open all ten, visible or not, in one pump at load).
// IS.9: a node nobody asked for just now waits while a canvas zooms, and the views lay out once, with the last of them: a layout of a large project
// is a frame or ten of its own. (Not at all when no block is another: the size was known.)
EditorHost::Entry* EditorHost::nextDue(uint32_t& id) {
  for (auto& [k, ep] : entries_) {
    Entry& e = *ep;
    if (e.opened || e.failed) continue;
    if (e.inst == nullptr) {
      e.inst = instanceOf(doc::DeviceId{k});
      if (e.inst == nullptr) continue;  // (its plugin is still being created)
    }
    if (e.mode != doc::PluginEditorMode::Window && !(e.shown && (e.eager || moving_.empty())) && !(e.eager && e.pumps >= 2)) continue;
    id = k;
    return &e;
  }
  return nullptr;
}

void EditorHost::openDue() {
  if (!front_) return;  // TB.5
  uint32_t id = 0;
  bool still = moving_.empty();
  if (Entry* const due = nextDue(id)) {
    Entry& e = *due;
    still = true;  // (opened in the middle of a zoom: the user asked for it, and sees its block at once)
    const std::optional<ui::Vec2> was = nodeSize(doc::DeviceId{id});
    const double t0 = nowSeconds();
    {
      const Lap lap("open (the UI thread's time)");
      open(id, e, e.mode);
    }
    e.opened = true;
    stats_.lastOpenMs = (nowSeconds() - t0) * 1e3;
    if (timingOn() && e.inst != nullptr)
      std::fprintf(stderr, "pqdaw: plugin timing: %s: editor %.1f ms\n", e.inst->descriptor().name.c_str(), stats_.lastOpenMs);
    if (e.hwnd != nullptr) ++stats_.editorsOpened;
    std::erase(added_, id);
    // Its size is known now, or it has none (the plugin face). A size of the user's is the block's whatever the editor's is.
    const std::optional<ui::Vec2> is = nodeSize(doc::DeviceId{id});
    const ui::Vec2 own = userSize(id);
    const bool same = was && is && ((own.x > 0.0f && own.y > 0.0f) || (was->x == is->x && was->y == is->y));
    layoutDue_ = layoutDue_ || e.mode == doc::PluginEditorMode::Window || !same;
    if (cfg_.wake) cfg_.wake();
    if (nextDue(id) != nullptr) return;  // (at the next pump)
  }
  if (!layoutDue_ || !still) return;
  layoutDue_ = false;
  ++stats_.openLayouts;
  notifyLayout();
}

void EditorHost::open(uint32_t device, Entry& e, doc::PluginEditorMode m) {
  e.mode = m;
  const auto noEditor = [&] {
    e.failed = true;
    hasEditorOf_[device] = {e.inst, false};
    // PB.4 / BR.S: a new device whose mode was set before its plugin could be asked: Off again (its plugin face).
    if (std::find(added_.begin(), added_.end(), device) != added_.end()) {
      store_.view().pluginEditors[device].mode = doc::PluginEditorMode::Off;
      modesDirty_ = true;
    }
  };
  {
    const Lap lap("  hasEditor");
    // (Not asked again where hasEditor() above knows it, from the plugin or the scan: for a VST3 the question makes the
    // whole editor and throws it away, right before it is made again.)
    if (!hasEditor(doc::DeviceId{device})) return noEditor();
  }
  hasEditorOf_[device] = {e.inst, true};
  const float ds = std::max(0.5f, cfg_.displayScale);
  HINSTANCE hi = GetModuleHandleW(nullptr);
  if (m == doc::PluginEditorMode::Node) {
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    e.home = {vx - 4400 * static_cast<int>(1 + slotCounter_++ % 6), vy + 16};
    // BR.S: shown already (the usual case: it opens because its face is on screen): made at its rest on the monitor,
    // so the editor paints as soon as it is attached (off the desktop a JUCE editor waits for a vertical blank that
    // never comes: its first paint used to wait for the move at the face's first paint).
    e.pw = e.ph = 64;
    const POINT at = restOf(e, cfg_.mainWindow);
    // (PB.3: topmost: under the cursor while a press is followed and hit-testable in a HitScope, it must be the window
    // WindowFromPoint finds there, above the main window; invisible and click-through otherwise)
    e.hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOPMOST, kHostClass,
                             L"pqdaw editor host",
                             WS_POPUP | WS_CLIPCHILDREN, at.x, at.y, 64, 64, nullptr, nullptr, hi, &e);
    if (e.hwnd == nullptr) {
      e.failed = true;
      return;
    }
    // Invisible (alpha 1 of 255: PB.3, so WindowFromPoint finds it inside a HitScope), still captured (editor_capture.h)
    SetLayeredWindowAttributes(e.hwnd, 0, 1, LWA_ALPHA);
    ShowWindow(e.hwnd, SW_SHOWNOACTIVATE);
    {
      const Lap lap("  OpenGL tap");
      startTap(e);  // VP.6c: before the editor opens (an editor drawing on demand may present only once)
    }
    // BR.S: the session starts (on its own thread) while the editor attaches, not at the face's first paint after it.
    if (e.shown) startCapture(e);
  } else {
    const doc::ViewState& v = store_.view();
    const auto it = v.pluginEditors.find(device);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (it != v.pluginEditors.end() && it->second.placed) {
      x = it->second.x;
      y = it->second.y;
    } else if (cfg_.mainWindow != nullptr) {
      RECT mr{};
      GetWindowRect(static_cast<HWND>(cfg_.mainWindow), &mr);
      x = mr.left + 80;
      y = mr.top + 80;
    }
    std::string title = "Plugin";
    if (const doc::Snapshot& s = store_.current())
      if (const doc::Device* d = doc::findDevice(*s, doc::DeviceId{device}).device) {
        title = !d->name.empty() ? d->name : d->plugin ? d->plugin->name : title;
      }
    e.hwnd = CreateWindowExW(0, kWindowClass, wide(title).c_str(), WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                             x, y, 320, 240, static_cast<HWND>(cfg_.mainWindow), nullptr, hi, &e);
    if (e.hwnd == nullptr) {
      e.failed = true;
      return;
    }
  }
  {
    const Lap lapOpen("  openEditor (the plugin's createView + attached)");
    if (Status s = e.inst->openEditor(e.hwnd); !s) {
      std::fprintf(stderr, "pqdaw: the plugin editor did not open: %s\n", s.error().message.c_str());
      e.failed = true;
      stopCapture(e);
      if (checkFault(e)) return;  // PB.6: it crashed or hung opening (its windows are abandoned, not destroyed)
      e.tap.reset();
      DestroyWindow(e.hwnd);
      e.hwnd = nullptr;
      e.failed = true;
      if (!e.inst->hasEditor()) noEditor();  // (the scan was wrong of it)
      return;
    }
  }
  const Lap lapSize("  scale + size");
  // BR.S (audit finding 8): the scale it opens at. The display's, where its own size is measured — unless this plugin's
  // editor was open before in this session (its own size is known) and the canvas's settled zoom wants another: then
  // that one at once, instead of opening at the display's and laying the whole editor out again right after.
  const std::string key = keyOf(doc::DeviceId{device});
  const auto known = lastWorld_.find(key);
  float s = ds;
  if (m == doc::PluginEditorMode::Node && lastZoom_ > 0.0f && known != lastWorld_.end()) s = scaleFor(lastZoom_);
  e.scaleSupported = e.inst->setEditorScale(s);
  if (!e.scaleSupported) s = ds;
  e.scale = s;
  e.resizable = e.inst->editorCanResize();
  e.resizeSerial = e.inst->requests().guiResizeSerial();
  plugins::EditorSize sz = e.inst->editorSize();
  if (checkFault(e)) return;
  if (sz.width == 0 || sz.height == 0) sz = {400, 300};
  e.world = {static_cast<float>(sz.width) / s, static_cast<float>(sz.height) / s};
  if (std::fabs(s - ds) > 0.01f) {
    e.scaledAt = nowSeconds();  // (its answers to the scale are not its own size: applyResize)
    // Its own size is the one known (measured at the display's scale); a resizable editor is given the px that go
    // with the scale, as after a zoom (applyZoom: CLAP's set_scale leaves the size to the host).
    e.world = known->second;
    if (e.resizable) {
      const plugins::EditorSize got = e.inst->setEditorSize(static_cast<uint32_t>(std::lround(e.world.x * s)),
                                                            static_cast<uint32_t>(std::lround(e.world.y * s)));
      if (checkFault(e)) return;
      e.resizeSerial = e.inst->requests().guiResizeSerial();
      if (got.width != 0 && got.height != 0) sz = got;
    }
  } else if (!key.empty()) {
    ui::Vec2& usual = lastWorld_[key];
    if (usual.x != e.world.x || usual.y != e.world.y)  // IS.9: … the size of the plates of this plugin's other nodes, too
      layoutDue_ = layoutDue_ || std::any_of(entries_.begin(), entries_.end(), [&](const auto& x) {
        return x.first != device && !x.second->opened && x.second->mode == doc::PluginEditorMode::Node && keyOf(doc::DeviceId{x.first}) == key;
      });
    usual = e.world;
    if (cfg_.sizeMeasured) cfg_.sizeMeasured(key, e.world);
  }
  if (m == doc::PluginEditorMode::Window && e.resizable)
    SetWindowLongPtrW(e.hwnd, GWL_STYLE, GetWindowLongPtrW(e.hwnd, GWL_STYLE) | WS_THICKFRAME | WS_MAXIMIZEBOX);
  applyResize(device, e, sz.width, sz.height, false);
  if (m == doc::PluginEditorMode::Node) syncSize(device, e);  // PB.5: a resizable editor takes the node's size
  if (m == doc::PluginEditorMode::Window) ShowWindow(e.hwnd, SW_SHOW);
  e.infoSerial = e.inst->paramInfoSerial();
  e.openedAt = nowSeconds();
  // Opened at the display's scale (its size was to be measured) under a zoom that wants another: asked like after a
  // zoom — once its first picture is there and the zoom stood (the face told the zoom before this editor was open).
  if (m == doc::PluginEditorMode::Node && e.scaleSupported && lastZoom_ > 0.0f && std::fabs(scaleFor(lastZoom_) - e.scale) >= 0.01f) {
    e.wantZoom = lastZoom_;
    e.zoomAt = e.openedAt;
  }
}

// PB.5: the node's size of its own (Device::editorW / H; none: 0 x 0).
ui::Vec2 EditorHost::userSize(uint32_t device) const {
  const doc::Snapshot& s = store_.current();
  const doc::Device* d = s ? doc::findDevice(*s, doc::DeviceId{device}).device : nullptr;
  return d != nullptr ? ui::Vec2{d->editorW, d->editorH} : ui::Vec2{0.0f, 0.0f};
}

// PB.5: a resizable node editor is asked for its node's size (at its scale) when the node has one that differs from the
// editor's (opened, the size set, undone or redone); its constraints win (the picture is scaled to the node). Others: the
// picture is scaled.
void EditorHost::syncSize(uint32_t device, Entry& e) {
  if (e.mode != doc::PluginEditorMode::Node || !e.resizable || e.inst == nullptr || e.hwnd == nullptr) return;
  const ui::Vec2 u = userSize(device);
  if (u.x <= 0.0f || u.y <= 0.0f) return;
  const uint32_t w = static_cast<uint32_t>(std::lround(u.x * e.scale)), h = static_cast<uint32_t>(std::lround(u.y * e.scale));
  if ((w == e.pw && h == e.ph) || (w == e.askedW && h == e.askedH)) return;
  e.askedW = w;
  e.askedH = h;
  const plugins::EditorSize got = e.inst->setEditorSize(w, h);
  if (checkFault(e)) return;
  e.resizeSerial = e.inst->requests().guiResizeSerial();
  if (got.width != 0) applyResize(device, e, got.width, got.height, false);
}

void EditorHost::close(uint32_t device, Entry& e, bool keepFrame) {
  stopCapture(e);
  // BR.S (audit finding 14): its last picture stays for the node it comes back to (Window -> Node, Off -> Node: shown
  // dimmed until the reopened editor's first frame), instead of a blank "Opening editor…" plate.
  if (keepFrame && e.mode == doc::PluginEditorMode::Node && e.havePicture && e.tex != 0 && e.pool && e.pool->attached()) {
    dropKept(device);
    auto k = std::make_unique<Kept>();
    k->pool = e.pool;
    k->tex = e.tex;
    k->uv1 = e.uv1;
    kept_[device] = std::move(k);
    e.tex = 0;
  }
  dropTexture(e);
  if (e.inst != nullptr && e.inst->editorOpen()) e.inst->closeEditor();
  if (e.inst != nullptr && e.inst->editorFault() != plugins::PluginInstance::EditorFault::None) abandonWindows(e);  // PB.6
  if (e.hwnd != nullptr) {
    const HWND f = GetFocus();
    if (inTree(e.hwnd, f) && cfg_.mainWindow != nullptr) SetFocus(static_cast<HWND>(cfg_.mainWindow));
    DestroyWindow(e.hwnd);
    e.hwnd = nullptr;
  }
  // VP.6c: the tap ends after the editor (its context's deletion frees our objects in it). BR.S: the hooks stay until
  // the last host goes (~EditorHost): installing and removing them suspends every thread of the process, the audio
  // threads too (measured: 60 ms idle, up to 3 s under load), and that used to happen at every open and close of a
  // single node editor.
  e.tap.reset();
}

void EditorHost::dropKept(uint32_t device) {
  const auto it = kept_.find(device);
  if (it == kept_.end()) return;
  if (it->second->tex != 0 && it->second->pool && it->second->pool->attached()) it->second->pool->destroy(it->second->tex);
  kept_.erase(it);
}

// PB.6: an editor that crashed or hung (PluginInstance's guard abandoned it) is detached: its windows never run the
// plugin's code again (every child's procedure becomes DefWindowProc), the host is hidden and kept (destroying it would
// send the plugin's windows WM_DESTROY), its mode becomes Off (the block shows the plugin face, without "Open editor":
// hasEditor is false now) and the status line says what happened. The plugin keeps processing.
bool EditorHost::checkFault(Entry& e) {
  if (e.inst == nullptr || e.inst->editorFault() == plugins::PluginInstance::EditorFault::None) return false;
  if (e.faultSeen) return true;
  e.faultSeen = true;
  ++stats_.editorsFaulted;
  abandonWindows(e);
  e.failed = true;
  store_.view().pluginEditors[e.device].mode = doc::PluginEditorMode::Off;
  modesDirty_ = true;
  if (cfg_.status) cfg_.status(e.inst->editorFaultText());
  if (cfg_.wake) cfg_.wake();
  notifyLayout();
  return true;
}

void EditorHost::abandonWindows(Entry& e) {
  stopCapture(e);
  dropTexture(e);
  if (e.tap) (void)e.tap.release();  // (its hooks sit in the plugin's GL context: left alone)
  if (e.hwnd == nullptr) return;
  const HWND f = GetFocus();
  if (inTree(e.hwnd, f) && cfg_.mainWindow != nullptr) SetFocus(static_cast<HWND>(cfg_.mainWindow));
  if (GetCapture() != nullptr && inTree(e.hwnd, GetCapture())) ReleaseCapture();
  EnumChildWindows(
      e.hwnd,
      [](HWND c, LPARAM) -> BOOL {
        SetWindowLongPtrW(c, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&DefWindowProcW));
        return TRUE;
      },
      0);
  ShowWindow(e.hwnd, SW_HIDE);
  // (the entry goes; the window stays, ours no more: not counted in liveWindows, never back in our procedure)
  SetWindowLongPtrW(e.hwnd, GWLP_USERDATA, 0);
  SetWindowLongPtrW(e.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&DefWindowProcW));
  gLiveWindows.fetch_sub(1, std::memory_order_relaxed);
  abandoned_.push_back(e.hwnd);
  e.hwnd = nullptr;
  e.dragTarget = e.hoverTarget = e.focusTarget = nullptr;
  e.buttons = 0;
  e.followed = false;
}

void EditorHost::send(Entry& e, void* target, uint32_t msg, uintptr_t wp, intptr_t lp) {
  if (e.inst == nullptr || e.hwnd == nullptr || target == nullptr) return;
  (void)e.inst->sendToEditor(target, msg, wp, lp);
  (void)checkFault(e);
}

void EditorHost::startTap(Entry& e) {
  e.tap.reset();
  e.tapWanted = false;
  if (e.hwnd == nullptr) return;
  // BR.S: the hooks' modules are loaded on the capture device's thread (GlTap::prepare, before the device). Not done
  // yet (the first editor right after the first plugin): the tap starts when it is (takeWarm) and the editor's
  // windows are invalidated then — an open never waits for the loader's lock (measured: 0.2 – 13 s behind the GPU
  // driver's modules).
  // The same while that thread still creates the device: installing the hooks suspends every thread, and one inside
  // the GPU driver's kernel calls is only suspended when it leaves them (measured: installs of 3 – 5 s then, 1 ms else).
  if (warm_.valid() && !deviceReady()) {
    e.tapWanted = true;
    return;
  }
  std::shared_ptr<std::atomic<bool>> flag = e.arrived;
  std::function<void()> wake = cfg_.wake;
  // BR.S: with the capture device if it exists by now (never waited for: without it the tap reads back, and is started
  // again with the device when that arrives: takeWarm).
  e.tapDevice = deviceReady();
  auto t = GlTap::start(e.hwnd, e.tapDevice ? device_->d3d11() : nullptr, [flag, wake] {
    flag->store(true, std::memory_order_release);
    if (wake) wake();
  });
  if (!t) {
    std::fprintf(stderr, "pqdaw: OpenGL editors cannot be captured: %s\n", t.error().message.c_str());
    return;
  }
  e.tap = std::move(*t);
  e.tap->setGpu(cfg_.gpuPath);
  e.tap->setActive(e.capture != nullptr && e.shown);
  if (e.capture) e.capture->setOverlay(e.tap.get());
}

void EditorHost::setGpuPath(bool on) noexcept {
  cfg_.gpuPath = on;
  for (auto& [id, e] : entries_)
    if (e->tap) e->tap->setGpu(on);
}

std::optional<GlTap::Stats> EditorHost::glStats(doc::DeviceId d) const {
  const auto it = entries_.find(d.value);
  if (it == entries_.end() || !it->second->tap) return std::nullopt;
  return it->second->tap->stats();
}

void EditorHost::applyResize(uint32_t /*device*/, Entry& e, uint32_t w, uint32_t h, bool fromEditor) {
  if (w == 0 || h == 0 || e.hwnd == nullptr) return;
  if (w != e.pw || h != e.ph) {
    e.pw = w;
    e.ph = h;
    e.hoverRectAt = 0.0;
    e.internalSize = true;
    if (e.mode == doc::PluginEditorMode::Window) {
      RECT r{0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
      AdjustWindowRectEx(&r, static_cast<DWORD>(GetWindowLongPtrW(e.hwnd, GWL_STYLE)), FALSE, 0);
      SetWindowPos(e.hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
      SetWindowPos(e.hwnd, nullptr, 0, 0, static_cast<int>(w), static_cast<int>(h), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      if (!e.followed) placeHost(e, false);  // (its rest depends on its width)
    }
    e.internalSize = false;
  }
  if (!fromEditor) return;
  // The editor's own size change (a request, its window resized): its own size follows -- not an answer to a scale
  // change (PB.5: at another scale than the display's, or just after one; JUCE answers a content scale with sizes of
  // its own, and the node then changed its size with the zoom).
  const float ds = std::max(0.5f, cfg_.displayScale);
  if (e.mode == doc::PluginEditorMode::Node && (std::fabs(e.scale - ds) > 0.01f || nowSeconds() - e.scaledAt < kScaleAnswerSeconds)) return;
  const ui::Vec2 nw{static_cast<float>(w) / e.scale, static_cast<float>(h) / e.scale};
  if (std::fabs(nw.x - e.world.x) > 1.0f || std::fabs(nw.y - e.world.y) > 1.0f) {
    e.world = nw;
    if (e.mode == doc::PluginEditorMode::Node) notifyLayout();
  }
}

void EditorHost::saveWindowPlace(uint32_t device, Entry& e) {
  if (e.hwnd == nullptr || IsIconic(e.hwnd)) return;
  RECT r{};
  GetWindowRect(e.hwnd, &r);
  doc::PluginEditorView& v = store_.view().pluginEditors[device];
  v.placed = true;
  v.x = std::clamp<int32_t>(r.left, -doc::kMaxEditorWindowCoord, doc::kMaxEditorWindowCoord);
  v.y = std::clamp<int32_t>(r.top, -doc::kMaxEditorWindowCoord, doc::kMaxEditorWindowCoord);
}

void EditorHost::pump() { update(true); }

void EditorHost::update(bool keysToo) {
  // PB.6: not from inside a call into a plugin's editor (its own message loop dispatching ours): later.
  if (plugins::PluginInstance::inEditorCall()) {
    if (cfg_.wake) cfg_.wake();
    return;
  }
  for (auto& [id, ep] : entries_) {
    (void)checkFault(*ep);  // (a fault in a call made from elsewhere)
    ++ep->pumps;
  }
  if (warm_.valid() && warm_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) takeWarm();
  if (modesDirty_) applyModes();
  // Keys the editors passed back (HostWindowProc), handled now that no window procedure and no plugin is on the stack.
  if (keysToo && !queuedKeys_.empty() && cfg_.appKey) {
    std::vector<ui::KeyEvent> keys;
    keys.swap(queuedKeys_);
    ++keyEcho_;
    for (const ui::KeyEvent& k : keys) cfg_.appKey(k);
    --keyEcho_;
    if (modesDirty_) applyModes();
  }
  openDue();
  if (modesDirty_) applyModes();  // (an opened editor that had none after all: Off)
  const double now = nowSeconds();
  // A probe's time is time in which its editor could draw. The editors draw on this thread: while it was busy elsewhere (the
  // circuit being laid out, another editor opening for a second) none could, and those opened just before failed their
  // probes in a row, each a Window with the plugin's lasting flag. A longer gap than kProbeGap since the last look is given back.
  constexpr double kProbeGap = 0.25;
  if (const double lost = now - probedAt_ - kProbeGap; probedAt_ > 0.0 && lost > 0.0)
    for (auto& [id, ep] : entries_) {
      if (ep->probeSince > 0.0) ep->probeSince = std::min(now, ep->probeSince + lost);
      if (ep->glCheckUntil > 0.0) ep->glCheckUntil = std::min(now + cfg_.probeSeconds, ep->glCheckUntil + lost);
    }
  probedAt_ = now;
  for (auto& [id, ep] : entries_) {
    // VP.6b: a node editor whose capture showed nothing drawn for probeSeconds: a Window.
    if (ep->mode == doc::PluginEditorMode::Node && ep->hwnd != nullptr && !ep->drawn && ep->probeSince > 0.0 &&
        now - ep->probeSince >= cfg_.probeSeconds) {
      if (ep->capture && ep->capture->arrived() >= kLiveFrames) {  // flat, but redrawn: a live editor (its next frame shows)
        ep->drawn = true;
        ep->probeSince = 0.0;
      } else {
        probeFailed(id, *ep, false);
      }
    }
    if (ep->mode == doc::PluginEditorMode::Node && ep->hwnd != nullptr) {
      // VP.6c: a node editor's OpenGL child is shown by the tap; it falls back to a Window when the hooks are
      // unavailable or when no frame came from it within probeSeconds of the first capture.
      if (!ep->glChild && now < ep->glCheckUntil && now - ep->lastGlCheck >= 0.1) {
        ep->lastGlCheck = now;
        if (hasOpenGlChild(ep->hwnd)) {
          ep->glChild = true;
          ++stats_.glEditors;
          if (!ep->tap && !ep->tapWanted) {
            probeFailed(id, *ep, true);
            continue;
          }
        }
      }
      const uint64_t glFrames = ep->tap ? ep->tap->stats().frames : 0;
      if (glFrames > 0 && !ep->drawn) {
        ep->drawn = true;
        ep->probeSince = 0.0;
      }
      if (ep->glChild && glFrames == 0 && ep->glCheckUntil > 0.0 && now >= ep->glCheckUntil) {
        probeFailed(id, *ep, true);
        continue;
      }
    }
    Entry& e = *ep;
    if (e.inst == nullptr || e.hwnd == nullptr) continue;
    // ---- BR.S: the capture session ----
    if (e.wantCapture && e.shown) startCapture(e);  // (waited for the window or the capture device)
    if (e.capture && e.capture->failed()) {
      std::fprintf(stderr, "pqdaw: the plugin editor is not captured: %s\n", e.capture->error().c_str());
      stopCapture(e);
    }
    if (e.capture && !e.captureLive && e.capture->ready()) {  // the session runs: the probe's clock starts
      e.captureLive = true;
      e.captureSince = now;
      if (timingOn())
        std::fprintf(stderr, "pqdaw: editor timing: capture session ready %.1f ms after the editor opened\n", (now - e.openedAt) * 1e3);
      if (!e.drawn && e.shown) e.probeSince = now;  // VP.6b: it must show a picture within probeSeconds (shown time only)
      if (e.glCheckUntil == 0.0) e.glCheckUntil = now + cfg_.probeSeconds;
      e.arrived->store(true);  // the first frame: whatever the window shows now
    }
    if (e.capture && !e.shown && e.hiddenAt > 0.0 && now - e.hiddenAt >= kKeepSeconds) stopCapture(e);  // kept long enough
    if (e.flatHeld && !e.havePicture && e.captureLive && now - e.captureSince >= kFlatShowSeconds) e.arrived->store(true);  // shown now
    // The plugin said its parameter names changed (audit finding 19): the faces read them again.
    if (const uint32_t serial = e.inst->paramInfoSerial(); serial != e.infoSerial) {
      e.infoSerial = serial;
      e.arrived->store(true);
    }
    // A zoom's scale, once the zoom stood for rescaleDelay — and never before the editor's first picture (a just
    // opened editor shows itself first; 2 s at most).
    if (e.wantZoom > 0.0f && now - e.zoomAt >= cfg_.rescaleDelay &&
        (cfg_.rescaleDelay <= 0.0 || e.havePicture || e.mode != doc::PluginEditorMode::Node || now - e.openedAt >= 2.0)) {
      applyZoom(id, e);
      if (e.hwnd == nullptr) continue;
    }
    if (e.hoverDue) {
      flushMove(e);
      if (e.hwnd == nullptr) continue;
    }
    // The editor's resize requests (VST3 resizeView, CLAP request_resize): its window and node follow.
    // PB.6: at most kMaxFollowsPerSecond (an editor answering every size with another one cannot keep the loop busy);
    // a request held back is followed when the second is over (wantsTick).
    if (const uint32_t serial = e.inst->requests().guiResizeSerial(); serial != e.resizeSerial) {
      if (now - e.followFrom >= 1.0) {
        e.followFrom = now;
        e.follows = 0;
      }
      if (e.follows < kMaxFollowsPerSecond) {
        ++e.follows;
        e.followHeld = false;
        e.resizeSerial = serial;
        applyResize(id, e, e.inst->requests().guiWidth(), e.inst->requests().guiHeight(), true);
      } else {
        e.followHeld = true;
      }
    }
    // New frames: the faces repaint (and take them at paint). PrintWindow: at most 30 Hz while shown.
    bool frame = e.arrived->exchange(false) || e.frameHeld;
    if (e.capture && e.capture->printing() && e.shown && now - e.lastPrint >= 1.0 / 30.0) {
      e.lastPrint = now;
      frame = true;
    }
    // BR.S (audit finding 9): the rate the faces hear of them (frameInterval): an arrival too soon after the last is
    // held and passed on when due (wantsTick).
    if (frame && e.lastFrameAt > 0.0 && now - e.lastFrameAt < frameInterval(e, now) - 0.002) {
      if (!e.frameHeld) ++stats_.framesHeld;
      e.frameHeld = true;
      frame = false;
    }
    if (frame) {
      e.frameHeld = false;
      e.lastFrameAt = now;
      // (copied: a listener may unregister itself; shared pointers, no std::function copied per frame)
      thread_local std::vector<std::shared_ptr<std::function<void()>>> fns;  // lint-static-ok: app UI thread
      fns.clear();
      if (const auto f = faces_.find(id); f != faces_.end())
        for (const auto& [k, fn] : f->second->listeners) fns.push_back(fn);
      for (size_t i = 0; i < fns.size(); ++i)
        if (fns[i] && *fns[i]) (*fns[i])();
      fns.clear();
    }
    // A press the editor captured itself (SetCapture: our events stop) ends when the buttons are up.
    if (e.followed && e.buttons == 0) endPress(e);
    if (e.followed && e.buttons != 0 && !inTree(e.hwnd, GetCapture()) && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0 &&
        (GetAsyncKeyState(VK_RBUTTON) & 0x8000) == 0 && cfg_.pressFollow) {
      e.buttons = 0;
      e.dragTarget = nullptr;
      endPress(e);
      if (e.giveBackDue && e.hwnd != nullptr) PostMessageW(e.hwnd, kMsgGiveBack, 0, 0);  // KB.2b
    }
  }
}

bool EditorHost::nodeHostActive() const noexcept {
  const HWND a = GetActiveWindow();
  if (a == nullptr) return false;
  for (const auto& [id, e] : entries_)
    if (e->mode == doc::PluginEditorMode::Node && e->hwnd == a) return true;
  return false;
}

bool EditorHost::wantsTick() const noexcept {
  for (const auto& [id, e] : entries_)
    if (e->followed || e->followHeld || (e->capture && e->capture->printing() && e->shown) || e->probeSince > 0.0 ||
        (e->glCheckUntil > 0.0 && nowSeconds() < e->glCheckUntil) ||
        // BR.S: an editor due to open soon, a held frame, a zoom's scale to ask
        (front_ && !e->opened && !e->failed && (e->eager || (e->shown && moving_.empty()))) || e->frameHeld || e->wantZoom > 0.0f)
      return true;
  return false;
}

// BR.S (audit finding 9): how often the faces hear of an editor's frames. In use (a press, the keys, the pointer over
// it within the last second) or not yet drawn: every frame. Else 30 a second, and 10 when its node is drawn under a
// quarter of its size (a zoomed-out canvas full of animating editors).
double EditorHost::frameInterval(const Entry& e, double now) const noexcept {
  if (!e.drawn || !e.havePicture || e.buttons != 0 || e.focused || now - e.activeAt < 1.0) return 0.0;
  if (e.placed && e.pw > 0 && (e.placement.x1 - e.placement.x0) < 0.25f * static_cast<float>(e.pw)) return 0.1;
  return 1.0 / 30.0;
}

// ---- node editors ------------------------------------------------------------------------------------------------

std::optional<ui::Vec2> EditorHost::nodeSize(doc::DeviceId d) {
  const auto it = entries_.find(d.value);
  if (it == entries_.end()) {
    // BR.S: wanted since the last store event, its entry made at the next pump (a device a command just added: the
    // views lay out for that event before or after that pump — its block is the plate either way).
    if (!modesDirty_ || store_.view().editorMode(d.value) != doc::PluginEditorMode::Node) return std::nullopt;
    if ((instanceOf(d) == nullptr && !pool_.pending(d)) || windowOnly(d)) return std::nullopt;
  } else {
    if (it->second->mode != doc::PluginEditorMode::Node || it->second->failed) return std::nullopt;
    const Entry& e = *it->second;
    if (e.hwnd != nullptr) return e.world;
    if (e.opened) return std::nullopt;  // (it did not open)
  }
  // BR.S: still to open: the size its node will most likely have, so the block does not jump when it opens — the
  // node's own, else this plugin's editor's size the last time it was open, else a usual one.
  if (const ui::Vec2 u = userSize(d.value); u.x > 0.0f && u.y > 0.0f) return u;
  const std::string key = keyOf(d);
  if (const auto k = lastWorld_.find(key); k != lastWorld_.end()) return k->second;
  if (cfg_.usualSize)
    if (const std::optional<ui::Vec2> known = cfg_.usualSize(key)) return known;
  return EditorSizes::kUsual;
}

// BR.S: the capture device is made on a thread of its own (CaptureDevice::createAsync) as soon as a plugin exists; the
// UI thread never waits for it. deviceReady: it exists now.
void EditorHost::warmDevice() {
  if (device_ || deviceFailed_ || warm_.valid()) return;
  // (first on that thread: the OpenGL hooks' module loads, so the UI thread's install never waits for the loader's
  // lock behind the GPU driver's modules: GlTap::prepare)
  warm_ = CaptureDevice::createAsync(haveLuid_ ? wantLuid_ : cfg_.adapterLuid, [] { GlTap::prepare(); }, cfg_.wake);
}

void EditorHost::takeWarm() {
  if (!warm_.valid()) return;
  auto d = warm_.get();
  if (!d) {
    std::fprintf(stderr, "pqdaw: no capture device for the plugin editors: %s\n", d.error().message.c_str());
    deviceFailed_ = true;
  } else {
    device_ = std::move(*d);
  }
  // The device is on the renderer's adapter if that was known when its creation started; else picture() moves it.
  for (auto& [id, x] : entries_)  // VP.6c: the taps waiting for the hooks, or started without the device, start with them
    if (x->hwnd != nullptr && x->mode == doc::PluginEditorMode::Node && (x->tapWanted || (x->tap && !x->tapDevice && device_))) {
      startTap(*x);
      RedrawWindow(x->hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
  if (!device_) return;
  for (auto& [id, x] : entries_)
    if (x->wantCapture && x->shown) startCapture(*x);
}

bool EditorHost::deviceReady() {
  if (device_) return true;
  if (deviceFailed_) return false;
  if (!warm_.valid()) {
    warmDevice();
    return false;
  }
  if (warm_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
  takeWarm();
  return device_ != nullptr;
}

// The node is on screen: its session runs. BR.S: a session kept from before it left the screen goes on (no restart);
// a new one starts on its own thread (EditorCapture::start returns at once; pump sees it ready); without the window
// or the capture device yet it starts when they are there (wantCapture, retried by the pump).
void EditorHost::startCapture(Entry& e) {
  e.shownFlag->store(true, std::memory_order_release);
  if (e.capture) {
    e.hiddenAt = 0.0;
    if (e.tap) e.tap->setActive(true);  // (a present missed while off screen: the editor is asked to draw again)
    if (e.captureLive && !e.drawn) e.probeSince = nowSeconds();
    e.arrived->store(true);
    if (cfg_.wake) cfg_.wake();
    return;
  }
  if (e.hwnd == nullptr || !deviceReady()) {
    e.wantCapture = !deviceFailed_;
    return;
  }
  if (e.capture) return;  // BR22.R: deviceReady took the device just now and started the waiting sessions, this one too
  e.wantCapture = false;
  const bool print = cfg_.printWindow || !CaptureDevice::wgcSupported();
  std::shared_ptr<std::atomic<bool>> flag = e.arrived, shown = e.shownFlag;
  std::function<void()> wake = cfg_.wake;
  auto c = EditorCapture::start(*device_, e.hwnd, [flag, shown, wake] {
    flag->store(true, std::memory_order_release);
    if (wake && shown->load(std::memory_order_acquire)) wake();  // (a kept session of a hidden node wakes nothing)
  }, print);
  if (!c) {
    std::fprintf(stderr, "pqdaw: the plugin editor is not captured: %s\n", c.error().message.c_str());
    return;
  }
  ++stats_.sessionsStarted;
  e.capture = std::move(*c);
  e.captureLive = false;
  e.hiddenAt = 0.0;
  if (e.tap) {
    e.capture->setOverlay(e.tap.get());
    e.tap->setActive(true);
  }
  if (cfg_.wake) cfg_.wake();  // (PrintWindow: ready at once)
}

// BR.S: the node left the screen. Its session is kept for kKeepSeconds (starting one costs 85 ms and more, and a pan
// across a patch shows and hides editors all the time); nothing is taken from it meanwhile and its arrivals wake
// nothing. The pump ends it when the time is over (Config::wakeAfter calls it then).
void EditorHost::pauseCapture(Entry& e) {
  e.shownFlag->store(false, std::memory_order_release);
  e.wantCapture = false;
  e.frameHeld = false;
  if (e.tap) e.tap->setActive(false);  // VP.6c: no copies while the node is off screen
  e.probeSince = 0.0;
  if (!e.capture) return;
  e.hiddenAt = nowSeconds();
  if (cfg_.wakeAfter) cfg_.wakeAfter(kKeepSeconds + 0.05);
}

void EditorHost::stopCapture(Entry& e) {
  e.capture.reset();
  e.captureLive = false;
  e.wantCapture = false;
  e.frameHeld = false;
  e.hiddenAt = 0.0;
  e.shownFlag->store(false, std::memory_order_release);
  if (e.tap) e.tap->setActive(false);  // VP.6c: no copies while the node is off screen
  e.probeSince = 0.0;
}

void EditorHost::probeFailed(uint32_t device, Entry& e, bool openGl) {
  ++stats_.probesFailed;
  if (openGl) ++stats_.openGlFound;
  const bool tapped = e.tap != nullptr;
  close(device, e);
  e.glCheckUntil = -1.0;  // (no more checks: the entry is replaced by its Window)
  // Nothing of the editor reached the hidden host: this plugin opens in a Window from now on (its flag; the user can
  // clear it in the Editor menu).
  const std::string k = keyOf(doc::DeviceId{device});
  if (!k.empty() && cfg_.setWindowOnly) cfg_.setWindowOnly(k, true);
  if (cfg_.status) {
    std::string name = "The plugin";
    if (const doc::Snapshot& s = store_.current())
      if (const doc::Device* d = doc::findDevice(*s, doc::DeviceId{device}).device)
        name = !d->name.empty() ? d->name : d->plugin ? d->plugin->name : name;
    const char* why = !openGl ? " draws nothing inside a node"
                      : tapped  ? " draws with OpenGL but sent its node no frame"
                                : " draws with OpenGL, which this system cannot show in a node";
    cfg_.status(name + why + ": its editor opens in a window");
  }
  store_.view().pluginEditors[device].mode = doc::PluginEditorMode::Window;
  modesDirty_ = true;
  if (cfg_.wake) cfg_.wake();
}

void EditorHost::dropTexture(Entry& e) {
  if (e.tex != 0 && e.pool && e.pool->attached()) e.pool->destroy(e.tex);
  e.tex = 0;
  e.texW = e.texH = 0;
  e.texShared = false;
  e.texHandle = nullptr;
  e.havePicture = false;
  e.flatHeld = false;
}

std::optional<EditorHost::Picture> EditorHost::picture(doc::DeviceId d, ui::TexturePool& pool) {
  const auto it = entries_.find(d.value);
  if (it == entries_.end() || it->second->mode != doc::PluginEditorMode::Node) return std::nullopt;
  Entry& e = *it->second;
  if (e.pool.get() != &pool) {
    dropTexture(e);
    e.pool = pool.share();
  }
  // The capture device belongs on the renderer's adapter (the shared textures live in memory both see): a device
  // made before the renderer was known moves there once.
  if (uint8_t l[8]; pool.adapterLuid(l) && (!haveLuid_ || std::memcmp(l, wantLuid_, 8) != 0)) {
    std::memcpy(wantLuid_, l, 8);
    haveLuid_ = true;
    if (device_ && !device_->onAdapter(l)) {
      for (auto& [id, x] : entries_) {
        const bool had = x->capture != nullptr || x->wantCapture;
        stopCapture(*x);
        dropTexture(*x);
        x->wantCapture = had && x->shown;  // (started again when the new device is there: the pump)
        x->tapDevice = false;              // VP.6c: its tap writes into textures of the new device then (takeWarm)
      }
      device_.reset();
      deviceFailed_ = false;
      warmDevice();  // BR.S: on its own thread, as the first one
    }
  }
  if (e.capture && e.capture->pending() && pool.attached()) {
    uint8_t luid[8];
    // VP.6b: until the editor showed a picture its frames are looked at on the CPU (one readback each while probing).
    const bool gpu = e.drawn && cfg_.gpuPath && !e.capture->printing() && pool.adapterLuid(luid) && device_ && device_->onAdapter(luid);
    CapturedFrame f;
    for (int attempt = 0; attempt < 3; ++attempt) {  // (a new shared texture: imported, then written)
      if (!e.capture->into(gpu ? EditorCapture::Path::Gpu : EditorCapture::Path::Cpu, f)) {
        // The renderer still holds the shared texture (its copy of the last frame has not run yet): ask again at the
        // next loop turn, so the newest frame is not left waiting for some other repaint.
        if (e.capture->pending()) {
          e.arrived->store(true, std::memory_order_release);
          if (cfg_.wake) cfg_.wake();
        }
        break;
      }
      stats_.lastIntoMicros = e.capture->lastIntoMicros();
      bool held = false;  // BR.S: a flat first frame, not shown yet
      if (gpu) {
        if (f.sharedNew || e.texHandle != f.sharedHandle || !e.texShared) {
          dropTexture(e);
          auto t = pool.importShared(f.sharedHandle, f.sharedW, f.sharedH);
          if (!t) {
            std::fprintf(stderr, "pqdaw: the editor's picture is not on the GPU: %s\n", t.error().message.c_str());
            cfg_.gpuPath = false;  // the CPU path from now on
            break;
          }
          e.tex = *t;
          e.texW = f.sharedW;
          e.texH = f.sharedH;
          e.texShared = true;
          e.texHandle = f.sharedHandle;
          e.capture->sharedImported();
          if (f.sharedNew) continue;  // now written
        }
        (void)pool.sharedWritten(e.tex);
        ++stats_.gpuFrames;
      } else {
        if (!e.drawn) {
          ++stats_.probeFrames;
          // A flat frame is not shown (the face keeps saying "Opening editor…") unless the editor keeps sending them.
          // BR.S: ... or the session has run for kFlatShowSeconds: an editor whose first real picture is flat (a
          // loading screen, an empty plot) shows it then; the probe goes on behind it (drawn stays false).
          const bool flat = flatFrame(f) && e.capture->arrived() < kLiveFrames;
          // (uploaded now, shown when the time is over — the pump asks for the repaint — or a real frame replaces it)
          held = flat && (!e.captureLive || nowSeconds() - e.captureSince < kFlatShowSeconds);
          if (!flat) {
            e.drawn = true;
            e.probeSince = 0.0;
          }
        }
        if (e.tex == 0 || e.texShared || e.texW != f.width || e.texH != f.height) {
          dropTexture(e);
          auto t = pool.create(f.width, f.height, ui::TextureFilter::Linear);
          if (!t) break;
          e.tex = *t;
          e.texW = f.width;
          e.texH = f.height;
        }
        (void)pool.update(e.tex, {0, 0, f.width, f.height}, f.rgba, f.pitch);
        stats_.cpuBytes += uint64_t(f.width) * f.height * 4;
      }
      e.uv1 = {static_cast<float>(f.width) / static_cast<float>(e.texW), static_cast<float>(f.height) / static_cast<float>(e.texH)};
      e.flatHeld = held;
      if (held) break;
      if (!e.pictureTimed) {
        e.pictureTimed = true;
        stats_.lastFirstPictureMs = (nowSeconds() - e.openedAt) * 1e3;
        if (timingOn())
          std::fprintf(stderr, "pqdaw: editor timing: first picture %.1f ms after the editor opened (%llu frames arrived)\n",
                       stats_.lastFirstPictureMs, static_cast<unsigned long long>(e.capture->arrived()));
      }
      e.havePicture = true;
      ++stats_.framesTaken;
      dropKept(d.value);  // (the live picture is there: the last one of before goes)
      break;
    }
  }
  // BR.S: a flat first frame held back is shown once its session ran for kFlatShowSeconds.
  if (e.flatHeld && !e.havePicture && e.tex != 0 && e.captureLive && nowSeconds() - e.captureSince >= kFlatShowSeconds) {
    e.flatHeld = false;
    e.havePicture = true;
    ++stats_.framesTaken;
    dropKept(d.value);
  }
  if (e.havePicture && e.tex != 0) return Picture{e.tex, e.uv1, false};
  // BR.S (audit finding 14): until the reopened editor's first frame, its last picture from before it was closed.
  if (const auto k = kept_.find(d.value); k != kept_.end() && k->second->tex != 0 && k->second->pool.get() == &pool && pool.attached())
    return Picture{k->second->tex, k->second->uv1, true};
  return std::nullopt;
}

EditorHost::FaceState& EditorHost::faceOf(uint32_t device) {
  std::unique_ptr<FaceState>& f = faces_[device];
  if (!f) f = std::make_unique<FaceState>();
  return *f;
}

void EditorHost::dropFaceIfIdle(uint32_t device) {
  const auto f = faces_.find(device);
  if (f != faces_.end() && !f->second->shown && f->second->listeners.empty()) faces_.erase(f);
}

void EditorHost::setShown(doc::DeviceId d, bool shown) {
  faceOf(d.value).shown = shown;
  if (!shown) dropFaceIfIdle(d.value);
  const auto it = entries_.find(d.value);
  if (it == entries_.end() || it->second->mode != doc::PluginEditorMode::Node) return;
  if (!front_) return;  // TB.5: (setFront looks at the face again)
  Entry& e = *it->second;
  const bool was = e.shown;
  e.shown = shown;
  if (shown) startCapture(e);
  else pauseCapture(e);  // BR.S: its session kept for a while
  if (was != shown && !e.followed) placeHost(e, false);
  if (shown && !e.opened && cfg_.wake) cfg_.wake();  // BR.S: it opens at the next pump (openDue)
}

void EditorHost::setMoving(const void* key, bool moving) {  // IS.9
  std::erase(moving_, key);
  if (moving) moving_.push_back(key);
  else if (moving_.empty() && cfg_.wake) cfg_.wake();  // (what waited to open)
}

void EditorHost::setFront(bool front) {  // TB.5
  if (front == front_) return;
  front_ = front;
  for (auto& [id, ep] : entries_) {
    Entry& e = *ep;
    if (e.mode == doc::PluginEditorMode::Window) {
      if (e.hwnd == nullptr) continue;
      if (!front && inTree(e.hwnd, GetFocus()) && cfg_.mainWindow != nullptr) SetFocus(static_cast<HWND>(cfg_.mainWindow));
      ShowWindow(e.hwnd, front ? SW_SHOWNA : SW_HIDE);
      continue;
    }
    if (e.mode != doc::PluginEditorMode::Node) continue;
    const auto f = faces_.find(id);
    const bool shown = front && f != faces_.end() && f->second->shown;
    if (!front && e.hwnd != nullptr) {  // (the shell cancelled the press; what the editor still holds goes)
      e.buttons = 0;
      e.dragTarget = nullptr;
      focus(doc::DeviceId{id}, false);
    }
    if (shown == e.shown) continue;
    e.shown = shown;
    if (shown) startCapture(e);
    else pauseCapture(e);
    placeHost(e, false);
  }
  if (front && cfg_.wake) cfg_.wake();  // (what waited to open)
}

void EditorHost::setPlacement(doc::DeviceId d, ui::Rect windowPx) {
  if (const auto f = faces_.find(d.value); f != faces_.end()) {
    f->second->placement = windowPx;
    f->second->placed = true;
  }
  const auto it = entries_.find(d.value);
  if (it == entries_.end()) return;
  it->second->placement = windowPx;
  it->second->placed = true;
}

void EditorHost::setFrameListener(doc::DeviceId d, const void* key, std::function<void()> fn) {
  if (fn) {
    faceOf(d.value).listeners[key] = std::make_shared<std::function<void()>>(std::move(fn));
  } else if (const auto f = faces_.find(d.value); f != faces_.end()) {
    f->second->listeners.erase(key);
    dropFaceIfIdle(d.value);
  }
}

bool EditorHost::framePending(doc::DeviceId d) {
  const auto it = entries_.find(d.value);
  return it != entries_.end() && it->second->shown && it->second->capture && it->second->capture->pending();
}

// VP.6c: where a node editor's host rests. Shown: its rightmost pixel column over the left edge of the main window's
// monitor — still invisible (alpha 1 of 255) and click-through — because editors that draw on the monitor's vertical blank
// (JUCE 7 / 8: a window on no monitor gets no repaint, measured: Squash presented once and never again, input included)
// draw only on a monitor. Not shown: off the virtual desktop (they stop drawing: nothing is spent on them).
static POINT restOf(const EditorHost::Entry& e, void* mainWindow) {
  if (!e.shown) return e.home;
  HMONITOR mon = mainWindow != nullptr ? MonitorFromWindow(static_cast<HWND>(mainWindow), MONITOR_DEFAULTTOPRIMARY)
                                            : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFO mi{};
  mi.cbSize = sizeof mi;
  if (!GetMonitorInfoW(mon, &mi)) return e.home;
  return {mi.rcMonitor.left - static_cast<LONG>(std::max<uint32_t>(e.pw, 1)) + 1, mi.rcMonitor.top};
}

void EditorHost::placeHost(Entry& e, bool follow, bool wheel) {
  if (e.hwnd == nullptr || e.mode != doc::PluginEditorMode::Node) return;
  POINT at = restOf(e, cfg_.mainWindow);
  if (follow) {
    // The event's point where the node shows it on the screen (PB.3: what the physical cursor is over for real input,
    // and consistent with the forwarded coordinates for any input), else the cursor.
    ui::Vec2 c{0.0f, 0.0f};
    if (cfg_.cursor) {
      c = cfg_.cursor();
    } else if (wheel) {  // the wheel: where its message was (JUCE finds the wheel's window and point by GetMessagePos)
      const DWORD m = GetMessagePos();
      c = {static_cast<float>(GET_X_LPARAM(m)), static_cast<float>(GET_Y_LPARAM(m))};
    } else if (e.placed && e.world.x > 0.0f && e.world.y > 0.0f) {
      const ui::Rect& pl = e.placement;
      const ui::Vec2 dev{pl.x0 + e.lastAt.x * (pl.x1 - pl.x0) / e.world.x, pl.y0 + e.lastAt.y * (pl.y1 - pl.y0) / e.world.y};
      c = cfg_.toScreen ? cfg_.toScreen(dev) : dev;
    } else {
      POINT p{};
      GetCursorPos(&p);
      c = {static_cast<float>(p.x), static_cast<float>(p.y)};
    }
    at = {static_cast<LONG>(std::lround(c.x)) - e.lastClient.x, static_cast<LONG>(std::lround(c.y)) - e.lastClient.y};
    e.followed = true;
  } else {
    e.followed = false;
  }
  SetWindowPos(e.hwnd, nullptr, at.x, at.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void EditorHost::endPress(Entry& e) {
  if (e.followed) placeHost(e, false);
}

bool EditorHost::pointer(doc::DeviceId d, const Pointer& p) {
  const auto it = entries_.find(d.value);
  if (it == entries_.end() || it->second->mode != doc::PluginEditorMode::Node || it->second->hwnd == nullptr) return false;
  Entry& e = *it->second;
  using K = Pointer::Kind;
  e.activeAt = nowSeconds();
  // BR.S (audit finding 10): a hover move (no button held) is not sent now: the latest one is sent once per pump
  // (a 1000 Hz mouse sent four synchronous messages into the plugin per event, each a window-tree walk).
  // BR22.F (ticket 22-19-18): a drag's moves wait for the pump too. Each was a synchronous round trip into the plugin
  // (the knob's own redraw included), as many per displayed frame as the mouse reports, on the UI thread; only the
  // latest of them can be seen.
  if (p.kind == K::Move) {
    if (e.dragTarget == nullptr && e.buttons == 0) ++stats_.hoverMoves;
    else ++stats_.dragMoves;
    e.hover = p;
    if (!e.hoverDue) {
      e.hoverDue = true;
      if (cfg_.wake) cfg_.wake();
    }
    return true;
  }
  if (e.hoverDue) {  // (in order: the editor sees the pointer arrive before a press, a release or the wheel there)
    if (p.kind == K::Leave && e.dragTarget == nullptr && e.buttons == 0) e.hoverDue = false;
    else flushMove(e);
    if (e.hwnd == nullptr) return true;
  }
  e.hoverRectAt = 0.0;  // (a press, the wheel, a leave: the hover target is found again)
  if (p.kind == K::Down) {
    lastPressed_ = d.value;
    lastPressAt_ = nowSeconds();
  }
  return deliver(e, p);
}

// BR22.F: the latest move, sent: a hover's (flushHover) or, with a button held, the drag's.
void EditorHost::flushMove(Entry& e) {
  if (e.dragTarget == nullptr && e.buttons == 0) {
    flushHover(e);
    return;
  }
  e.hoverDue = false;
  if (e.hwnd == nullptr || e.inst == nullptr) return;
  ++stats_.dragSent;
  const Pointer p = e.hover;  // (a copy: the editor may run a message loop of its own in the call)
  (void)deliver(e, p);
}

// One pointer event into the editor's window, now (never a hover move: flushHover).
bool EditorHost::deliver(Entry& e, const Pointer& p) {
  using K = Pointer::Kind;
  // (the editor's world units -> its client px as it is now: its size may not be world x scale, PB.5)
  const float kx = e.world.x > 0.0f ? static_cast<float>(e.pw) / e.world.x : e.scale;
  const float ky = e.world.y > 0.0f ? static_cast<float>(e.ph) / e.world.y : e.scale;
  POINT c{static_cast<LONG>(std::lround(p.at.x * kx)), static_cast<LONG>(std::lround(p.at.y * ky))};
  e.lastClient = c;
  e.lastAt = p.at;
  const ui::Mods mods = p.mods;
  const uint32_t keys = (mods & ui::mod::kCtrl ? MK_CONTROL : 0u) | (mods & ui::mod::kShift ? MK_SHIFT : 0u);
  auto lparamIn = [&](HWND target) {
    POINT q = c;
    MapWindowPoints(e.hwnd, target, &q, 1);
    return MAKELPARAM(static_cast<int16_t>(q.x), static_cast<int16_t>(q.y));
  };
  auto setCursor = [&](HWND target) {
    send(e, target, WM_SETCURSOR, reinterpret_cast<WPARAM>(target), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    e.cursor = cursorOf(GetCursor());
  };
  const HitScope hit(e.hwnd);  // PB.3: the editor finds itself under the event (WindowFromPoint)
  switch (p.kind) {
    case K::Down: {
      POINT q = c;
      HWND target = e.dragTarget != nullptr ? e.dragTarget : static_cast<HWND>(deepestOf(e, &q));
      if (e.hwnd == nullptr || target == nullptr) return true;  // (it faulted in the hit test)
      e.dragTarget = target;
      e.buttons |= mkOf(p.button);
      if (cfg_.pressFollow) placeHost(e, true);  // the pressed point under the physical cursor (still invisible)
      UINT msg = 0;
      const bool dbl = p.clicks >= 2 && (GetClassLongPtrW(target, GCL_STYLE) & CS_DBLCLKS) != 0;
      switch (p.button) {
        case ui::PointerButton::Right: msg = dbl ? WM_RBUTTONDBLCLK : WM_RBUTTONDOWN; break;
        case ui::PointerButton::Middle: msg = dbl ? WM_MBUTTONDBLCLK : WM_MBUTTONDOWN; break;
        case ui::PointerButton::X1:
        case ui::PointerButton::X2: msg = dbl ? WM_XBUTTONDBLCLK : WM_XBUTTONDOWN; break;
        default: msg = dbl ? WM_LBUTTONDBLCLK : WM_LBUTTONDOWN; break;
      }
      WPARAM wp = e.buttons | keys;
      if (msg == WM_XBUTTONDOWN || msg == WM_XBUTTONDBLCLK) wp |= static_cast<WPARAM>(p.button == ui::PointerButton::X1 ? XBUTTON1 : XBUTTON2) << 16;
      send(e, target, msg, wp, lparamIn(target));
      if (e.hwnd == nullptr) return true;  // (PB.6: it faulted on the press)
      // The keys go to the child the editor focused on this press (or the one pressed).
      const HWND f = GetFocus();
      e.focusTarget = inTree(e.hwnd, f) ? f : target;
      if (IsWindow(target)) setCursor(target);
      return true;
    }
    case K::Move: {  // (a drag's move, or one with a button held, from flushMove)
      POINT q = c;
      HWND target = e.dragTarget;
      if (target == nullptr) {
        target = static_cast<HWND>(deepestOf(e, &q));
        if (e.hwnd == nullptr) return true;
        if (e.hoverTarget != nullptr && e.hoverTarget != target && IsWindow(e.hoverTarget)) send(e, e.hoverTarget, WM_MOUSELEAVE, 0, 0);
        e.hoverTarget = target;
      }
      // PB.5: during a press the host stays where the press put it (its point under the cursor). JUCE measures a drag
      // from the press's SCREEN point through the window's live position: moving the host with the cursor made every
      // drag count in screen px whatever the zoom; with the host still, the forwarded points (through the zoom) are
      // the drag, so a knob turns as far as the node shows the pointer going.
      if (!IsWindow(target)) return false;
      send(e, target, WM_MOUSEMOVE, e.buttons | keys, lparamIn(target));
      if (e.hwnd != nullptr && IsWindow(target)) setCursor(target);
      return true;
    }
    case K::Up: {
      POINT q = c;
      HWND target = e.dragTarget != nullptr ? e.dragTarget : static_cast<HWND>(deepestOf(e, &q));
      if (e.hwnd == nullptr) return true;
      e.buttons &= ~mkOf(p.button);
      UINT msg = p.button == ui::PointerButton::Right    ? WM_RBUTTONUP
                 : p.button == ui::PointerButton::Middle ? WM_MBUTTONUP
                 : (p.button == ui::PointerButton::X1 || p.button == ui::PointerButton::X2) ? WM_XBUTTONUP
                                                                                            : WM_LBUTTONUP;
      WPARAM wp = e.buttons | keys;
      if (msg == WM_XBUTTONUP) wp |= static_cast<WPARAM>(p.button == ui::PointerButton::X1 ? XBUTTON1 : XBUTTON2) << 16;
      if (IsWindow(target)) send(e, target, msg, wp, lparamIn(target));
      if (e.buttons == 0) {
        e.dragTarget = nullptr;
        endPress(e);
        if (e.giveBackDue && e.hwnd != nullptr) PostMessageW(e.hwnd, kMsgGiveBack, 0, 0);  // KB.2b
      }
      return true;
    }
    case K::Wheel: {
      POINT q = c;
      HWND target = e.dragTarget != nullptr ? e.dragTarget : static_cast<HWND>(deepestOf(e, &q));
      if (e.hwnd == nullptr || target == nullptr) return true;
      // PB.3: the wheel's point under the cursor for the step (JUCE finds the wheel's window and point by
      // GetMessagePos), back after it
      const bool follow = cfg_.pressFollow && !e.followed;
      if (follow) placeHost(e, true, true);
      POINT s = c;
      ClientToScreen(e.hwnd, &s);
      const LPARAM lp = MAKELPARAM(static_cast<int16_t>(s.x), static_cast<int16_t>(s.y));
      bool any = false;
      if (p.wheel.y != 0.0f) {
        send(e, target, WM_MOUSEWHEEL, MAKEWPARAM(keys, static_cast<int16_t>(std::lround(p.wheel.y * WHEEL_DELTA))), lp);
        any = true;
      }
      if (p.wheel.x != 0.0f) {
        send(e, target, WM_MOUSEHWHEEL, MAKEWPARAM(keys, static_cast<int16_t>(std::lround(p.wheel.x * WHEEL_DELTA))), lp);
        any = true;
      }
      if (follow) placeHost(e, false);
      return any;
    }
    case K::Leave:
      if (e.hoverTarget != nullptr && IsWindow(e.hoverTarget)) send(e, e.hoverTarget, WM_MOUSELEAVE, 0, 0);
      e.hoverTarget = nullptr;
      return true;
  }
  return false;
}

// The deepest visible child of the editor's host at `*pointInOut` (the host's client px; on return: in the child's).
// By the windows' rects, top of the z-order first: ChildWindowFromPointEx hit-tests, which a layered, click-through
// host defeats (measured: it returned the host itself). BR.S (audit finding 20): the children's WM_NCHITTEST runs under
// the editor guard (it is the plugin's window procedure: a crash or a hang in it is contained as in any other call).
void* EditorHost::deepestOf(Entry& e, void* pointInOut) {
  POINT& p = *static_cast<POINT*>(pointInOut);
  ++stats_.hitWalks;
  HWND cur = e.hwnd;
  for (int depth = 0; depth < 32 && cur != nullptr; ++depth) {
    HWND hit = nullptr;
    for (HWND ch = GetWindow(cur, GW_CHILD); ch != nullptr; ch = GetWindow(ch, GW_HWNDNEXT)) {
      if ((GetWindowLongPtrW(ch, GWL_STYLE) & WS_VISIBLE) == 0 || !IsWindowEnabled(ch)) continue;
      RECT r{};
      GetWindowRect(ch, &r);
      MapWindowPoints(nullptr, cur, reinterpret_cast<POINT*>(&r), 2);
      if (p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom) {
        // VP.6c: a child that answers HTTRANSPARENT lets the mouse through to what lies under it, as the system's own
        // hit test does (JUCE's OpenGL child window: its events belong to the editor's window under it).
        POINT s = p;
        ClientToScreen(cur, &s);
        const LRESULT ht = static_cast<LRESULT>(e.inst->sendToEditor(ch, WM_NCHITTEST, 0, MAKELPARAM(s.x, s.y)));
        if (checkFault(e)) return nullptr;  // (its windows are abandoned: e.hwnd is null)
        if (!IsWindow(cur)) return nullptr;
        if (ht == HTTRANSPARENT) continue;
        hit = ch;
        break;
      }
    }
    if (hit == nullptr) break;
    MapWindowPoints(cur, hit, &p, 1);
    cur = hit;
  }
  return cur;
}

// BR.S (audit finding 10): the latest hover move, sent (once per pump). Its target is the one found last while the
// point stays inside that window's rect (found again after a quarter of a second, a press, the wheel or a resize: a
// child may have appeared over it); the cursor the editor sets is read after it. The HitScope stays: JUCE finds the
// component under a move through WindowFromPoint, as for a click (its hover highlights need it), and after the
// coalescing its two style writes are per frame, not per mouse event.
void EditorHost::flushHover(Entry& e) {
  e.hoverDue = false;
  if (e.hwnd == nullptr || e.inst == nullptr || e.dragTarget != nullptr || e.buttons != 0) return;
  const Pointer& p = e.hover;
  const float kx = e.world.x > 0.0f ? static_cast<float>(e.pw) / e.world.x : e.scale;
  const float ky = e.world.y > 0.0f ? static_cast<float>(e.ph) / e.world.y : e.scale;
  const POINT c{static_cast<LONG>(std::lround(p.at.x * kx)), static_cast<LONG>(std::lround(p.at.y * ky))};
  e.lastClient = c;
  e.lastAt = p.at;
  const uint32_t keys = (p.mods & ui::mod::kCtrl ? MK_CONTROL : 0u) | (p.mods & ui::mod::kShift ? MK_SHIFT : 0u);
  const HitScope hit(e.hwnd);
  const double now = nowSeconds();
  HWND target = e.hoverTarget;
  if (target == nullptr || !IsWindow(target) || now - e.hoverRectAt > 0.25 || !PtInRect(&e.hoverRect, c)) {
    POINT q = c;
    target = static_cast<HWND>(deepestOf(e, &q));
    if (e.hwnd == nullptr || target == nullptr) return;
    if (e.hoverTarget != nullptr && e.hoverTarget != target && IsWindow(e.hoverTarget)) send(e, e.hoverTarget, WM_MOUSELEAVE, 0, 0);
    if (e.hwnd == nullptr || !IsWindow(target)) return;
    e.hoverTarget = target;
    GetWindowRect(target, &e.hoverRect);
    MapWindowPoints(nullptr, e.hwnd, reinterpret_cast<POINT*>(&e.hoverRect), 2);
    e.hoverRectAt = now;
  }
  POINT q = c;
  MapWindowPoints(e.hwnd, target, &q, 1);
  ++stats_.hoverSent;
  send(e, target, WM_MOUSEMOVE, keys, MAKELPARAM(static_cast<int16_t>(q.x), static_cast<int16_t>(q.y)));
  if (e.hwnd == nullptr || !IsWindow(target)) return;
  send(e, target, WM_SETCURSOR, reinterpret_cast<WPARAM>(target), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
  const ui::Cursor was = e.cursor;
  e.cursor = cursorOf(GetCursor());
  if (e.cursor != was) e.arrived->store(true);  // (the face's cursor follows at its next update)
}

ui::Cursor EditorHost::cursor(doc::DeviceId d) {
  const auto it = entries_.find(d.value);
  return it != entries_.end() ? it->second->cursor : ui::Cursor::Arrow;
}

bool EditorHost::key(doc::DeviceId d, const ui::KeyEvent& k) {
  if (keyEcho_ != 0) return false;  // PB.6: a key the editor passed back is the app's (HostWindowProc)
  const auto it = entries_.find(d.value);
  if (it == entries_.end() || it->second->hwnd == nullptr || it->second->inst == nullptr) return false;  // (KB.2: the face decides)
  Entry& e = *it->second;
  HWND target = e.focusTarget != nullptr && IsWindow(e.focusTarget) ? e.focusTarget : GetWindow(e.hwnd, GW_CHILD);
  if (target == nullptr) return false;
  const uint32_t vk = vkOf(k.key);
  if (vk == 0) return false;
  const UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
  LPARAM lp = 1 | (static_cast<LPARAM>(scan & 0xFF) << 16);
  if (!k.down) lp |= (LPARAM(1) << 30) | (LPARAM(1) << 31);
  else if (k.repeat) lp |= LPARAM(1) << 30;
  send(e, target, k.down ? WM_KEYDOWN : WM_KEYUP, vk, lp);
  return true;
}

bool EditorHost::text(doc::DeviceId d, std::string_view utf8) {
  if (keyEcho_ != 0) return false;  // PB.6 (key)
  const auto it = entries_.find(d.value);
  if (it == entries_.end() || it->second->hwnd == nullptr || it->second->inst == nullptr) return false;  // (KB.2: the face decides)
  Entry& e = *it->second;
  HWND target = e.focusTarget != nullptr && IsWindow(e.focusTarget) ? e.focusTarget : GetWindow(e.hwnd, GW_CHILD);
  if (target == nullptr) return false;
  for (wchar_t ch : wide(std::string(utf8)))
    if (e.hwnd != nullptr) send(e, target, WM_CHAR, ch, 1);
  return true;
}

void EditorHost::focus(doc::DeviceId d, bool focused) {
  const auto it = entries_.find(d.value);
  if (it == entries_.end()) return;
  Entry& e = *it->second;
  e.focused = focused;
  // Q?-VP-l: the keys return to the app — also the Win32 focus, if the editor took it.
  if (!focused && e.hwnd != nullptr && inTree(e.hwnd, GetFocus()) && cfg_.mainWindow != nullptr) SetFocus(static_cast<HWND>(cfg_.mainWindow));
}

// Never below the display scale (the mips make a zoomed-out picture); at most twice it. Quarter steps: a wheel's
// worth of zoom does not re-render the editor at every notch.
float EditorHost::scaleFor(float pxPerUnit) const noexcept {
  const float ds = std::max(0.5f, cfg_.displayScale);
  return std::round(std::clamp(pxPerUnit, ds, 2.0f * ds) * 4.0f) / 4.0f;
}

// BR.S (audit finding 8): the zoom is remembered (an editor opening later opens at its scale) and the editor is asked
// for the scale only once the zoom stood for Config::rescaleDelay (the pump: applyZoom) — each ask is a whole layout
// and redraw of the plugin's editor on the UI thread, and it used to follow every zoom gesture after 120 ms, and the
// open itself.
void EditorHost::zoomSettled(doc::DeviceId d, float pxPerUnit) {
  if (pxPerUnit > 0.0f) lastZoom_ = pxPerUnit;
  const auto it = entries_.find(d.value);
  if (it == entries_.end() || it->second->mode != doc::PluginEditorMode::Node) return;
  Entry& e = *it->second;
  if (!e.scaleSupported || e.inst == nullptr || e.hwnd == nullptr) return;
  if (std::fabs(scaleFor(pxPerUnit) - e.scale) < 0.01f) {
    e.wantZoom = 0.0f;  // (zoomed back before it was asked)
    return;
  }
  e.wantZoom = pxPerUnit;
  e.zoomAt = nowSeconds();
  if (cfg_.rescaleDelay <= 0.0) applyZoom(d.value, e);
  else if (cfg_.wake) cfg_.wake();
}

void EditorHost::applyZoom(uint32_t device, Entry& e) {
  const doc::DeviceId d{device};
  const float want = scaleFor(e.wantZoom);
  e.wantZoom = 0.0f;
  if (!e.scaleSupported || e.inst == nullptr || e.hwnd == nullptr) return;
  if (std::fabs(want - e.scale) < 0.01f) return;
  if (plugins::PluginInstance::inEditorCall()) return;  // PB.6 (pump)
  ++stats_.rescales;
  if (!e.inst->setEditorScale(want)) {
    e.scaleSupported = false;
    (void)checkFault(e);
    return;
  }
  e.scale = want;
  e.scaledAt = nowSeconds();
  const ui::Vec2 u = userSize(d.value);
  const ui::Vec2 base = e.resizable && u.x > 0.0f && u.y > 0.0f ? u : e.world;
  plugins::EditorSize sz{static_cast<uint32_t>(std::lround(base.x * want)), static_cast<uint32_t>(std::lround(base.y * want))};
  if (e.resizable) sz = e.inst->setEditorSize(sz.width, sz.height);
  else sz = e.inst->editorSize();
  if (checkFault(e)) return;
  e.resizeSerial = e.inst->requests().guiResizeSerial();
  applyResize(d.value, e, sz.width, sz.height, false);  // the same world size, more texels
}

ui::Vec2 EditorHost::resize(doc::DeviceId d, ui::Vec2 world, bool done) {
  const auto it = entries_.find(d.value);
  if (it == entries_.end() || it->second->inst == nullptr || it->second->hwnd == nullptr) return world;
  Entry& e = *it->second;
  if (!e.resizable) return world;  // PB.5: its picture is scaled to the node
  // PB.6: one ask at a time (never from inside a call into it) and, while the grip moves, at most one per
  // kAskInterval: a slow editor lags the drag instead of queueing it (the preview shows the wanted size meanwhile);
  // the release always asks.
  // BR.S (audit finding 13): an ask held back answers with the size the editor HAS (its last constrained one), not the
  // size wanted: the preview used to jump between the two at every other step of the drag.
  if (plugins::PluginInstance::inEditorCall()) return e.world;
  const double now = nowSeconds();
  if (!done && now - e.lastAskAt < kAskInterval) return e.world;
  e.lastAskAt = now;
  e.askedW = static_cast<uint32_t>(std::lround(world.x * e.scale));
  e.askedH = static_cast<uint32_t>(std::lround(world.y * e.scale));
  const plugins::EditorSize got = e.inst->setEditorSize(e.askedW, e.askedH);
  if (checkFault(e)) return world;
  e.resizeSerial = e.inst->requests().guiResizeSerial();
  if (got.width == 0) return world;
  applyResize(d.value, e, got.width, got.height, false);
  // Its own size is now what it took (world units at its scale): the size the face gives the node.
  e.world = {static_cast<float>(e.pw) / e.scale, static_cast<float>(e.ph) / e.scale};
  if (done) notifyLayout();
  return e.world;
}

bool EditorHost::canResize(doc::DeviceId d) {
  const auto it = entries_.find(d.value);
  return it != entries_.end() && it->second->resizable;
}

void* EditorHost::hostWindow(doc::DeviceId d) const {
  const auto it = entries_.find(d.value);
  return it != entries_.end() ? it->second->hwnd : nullptr;
}

bool EditorHost::capturing(doc::DeviceId d) const {
  const auto it = entries_.find(d.value);
  return it != entries_.end() && it->second->shown && (it->second->capture != nullptr || it->second->wantCapture);
}

bool EditorHost::opened(doc::DeviceId d) const {
  const auto it = entries_.find(d.value);
  return it != entries_.end() && it->second->hwnd != nullptr;
}

bool EditorHost::drawn(doc::DeviceId d) const {
  const auto it = entries_.find(d.value);
  return it != entries_.end() && it->second->drawn;
}

float EditorHost::editorScale(doc::DeviceId d) const {
  const auto it = entries_.find(d.value);
  return it != entries_.end() ? it->second->scale : 0.0f;
}

// ---- popups ----------------------------------------------------------------------------------------------------------

void __stdcall EditorHost::winEvent(void* /*hook*/, unsigned long event, void* hwnd, long idObject, long idChild, unsigned long /*thread*/,
                                    unsigned long /*time*/) {
  if (event != EVENT_OBJECT_SHOW || idObject != OBJID_WINDOW || idChild != CHILDID_SELF || hwnd == nullptr) return;
  for (EditorHost* h : gHosts) h->relocatePopup(hwnd);
}

void EditorHost::relocatePopup(void* hwndIn) {
  const HWND w = static_cast<HWND>(hwndIn);
  if (GetAncestor(w, GA_ROOT) != w || GetWindowThreadProcessId(w, nullptr) != GetCurrentThreadId()) return;
  if (w == static_cast<HWND>(cfg_.mainWindow)) return;
  for (const auto& [id, e] : entries_)
    if (e->hwnd == w) return;  // one of ours
  Entry* owner = nullptr;
  for (HWND o = GetWindow(w, GW_OWNER); o != nullptr && owner == nullptr; o = GetWindow(o, GW_OWNER))
    for (auto& [id, e] : entries_)
      if (e->hwnd == o && e->mode == doc::PluginEditorMode::Node) owner = e.get();
  RECT r{};
  GetWindowRect(w, &r);
  if (owner == nullptr)  // an unowned popup (a menu) placed over a host window, or near it
    for (auto& [id, e] : entries_) {
      if (e->mode != doc::PluginEditorMode::Node || e->hwnd == nullptr) continue;
      RECT hr{};
      GetWindowRect(e->hwnd, &hr);
      if (r.left >= hr.left - 64 && r.left <= hr.right + 64 && r.top >= hr.top - 64 && r.top <= hr.bottom + 64) owner = e.get();
    }
  if (owner == nullptr) {  // a menu of the editor pressed last (TrackPopupMenu places it where the editor said)
    wchar_t cls[16] = {};
    GetClassNameW(w, cls, 16);
    if (std::wstring_view(cls) == L"#32768" && nowSeconds() - lastPressAt_ < 5.0)
      if (auto it = entries_.find(lastPressed_); it != entries_.end() && it->second->mode == doc::PluginEditorMode::Node) owner = it->second.get();
  }
  if (owner == nullptr || !owner->placed || owner->world.x <= 0.0f || owner->world.y <= 0.0f) return;
  POINT origin{0, 0};
  ClientToScreen(owner->hwnd, &origin);
  // Its top-left in the editor's world units → where the node draws that point (the main window's px) → screen.
  // (its client px -> world units as the editor is now: PB.5)
  const float wx = static_cast<float>(r.left - origin.x) * owner->world.x / static_cast<float>(std::max<uint32_t>(owner->pw, 1));
  const float wy = static_cast<float>(r.top - origin.y) * owner->world.y / static_cast<float>(std::max<uint32_t>(owner->ph, 1));
  const ui::Rect& pl = owner->placement;
  const ui::Vec2 dev{pl.x0 + wx * (pl.x1 - pl.x0) / owner->world.x, pl.y0 + wy * (pl.y1 - pl.y0) / owner->world.y};
  const ui::Vec2 s = cfg_.toScreen ? cfg_.toScreen(dev) : dev;
  const int sx = static_cast<int>(std::lround(s.x)), sy = static_cast<int>(std::lround(s.y));
  if (sx == r.left && sy == r.top) return;
  SetWindowPos(w, nullptr, sx, sy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  ++stats_.popupsMoved;
  lastPopupAt_ = {static_cast<float>(sx), static_cast<float>(sy)};
}

// PB.3: CAPTURE (editor_host.h). The host is click-through, so the system sends real mouse input into a node editor's
// windows only when the editor took the capture on a forwarded press (JUCE, VSTGUI), or the wheel to an editor holding
// the Win32 focus. Then it is the main window's: its client point from where the message happened (msg.pt), so the face
// keeps the drag and maps it through the zoom (the editor still gets it, forwarded). The system's WM_MOUSELEAVE for such
// a window (the cursor is never over the invisible host) is dropped: the face sends a leave when the pointer leaves it.
bool EditorHost::reroute(void* msg) {
  MSG& m = *static_cast<MSG*>(msg);
  if (cfg_.mainWindow == nullptr || m.hwnd == nullptr) return false;
  const HWND root = GetAncestor(m.hwnd, GA_ROOT);
  for (const auto& [id, e] : entries_) {
    if (e->hwnd != root || e->mode != doc::PluginEditorMode::Node) continue;
    if (m.message == WM_MOUSELEAVE) {
      m.message = WM_NULL;
      return true;
    }
    const HWND main = static_cast<HWND>(cfg_.mainWindow);
    if (m.message != WM_MOUSEWHEEL && m.message != WM_MOUSEHWHEEL) {  // (the wheel's lParam is screen px already)
      POINT p = m.pt;
      ScreenToClient(main, &p);
      m.lParam = MAKELPARAM(static_cast<int16_t>(p.x), static_cast<int16_t>(p.y));
    }
    m.hwnd = main;
    return true;
  }
  return false;
}

intptr_t __stdcall EditorHost::getMessageHook(int code, uintptr_t wp, intptr_t lp) {
  if (code == HC_ACTION && lp != 0) {
    const UINT msg = reinterpret_cast<const MSG*>(lp)->message;
    if ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_MOUSELEAVE)
      for (EditorHost* h : gHosts)
        if (h->reroute(reinterpret_cast<MSG*>(lp))) break;
  }
  return CallNextHookEx(nullptr, code, static_cast<WPARAM>(wp), static_cast<LPARAM>(lp));
}

}  // namespace pq::app
