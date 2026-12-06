#include "synth_core.h"

#include <windows.h>
#include <windowsx.h>
#include <objbase.h>
#include <malloc.h>
#include <GL/gl.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

namespace pqtest {

__declspec(noinline) void useEditorStack() {
  // _alloca probes every page (__chkstk): a stack overflow when the thread's reservation is too small.
  auto* p = static_cast<volatile char*>(_alloca(kEditorStackBytes));
  for (size_t i = 0; i < kEditorStackBytes; i += 4096) p[i] = 0;
}

bool onOleSta() {
  if ((mode() & kPqModeSlowLoad) != 0) Sleep(kPqSlowLoadMs);  // PB.8: a plugin that takes its time to load
  APTTYPE t{};
  APTTYPEQUALIFIER q{};
  return SUCCEEDED(CoGetApartmentType(&t, &q)) && (t == APTTYPE_STA || t == APTTYPE_MAINSTA);
}

namespace {

constexpr uint32_t kLogCap = 8192;
std::mutex gLogMutex;
PqTestLogEntry gLog[kLogCap];
uint32_t gLogHead = 0, gLogCount = 0;
uint64_t gLogDropped = 0;
std::atomic<SynthCore*> gLastCore{nullptr};
std::atomic<HWND> gEditor{nullptr}, gPopup{nullptr};
std::atomic<uint64_t> gEditorsCreated{0};
std::atomic<uint32_t> gEditorDraw{0};
std::atomic<uint32_t> gMode{0};  // VP.13a: pq_test_plugin_set_mode
POINT gDragFrom{0, 0};  // PB.5: kPqModeScreenDrag (the editor's thread)  // lint-static-ok: test plugin
bool gDragging = false;  // lint-static-ok: test plugin
std::atomic<uint64_t> gGlFrames{0}, gGlStateErrors{0};

// VP.6c: the OpenGL child of draw modes 4 (rendered every 30 ms) and 5 (on demand: when sized or painted), on its own
// thread as JUCE's OpenGLContext does. Its pattern (pq_test_plugin_gl_pattern_rgb): the upper half of the child
// yellow | magenta, the lower half cyan | orange. Around every SwapBuffers it checks that the GL state it left is
// still there (scissor box and test, pack alignment, clear colour, read buffer): a capture that does not restore it
// counts an error (pq_test_plugin_gl_state_errors).
struct GlView {
  HWND wnd = nullptr;
  bool continuous = true;
  HANDLE ev = nullptr;
  std::atomic<bool> stop{false};
  std::thread th;
};
GlView* gGl = nullptr;  // main thread (one editor's child at a time)

uint32_t glPatternRgb(int x, int y, int w, int h) {
  const bool right = x >= w / 2, lower = y >= h / 2;
  if (!lower) return right ? 0xFF00FFu : 0xFFFF00u;
  return right ? 0xFF8000u : 0x00FFFFu;
}

void glRender(GlView* v) {
  HDC dc = GetDC(v->wnd);
  HGLRC rc = dc ? wglCreateContext(dc) : nullptr;
  if (rc == nullptr || !wglMakeCurrent(dc, rc)) {
    if (rc) wglDeleteContext(rc);
    if (dc) ReleaseDC(v->wnd, dc);
    return;
  }
  while (!v->stop.load()) {
    RECT r{};
    GetClientRect(v->wnd, &r);
    const int w = r.right, h = r.bottom;
    if (w > 0 && h > 0) {
      glViewport(0, 0, w, h);
      glEnable(GL_SCISSOR_TEST);
      const int upper = h / 2;  // window rows [0, upper) are GL rows [h - upper, h)
      const struct { int x, y, cw, ch, px, py; } q[4] = {
          {0, h - upper, w / 2, upper, 0, 0}, {w / 2, h - upper, w - w / 2, upper, w / 2, 0},
          {0, 0, w / 2, h - upper, 0, upper}, {w / 2, 0, w - w / 2, h - upper, w / 2, upper}};
      for (const auto& c : q) {
        const uint32_t rgb = glPatternRgb(c.px, c.py, w, h);
        glScissor(c.x, c.y, c.cw, c.ch);
        glClearColor(float(rgb >> 16) / 255.0f, float((rgb >> 8) & 0xFF) / 255.0f, float(rgb & 0xFF) / 255.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
      }
      // The state a capture must leave alone.
      glScissor(1, 2, 3, 4);
      glPixelStorei(GL_PACK_ALIGNMENT, 2);
      glClearColor(0.25f, 0.5f, 0.75f, 0.0f);
      GLint readBuf = 0;
      glGetIntegerv(GL_READ_BUFFER, &readBuf);
      SwapBuffers(dc);
      GLint box[4] = {}, align = 0, readAfter = 0;
      GLfloat cc[4] = {};
      glGetIntegerv(GL_SCISSOR_BOX, box);
      glGetIntegerv(GL_PACK_ALIGNMENT, &align);
      glGetFloatv(GL_COLOR_CLEAR_VALUE, cc);
      glGetIntegerv(GL_READ_BUFFER, &readAfter);
      if (!glIsEnabled(GL_SCISSOR_TEST) || box[0] != 1 || box[1] != 2 || box[2] != 3 || box[3] != 4 || align != 2 ||
          cc[0] != 0.25f || cc[1] != 0.5f || cc[2] != 0.75f || readAfter != readBuf || glGetError() != GL_NO_ERROR)
        gGlStateErrors.fetch_add(1);
      glDisable(GL_SCISSOR_TEST);
      gGlFrames.fetch_add(1);
    }
    WaitForSingleObject(v->ev, v->continuous ? 30 : INFINITE);
  }
  wglMakeCurrent(nullptr, nullptr);
  wglDeleteContext(rc);
  ReleaseDC(v->wnd, dc);
}

LRESULT CALLBACK glProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
      ValidateRect(h, nullptr);
      if (gGl && gGl->wnd == h) SetEvent(gGl->ev);
      return 0;
    case WM_SIZE:
      if (gGl && gGl->wnd == h) SetEvent(gGl->ev);
      return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

HINSTANCE thisModule() {
  HMODULE m = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&thisModule), &m);
  return m;
}

uint32_t patternRgb(int x, int y, int w, int h) {
  const bool right = x >= w / 2, bottom = y >= h / 2;
  if (!bottom) return right ? 0x00FF00u : 0xFF0000u;
  return right ? 0xFFFFFFu : 0x0000FFu;
}

LRESULT CALLBACK popupProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(h, &ps);
      HBRUSH b = CreateSolidBrush(RGB(255, 255, 0));
      RECT r;
      GetClientRect(h, &r);
      FillRect(dc, &r, b);
      DeleteObject(b);
      EndPaint(h, &ps);
      return 0;
    }
    case WM_LBUTTONDOWN: {
      PqTestLogEntry e;
      e.kind = kPqLogPopupClick;
      e.msg = msg;
      e.x = GET_X_LPARAM(lp);
      e.y = GET_Y_LPARAM(lp);
      logEvent(e);
      DestroyWindow(h);
      return 0;
    }
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) DestroyWindow(h);
      return 0;
    case WM_DESTROY:
      gPopup.store(nullptr);
      return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

void openPopup(HWND editor, int clientX, int clientY) {
  POINT p{clientX, clientY};
  ClientToScreen(editor, &p);
  if (HWND old = gPopup.load()) DestroyWindow(old);
  HWND owner = GetAncestor(editor, GA_ROOT);
  HWND pop = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"pq_test_synth_popup", L"", WS_POPUP | WS_BORDER, p.x,
                             p.y, 160, 100, owner, nullptr, thisModule(), nullptr);
  gPopup.store(pop);
  PqTestLogEntry e;
  e.kind = kPqLogPopupOpen;
  e.x = p.x;
  e.y = p.y;
  logEvent(e);
  ShowWindow(pop, SW_SHOWNOACTIVATE);
}

LRESULT CALLBACK editorProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_TIMER:  // VP.6b: draw mode 3 repaints all the time
      if (wp == 1 && gEditorDraw.load() == 3) InvalidateRect(h, nullptr, FALSE);
      return 0;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(h, &ps);
      // VP.6b (pq_test_plugin_set_editor_draw): like an OpenGL editor in a hidden host, draw nothing (2); like a meter
      // with no signal, one flat colour, repainted every 30 ms (3).
      const uint32_t draw = gEditorDraw.load();
      if (draw == 2) {
        EndPaint(h, &ps);
        return 0;
      }
      if (draw == 3) {
        RECT all;
        GetClientRect(h, &all);
        FillRect(dc, &all, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        EndPaint(h, &ps);
        return 0;
      }
      RECT r;
      GetClientRect(h, &r);
      const int w = r.right, ht = r.bottom;
      const RECT q[4] = {{0, 0, w / 2, ht / 2}, {w / 2, 0, w, ht / 2}, {0, ht / 2, w / 2, ht}, {w / 2, ht / 2, w, ht}};
      for (const RECT& rr : q) {
        const uint32_t c = patternRgb(rr.left, rr.top, w, ht);
        HBRUSH b = CreateSolidBrush(RGB(c >> 16, (c >> 8) & 0xFF, c & 0xFF));
        FillRect(dc, &rr, b);
        DeleteObject(b);
      }
      EndPaint(h, &ps);
      return 0;
    }
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MOUSEWHEEL: {
      PqTestLogEntry e;
      e.kind = kPqLogMouse;
      e.msg = msg;
      e.wparam = wp;
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      if (msg == WM_MOUSEWHEEL) ScreenToClient(h, &p);  // wheel coordinates are screen coordinates
      e.x = p.x;
      e.y = p.y;
      if ((gMode.load() & kPqModeHitTest) != 0) {  // PB.3: as JUCE's ComponentPeer::contains, the screen must show us there
        POINT s = p;
        ClientToScreen(h, &s);
        const HWND at = WindowFromPoint(s);
        if (at != h && !IsChild(h, at)) {
          e.kind = kPqLogMouseRejected;
          logEvent(e);
          return 0;
        }
      }
      logEvent(e);
      if ((gMode.load() & kPqModeScreenDrag) != 0) {  // PB.5: JUCE's MouseEvent offset from the press
        POINT s = p;
        ClientToScreen(h, &s);
        if (msg == WM_LBUTTONDOWN) {  // (and the capture, as JUCE takes it)
          gDragFrom = s;
          gDragging = true;
          SetCapture(h);
        } else if (msg == WM_LBUTTONUP) {
          gDragging = false;
          if (GetCapture() == h) ReleaseCapture();
        } else if (msg == WM_MOUSEMOVE && gDragging && (wp & MK_LBUTTON) != 0) {
          POINT from = gDragFrom;  // the press's screen point where the window is NOW
          ScreenToClient(h, &from);
          PqTestLogEntry d;
          d.kind = kPqLogDrag;
          d.x = p.x - from.x;
          d.y = p.y - from.y;
          logEvent(d);
        }
      }
      if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN) SetFocus(h);
      if (msg == WM_RBUTTONUP) openPopup(h, p.x, p.y);
      return 0;
    }
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_CHAR: {
      PqTestLogEntry e;
      e.kind = kPqLogKey;
      e.msg = msg;
      e.wparam = wp;
      logEvent(e);
      // PB.6: JUCE's way with a key it does not consume (all of them, here): posted to the parent
      if ((gMode.load() & kPqModeForwardKeys) != 0 && msg != WM_CHAR)
        if (HWND parent = GetParent(h)) PostMessageW(parent, msg, wp, lp);
      return 0;
    }
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS;
    case WM_SIZE:
      if (HWND gl = FindWindowExW(h, nullptr, L"pq_test_synth_gl", nullptr)) {
        const int w = LOWORD(lp), ht = HIWORD(lp);
        const bool full = gEditorDraw.load() == 7;  // (7: the whole editor)
        SetWindowPos(gl, nullptr, 0, full ? 0 : ht / 2, w, full ? ht : ht - ht / 2, SWP_NOZORDER | SWP_NOACTIVATE);
      }
      return 0;
    case WM_DESTROY:
      if (gEditor.load() == h) gEditor.store(nullptr);
      return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

// Window classes a DLL registers outlive its unload (with a dangling WndProc): registered while an editor exists and
// unregistered with the last one.
int gEditors = 0;  // main thread only

void registerClasses() {
  if (gEditors++ > 0) return;
  WNDCLASSW wc{};
  wc.style = CS_DBLCLKS;
  wc.lpfnWndProc = editorProc;
  wc.hInstance = thisModule();
  wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  wc.lpszClassName = L"pq_test_synth_editor";
  RegisterClassW(&wc);
  WNDCLASSW pc{};
  pc.lpfnWndProc = popupProc;
  pc.hInstance = thisModule();
  pc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  pc.lpszClassName = L"pq_test_synth_popup";
  RegisterClassW(&pc);
  WNDCLASSW gc{};
  gc.style = CS_OWNDC;
  gc.lpfnWndProc = glProc;
  gc.hInstance = thisModule();
  gc.lpszClassName = L"pq_test_synth_gl";
  RegisterClassW(&gc);
}

void unregisterClasses() {
  if (--gEditors > 0) return;
  UnregisterClassW(L"pq_test_synth_editor", thisModule());
  UnregisterClassW(L"pq_test_synth_popup", thisModule());
  UnregisterClassW(L"pq_test_synth_gl", thisModule());
}

}  // namespace

void logEvent(const PqTestLogEntry& e) {
  std::lock_guard lock(gLogMutex);
  if (gLogCount >= kLogCap) {
    ++gLogDropped;
    return;
  }
  gLog[(gLogHead + gLogCount++) % kLogCap] = e;
}

namespace {
constexpr uint32_t kTransportCap = 4096;  // SW.1
std::mutex gTransportMutex;
PqTestTransport gTransport[kTransportCap];
uint32_t gTransportHead = 0, gTransportCount = 0;
}  // namespace

void logTransport(const PqTestTransport& t) {
  std::lock_guard lock(gTransportMutex);
  if (gTransportCount >= kTransportCap) return;
  gTransport[(gTransportHead + gTransportCount++) % kTransportCap] = t;
}

// ---- synth ----------------------------------------------------------------------------------------------------------

SynthCore::~SynthCore() {
  SynthCore* self = this;
  gLastCore.compare_exchange_strong(self, nullptr);
}

void SynthCore::activate(double sampleRate, uint32_t) {
  sr_ = sampleRate;
  delay_.assign(kLatencySteps + 1, 0.0f);
  delayPos_ = 0;
  for (auto& v : voices_) v = Voice{};
  std::fill(std::begin(bend_), std::end(bend_), 0.0);
  gLastCore.store(this);
}

void SynthCore::setParam(uint32_t id, double v) {
  v = std::clamp(v, 0.0, 1.0);
  if (id == kGain) gain_.store(v);
  else if (id == kLatency) latency_.store(uint32_t(std::lround(v * kLatencySteps)));
}

double SynthCore::param(uint32_t id) const {
  if (id == kGain) return gain_.load();
  if (id == kLatency) return double(latency_.load()) / kLatencySteps;
  if (id == kState) return double(std::min<uint64_t>(counter_.load(), kStateSteps)) / kStateSteps;
  return 0;
}

double SynthCore::freq(const Voice& v) const {
  const double bend = v.channel >= 0 && v.channel < 16 ? bend_[v.channel] * kBendRange : 0.0;
  return 440.0 * std::exp2((double(v.key) + v.tuning + bend - 69.0) / 12.0);
}

void SynthCore::apply(const SynthEvent& e) {
  PqTestLogEntry l;
  l.offset = e.offset;
  l.block = block_;
  l.key = e.key;
  l.channel = e.channel;
  l.noteId = e.noteId;
  l.expr = e.expr;
  l.paramId = e.paramId;
  l.value = e.value;
  switch (e.kind) {
    case SynthEvent::NoteOn: {
      l.kind = kPqLogNoteOn;
      counter_.fetch_add(1);
      Voice* slot = nullptr;
      for (auto& v : voices_)
        if (!v.on) { slot = &v; break; }
      if (!slot) slot = &voices_[0];
      *slot = Voice{true, e.key, e.channel, e.noteId, e.value, 0.0, 0.0};
      break;
    }
    case SynthEvent::NoteOff:
      l.kind = kPqLogNoteOff;
      for (auto& v : voices_)
        if (v.on && (e.noteId >= 0 ? v.noteId == e.noteId : (v.key == e.key && v.channel == e.channel))) v.on = false;
      break;
    case SynthEvent::Tuning:
      l.kind = kPqLogExpression;
      l.expr = 2;
      for (auto& v : voices_)
        if (v.on && (e.noteId >= 0 ? v.noteId == e.noteId : (v.key == e.key && v.channel == e.channel))) v.tuning = e.value;
      break;
    case SynthEvent::Expression: l.kind = kPqLogExpression; break;
    case SynthEvent::Bend:
      l.kind = kPqLogBend;
      if (e.channel >= 0 && e.channel < 16) bend_[e.channel] = e.value;
      break;
    case SynthEvent::Pressure: l.kind = kPqLogPressure; break;
    case SynthEvent::Cc: l.kind = kPqLogCc; break;
    case SynthEvent::Param:
      l.kind = kPqLogParam;
      setParam(e.paramId, e.value);
      break;
  }
  logEvent(l);
}

void SynthCore::process(const SynthEvent* ev, uint32_t n, float* const* out, uint32_t nch, uint32_t frames) {
  uint32_t k = 0;
  const double g = 0.2 * 2.0 * gain_.load();
  const uint32_t lat = std::min(latency_.load(), kLatencySteps);
  const uint32_t dsize = uint32_t(delay_.size());
  for (uint32_t i = 0; i < frames; ++i) {
    while (k < n && ev[k].offset <= i) apply(ev[k++]);
    double s = 0;
    for (auto& v : voices_) {
      if (!v.on) continue;
      s += std::sin(v.phase) * v.velocity;
      v.phase += 2.0 * 3.14159265358979323846 * freq(v) / sr_;
      if (v.phase > 6.283185307179586) v.phase -= 6.283185307179586;
    }
    // Delay by `lat` frames.
    delay_[delayPos_] = float(s * g);
    const float y = delay_[(delayPos_ + dsize - lat) % dsize];
    delayPos_ = (delayPos_ + 1) % dsize;
    for (uint32_t c = 0; c < nch; ++c) out[c][i] = y;
  }
  while (k < n) apply(ev[k++]);
  ++block_;
}

// ---- editor ---------------------------------------------------------------------------------------------------------

void* createEditor(void* parent, int w, int h) {
  registerClasses();
  HWND e = CreateWindowExW(0, L"pq_test_synth_editor", L"pq_test_synth", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0,
                           0, w, h, static_cast<HWND>(parent), nullptr, thisModule(), nullptr);
  if (!e) unregisterClasses();
  gEditor.store(e);
  if (e) {
    gEditorsCreated.fetch_add(1);
    SetTimer(e, 1, 30, nullptr);
  }
  const uint32_t draw = gEditorDraw.load();
  if (e && draw >= 4 && draw <= 7) {  // an OpenGL child over the bottom half: rendered (4, 5: VP.6c), or only a pixel format
    // (6: VP.6b); (7) rendered every 30 ms over the whole editor (VP.6c measurements)
    const bool full = draw == 7;
    HWND gl = CreateWindowExW(0, L"pq_test_synth_gl", L"", WS_CHILD | WS_VISIBLE, 0, full ? 0 : h / 2, w, full ? h : h - h / 2, e, nullptr,
                              thisModule(), nullptr);
    if (HDC dc = gl ? GetDC(gl) : nullptr) {
      PIXELFORMATDESCRIPTOR pfd{};
      pfd.nSize = sizeof pfd;
      pfd.nVersion = 1;
      pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
      pfd.iPixelType = PFD_TYPE_RGBA;
      pfd.cColorBits = 32;
      const int pf = ChoosePixelFormat(dc, &pfd);
      if (pf != 0) SetPixelFormat(dc, pf, &pfd);
      ReleaseDC(gl, dc);
    }
    if (gl && draw != 6 && gGl == nullptr) {
      gGl = new GlView();
      gGl->wnd = gl;
      gGl->continuous = draw != 5;
      gGl->ev = CreateEventW(nullptr, FALSE, TRUE, nullptr);
      gGl->th = std::thread(glRender, gGl);
    }
  }
  return e;
}

void destroyEditor(void* hwnd) {
  if (!hwnd) return;
  if (HWND p = gPopup.load()) DestroyWindow(p);
  if (gGl && IsChild(static_cast<HWND>(hwnd), gGl->wnd)) {  // the GL thread ends (its context deleted) before the windows go
    gGl->stop.store(true);
    SetEvent(gGl->ev);
    gGl->th.join();
    CloseHandle(gGl->ev);
    delete gGl;
    gGl = nullptr;
  }
  DestroyWindow(static_cast<HWND>(hwnd));
  unregisterClasses();
}

void misbehaveOnSize() {
  const uint32_t m = gMode.load();
  if ((m & kPqModeBlockEditor) != 0) Sleep(kPqBlockEditorMs);
  if ((m & kPqModeModalEditor) != 0) {
    const ULONGLONG until = GetTickCount64() + kPqBlockEditorMs;
    while (GetTickCount64() < until) {
      MSG msg;
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
      MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    }
  }
  if ((m & kPqModeCrashEditor) != 0) {
    volatile int* nowhere = nullptr;
    *nowhere = 1;  // an access violation inside the host's call
  }
}

void resizeEditor(void* hwnd, int w, int h) {
  if (hwnd) SetWindowPos(static_cast<HWND>(hwnd), nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
}

}  // namespace pqtest

namespace pqtest {
uint32_t mode() { return gMode.load(); }
}  // namespace pqtest

// ---- exports ----------------------------------------------------------------------------------------------------------

extern "C" __declspec(dllexport) uint32_t pq_test_plugin_log(PqTestLogEntry* out, uint32_t max) {
  std::lock_guard lock(pqtest::gLogMutex);
  const uint32_t n = std::min(max, pqtest::gLogCount);
  for (uint32_t i = 0; i < n; ++i) out[i] = pqtest::gLog[(pqtest::gLogHead + i) % pqtest::kLogCap];
  pqtest::gLogHead = (pqtest::gLogHead + n) % pqtest::kLogCap;
  pqtest::gLogCount -= n;
  return n;
}
extern "C" __declspec(dllexport) uint32_t pq_test_plugin_transport(PqTestTransport* out, uint32_t max) {  // SW.1
  std::lock_guard lock(pqtest::gTransportMutex);
  const uint32_t n = std::min(max, pqtest::gTransportCount);
  for (uint32_t i = 0; i < n; ++i) out[i] = pqtest::gTransport[(pqtest::gTransportHead + i) % pqtest::kTransportCap];
  pqtest::gTransportHead = (pqtest::gTransportHead + n) % pqtest::kTransportCap;
  pqtest::gTransportCount -= n;
  return n;
}
extern "C" __declspec(dllexport) uint64_t pq_test_plugin_log_dropped() {
  std::lock_guard lock(pqtest::gLogMutex);
  return pqtest::gLogDropped;
}
extern "C" __declspec(dllexport) uint64_t pq_test_plugin_counter() {
  auto* c = pqtest::gLastCore.load();
  return c ? c->counter() : 0;
}
extern "C" __declspec(dllexport) void* pq_test_plugin_editor_hwnd() { return pqtest::gEditor.load(); }
extern "C" __declspec(dllexport) void pq_test_plugin_set_editor_draw(uint32_t mode) { pqtest::gEditorDraw.store(mode); }
extern "C" __declspec(dllexport) uint64_t pq_test_plugin_editors_created() { return pqtest::gEditorsCreated.load(); }
extern "C" __declspec(dllexport) void pq_test_plugin_set_mode(uint32_t mode) { pqtest::gMode.store(mode); }
extern "C" __declspec(dllexport) uint64_t pq_test_plugin_gl_frames() { return pqtest::gGlFrames.load(); }
extern "C" __declspec(dllexport) uint64_t pq_test_plugin_gl_state_errors() { return pqtest::gGlStateErrors.load(); }
extern "C" __declspec(dllexport) uint32_t pq_test_plugin_gl_pattern_rgb(int32_t x, int32_t y, int32_t w, int32_t h) {
  return pqtest::glPatternRgb(x, y, w, h);
}
extern "C" __declspec(dllexport) void* pq_test_plugin_popup_hwnd() { return pqtest::gPopup.load(); }
extern "C" __declspec(dllexport) uint32_t pq_test_plugin_pattern_rgb(int32_t x, int32_t y, int32_t w, int32_t h) {
  return pqtest::patternRgb(x, y, w, h);
}
