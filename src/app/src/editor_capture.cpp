// VP.6: capturing a hidden plugin editor window (pq/app/editor_capture.h): Windows.Graphics.Capture (C++/WinRT) on a
// D3D11 device of the renderer's adapter, frames copied on the GPU into a keyed-mutex NT-handle texture the renderer
// imports (or read back through a staging texture: the CPU path), PrintWindow as the fallback without WGC.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// (after windows.h)
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <combaseapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "pq/app/editor_capture.h"
#include "pq/app/gl_capture.h"
#include "pq/ui/gpu.h"

namespace pq::app {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

namespace {

Error hrError(const char* what, HRESULT hr) {
  char buf[160];
  std::snprintf(buf, sizeof buf, "%s: HRESULT 0x%08lx", what, static_cast<unsigned long>(hr));
  return Error{ErrorCode::Device, buf, {}};
}

}  // namespace

struct CaptureDevice::Impl {
  winrt::com_ptr<ID3D11Device> device;
  winrt::com_ptr<ID3D11DeviceContext> context;
  wdx::Direct3D11::IDirect3DDevice winrtDevice{nullptr};
  LUID luid{};
};

Result<std::unique_ptr<CaptureDevice>> CaptureDevice::create(const uint8_t* luid) {
  std::unique_ptr<CaptureDevice> d(new CaptureDevice());
  d->impl_ = std::make_unique<Impl>();
  Impl& m = *d->impl_;
  winrt::com_ptr<IDXGIFactory1> factory;
  if (HRESULT hr = CreateDXGIFactory1(winrt::guid_of<IDXGIFactory1>(), factory.put_void()); FAILED(hr))
    return hrError("CreateDXGIFactory1", hr);
  winrt::com_ptr<IDXGIAdapter1> adapter;
  if (luid != nullptr) {
    for (UINT i = 0;; ++i) {
      winrt::com_ptr<IDXGIAdapter1> a;
      if (factory->EnumAdapters1(i, a.put()) == DXGI_ERROR_NOT_FOUND) break;
      DXGI_ADAPTER_DESC1 desc{};
      a->GetDesc1(&desc);
      if (std::memcmp(&desc.AdapterLuid, luid, sizeof(LUID)) == 0) {
        adapter = a;
        break;
      }
    }
  }
  D3D_FEATURE_LEVEL got{};
  const HRESULT hr = D3D11CreateDevice(adapter.get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                       D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, m.device.put(), &got,
                                       m.context.put());
  if (FAILED(hr)) return hrError("D3D11CreateDevice", hr);
  winrt::com_ptr<IDXGIDevice> dxgi = m.device.as<IDXGIDevice>();
  winrt::com_ptr<IDXGIAdapter> used;
  dxgi->GetAdapter(used.put());
  DXGI_ADAPTER_DESC ud{};
  used->GetDesc(&ud);
  m.luid = ud.AdapterLuid;
  winrt::com_ptr<::IInspectable> insp;
  if (HRESULT h2 = CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), insp.put()); FAILED(h2))
    return hrError("CreateDirect3D11DeviceFromDXGIDevice", h2);
  m.winrtDevice = insp.as<wdx::Direct3D11::IDirect3DDevice>();
  // VP.6c: the OpenGL taps create and register textures on this device from plugins' GL threads.
  if (auto mt = m.context.try_as<ID3D11Multithread>()) mt->SetMultithreadProtected(TRUE);
  return d;
}

std::future<Result<std::unique_ptr<CaptureDevice>>> CaptureDevice::createAsync(const uint8_t* luid, std::function<void()> first,
                                                                               std::function<void()> done) {
  std::vector<uint8_t> id;
  if (luid != nullptr) id.assign(luid, luid + 8);
  return std::async(std::launch::async, [id = std::move(id), first = std::move(first), done = std::move(done)]() -> Result<std::unique_ptr<CaptureDevice>> {
    std::unique_lock driver(ui::gpuDriverStart());  // (never while the app's Vulkan device is being made)
    if (first) first();
    // (the WinRT device made here is used from the UI thread and the capture threads: the process keeps its
    // multi-threaded apartment for good, so this thread's end takes nothing with it)
    CO_MTA_USAGE_COOKIE cookie{};
    (void)CoIncrementMTAUsage(&cookie);
    Result<std::unique_ptr<CaptureDevice>> r = Error{ErrorCode::Device, "the capture device was not created", {}};
    try {
      r = create(id.empty() ? nullptr : id.data());
    } catch (const winrt::hresult_error& e) {
      r = hrError("the capture device", e.code());
    }
    driver.unlock();
    if (done) done();
    return r;
  });
}

CaptureDevice::~CaptureDevice() = default;

void* CaptureDevice::d3d11() const noexcept { return impl_->device.get(); }

bool CaptureDevice::onAdapter(const uint8_t luid[8]) const noexcept { return std::memcmp(&impl_->luid, luid, sizeof(LUID)) == 0; }

bool CaptureDevice::wgcSupported() noexcept {
  try {
    return wgc::GraphicsCaptureSession::IsSupported();
  } catch (...) {
    return false;
  }
}

// BR22.R: what the FrameArrived handler touches, on a thread of the system's: shared with the handler, since taking the
// handler off (or closing the pool) does not wait for a call already running. That call used to go on in the freed Impl.
struct Arrivals {
  std::function<void()> wake;  // set before the session starts, never changed
  std::atomic<bool> pend{false};
  std::atomic<uint64_t> count{0};
};

struct EditorCapture::Impl {
  CaptureDevice::Impl* dev = nullptr;
  HWND hwnd = nullptr;
  std::shared_ptr<Arrivals> in = std::make_shared<Arrivals>();
  bool print = false;
  // BR.S: the session's start on its own thread (it writes item / pool / session / poolSize, then `ready`; the UI
  // thread reads them only once ready)
  std::thread starter;
  std::atomic<bool> ready{false}, failed{false};
  std::string error;  // written before `failed`
  // WGC
  wgc::GraphicsCaptureItem item{nullptr};
  wgc::Direct3D11CaptureFramePool pool{nullptr};
  wgc::GraphicsCaptureSession session{nullptr};
  winrt::event_token arrivedToken{};
  winrt::Windows::Graphics::SizeInt32 poolSize{0, 0};
  wgc::Direct3D11CaptureFrame held{nullptr};  // taken but not yet copied (the mutex was busy, a texture was made)
  uint64_t taken = 0;
  double lastUs = 0.0;
  // GPU path: the shared texture
  winrt::com_ptr<ID3D11Texture2D> shared;
  winrt::com_ptr<IDXGIKeyedMutex> mutex;
  HANDLE sharedHandle = nullptr;
  uint32_t sw = 0, sh = 0;
  bool sharedFresh = false;  // made, not yet imported by the caller (never written before: the import's transition)
  // CPU path
  winrt::com_ptr<ID3D11Texture2D> staging;
  uint32_t stw = 0, sth = 0;
  std::vector<uint8_t> rgba;
  // PrintWindow
  HDC memDc = nullptr;
  HBITMAP dib = nullptr;
  void* bits = nullptr;
  uint32_t dw = 0, dh = 0;
  // VP.6c: OpenGL overlays
  GlTap* tap = nullptr;
  uint32_t lastW = 0, lastH = 0;  // the last frame's size (a GL frame alone composes into it)
  bool baseMissing = false;       // the shared texture is new: nothing captured in it yet
  std::vector<uint8_t> ovRows;    // a readback overlay as BGRA rows, top-down (the GPU path)
  winrt::com_ptr<ID3D11Texture2D> ovStaging;  // a GPU overlay read back (the CPU path)
  uint32_t osw = 0, osh = 0;

  // The overlay's place in the window's client area, clipped: false if nothing of it shows.
  bool place(const GlTap::Overlay& o, uint32_t w, uint32_t h, D3D11_BOX& src, uint32_t& dx, uint32_t& dy) const {
    HWND ow = static_cast<HWND>(o.window);
    if (!IsWindow(ow) || !IsWindowVisible(ow)) return false;
    POINT p{0, 0};
    MapWindowPoints(ow, hwnd, &p, 1);
    int sx = 0, sy = 0, x = p.x, y = p.y;
    if (x < 0) sx = -x, x = 0;
    if (y < 0) sy = -y, y = 0;
    const int cw = std::min(static_cast<int>(o.width) - sx, static_cast<int>(w) - x);
    const int ch = std::min(static_cast<int>(o.height) - sy, static_cast<int>(h) - y);
    if (cw <= 0 || ch <= 0) return false;
    src = D3D11_BOX{static_cast<UINT>(sx), static_cast<UINT>(sy), 0, static_cast<UINT>(sx + cw), static_cast<UINT>(sy + ch), 1};
    dx = static_cast<uint32_t>(x);
    dy = static_cast<uint32_t>(y);
    return true;
  }
  // GPU path: the overlays into the shared texture (its mutex held).
  void composeGpu(const GlTap::Overlay* ov, uint32_t n, uint32_t w, uint32_t h) {
    for (uint32_t i = 0; i < n; ++i) {
      const GlTap::Overlay& o = ov[i];
      D3D11_BOX b{};
      uint32_t dx = 0, dy = 0;
      if (!place(o, w, h, b, dx, dy)) continue;
      if (o.texture != nullptr) {
        dev->context->CopySubresourceRegion(shared.get(), 0, dx, dy, 0, static_cast<ID3D11Texture2D*>(o.texture), 0, &b);
        continue;
      }
      const uint32_t cw = b.right - b.left, ch = b.bottom - b.top;
      ovRows.resize(size_t(cw) * ch * 4);
      for (uint32_t y = 0; y < ch; ++y) {  // bottom-up RGBA → top-down BGRA, alpha 1
        const uint8_t* s = o.rgba + size_t(o.height - 1 - (b.top + y)) * o.pitch + size_t(b.left) * 4;
        uint8_t* d = ovRows.data() + size_t(y) * cw * 4;
        for (uint32_t x = 0; x < cw; ++x) {
          d[x * 4 + 0] = s[x * 4 + 2];
          d[x * 4 + 1] = s[x * 4 + 1];
          d[x * 4 + 2] = s[x * 4 + 0];
          d[x * 4 + 3] = 255;
        }
      }
      const D3D11_BOX db{dx, dy, 0, dx + cw, dy + ch, 1};
      dev->context->UpdateSubresource(shared.get(), 0, &db, ovRows.data(), cw * 4, 0);
    }
  }
  // CPU path: the overlays into `rgba` (w × h, RGBA, top-down).
  void composeCpu(const GlTap::Overlay* ov, uint32_t n, uint32_t w, uint32_t h) {
    for (uint32_t i = 0; i < n; ++i) {
      const GlTap::Overlay& o = ov[i];
      D3D11_BOX b{};
      uint32_t dx = 0, dy = 0;
      if (!place(o, w, h, b, dx, dy)) continue;
      const uint32_t cw = b.right - b.left, ch = b.bottom - b.top;
      if (o.texture != nullptr) {
        if (!ovStaging || osw != o.width || osh != o.height) {
          D3D11_TEXTURE2D_DESC d{};
          d.Width = o.width;
          d.Height = o.height;
          d.MipLevels = 1;
          d.ArraySize = 1;
          d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
          d.SampleDesc.Count = 1;
          d.Usage = D3D11_USAGE_STAGING;
          d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
          ovStaging = nullptr;
          if (FAILED(dev->device->CreateTexture2D(&d, nullptr, ovStaging.put()))) continue;
          osw = o.width;
          osh = o.height;
        }
        dev->context->CopyResource(ovStaging.get(), static_cast<ID3D11Texture2D*>(o.texture));
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(dev->context->Map(ovStaging.get(), 0, D3D11_MAP_READ, 0, &map))) continue;
        for (uint32_t y = 0; y < ch; ++y) {
          const uint8_t* s = static_cast<const uint8_t*>(map.pData) + size_t(map.RowPitch) * (b.top + y) + size_t(b.left) * 4;
          uint8_t* d = rgba.data() + (size_t(dy + y) * w + dx) * 4;
          for (uint32_t x = 0; x < cw; ++x) {
            d[x * 4 + 0] = s[x * 4 + 2];
            d[x * 4 + 1] = s[x * 4 + 1];
            d[x * 4 + 2] = s[x * 4 + 0];
            d[x * 4 + 3] = 255;
          }
        }
        dev->context->Unmap(ovStaging.get(), 0);
        continue;
      }
      for (uint32_t y = 0; y < ch; ++y) {
        const uint8_t* s = o.rgba + size_t(o.height - 1 - (b.top + y)) * o.pitch + size_t(b.left) * 4;
        uint8_t* d = rgba.data() + (size_t(dy + y) * w + dx) * 4;
        std::memcpy(d, s, size_t(cw) * 4);
        for (uint32_t x = 0; x < cw; ++x) d[x * 4 + 3] = 255;
      }
    }
  }

  ~Impl() {
    if (starter.joinable()) starter.join();
    try {
      if (pool) pool.FrameArrived(arrivedToken);
      held = nullptr;
      if (session) session.Close();
      if (pool) pool.Close();
    } catch (...) {
    }
    if (sharedHandle) CloseHandle(sharedHandle);
    if (dib) DeleteObject(dib);
    if (memDc) DeleteDC(memDc);
  }

  bool ensureShared(uint32_t w, uint32_t h, bool& made) {
    made = false;
    if (shared && sw == w && sh == h) return true;
    if (sharedHandle) CloseHandle(sharedHandle);
    sharedHandle = nullptr;
    shared = nullptr;
    mutex = nullptr;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    if (FAILED(dev->device->CreateTexture2D(&d, nullptr, shared.put()))) return false;
    winrt::com_ptr<IDXGIResource1> res = shared.as<IDXGIResource1>();
    if (FAILED(res->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &sharedHandle))) {
      shared = nullptr;
      return false;
    }
    mutex = shared.as<IDXGIKeyedMutex>();
    sw = w;
    sh = h;
    made = true;
    sharedFresh = true;
    baseMissing = true;
    return true;
  }
};

Result<std::unique_ptr<EditorCapture>> EditorCapture::start(CaptureDevice& dev, void* hwnd, std::function<void()> wake, bool print) {
  std::unique_ptr<EditorCapture> c(new EditorCapture());
  c->impl_ = std::make_unique<Impl>();
  Impl& m = *c->impl_;
  m.dev = &dev.impl();
  m.hwnd = static_cast<HWND>(hwnd);
  m.in->wake = std::move(wake);
  m.print = print;
  if (print) {
    m.in->pend.store(true);
    m.ready.store(true, std::memory_order_release);
    return c;
  }
  Impl* raw = &m;
  m.starter = std::thread([raw] {
    Impl& s = *raw;
    const auto fail = [&s](const char* what, HRESULT hr) {
      char buf[160];
      std::snprintf(buf, sizeof buf, "%s failed (0x%08lx)", what, static_cast<unsigned long>(hr));
      s.error = buf;
      s.failed.store(true, std::memory_order_release);
    };
    try {
      auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
      if (HRESULT hr = interop->CreateForWindow(s.hwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(s.item)); FAILED(hr)) {
        fail("GraphicsCaptureItem::CreateForWindow", hr);
      } else {
        s.poolSize = s.item.Size();
        s.pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(s.dev->winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2,
                                                                     s.poolSize);
        s.arrivedToken = s.pool.FrameArrived([in = s.in](const wgc::Direct3D11CaptureFramePool&, const winrt::Windows::Foundation::IInspectable&) {
          in->count.fetch_add(1, std::memory_order_relaxed);
          in->pend.store(true, std::memory_order_release);
          if (in->wake) in->wake();
        });
        s.session = s.pool.CreateCaptureSession(s.item);
        s.session.IsCursorCaptureEnabled(false);
        try {
          s.session.IsBorderRequired(false);  // (Windows 11; older builds have no border to remove)
        } catch (...) {
        }
        s.session.StartCapture();
        s.ready.store(true, std::memory_order_release);
      }
    } catch (const winrt::hresult_error& e) {
      fail("Windows.Graphics.Capture", e.code());
    } catch (...) {
      fail("Windows.Graphics.Capture", E_FAIL);
    }
    if (s.in->wake) s.in->wake();
  });
  return c;
}

EditorCapture::~EditorCapture() = default;

bool EditorCapture::ready() const noexcept { return impl_->ready.load(std::memory_order_acquire); }
bool EditorCapture::failed() const noexcept { return impl_->failed.load(std::memory_order_acquire); }
const std::string& EditorCapture::error() const noexcept { return impl_->error; }
bool EditorCapture::printing() const noexcept { return impl_->print; }
void EditorCapture::sharedImported() noexcept { impl_->sharedFresh = false; }
void EditorCapture::setOverlay(GlTap* tap) noexcept { impl_->tap = tap; }
bool EditorCapture::pending() const noexcept {
  if (impl_->print) return true;
  if (!impl_->ready.load(std::memory_order_acquire)) return false;  // BR.S: the session is still starting
  return impl_->in->pend.load(std::memory_order_acquire) || impl_->held || (impl_->tap && impl_->tap->pending());
}
uint64_t EditorCapture::arrived() const noexcept { return impl_->in->count.load(std::memory_order_relaxed); }
uint64_t EditorCapture::taken() const noexcept { return impl_->taken; }
double EditorCapture::lastIntoMicros() const noexcept { return impl_->lastUs; }

bool EditorCapture::into(Path path, CapturedFrame& out) {
  Impl& m = *impl_;
  const auto t0 = std::chrono::steady_clock::now();
  auto done = [&](bool r) {
    m.lastUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    return r;
  };
  out = CapturedFrame{};
  if (m.print) {  // PrintWindow: the window's whole client area into a top-down DIB, BGRA → RGBA
    RECT rc{};
    GetClientRect(m.hwnd, &rc);
    const uint32_t w = static_cast<uint32_t>(std::max<LONG>(0, rc.right)), h = static_cast<uint32_t>(std::max<LONG>(0, rc.bottom));
    if (w == 0 || h == 0) return done(false);
    if (w != m.dw || h != m.dh || !m.dib) {
      if (m.dib) DeleteObject(m.dib);
      if (!m.memDc) m.memDc = CreateCompatibleDC(nullptr);
      BITMAPINFO bi{};
      bi.bmiHeader.biSize = sizeof bi.bmiHeader;
      bi.bmiHeader.biWidth = static_cast<LONG>(w);
      bi.bmiHeader.biHeight = -static_cast<LONG>(h);
      bi.bmiHeader.biPlanes = 1;
      bi.bmiHeader.biBitCount = 32;
      bi.bmiHeader.biCompression = BI_RGB;
      m.dib = CreateDIBSection(m.memDc, &bi, DIB_RGB_COLORS, &m.bits, nullptr, 0);
      if (!m.dib) return done(false);
      SelectObject(m.memDc, m.dib);
      m.dw = w;
      m.dh = h;
    }
    if (!PrintWindow(m.hwnd, m.memDc, PW_CLIENTONLY | PW_RENDERFULLCONTENT)) return done(false);
    GdiFlush();
    m.rgba.resize(size_t(w) * h * 4);
    const uint8_t* src = static_cast<const uint8_t*>(m.bits);
    for (size_t i = 0, n = size_t(w) * h; i < n; ++i) {
      m.rgba[i * 4 + 0] = src[i * 4 + 2];
      m.rgba[i * 4 + 1] = src[i * 4 + 1];
      m.rgba[i * 4 + 2] = src[i * 4 + 0];
      m.rgba[i * 4 + 3] = 255;
    }
    if (m.tap) {
      GlTap::Overlay ov[GlTap::kMaxWindows];
      m.composeCpu(ov, m.tap->take(ov, GlTap::kMaxWindows), w, h);
    }
    out.width = w;
    out.height = h;
    out.rgba = m.rgba;
    out.pitch = w * 4;
    ++m.taken;
    return done(true);
  }
  if (!m.ready.load(std::memory_order_acquire)) return done(false);  // BR.S: the session is still starting
  try {
    m.in->pend.store(false, std::memory_order_release);
    wgc::Direct3D11CaptureFrame frame{nullptr};
    while (wgc::Direct3D11CaptureFrame f = m.pool.TryGetNextFrame()) frame = f;
    if (frame) {
      if (m.held) m.held.Close();
      m.held = frame;
    }
    // VP.6c: a GL frame alone is composed into the last picture (the GL windows changed, the rest did not).
    const bool glNew = m.tap != nullptr && m.tap->pending();
    if (!m.held && !(glNew && m.lastW != 0)) return done(false);
    winrt::com_ptr<ID3D11Texture2D> tex;
    winrt::Windows::Graphics::SizeInt32 cs{static_cast<int32_t>(m.lastW), static_cast<int32_t>(m.lastH)};
    uint32_t w = m.lastW, h = m.lastH;
    if (m.held) {
      cs = m.held.ContentSize();
      auto access = m.held.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
      if (FAILED(access->GetInterface(winrt::guid_of<ID3D11Texture2D>(), tex.put_void()))) return done(false);
      D3D11_TEXTURE2D_DESC td{};
      tex->GetDesc(&td);
      if (static_cast<uint32_t>(cs.Width) > td.Width || static_cast<uint32_t>(cs.Height) > td.Height) {
        // The window grew: this frame holds only the part that fits the old buffers (measured: a zoomed-in quadrant
        // otherwise). Dropped; buffers of the new size, and a repaint for a whole frame in them.
        m.held.Close();
        m.held = nullptr;
        m.poolSize = cs;
        m.pool.Recreate(m.dev->winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, cs);
        RedrawWindow(m.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        return done(false);
      }
      w = std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cs.Width)), td.Width);
      h = std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cs.Height)), td.Height);
    }
    const D3D11_BOX box{0, 0, 0, w, h, 1};
    GlTap::Overlay ov[GlTap::kMaxWindows];
    out.width = w;
    out.height = h;
    if (path == Path::Gpu) {
      bool made = false;
      if (!m.ensureShared(w, h, made)) return done(false);
      out.sharedHandle = m.sharedHandle;
      out.sharedW = m.sw;
      out.sharedH = m.sh;
      if (made || m.sharedFresh) {  // imported before its first write: the frame stays held until the caller did
        out.sharedNew = true;
        return done(true);
      }
      // The renderer releases key 0 once its copy of the last frame ran: until then this frame waits (no wait here).
      if (m.mutex->AcquireSync(0, 0) != S_OK) {
        m.in->pend.store(true, std::memory_order_release);
        return done(false);
      }
      if (tex) {
        m.dev->context->CopySubresourceRegion(m.shared.get(), 0, 0, 0, 0, tex.get(), 0, &box);
      } else if (m.baseMissing) {
        // A GL frame first on a new shared texture (the last captured frame went by the CPU path, the probe): that
        // frame is its base, or the window repaints for one.
        if (m.rgba.size() == size_t(w) * h * 4) {
          m.ovRows.resize(m.rgba.size());
          for (size_t i = 0; i < m.rgba.size(); i += 4) {
            m.ovRows[i + 0] = m.rgba[i + 2];
            m.ovRows[i + 1] = m.rgba[i + 1];
            m.ovRows[i + 2] = m.rgba[i + 0];
            m.ovRows[i + 3] = 255;
          }
          const D3D11_BOX db{0, 0, 0, w, h, 1};
          m.dev->context->UpdateSubresource(m.shared.get(), 0, &db, m.ovRows.data(), w * 4, 0);
        } else {
          RedrawWindow(m.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        }
      }
      m.baseMissing = false;
      if (m.tap) m.composeGpu(ov, m.tap->take(ov, GlTap::kMaxWindows), w, h);
      m.mutex->ReleaseSync(1);
      m.dev->context->Flush();
    } else {
      if (tex) {
        if (!m.staging || m.stw != w || m.sth != h) {
          D3D11_TEXTURE2D_DESC d{};
          d.Width = w;
          d.Height = h;
          d.MipLevels = 1;
          d.ArraySize = 1;
          d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
          d.SampleDesc.Count = 1;
          d.Usage = D3D11_USAGE_STAGING;
          d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
          m.staging = nullptr;
          if (FAILED(m.dev->device->CreateTexture2D(&d, nullptr, m.staging.put()))) return done(false);
          m.stw = w;
          m.sth = h;
        }
        m.dev->context->CopySubresourceRegion(m.staging.get(), 0, 0, 0, 0, tex.get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(m.dev->context->Map(m.staging.get(), 0, D3D11_MAP_READ, 0, &map))) return done(false);
        m.rgba.resize(size_t(w) * h * 4);
        for (uint32_t y = 0; y < h; ++y) {
          const uint8_t* s = static_cast<const uint8_t*>(map.pData) + size_t(map.RowPitch) * y;
          uint8_t* d = m.rgba.data() + size_t(w) * 4 * y;
          for (uint32_t x = 0; x < w; ++x) {
            d[x * 4 + 0] = s[x * 4 + 2];
            d[x * 4 + 1] = s[x * 4 + 1];
            d[x * 4 + 2] = s[x * 4 + 0];
            d[x * 4 + 3] = 255;
          }
        }
        m.dev->context->Unmap(m.staging.get(), 0);
      } else if (m.rgba.size() != size_t(w) * h * 4) {
        // (the last captured frame went by the GPU path, or had another size: black under the GL frames until the
        // window, repainted, is captured again)
        m.rgba.assign(size_t(w) * h * 4, 0);
        RedrawWindow(m.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
      }
      if (m.tap) m.composeCpu(ov, m.tap->take(ov, GlTap::kMaxWindows), w, h);
      out.rgba = m.rgba;
      out.pitch = w * 4;
    }
    m.lastW = w;
    m.lastH = h;
    ++m.taken;
    if (!m.held) return done(true);
    m.held.Close();
    m.held = nullptr;
    // The window was resized: buffers of its size from the next frame on (only now: a frame of the old buffers is not
    // used after the pool is recreated).
    if (cs.Width != m.poolSize.Width || cs.Height != m.poolSize.Height) {
      m.poolSize = cs;
      m.pool.Recreate(m.dev->winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, cs);
      RedrawWindow(m.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);  // a frame in the new buffers soon
    }
    return done(true);
  } catch (const winrt::hresult_error&) {
    return done(false);
  }
}

}  // namespace pq::app
