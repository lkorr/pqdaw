#pragma once

// VP.6: capturing a hidden plugin editor window (pq/app/editor_host.h; ARCHITECTURE "Plugin hosting" → "Editors").
//
//   CaptureDevice  one D3D11 device (BGRA) on the renderer's adapter (by its DXGI LUID: the shared textures live in
//                  memory both devices see), shared by every capture; main thread.
//   EditorCapture  one Windows.Graphics.Capture session on one host window: a free-threaded frame pool (2 buffers) on
//                  the device, border and cursor off. Frames arrive only when the window's content changes (WGC's own
//                  rule); the arrival (a WGC thread) only raises `pending` and calls the waker. The main thread takes
//                  the newest frame at paint (into): GPU path — copied on the GPU into a D3D11 texture shared by an NT
//                  handle with a keyed mutex (acquire 0 → copy → release 1; the renderer imports it once and copies it
//                  into its mip-mapped image in the next frame: no CPU copy); CPU path (no Vulkan interop, or another
//                  adapter) — copied into a staging texture, mapped and handed over as RGBA rows.
//                  Without WGC (Windows older than 1903, or the session refused): PrintWindow(PW_RENDERFULLCONTENT)
//                  of the window into a DIB at most 30 times a second while it is shown (the caller's poll).
//
// BR.S: NOTHING SLOW ON THE UI THREAD. Measured there (PQ_EDITOR_TIMING, the dev machine): creating the device 150 –
// 990 ms (once), starting a session 85 – 130 ms idle and up to 3.4 s under load (every time a node came on screen).
// Both now run on threads of their own: CaptureDevice::createAsync (the host starts it when the first plugin exists)
// and EditorCapture::start, which returns at once (ready() later, or failed(); `wake` is called at either).
//
// Measured on the dev machine (Windows 11 26200, RTX 3060 Ti; tools in REVIEW / PROGRESS): WGC delivers a window's
// content wherever it is placed — off the virtual desktop, at (-32000, -32000), cloaked, layered with alpha 0 — except
// minimised (no frames) and hidden (SW_HIDE: no capture item). GDI content is painted only where a window is on screen
// unless the window is LAYERED (its own redirection surface): an off-screen non-layered window captures black for GDI
// editors (DXGI flip-model swapchains capture everywhere). So the host window is a layered, click-through WS_POPUP off
// the virtual desktop (PB.3: alpha 1 of 255, not 0, so WindowFromPoint can find it while it handles an event).

#include <atomic>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "pq/core/result.h"

namespace pq::app {

class GlTap;

class CaptureDevice {
public:
  // `luid`: the adapter to create the device on (null or not found: the default hardware adapter).
  static Result<std::unique_ptr<CaptureDevice>> create(const uint8_t* luid);
  // BR.S: create() on a thread of its own (`luid` is copied); `first` runs there before it (work that must not wait
  // behind the device's module loads), `done` when it finished (any result).
  static std::future<Result<std::unique_ptr<CaptureDevice>>> createAsync(const uint8_t* luid, std::function<void()> first,
                                                                         std::function<void()> done);
  ~CaptureDevice();
  CaptureDevice(const CaptureDevice&) = delete;
  CaptureDevice& operator=(const CaptureDevice&) = delete;
  bool onAdapter(const uint8_t luid[8]) const noexcept;  // the device's adapter is `luid`
  static bool wgcSupported() noexcept;                   // GraphicsCaptureSession::IsSupported
  void* d3d11() const noexcept;                          // ID3D11Device* (multithread-protected: GL threads use it, VP.6c)

  struct Impl;
  Impl& impl() const noexcept { return *impl_; }

private:
  CaptureDevice() = default;
  std::unique_ptr<Impl> impl_;
};

// What a frame went into.
struct CapturedFrame {
  uint32_t width = 0, height = 0;  // the window's content size (physical px)
  // GPU path: the shared texture (its NT handle, size) and whether it was (re)created by this call (the caller imports
  // it again); its content is the frame (the caller says so to the renderer).
  void* sharedHandle = nullptr;
  uint32_t sharedW = 0, sharedH = 0;
  bool sharedNew = false;
  // CPU path: RGBA8 rows, `pitch` bytes apart (valid until the next call), alpha 255.
  std::span<const uint8_t> rgba;
  uint32_t pitch = 0;
};

class EditorCapture {
public:
  enum class Path : uint8_t { Gpu, Cpu };
  // Starts capturing `hwnd`. `wake`: any thread, after a frame arrived (thread-safe, cheap) and when the session is
  // ready or failed. `print`: PrintWindow instead of WGC (no session; the caller polls).
  // BR.S: the WGC session (item, frame pool, StartCapture) is made on a thread of its own: start returns at once;
  // until ready() nothing is pending and into() gives nothing; failed(): no capture item for the window (error()).
  // BR22.R: a frame arriving while the capture ends may still call `wake` during the destructor or just after it: it
  // holds what it uses by value or shared.
  static Result<std::unique_ptr<EditorCapture>> start(CaptureDevice& dev, void* hwnd, std::function<void()> wake, bool print);
  ~EditorCapture();  // the session closed (waits for a start still running)
  EditorCapture(const EditorCapture&) = delete;
  EditorCapture& operator=(const EditorCapture&) = delete;

  bool ready() const noexcept;    // the session runs (PrintWindow: at once)
  bool failed() const noexcept;   // it could not be started (error())
  const std::string& error() const noexcept;  // valid once failed()
  bool printing() const noexcept;
  // Whether a frame arrived that into() has not taken yet (PrintWindow: always due while polled).
  bool pending() const noexcept;
  // Main thread: the newest frame into `out` by `path`. False: nothing new (or the renderer still holds the shared
  // texture's mutex from the last frame: the frame stays pending).
  bool into(Path path, CapturedFrame& out);
  // VP.6c: the OpenGL frames of the window's GL children (pq/app/gl_capture.h), composited over the captured picture at
  // their windows' offsets (where the capture shows black); a GL frame alone makes a frame due. Null: none.
  void setOverlay(GlTap* tap) noexcept;
  // The caller imported the shared texture into() reported as new (sharedNew): from now on frames are written to it.
  // Until then every call reports it as new again and writes nothing (an import must come before the first write).
  void sharedImported() noexcept;

  // Stats: frames that arrived / were taken; CPU time of the last into() (µs).
  uint64_t arrived() const noexcept;
  uint64_t taken() const noexcept;
  double lastIntoMicros() const noexcept;

  struct Impl;

private:
  EditorCapture() = default;
  std::unique_ptr<Impl> impl_;
};

}  // namespace pq::app
