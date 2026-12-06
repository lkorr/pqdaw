#pragma once

// VP.6c: OpenGL editors in a node (ARCHITECTURE "Plugin hosting" → "Editors"). Nothing an OpenGL child window draws
// reaches a hidden host window — Windows.Graphics.Capture and PrintWindow see black (Q341) — but the plugin runs in our
// process, so its presents can be intercepted where it makes them (what OBS's game capture does):
//
//   Hooks    inline detours on gdi32full!SwapBuffers, opengl32!wglSwapBuffers / wglSwapLayerBuffers (the presents) and
//            opengl32!wglDeleteContext (our objects in a context go with it): the first bytes of each function jump to a
//            relay near it, the displaced prologue instructions run from a trampoline (a whitelist of prologue
//            instructions is relocated; anything else: no hook, the editor falls back to a Window). Installed and removed
//            with every other thread of the process suspended (instruction pointers inside a patched range moved), the
//            trampolines kept for the process's lifetime. Installed with the first tap; removed when no tap is left and
//            no context holds our objects (collect), or at the last EditorHost's end (shutdown).
//   Swaps    a present whose DC's window has one of the taps' roots as its root window (WindowFromDC → GA_ROOT) is
//            copied before the original runs, on the plugin's GL thread, with its context current; every other swap
//            passes straight through (one atomic load when no tap exists). Only the outermost present on a thread counts
//            (SwapBuffers calls wglSwapBuffers). The GL state the copy touches is saved and restored.
//   GPU path WGL_NV_DX_interop2: a D3D11 texture on the capture device, registered with the plugin's context; the back
//            buffer is blitted into it flipped (a multisampled back buffer is resolved first), alpha set to 1: no CPU
//            copy. The main thread copies it into the editor's shared texture at the GL window's offset.
//   Readback glReadPixels of the back buffer into memory (contexts without the extension or framebuffer objects; tests).
//   Handover per GL window a triple buffer (writer / middle / reader slot indices, one atomic exchange each side): the GL
//            thread never waits for the main thread and the main thread always gets the newest frame.
//
// Frames are copied only while the tap is active (its node on screen); a swap missed while inactive makes the next
// activation invalidate the editor's windows (an editor that draws on demand draws again).

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

#include "pq/core/result.h"

namespace pq::app {

class GlTap {
public:
  // Main thread. Copies the presents into windows under `root` (an HWND: the host window). `d3dDevice`: an
  // ID3D11Device* for the GPU path (null: readback only); kept referenced. `wake`: any thread, after a frame (cheap).
  // Installs the hooks with the first tap. Errors: the hooks could not be installed (the reason).
  static Result<std::unique_ptr<GlTap>> start(void* root, void* d3dDevice, std::function<void()> wake);
  ~GlTap();  // no more copies (waits for a copy in progress), its windows' objects freed by their GL threads
  GlTap(const GlTap&) = delete;
  GlTap& operator=(const GlTap&) = delete;

  void setGpu(bool on) noexcept;     // the GPU path where the context has the interop (default on)
  void setActive(bool on) noexcept;  // copies only while active (default on)
  bool pending() const noexcept;     // a frame arrived that take() has not returned yet

  struct Overlay {
    void* window = nullptr;          // the GL window (HWND)
    uint32_t width = 0, height = 0;  // the frame (its client size at the swap, physical px)
    void* texture = nullptr;         // GPU: ID3D11Texture2D* (B8G8R8A8, top-down, alpha 1) on the tap's device
    const uint8_t* rgba = nullptr;   // readback: RGBA8 rows BOTTOM-UP, `pitch` bytes apart, alpha as drawn
    uint32_t pitch = 0;
  };
  static constexpr uint32_t kMaxWindows = 4;  // GL windows per root
  // Main thread: the newest frame of each GL window seen (valid until the next call or the tap's end); clears pending.
  uint32_t take(Overlay* out, uint32_t max) noexcept;

  struct Stats {
    uint64_t frames = 0;           // frames copied (both paths)
    uint64_t gpuFrames = 0;        // ... through the interop
    uint64_t missed = 0;           // swaps not copied (inactive)
    double lastCopyMicros = 0.0;   // CPU time of the last copy on the GL thread (µs)
  };
  Stats stats() const noexcept;

  // Process-wide (main thread).
  static bool hooksInstalled() noexcept;
  // BR.S: any thread, once: loads opengl32 and builds the hooks' trampolines (everything that needs the loader's lock),
  // so that start()'s install on the UI thread only suspends the threads and patches. Without it start() does it.
  static void prepare();
  static bool prepared() noexcept;  // prepare() finished (start() will not load anything)
  static void collect() noexcept;   // hooks removed when no tap is left and no context holds our objects
  static void shutdown() noexcept;  // hooks removed now (objects in live contexts are left to them)
  static uint64_t passedThrough() noexcept;  // swaps into windows of no tap, since the process started
  static uint32_t contexts() noexcept;       // GL contexts holding our objects

  struct Impl;

private:
  GlTap() = default;
  Impl* impl_ = nullptr;  // (freed after the hook let go of it)
};

}  // namespace pq::app
