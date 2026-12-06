// VP.6c: OpenGL presents of hidden editors copied in-process (pq/app/gl_capture.h): inline detours on the presents,
// the back buffer blitted into a D3D11 texture through WGL_NV_DX_interop2 (or read back), handed to the main thread by a
// triple buffer per GL window.
//
// Not the audio thread: the hooks run on plugins' GL threads (and the main thread); the context table takes a mutex.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// (after windows.h)
#include <d3d11.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#include "pq/app/gl_capture.h"

namespace pq::app {

namespace {

// ---- inline hooks -------------------------------------------------------------------------------------------------

// One instruction of a function prologue from a small whitelist: its length, 0 if not recognised (no hook then).
// kind 0: copied as is; 1: jmp rel32 (another hook's: relocated, terminal); 2: jmp [rip + disp32] (terminal).
size_t decodeOne(const uint8_t* p, int& kind) noexcept {
  kind = 0;
  if (p[0] == 0xE9) {
    kind = 1;
    return 5;
  }
  if (p[0] == 0xFF && p[1] == 0x25) {
    kind = 2;
    return 6;
  }
  if (p[0] == 0x48 && p[1] == 0xFF && p[2] == 0x25) {
    kind = 2;
    return 7;
  }
  size_t i = 0;
  if ((p[i] & 0xF0) == 0x40) ++i;  // REX
  const uint8_t op = p[i++];
  if (op >= 0x50 && op <= 0x57) return i;  // push r
  auto modrm = [&](size_t imm) -> size_t {
    const uint8_t m = p[i++];
    const uint8_t mod = m >> 6, rm = m & 7;
    if (mod == 0 && rm == 5) return 0;  // RIP-relative: not relocated
    if (mod != 3 && rm == 4) {
      const uint8_t sib = p[i++];
      if (mod == 0 && (sib & 7) == 5) i += 4;
    }
    if (mod == 1) i += 1;
    else if (mod == 2) i += 4;
    return i + imm;
  };
  switch (op) {
    case 0x01: case 0x03: case 0x29: case 0x2B: case 0x31: case 0x33: case 0x39: case 0x3B: case 0x85:
    case 0x89: case 0x8B: case 0x8D: return modrm(0);
    case 0x83: return modrm(1);
    case 0x81: return modrm(4);
    case 0xC7: return ((p[i] >> 3) & 7) == 0 ? modrm(4) : 0;
    default: return 0;
  }
}

// A page within ±1.75 GB of `target` (a rel32 jump reaches it).
uint8_t* allocNear(const uint8_t* target) noexcept {
  SYSTEM_INFO si{};
  GetSystemInfo(&si);
  const uintptr_t gran = si.dwAllocationGranularity, t = reinterpret_cast<uintptr_t>(target);
  const uintptr_t range = 0x70000000ull;
  const uintptr_t lo = t > range + gran ? t - range : gran;
  for (uintptr_t a = (t & ~(gran - 1)); a > lo;) {
    a -= gran;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi) == 0) break;
    if (mbi.State == MEM_FREE) {
      if (void* r = VirtualAlloc(reinterpret_cast<void*>(a), 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE))
        return static_cast<uint8_t*>(r);
    } else {
      a = reinterpret_cast<uintptr_t>(mbi.AllocationBase) & ~(gran - 1);
    }
  }
  for (uintptr_t a = (t & ~(gran - 1)) + gran; a < t + range;) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi) == 0) break;
    if (mbi.State == MEM_FREE) {
      const uintptr_t at = (reinterpret_cast<uintptr_t>(mbi.BaseAddress) + gran - 1) & ~(gran - 1);
      if (void* r = VirtualAlloc(reinterpret_cast<void*>(at), 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE))
        return static_cast<uint8_t*>(r);
    }
    a = (reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize + gran - 1) & ~(gran - 1);
  }
  return nullptr;
}

void putAbsJump(uint8_t* at, const void* to) noexcept {  // jmp [rip+0]; dq to   (14 bytes)
  at[0] = 0xFF;
  at[1] = 0x25;
  std::memset(at + 2, 0, 4);
  const uint64_t v = reinterpret_cast<uint64_t>(to);
  std::memcpy(at + 6, &v, 8);
}

struct Hook {
  const wchar_t* module;
  const char* name;
  void* detour;
  uint8_t* target = nullptr;
  uint8_t* page = nullptr;   // [0, 14): relay to the detour; [16, …): trampoline
  uint8_t saved[8] = {};
  size_t len = 0;            // prologue bytes displaced (≥ 5)
  bool prepared = false, failed = false, installed = false;
  void* original() const noexcept { return page + 16; }
};

// Builds the relay and the trampoline once (kept for the process's lifetime: a thread may still be inside them).
bool prepare(Hook& h, std::string& why) {
  if (h.prepared) return true;
  if (h.failed) {
    why = std::string(h.name) + ": not hookable";
    return false;
  }
  HMODULE m = LoadLibraryW(h.module);  // (kept loaded: the hook points into it)
  h.target = m ? reinterpret_cast<uint8_t*>(GetProcAddress(m, h.name)) : nullptr;
  if (h.target == nullptr) {
    h.failed = true;
    why = std::string(h.name) + ": not found";
    return false;
  }
  h.page = allocNear(h.target);
  if (h.page == nullptr) {
    h.failed = true;
    why = std::string(h.name) + ": no memory near it";
    return false;
  }
  uint8_t* tr = h.page + 16;
  size_t n = 0, out = 0;
  bool terminal = false;
  while (n < 5) {
    int kind = 0;
    const size_t l = decodeOne(h.target + n, kind);
    if (l == 0) {
      char b[96];
      std::snprintf(b, sizeof b, "%s: prologue byte %02x at +%zu not relocatable", h.name, h.target[n], n);
      why = b;
      h.failed = true;
      return false;
    }
    if (kind == 1) {
      int32_t rel;
      std::memcpy(&rel, h.target + n + 1, 4);
      putAbsJump(tr + out, h.target + n + 5 + rel);
      out += 14;
      terminal = true;
    } else if (kind == 2) {
      int32_t rel;
      std::memcpy(&rel, h.target + n + l - 4, 4);
      const uint64_t slot = reinterpret_cast<uint64_t>(h.target + n + l + rel);
      tr[out++] = 0x48;  // mov rax, imm64 (rax is free at a function's entry); jmp [rax]
      tr[out++] = 0xB8;
      std::memcpy(tr + out, &slot, 8);
      out += 8;
      tr[out++] = 0xFF;
      tr[out++] = 0x20;
      terminal = true;
    } else {
      std::memcpy(tr + out, h.target + n, l);
      out += l;
    }
    n += l;
    if (terminal) break;
  }
  if (!terminal) putAbsJump(tr + out, h.target + n);
  putAbsJump(h.page, h.detour);
  DWORD old = 0;
  VirtualProtect(h.page, 4096, PAGE_EXECUTE_READ, &old);
  FlushInstructionCache(GetCurrentProcess(), h.page, 4096);
  h.len = n;
  std::memcpy(h.saved, h.target, 8);
  h.prepared = true;
  return true;
}

using NextThread = LONG(NTAPI*)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, PHANDLE);
NextThread gNextThread = nullptr;  // ntdll!NtGetNextThread (prepareAll)  // lint-static-ok: app, set once under gPrepareMutex

// Every other thread of the process suspended (no allocation while they are: one may hold the heap's lock).
// BR.S: the threads come from ntdll's NtGetNextThread (this process's only: a few dozen handles), not from a toolhelp
// snapshot (every thread of the SYSTEM: measured 60 ms idle, up to 3 s on a loaded machine, on the UI thread with the
// audio threads waiting behind it), and each thread's instruction pointer is read once, not once per hook. The
// snapshot remains the fallback where the export is missing.
struct Freeze {
  static constexpr size_t kMaxThreads = 4096;  // (reserved before anything is suspended)
  static constexpr DWORD kAccess = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION;
  std::vector<HANDLE> threads;
  std::vector<uintptr_t> ips;  // per thread: its next instruction (0: not read)
  Freeze() {
    threads.reserve(kMaxThreads);
    ips.reserve(kMaxThreads);
    const NextThread next = gNextThread;  // (resolved by prepareAll: nothing here takes the loader's lock)
    const DWORD self = GetCurrentThreadId();
    if (next != nullptr) {
      HANDLE prev = nullptr, t = nullptr, own = nullptr;
      while (threads.size() < kMaxThreads && next(GetCurrentProcess(), prev, kAccess, 0, 0, &t) >= 0) {
        if (own != nullptr) CloseHandle(own);  // (this thread's handle: only the walk's cursor)
        own = nullptr;
        prev = t;
        if (GetThreadId(t) == self) {
          own = t;
          continue;
        }
        if (SuspendThread(t) == static_cast<DWORD>(-1)) continue;  // (kept open as the cursor; closed below)
        threads.push_back(t);
      }
      if (own != nullptr) CloseHandle(own);
    } else {
      DWORD ids[1024];
      size_t n = 0;
      HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te{};
        te.dwSize = sizeof te;
        const DWORD pid = GetCurrentProcessId();
        if (Thread32First(snap, &te)) do {
            if (te.th32OwnerProcessID == pid && te.th32ThreadID != self && n < 1024) ids[n++] = te.th32ThreadID;
            te.dwSize = sizeof te;
          } while (Thread32Next(snap, &te));
        CloseHandle(snap);
      }
      for (size_t i = 0; i < n; ++i) {
        HANDLE t = OpenThread(kAccess, FALSE, ids[i]);
        if (t == nullptr) continue;
        if (SuspendThread(t) == static_cast<DWORD>(-1)) {
          CloseHandle(t);
          continue;
        }
        threads.push_back(t);
      }
    }
    for (HANDLE t : threads) {  // (GetThreadContext waits until the thread is really suspended)
      CONTEXT c{};
      c.ContextFlags = CONTEXT_CONTROL;
      ips.push_back(GetThreadContext(t, &c) ? static_cast<uintptr_t>(c.Rip) : 0);
    }
  }
  // A thread whose next instruction is in [from, from + len) continues at the same offset from `to`.
  void moveIps(const uint8_t* from, size_t len, const uint8_t* to) noexcept {
    const uintptr_t f = reinterpret_cast<uintptr_t>(from);
    for (size_t i = 0; i < threads.size(); ++i) {
      if (ips[i] < f || ips[i] >= f + len) continue;
      CONTEXT c{};
      c.ContextFlags = CONTEXT_CONTROL;
      if (!GetThreadContext(threads[i], &c)) continue;
      c.Rip = reinterpret_cast<uintptr_t>(to) + (ips[i] - f);
      if (SetThreadContext(threads[i], &c)) ips[i] = static_cast<uintptr_t>(c.Rip);
    }
  }
  ~Freeze() {
    for (HANDLE t : threads) {
      ResumeThread(t);
      CloseHandle(t);
    }
  }
};

void writeCode(uint8_t* at, const uint8_t* bytes, size_t n) noexcept {
  DWORD old = 0;
  VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old);
  std::memcpy(at, bytes, n);
  VirtualProtect(at, n, old, &old);
  FlushInstructionCache(GetCurrentProcess(), at, n);
}

// ---- OpenGL --------------------------------------------------------------------------------------------------------

using GLenum = unsigned;
using GLuint = unsigned;
using GLint = int;
using GLboolean = unsigned char;
constexpr GLenum kGlTexture2D = 0x0DE1, kGlColorBufferBit = 0x4000, kGlNearest = 0x2600, kGlLinear = 0x2601, kGlBack = 0x0405,
                 kGlReadBuffer = 0x0C02, kGlScissorTest = 0x0C11, kGlRasterizerDiscard = 0x8C89, kGlColorWritemask = 0x0C23,
                 kGlColorClearValue = 0x0C22, kGlPackAlignment = 0x0D05, kGlPackRowLength = 0x0D02, kGlPackSkipRows = 0x0D03,
                 kGlPackSkipPixels = 0x0D04, kGlPixelPackBuffer = 0x88EB, kGlPixelPackBufferBinding = 0x88ED, kGlRgba = 0x1908,
                 kGlRgba8 = 0x8058, kGlUnsignedByte = 0x1401, kGlVersion = 0x1F02, kGlReadFramebuffer = 0x8CA8,
                 kGlDrawFramebuffer = 0x8CA9, kGlReadFramebufferBinding = 0x8CAA, kGlDrawFramebufferBinding = 0x8CA6,
                 kGlColorAttachment0 = 0x8CE0, kGlFramebufferComplete = 0x8CD5, kGlSampleBuffers = 0x80A8,
                 kGlTextureBinding2D = 0x8069, kGlTextureMinFilter = 0x2801, kGlTextureMagFilter = 0x2800;
constexpr GLenum kWglAccessWriteDiscard = 0x0002;
constexpr UINT kWglSwapMainPlane = 0x00000001;

struct Gl {
  void(APIENTRY* GetIntegerv)(GLenum, GLint*) = nullptr;
  void(APIENTRY* GetBooleanv)(GLenum, GLboolean*) = nullptr;
  void(APIENTRY* GetFloatv)(GLenum, float*) = nullptr;
  GLboolean(APIENTRY* IsEnabled)(GLenum) = nullptr;
  void(APIENTRY* Enable)(GLenum) = nullptr;
  void(APIENTRY* Disable)(GLenum) = nullptr;
  void(APIENTRY* ColorMask)(GLboolean, GLboolean, GLboolean, GLboolean) = nullptr;
  void(APIENTRY* ClearColor)(float, float, float, float) = nullptr;
  void(APIENTRY* Clear)(GLenum) = nullptr;
  void(APIENTRY* ReadBuffer)(GLenum) = nullptr;
  void(APIENTRY* ReadPixels)(GLint, GLint, GLint, GLint, GLenum, GLenum, void*) = nullptr;
  void(APIENTRY* PixelStorei)(GLenum, GLint) = nullptr;
  void(APIENTRY* GenTextures)(GLint, GLuint*) = nullptr;
  void(APIENTRY* DeleteTextures)(GLint, const GLuint*) = nullptr;
  void(APIENTRY* BindTexture)(GLenum, GLuint) = nullptr;
  void(APIENTRY* TexImage2D)(GLenum, GLint, GLint, GLint, GLint, GLint, GLenum, GLenum, const void*) = nullptr;
  void(APIENTRY* TexParameteri)(GLenum, GLenum, GLint) = nullptr;
  const GLboolean*(APIENTRY* GetString)(GLenum) = nullptr;
  // 3.0 / ARB_framebuffer_object
  void(APIENTRY* GenFramebuffers)(GLint, GLuint*) = nullptr;
  void(APIENTRY* DeleteFramebuffers)(GLint, const GLuint*) = nullptr;
  void(APIENTRY* BindFramebuffer)(GLenum, GLuint) = nullptr;
  void(APIENTRY* FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint) = nullptr;
  GLenum(APIENTRY* CheckFramebufferStatus)(GLenum) = nullptr;
  void(APIENTRY* BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLenum, GLenum) = nullptr;
  void(APIENTRY* BindBuffer)(GLenum, GLuint) = nullptr;
  // WGL_NV_DX_interop2
  HANDLE(WINAPI* DXOpenDeviceNV)(void*) = nullptr;
  BOOL(WINAPI* DXCloseDeviceNV)(HANDLE) = nullptr;
  HANDLE(WINAPI* DXRegisterObjectNV)(HANDLE, void*, GLuint, GLenum, GLenum) = nullptr;
  BOOL(WINAPI* DXUnregisterObjectNV)(HANDLE, HANDLE) = nullptr;
  BOOL(WINAPI* DXLockObjectsNV)(HANDLE, GLint, HANDLE*) = nullptr;
  BOOL(WINAPI* DXUnlockObjectsNV)(HANDLE, GLint, HANDLE*) = nullptr;
};

// opengl32's WGL entry points (resolved with the hooks).
struct Wgl {
  HGLRC(WINAPI* GetCurrentContext)() = nullptr;
  HDC(WINAPI* GetCurrentDC)() = nullptr;
  BOOL(WINAPI* MakeCurrent)(HDC, HGLRC) = nullptr;
  PROC(WINAPI* GetProcAddress)(LPCSTR) = nullptr;
  HMODULE module = nullptr;
};
Wgl gWgl;  // lint-static-ok: written once on the main thread before the hooks exist; read by GL threads after

// One GL window's frames (pq/app/gl_capture.h "Handover").
struct Slot {
  ID3D11Texture2D* tex = nullptr;  // GPU: registered with `regCtx` as `glTex` (`obj`)
  GLuint glTex = 0;
  HANDLE obj = nullptr;
  HGLRC regCtx = nullptr;
  uint32_t tw = 0, th = 0;         // the texture's size
  std::vector<uint8_t> rgba;       // readback
  uint32_t fw = 0, fh = 0;         // the frame
  bool gpu = false, valid = false;
};

struct Surface {
  std::atomic<int> refs{2};         // the tap's and the context's
  std::atomic<bool> detached{false};  // the tap ended
  std::atomic<HGLRC> owner{nullptr};  // the context drawing it (null: its context was deleted; the next one adopts it)
  HWND window = nullptr;
  ID3D11Device* dev = nullptr;      // referenced
  Slot slots[3];
  uint32_t writer = 0, reader = 2;  // GL thread / main thread
  std::atomic<uint32_t> middle{1};  // | kFresh: written since the reader took it
  static constexpr uint32_t kFresh = 4;
  ~Surface() {
    for (Slot& s : slots)
      if (s.tex) s.tex->Release();
    if (dev) dev->Release();
  }
};
void release(Surface* s) noexcept {
  if (s->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete s;
}

// Our objects in one GL context (touched only on the thread the context is current on, or by its deletion).
struct Ctx {
  HGLRC rc = nullptr;
  HDC lastDc = nullptr;
  Gl gl;
  bool fbo = false, pbo = false, interop = false, interopBroken = false;
  GLuint fb = 0, resolveFb = 0, resolveTex = 0;
  uint32_t rw = 0, rh = 0;
  HANDLE dx = nullptr;               // DXOpenDeviceNV(dxFor)
  ID3D11Device* dxFor = nullptr;
  std::vector<Surface*> surfaces;    // one reference each
};

std::mutex gCtxMutex;          // lint-static-ok: GL threads / main thread (not the audio thread)
std::vector<Ctx*> gCtxs;       // lint-static-ok: under gCtxMutex
std::atomic<uint32_t> gCtxCount{0};
std::atomic<uint64_t> gPassed{0};
thread_local int tSwapDepth = 0;  // lint-static-ok: per GL thread, the outermost present counts

}  // namespace

struct GlTap::Impl {
  HWND root = nullptr;
  ID3D11Device* dev = nullptr;  // referenced
  std::function<void()> wake;
  std::atomic<bool> gpu{true}, active{true}, pend{false}, missedSince{false};
  std::atomic<Surface*> surf[kMaxWindows] = {};
  std::atomic<uint64_t> frames{0}, gpuFrames{0}, missed{0};
  std::atomic<double> lastUs{0.0};
};

namespace {

// The taps' roots, found by the hooks without a lock: a slot is in use while `root` is set; `busy` counts hooks inside.
struct TapSlot {
  std::atomic<HWND> root{nullptr};
  std::atomic<GlTap::Impl*> tap{nullptr};
  std::atomic<int> busy{0};
};
constexpr uint32_t kTapSlots = 64;
TapSlot gTaps[kTapSlots];  // lint-static-ok: the hooks' lock-free lookup (GL threads read, the main thread writes)
std::atomic<uint32_t> gTapCount{0};

BOOL WINAPI hkSwapBuffers(HDC dc);
BOOL WINAPI hkWglSwapBuffers(HDC dc);
BOOL WINAPI hkWglSwapLayerBuffers(HDC dc, UINT planes);
BOOL WINAPI hkWglDeleteContext(HGLRC rc);

Hook gHooks[] = {  // lint-static-ok: main thread (install / remove); the trampolines are read-only code
    {L"gdi32full.dll", "SwapBuffers", reinterpret_cast<void*>(&hkSwapBuffers)},
    {L"opengl32.dll", "wglSwapBuffers", reinterpret_cast<void*>(&hkWglSwapBuffers)},
    {L"opengl32.dll", "wglSwapLayerBuffers", reinterpret_cast<void*>(&hkWglSwapLayerBuffers)},
    {L"opengl32.dll", "wglDeleteContext", reinterpret_cast<void*>(&hkWglDeleteContext)},
};
enum : int { kHkSwap, kHkWglSwap, kHkWglSwapLayer, kHkWglDelete };
bool gInstalled = false;  // lint-static-ok: main thread

template <class F>
F orig(int i) noexcept {
  return reinterpret_cast<F>(gHooks[i].original());
}

template <class F>
void load(F& f, HMODULE m, const char* name) noexcept {
  f = reinterpret_cast<F>(GetProcAddress(m, name));
}
template <class F>
void loadExt(F& f, const char* name) noexcept {
  PROC p = gWgl.GetProcAddress(name);
  const intptr_t v = reinterpret_cast<intptr_t>(p);
  f = (v == 0 || v == 1 || v == 2 || v == 3 || v == -1) ? nullptr : reinterpret_cast<F>(p);
}

// The context's entry points and what it can do (first swap with it current).
void loadGl(Ctx& c, HDC dc) noexcept {
  Gl& g = c.gl;
  HMODULE m = gWgl.module;
  load(g.GetIntegerv, m, "glGetIntegerv");
  load(g.GetBooleanv, m, "glGetBooleanv");
  load(g.GetFloatv, m, "glGetFloatv");
  load(g.IsEnabled, m, "glIsEnabled");
  load(g.Enable, m, "glEnable");
  load(g.Disable, m, "glDisable");
  load(g.ColorMask, m, "glColorMask");
  load(g.ClearColor, m, "glClearColor");
  load(g.Clear, m, "glClear");
  load(g.ReadBuffer, m, "glReadBuffer");
  load(g.ReadPixels, m, "glReadPixels");
  load(g.PixelStorei, m, "glPixelStorei");
  load(g.GenTextures, m, "glGenTextures");
  load(g.DeleteTextures, m, "glDeleteTextures");
  load(g.BindTexture, m, "glBindTexture");
  load(g.TexImage2D, m, "glTexImage2D");
  load(g.TexParameteri, m, "glTexParameteri");
  load(g.GetString, m, "glGetString");
  int major = 1;
  if (g.GetString != nullptr)
    if (const char* v = reinterpret_cast<const char*>(g.GetString(kGlVersion))) major = std::atoi(v);
  if (major >= 3) {
    loadExt(g.GenFramebuffers, "glGenFramebuffers");
    loadExt(g.DeleteFramebuffers, "glDeleteFramebuffers");
    loadExt(g.BindFramebuffer, "glBindFramebuffer");
    loadExt(g.FramebufferTexture2D, "glFramebufferTexture2D");
    loadExt(g.CheckFramebufferStatus, "glCheckFramebufferStatus");
    loadExt(g.BlitFramebuffer, "glBlitFramebuffer");
  }
  if (major >= 2) loadExt(g.BindBuffer, "glBindBuffer");
  c.fbo = g.GenFramebuffers && g.DeleteFramebuffers && g.BindFramebuffer && g.FramebufferTexture2D && g.CheckFramebufferStatus &&
          g.BlitFramebuffer;
  c.pbo = g.BindBuffer != nullptr;
  const char* ext = nullptr;
  const char*(WINAPI * getExt)(HDC) = nullptr;
  loadExt(getExt, "wglGetExtensionsStringARB");
  if (getExt != nullptr) ext = getExt(dc);
  if (c.fbo && ext != nullptr && std::strstr(ext, "WGL_NV_DX_interop2") != nullptr) {
    loadExt(g.DXOpenDeviceNV, "wglDXOpenDeviceNV");
    loadExt(g.DXCloseDeviceNV, "wglDXCloseDeviceNV");
    loadExt(g.DXRegisterObjectNV, "wglDXRegisterObjectNV");
    loadExt(g.DXUnregisterObjectNV, "wglDXUnregisterObjectNV");
    loadExt(g.DXLockObjectsNV, "wglDXLockObjectsNV");
    loadExt(g.DXUnlockObjectsNV, "wglDXUnlockObjectsNV");
    c.interop = g.DXOpenDeviceNV && g.DXCloseDeviceNV && g.DXRegisterObjectNV && g.DXUnregisterObjectNV && g.DXLockObjectsNV &&
                g.DXUnlockObjectsNV;
  }
}

// A slot's GL side gone (its context current, or `gl` false: the context is gone with them).
void dropSlotGl(Ctx& c, Slot& s, bool gl) noexcept {
  if (gl && s.regCtx == c.rc) {
    if (s.obj && c.dx) c.gl.DXUnregisterObjectNV(c.dx, s.obj);
    if (s.glTex) c.gl.DeleteTextures(1, &s.glTex);
  }
  s.obj = nullptr;
  s.glTex = 0;
  s.regCtx = nullptr;
}

// The surface's objects in this context freed (GL calls only when `gl`).
void dropSurfaceGl(Ctx& c, Surface& s, bool gl) noexcept {
  for (Slot& sl : s.slots)
    if (sl.regCtx == c.rc) dropSlotGl(c, sl, gl);
}

// All our objects in the context (current when `gl`).
void dropCtxGl(Ctx& c, bool gl) noexcept {
  for (Surface* s : c.surfaces) {
    dropSurfaceGl(c, *s, gl);
    HGLRC mine = c.rc;
    s->owner.compare_exchange_strong(mine, nullptr);
    release(s);
  }
  c.surfaces.clear();
  if (gl) {
    if (c.fb) c.gl.DeleteFramebuffers(1, &c.fb);
    if (c.resolveFb) c.gl.DeleteFramebuffers(1, &c.resolveFb);
    if (c.resolveTex) c.gl.DeleteTextures(1, &c.resolveTex);
    if (c.dx) c.gl.DXCloseDeviceNV(c.dx);
  }
  c.fb = c.resolveFb = c.resolveTex = 0;
  c.dx = nullptr;
  if (c.dxFor) c.dxFor->Release();
  c.dxFor = nullptr;
}

Ctx* findCtx(HGLRC rc) {
  for (Ctx* c : gCtxs)
    if (c->rc == rc) return c;
  return nullptr;
}

// The GPU copy: back buffer → the slot's interop texture, top-down, alpha 1. False: not possible (the readback then).
bool copyGpu(Ctx& c, Surface& s, Slot& sl, uint32_t w, uint32_t h) noexcept {
  Gl& g = c.gl;
  if (!c.interop || c.interopBroken || s.dev == nullptr) return false;
  if (c.dxFor != s.dev) {
    if (c.dx != nullptr) return false;  // (another device's objects live in this context)
    c.dx = g.DXOpenDeviceNV(s.dev);
    if (c.dx == nullptr) {
      c.interopBroken = true;
      return false;
    }
    c.dxFor = s.dev;
    c.dxFor->AddRef();
  }
  if (sl.regCtx != c.rc) dropSlotGl(c, sl, false);  // (registered with a deleted context)
  if (sl.tex == nullptr || sl.tw != w || sl.th != h || sl.obj == nullptr) {
    dropSlotGl(c, sl, true);
    if (sl.tex) sl.tex->Release();
    sl.tex = nullptr;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(s.dev->CreateTexture2D(&d, nullptr, &sl.tex))) {
      sl.tex = nullptr;
      return false;
    }
    sl.tw = w;
    sl.th = h;
    g.GenTextures(1, &sl.glTex);
    sl.obj = g.DXRegisterObjectNV(c.dx, sl.tex, sl.glTex, kGlTexture2D, kWglAccessWriteDiscard);
    if (sl.obj == nullptr) {
      g.DeleteTextures(1, &sl.glTex);
      sl.glTex = 0;
      c.interopBroken = true;
      return false;
    }
    sl.regCtx = c.rc;
  }
  if (c.fb == 0) g.GenFramebuffers(1, &c.fb);
  // saved state
  GLint readFb = 0, drawFb = 0, readBuf0 = kGlBack, tex2d = 0;
  g.GetIntegerv(kGlReadFramebufferBinding, &readFb);
  g.GetIntegerv(kGlDrawFramebufferBinding, &drawFb);
  GLboolean mask[4] = {1, 1, 1, 1};
  g.GetBooleanv(kGlColorWritemask, mask);
  float clear[4] = {0, 0, 0, 0};
  g.GetFloatv(kGlColorClearValue, clear);
  const GLboolean scissor = g.IsEnabled(kGlScissorTest), discard = g.IsEnabled(kGlRasterizerDiscard);
  if (scissor) g.Disable(kGlScissorTest);
  if (discard) g.Disable(kGlRasterizerDiscard);
  g.ColorMask(1, 1, 1, 1);
  g.BindFramebuffer(kGlReadFramebuffer, 0);
  g.GetIntegerv(kGlReadBuffer, &readBuf0);
  g.ReadBuffer(kGlBack);
  // A multisampled back buffer is resolved first (a flipped resolve is not allowed).
  g.BindFramebuffer(kGlDrawFramebuffer, 0);
  GLint samples = 0;
  g.GetIntegerv(kGlSampleBuffers, &samples);
  bool ok = true;
  if (samples > 0) {
    g.GetIntegerv(kGlTextureBinding2D, &tex2d);
    if (c.resolveTex == 0 || c.rw != w || c.rh != h) {
      if (c.resolveTex == 0) g.GenTextures(1, &c.resolveTex);
      g.BindTexture(kGlTexture2D, c.resolveTex);
      g.TexImage2D(kGlTexture2D, 0, static_cast<GLint>(kGlRgba8), static_cast<GLint>(w), static_cast<GLint>(h), 0, kGlRgba,
                   kGlUnsignedByte, nullptr);
      g.TexParameteri(kGlTexture2D, kGlTextureMinFilter, static_cast<GLint>(kGlNearest));
      g.TexParameteri(kGlTexture2D, kGlTextureMagFilter, static_cast<GLint>(kGlNearest));
      g.BindTexture(kGlTexture2D, static_cast<GLuint>(tex2d));
      if (c.resolveFb == 0) g.GenFramebuffers(1, &c.resolveFb);
      g.BindFramebuffer(kGlDrawFramebuffer, c.resolveFb);
      g.FramebufferTexture2D(kGlDrawFramebuffer, kGlColorAttachment0, kGlTexture2D, c.resolveTex, 0);
      c.rw = w;
      c.rh = h;
    }
    g.BindFramebuffer(kGlDrawFramebuffer, c.resolveFb);
    const GLint W = static_cast<GLint>(w), H = static_cast<GLint>(h);
    g.BlitFramebuffer(0, 0, W, H, 0, 0, W, H, kGlColorBufferBit, kGlNearest);
    g.BindFramebuffer(kGlReadFramebuffer, c.resolveFb);
  }
  HANDLE obj = sl.obj;
  if (!g.DXLockObjectsNV(c.dx, 1, &obj)) {
    ok = false;
  } else {
    g.BindFramebuffer(kGlDrawFramebuffer, c.fb);
    g.FramebufferTexture2D(kGlDrawFramebuffer, kGlColorAttachment0, kGlTexture2D, sl.glTex, 0);
    if (g.CheckFramebufferStatus(kGlDrawFramebuffer) == kGlFramebufferComplete) {
      const GLint W = static_cast<GLint>(w), H = static_cast<GLint>(h);
      g.BlitFramebuffer(0, 0, W, H, 0, H, W, 0, kGlColorBufferBit, kGlNearest);  // flipped: the texture is top-down
      g.ColorMask(0, 0, 0, 1);  // alpha 1 (a back buffer's alpha is whatever the editor left there)
      g.ClearColor(0, 0, 0, 1);
      g.Clear(kGlColorBufferBit);
    } else {
      ok = false;
    }
    g.FramebufferTexture2D(kGlDrawFramebuffer, kGlColorAttachment0, kGlTexture2D, 0, 0);
    g.DXUnlockObjectsNV(c.dx, 1, &obj);
  }
  // restored
  g.BindFramebuffer(kGlReadFramebuffer, 0);
  g.ReadBuffer(static_cast<GLenum>(readBuf0));
  g.BindFramebuffer(kGlReadFramebuffer, static_cast<GLuint>(readFb));
  g.BindFramebuffer(kGlDrawFramebuffer, static_cast<GLuint>(drawFb));
  g.ColorMask(mask[0], mask[1], mask[2], mask[3]);
  g.ClearColor(clear[0], clear[1], clear[2], clear[3]);
  if (scissor) g.Enable(kGlScissorTest);
  if (discard) g.Enable(kGlRasterizerDiscard);
  if (!ok) c.interopBroken = true;
  return ok;
}

// The readback: back buffer → the slot's memory (RGBA, bottom-up).
void copyCpu(Ctx& c, Slot& sl, uint32_t w, uint32_t h) noexcept {
  Gl& g = c.gl;
  GLint readFb = 0, readBuf = kGlBack, packBuf = 0, align = 4, rowLen = 0, skipRows = 0, skipPx = 0;
  if (c.fbo) {
    g.GetIntegerv(kGlReadFramebufferBinding, &readFb);
    g.BindFramebuffer(kGlReadFramebuffer, 0);
  }
  g.GetIntegerv(kGlReadBuffer, &readBuf);
  if (c.pbo) {
    g.GetIntegerv(kGlPixelPackBufferBinding, &packBuf);
    if (packBuf) g.BindBuffer(kGlPixelPackBuffer, 0);
  }
  g.GetIntegerv(kGlPackAlignment, &align);
  g.GetIntegerv(kGlPackRowLength, &rowLen);
  g.GetIntegerv(kGlPackSkipRows, &skipRows);
  g.GetIntegerv(kGlPackSkipPixels, &skipPx);
  g.PixelStorei(kGlPackAlignment, 4);
  g.PixelStorei(kGlPackRowLength, 0);
  g.PixelStorei(kGlPackSkipRows, 0);
  g.PixelStorei(kGlPackSkipPixels, 0);
  g.ReadBuffer(kGlBack);
  sl.rgba.resize(size_t(w) * h * 4);  // (the GL thread: not the audio thread)
  g.ReadPixels(0, 0, static_cast<GLint>(w), static_cast<GLint>(h), kGlRgba, kGlUnsignedByte, sl.rgba.data());
  g.ReadBuffer(static_cast<GLenum>(readBuf));
  g.PixelStorei(kGlPackAlignment, align);
  g.PixelStorei(kGlPackRowLength, rowLen);
  g.PixelStorei(kGlPackSkipRows, skipRows);
  g.PixelStorei(kGlPackSkipPixels, skipPx);
  if (c.pbo && packBuf) g.BindBuffer(kGlPixelPackBuffer, static_cast<GLuint>(packBuf));
  if (c.fbo) g.BindFramebuffer(kGlReadFramebuffer, static_cast<GLuint>(readFb));
}

// A swap into `hwnd` (under tap t's root) with `rc` current.
void copySwap(GlTap::Impl& t, HDC dc, HWND hwnd, HGLRC rc) {
  const auto t0 = std::chrono::steady_clock::now();
  Ctx* c = nullptr;
  {
    std::lock_guard lock(gCtxMutex);
    c = findCtx(rc);
    if (c == nullptr) {
      c = new Ctx();
      c->rc = rc;
      gCtxs.push_back(c);
      gCtxCount.store(static_cast<uint32_t>(gCtxs.size()), std::memory_order_relaxed);
      loadGl(*c, dc);
    }
  }
  c->lastDc = dc;
  if (c->gl.ReadPixels == nullptr || c->gl.GetIntegerv == nullptr) return;
  // Windows of ended taps: their objects go now (this context is current).
  for (size_t i = 0; i < c->surfaces.size();) {
    Surface* s = c->surfaces[i];
    if (s->detached.load(std::memory_order_acquire)) {
      dropSurfaceGl(*c, *s, true);
      c->surfaces.erase(c->surfaces.begin() + static_cast<ptrdiff_t>(i));
      release(s);
    } else {
      ++i;
    }
  }
  // This window's surface (made by the first swap into it).
  Surface* s = nullptr;
  for (auto& a : t.surf) {
    Surface* x = a.load(std::memory_order_acquire);
    if (x != nullptr && x->window == hwnd) {
      s = x;
      break;
    }
  }
  if (s == nullptr) {
    auto* n = new Surface();
    n->window = hwnd;
    n->owner.store(rc);
    n->dev = t.dev;
    if (n->dev) n->dev->AddRef();
    for (auto& a : t.surf) {
      Surface* expected = nullptr;
      if (a.compare_exchange_strong(expected, n, std::memory_order_acq_rel)) {
        s = n;
        break;
      }
    }
    if (s == nullptr) {  // (more GL windows than kMaxWindows)
      n->refs.store(1);
      release(n);
      return;
    }
    c->surfaces.push_back(s);
  }
  HGLRC own = s->owner.load(std::memory_order_acquire);
  if (own == nullptr && s->owner.compare_exchange_strong(own, rc)) {  // its context was deleted: this one adopts it
    s->refs.fetch_add(1, std::memory_order_relaxed);
    c->surfaces.push_back(s);
    own = rc;
  }
  if (own != rc) return;  // (another context draws into it)
  if (!t.active.load(std::memory_order_relaxed)) {
    t.missed.fetch_add(1, std::memory_order_relaxed);
    t.missedSince.store(true, std::memory_order_relaxed);
    return;
  }
  RECT rcl{};
  GetClientRect(hwnd, &rcl);
  const uint32_t w = static_cast<uint32_t>(std::max<LONG>(0, rcl.right)), h = static_cast<uint32_t>(std::max<LONG>(0, rcl.bottom));
  if (w == 0 || h == 0 || w > 16384 || h > 16384) return;
  Slot& sl = s->slots[s->writer];
  const bool gpu = t.gpu.load(std::memory_order_relaxed) && copyGpu(*c, *s, sl, w, h);
  if (!gpu) copyCpu(*c, sl, w, h);
  sl.fw = w;
  sl.fh = h;
  sl.gpu = gpu;
  sl.valid = true;
  s->writer = s->middle.exchange(s->writer | Surface::kFresh, std::memory_order_acq_rel) & 3u;
  t.frames.fetch_add(1, std::memory_order_relaxed);
  if (gpu) t.gpuFrames.fetch_add(1, std::memory_order_relaxed);
  t.lastUs.store(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count(), std::memory_order_relaxed);
  t.pend.store(true, std::memory_order_release);
  if (t.wake) t.wake();
}

void onSwap(HDC dc) noexcept {
  if (gTapCount.load(std::memory_order_acquire) == 0 || dc == nullptr) return;
  HWND w = WindowFromDC(dc);
  if (w == nullptr) return;
  HWND root = GetAncestor(w, GA_ROOT);
  for (TapSlot& slot : gTaps) {
    if (slot.root.load(std::memory_order_acquire) != root || root == nullptr) continue;
    slot.busy.fetch_add(1, std::memory_order_acq_rel);
    GlTap::Impl* t = slot.root.load(std::memory_order_acquire) == root ? slot.tap.load(std::memory_order_acquire) : nullptr;
    HGLRC rc = t != nullptr ? gWgl.GetCurrentContext() : nullptr;
    if (rc != nullptr) {
      try {
        copySwap(*t, dc, w, rc);
      } catch (...) {  // (allocation failure: the frame is dropped)
      }
    }
    slot.busy.fetch_sub(1, std::memory_order_acq_rel);
    return;
  }
  gPassed.fetch_add(1, std::memory_order_relaxed);
}

struct Depth {
  bool outer;
  Depth() noexcept : outer(tSwapDepth++ == 0) {}
  ~Depth() { --tSwapDepth; }
};

BOOL WINAPI hkSwapBuffers(HDC dc) {
  Depth d;
  if (d.outer) onSwap(dc);
  return orig<BOOL(WINAPI*)(HDC)>(kHkSwap)(dc);
}
BOOL WINAPI hkWglSwapBuffers(HDC dc) {
  Depth d;
  if (d.outer) onSwap(dc);
  return orig<BOOL(WINAPI*)(HDC)>(kHkWglSwap)(dc);
}
BOOL WINAPI hkWglSwapLayerBuffers(HDC dc, UINT planes) {
  Depth d;
  if (d.outer && (planes & kWglSwapMainPlane) != 0) onSwap(dc);
  return orig<BOOL(WINAPI*)(HDC, UINT)>(kHkWglSwapLayer)(dc, planes);
}
BOOL WINAPI hkWglDeleteContext(HGLRC rc) {
  Ctx* c = nullptr;
  {
    std::lock_guard lock(gCtxMutex);
    if ((c = findCtx(rc)) != nullptr) {
      std::erase(gCtxs, c);
      gCtxCount.store(static_cast<uint32_t>(gCtxs.size()), std::memory_order_relaxed);
    }
  }
  if (c != nullptr) {
    // Our objects in it go first (with it current here: it is current on this thread, or on none and its last DC
    // takes it; otherwise they go with the context).
    HGLRC cur = gWgl.GetCurrentContext();
    HDC curDc = gWgl.GetCurrentDC();
    const bool made = cur == rc || (c->lastDc != nullptr && gWgl.MakeCurrent(c->lastDc, rc));
    dropCtxGl(*c, made);
    if (made && cur != rc) gWgl.MakeCurrent(curDc, cur);
    delete c;
  }
  return orig<BOOL(WINAPI*)(HGLRC)>(kHkWglDelete)(rc);
}

// BR.S: everything of the hooks that loads modules or resolves exports (the loader's lock), once, on any thread:
// GlTap::prepare runs it on the capture device's thread BEFORE that thread creates the D3D device. Measured without
// it: the UI thread's LoadLibrary here waited 0.2 – 13 s for the loader's lock while the device's thread loaded the
// GPU driver's modules. installAll (the UI thread) then only suspends the threads and writes the five-byte jumps.
std::mutex gPrepareMutex;  // lint-static-ok: app
bool gPrepareDone = false;  // lint-static-ok: app, under gPrepareMutex
std::atomic<bool> gPrepared{false};  // lint-static-ok: app: prepareAll finished (either way)
std::string gPrepareError;  // lint-static-ok: app, under gPrepareMutex

Status prepareAll() {
  std::lock_guard lock(gPrepareMutex);
  if (gPrepareDone) return gPrepareError.empty() ? Status{Ok{}} : Status{Error{ErrorCode::Unsupported, gPrepareError, {}}};
  gPrepareDone = true;
  struct Done {
    ~Done() { gPrepared.store(true, std::memory_order_release); }
  } done;
  if (HMODULE nt = GetModuleHandleW(L"ntdll.dll"))
    gNextThread = reinterpret_cast<NextThread>(reinterpret_cast<void*>(GetProcAddress(nt, "NtGetNextThread")));
  if (gWgl.module == nullptr) {
    HMODULE m = LoadLibraryW(L"opengl32.dll");  // (kept loaded)
    if (m == nullptr) {
      gPrepareError = "opengl32.dll did not load";
      return Error{ErrorCode::Device, gPrepareError, {}};
    }
    load(gWgl.GetCurrentContext, m, "wglGetCurrentContext");
    load(gWgl.GetCurrentDC, m, "wglGetCurrentDC");
    load(gWgl.MakeCurrent, m, "wglMakeCurrent");
    load(gWgl.GetProcAddress, m, "wglGetProcAddress");
    gWgl.module = m;
  }
  std::string why;
  for (Hook& h : gHooks)
    if (!prepare(h, why)) {
      gPrepareError = "the OpenGL hooks: " + why;
      return Error{ErrorCode::Unsupported, gPrepareError, {}};
    }
  return Ok{};
}

Status installAll() {
  if (gInstalled) return Ok{};
  const bool timing = std::getenv("PQ_EDITOR_TIMING") != nullptr;
  const auto t0 = std::chrono::steady_clock::now();
  const auto lap = [&](const char* what) {
    if (timing)
      std::fprintf(stderr, "pqdaw: editor timing:     GL hooks: %s at %.1f ms\n", what,
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  };
  if (Status s = prepareAll(); !s) return s;
  lap("prepared");
  {
    Freeze f;
    lap("threads suspended");
    for (Hook& h : gHooks) {
      uint8_t code[8];
      std::memcpy(code, h.saved, 8);
      code[0] = 0xE9;
      const int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(h.page) - reinterpret_cast<intptr_t>(h.target + 5));
      std::memcpy(code + 1, &rel, 4);
      f.moveIps(h.target, h.len, h.page + 16);
      writeCode(h.target, code, 5);
      h.installed = true;
    }
  }
  lap("patched, threads resumed");
  gInstalled = true;
  return Ok{};
}

void removeAll() noexcept {
  if (!gInstalled) return;
  {
    Freeze f;
    for (Hook& h : gHooks) {
      if (!h.installed) continue;
      writeCode(h.target, h.saved, 5);
      f.moveIps(h.page + 16, h.len, h.target);  // (a thread in the relocated prologue continues in the original)
      h.installed = false;
    }
  }
  gInstalled = false;
}

}  // namespace

Result<std::unique_ptr<GlTap>> GlTap::start(void* root, void* d3dDevice, std::function<void()> wake) {
  if (Status s = installAll(); !s) return s.error();
  TapSlot* slot = nullptr;
  for (TapSlot& x : gTaps)
    if (x.root.load(std::memory_order_relaxed) == nullptr && x.tap.load(std::memory_order_relaxed) == nullptr) {
      slot = &x;
      break;
    }
  if (slot == nullptr) return Error{ErrorCode::Unsupported, "too many OpenGL taps", {}};
  std::unique_ptr<GlTap> t(new GlTap());
  t->impl_ = new Impl();
  t->impl_->root = static_cast<HWND>(root);
  t->impl_->dev = static_cast<ID3D11Device*>(d3dDevice);
  if (t->impl_->dev) t->impl_->dev->AddRef();
  t->impl_->wake = std::move(wake);
  slot->tap.store(t->impl_, std::memory_order_release);
  slot->root.store(static_cast<HWND>(root), std::memory_order_release);
  gTapCount.fetch_add(1, std::memory_order_acq_rel);
  return t;
}

GlTap::~GlTap() {
  for (TapSlot& x : gTaps) {
    if (x.tap.load(std::memory_order_acquire) != impl_) continue;
    x.root.store(nullptr, std::memory_order_release);
    while (x.busy.load(std::memory_order_acquire) != 0) SwitchToThread();  // a copy in progress (bounded: one blit)
    x.tap.store(nullptr, std::memory_order_release);
    gTapCount.fetch_sub(1, std::memory_order_acq_rel);
  }
  for (auto& a : impl_->surf)
    if (Surface* s = a.exchange(nullptr)) {
      s->detached.store(true, std::memory_order_release);
      release(s);
    }
  if (impl_->dev) impl_->dev->Release();
  delete impl_;
}

void GlTap::setGpu(bool on) noexcept { impl_->gpu.store(on); }

void GlTap::setActive(bool on) noexcept {
  impl_->active.store(on);
  // A swap missed while inactive: the editor's windows are invalidated, so an editor drawing on demand draws again.
  if (on && impl_->missedSince.exchange(false))
    RedrawWindow(impl_->root, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

bool GlTap::pending() const noexcept { return impl_->pend.load(std::memory_order_acquire); }

uint32_t GlTap::take(Overlay* out, uint32_t max) noexcept {
  impl_->pend.store(false, std::memory_order_release);
  uint32_t n = 0;
  for (auto& a : impl_->surf) {
    Surface* s = a.load(std::memory_order_acquire);
    if (s == nullptr || n >= max) continue;
    if ((s->middle.load(std::memory_order_acquire) & Surface::kFresh) != 0)
      s->reader = s->middle.exchange(s->reader, std::memory_order_acq_rel) & 3u;
    const Slot& sl = s->slots[s->reader];
    if (!sl.valid) continue;
    Overlay& o = out[n++];
    o = Overlay{};
    o.window = s->window;
    o.width = sl.fw;
    o.height = sl.fh;
    if (sl.gpu) {
      o.texture = sl.tex;
    } else {
      o.rgba = sl.rgba.data();
      o.pitch = sl.fw * 4;
    }
  }
  return n;
}

GlTap::Stats GlTap::stats() const noexcept {
  Stats s;
  s.frames = impl_->frames.load(std::memory_order_relaxed);
  s.gpuFrames = impl_->gpuFrames.load(std::memory_order_relaxed);
  s.missed = impl_->missed.load(std::memory_order_relaxed);
  s.lastCopyMicros = impl_->lastUs.load(std::memory_order_relaxed);
  return s;
}

bool GlTap::hooksInstalled() noexcept { return gInstalled; }
void GlTap::prepare() { (void)prepareAll(); }
bool GlTap::prepared() noexcept { return gPrepared.load(std::memory_order_acquire); }
uint64_t GlTap::passedThrough() noexcept { return gPassed.load(std::memory_order_relaxed); }
uint32_t GlTap::contexts() noexcept { return gCtxCount.load(std::memory_order_relaxed); }

void GlTap::collect() noexcept {
  if (gInstalled && gTapCount.load() == 0 && gCtxCount.load() == 0) removeAll();
}

void GlTap::shutdown() noexcept {
  if (gTapCount.load() != 0) return;
  removeAll();
  // Contexts still holding our objects keep them (they go with the contexts); their records are forgotten (left
  // allocated: a deletion may be on its way through the last hook), so a later context with a reused handle starts clean.
  std::lock_guard lock(gCtxMutex);
  gCtxs.clear();
  gCtxCount.store(0, std::memory_order_relaxed);
}

}  // namespace pq::app
