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

#include <algorithm>
#include <chrono>
#include <cstring>

#include "pq/app/editor_capture.h"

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
  return d;
}

CaptureDevice::~CaptureDevice() = default;

bool CaptureDevice::onAdapter(const uint8_t luid[8]) const noexcept { return std::memcmp(&impl_->luid, luid, sizeof(LUID)) == 0; }

bool CaptureDevice::wgcSupported() noexcept {
  try {
    return wgc::GraphicsCaptureSession::IsSupported();
  } catch (...) {
    return false;
  }
}

struct EditorCapture::Impl {
  CaptureDevice::Impl* dev = nullptr;
  HWND hwnd = nullptr;
  std::function<void()> wake;
  bool print = false;
  // WGC
  wgc::GraphicsCaptureItem item{nullptr};
  wgc::Direct3D11CaptureFramePool pool{nullptr};
  wgc::GraphicsCaptureSession session{nullptr};
  winrt::event_token arrivedToken{};
  winrt::Windows::Graphics::SizeInt32 poolSize{0, 0};
  wgc::Direct3D11CaptureFrame held{nullptr};  // taken but not yet copied (the mutex was busy, a texture was made)
  std::atomic<bool> pend{false};
  std::atomic<uint64_t> arrived{0};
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

  ~Impl() {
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
    return true;
  }
};

Result<std::unique_ptr<EditorCapture>> EditorCapture::start(CaptureDevice& dev, void* hwnd, std::function<void()> wake, bool print) {
  std::unique_ptr<EditorCapture> c(new EditorCapture());
  c->impl_ = std::make_unique<Impl>();
  Impl& m = *c->impl_;
  m.dev = &dev.impl();
  m.hwnd = static_cast<HWND>(hwnd);
  m.wake = std::move(wake);
  m.print = print;
  if (print) {
    m.pend.store(true);
    return c;
  }
  try {
    auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    if (HRESULT hr = interop->CreateForWindow(m.hwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(m.item)); FAILED(hr))
      return hrError("GraphicsCaptureItem::CreateForWindow", hr);
    m.poolSize = m.item.Size();
    m.pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(m.dev->winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2,
                                                                 m.poolSize);
    Impl* raw = &m;
    m.arrivedToken = m.pool.FrameArrived([raw](const wgc::Direct3D11CaptureFramePool&, const winrt::Windows::Foundation::IInspectable&) {
      raw->arrived.fetch_add(1, std::memory_order_relaxed);
      raw->pend.store(true, std::memory_order_release);
      if (raw->wake) raw->wake();
    });
    m.session = m.pool.CreateCaptureSession(m.item);
    m.session.IsCursorCaptureEnabled(false);
    try {
      m.session.IsBorderRequired(false);  // (Windows 11; older builds have no border to remove)
    } catch (...) {
    }
    m.session.StartCapture();
  } catch (const winrt::hresult_error& e) {
    return hrError("Windows.Graphics.Capture", e.code());
  }
  return c;
}

EditorCapture::~EditorCapture() = default;

bool EditorCapture::printing() const noexcept { return impl_->print; }
void EditorCapture::sharedImported() noexcept { impl_->sharedFresh = false; }
bool EditorCapture::pending() const noexcept { return impl_->print || impl_->pend.load(std::memory_order_acquire) || impl_->held; }
uint64_t EditorCapture::arrived() const noexcept { return impl_->arrived.load(std::memory_order_relaxed); }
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
    out.width = w;
    out.height = h;
    out.rgba = m.rgba;
    out.pitch = w * 4;
    ++m.taken;
    return done(true);
  }
  try {
    m.pend.store(false, std::memory_order_release);
    wgc::Direct3D11CaptureFrame frame{nullptr};
    while (wgc::Direct3D11CaptureFrame f = m.pool.TryGetNextFrame()) frame = f;
    if (frame) {
      if (m.held) m.held.Close();
      m.held = frame;
    }
    if (!m.held) return done(false);
    const winrt::Windows::Graphics::SizeInt32 cs = m.held.ContentSize();
    auto access = m.held.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    winrt::com_ptr<ID3D11Texture2D> tex;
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
    const uint32_t w = std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cs.Width)), td.Width);
    const uint32_t h = std::min<uint32_t>(static_cast<uint32_t>(std::max(1, cs.Height)), td.Height);
    const D3D11_BOX box{0, 0, 0, w, h, 1};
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
        m.pend.store(true, std::memory_order_release);
        return done(false);
      }
      m.dev->context->CopySubresourceRegion(m.shared.get(), 0, 0, 0, 0, tex.get(), 0, &box);
      m.mutex->ReleaseSync(1);
      m.dev->context->Flush();
    } else {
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
      out.rgba = m.rgba;
      out.pitch = w * 4;
    }
    m.held.Close();
    m.held = nullptr;
    ++m.taken;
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
