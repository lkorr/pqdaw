// T5.7: our OLE drop target (pq/app/os_drop.h).

#include "pq/app/os_drop.h"
#include "pq/app/os_drag.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace pq::app {

namespace {

std::string utf8Of(const wchar_t* w, int n) {
  if (n <= 0) return {};
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, w, n, nullptr, 0, nullptr, nullptr);
  std::string s(static_cast<size_t>(bytes), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, n, s.data(), bytes, nullptr, nullptr);
  return s;
}

ui::Mods modsOf(DWORD keys) {
  ui::Mods m = ui::mod::kNone;
  if (keys & MK_CONTROL) m |= ui::mod::kCtrl;
  if (keys & MK_SHIFT) m |= ui::mod::kShift;
  if (keys & MK_ALT) m |= ui::mod::kAlt;
  return m;
}

// Our effect within what the source allows (Explorer allows copy, move and link).
DWORD effectOf(ui::DropEffect e, DWORD allowed) {
  DWORD want = DROPEFFECT_NONE;
  switch (e) {
    case ui::DropEffect::None: want = DROPEFFECT_NONE; break;
    case ui::DropEffect::Copy: want = DROPEFFECT_COPY; break;
    case ui::DropEffect::Move: want = DROPEFFECT_MOVE; break;
    case ui::DropEffect::Link: want = DROPEFFECT_LINK; break;
  }
  if (want & allowed) return want;
  return (want != DROPEFFECT_NONE && (allowed & DROPEFFECT_COPY)) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
}

}  // namespace

namespace {
std::wstring wideOf(const std::string& s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  for (wchar_t& c : w)
    if (c == L'/') c = L'\\';
  return w;
}
}  // namespace

void showInExplorer(const std::string& path) {
  const std::wstring w = wideOf(path);
  PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(w.c_str());
  if (!pidl) return;
  (void)SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
  ILFree(pidl);
}

namespace {

// Ends the operation at an item Windows would delete for good; whether each one did arrive in the bin.
class BinOnly final : public IFileOperationProgressSink {
public:
  bool lost = false;
  STDMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (out == nullptr) return E_POINTER;
    *out = id == __uuidof(IUnknown) || id == __uuidof(IFileOperationProgressSink) ? static_cast<IFileOperationProgressSink*>(this) : nullptr;
    return *out != nullptr ? S_OK : E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return 2; }  // (it lives on the stack, longer than the operation)
  STDMETHODIMP_(ULONG) Release() override { return 1; }
  STDMETHODIMP PreDeleteItem(DWORD flags, IShellItem*) override { return (flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) != 0 ? S_OK : E_ABORT; }
  STDMETHODIMP PostDeleteItem(DWORD, IShellItem*, HRESULT hr, IShellItem* now) override {
    lost = lost || FAILED(hr) || now == nullptr;
    return S_OK;
  }
  STDMETHODIMP StartOperations() override { return S_OK; }
  STDMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
  STDMETHODIMP PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
  STDMETHODIMP PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
  STDMETHODIMP PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
  STDMETHODIMP PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
  STDMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
  STDMETHODIMP PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
  STDMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
  STDMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
  STDMETHODIMP UpdateProgress(UINT, UINT) override { return S_OK; }
  STDMETHODIMP ResetTimer() override { return S_OK; }
  STDMETHODIMP PauseTimer() override { return S_OK; }
  STDMETHODIMP ResumeTimer() override { return S_OK; }
};

uint64_t bytesUnder(const std::filesystem::path& p) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (fs::is_regular_file(p, ec)) {
    const std::uintmax_t n = fs::file_size(p, ec);
    return ec ? 0 : n;
  }
  uint64_t sum = 0;
  for (fs::recursive_directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code fec;
    if (const std::uintmax_t n = it->file_size(fec); !fec) sum += n;
  }
  return sum;
}

// What Explorer's settings say of the bin of `item`'s drive, asked before: "" when `bytes` more fit beside
// what is in it. Over its limit Windows deletes the oldest things in it for good: the user's, or the takes put there a
// moment before. What cannot be read counts as full.
std::string binRefuses(const std::filesystem::path& item, uint64_t bytes) {
  wchar_t mount[MAX_PATH], volume[64];
  if (!GetVolumePathNameW(item.c_str(), mount, MAX_PATH) || !GetVolumeNameForVolumeMountPointW(mount, volume, 64)) return "this drive has no Recycle Bin";
  std::wstring id(volume);  // "\\\\?\\Volume{...}\\"
  const size_t a = id.find(L'{'), b = id.find(L'}');
  if (a == std::wstring::npos || b == std::wstring::npos) return "this drive has no Recycle Bin";
  const std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket\\Volume\\" + id.substr(a, b - a + 1);
  auto number = [&](const wchar_t* name) -> std::optional<DWORD> {
    DWORD v = 0, n = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_DWORD, nullptr, &v, &n) != ERROR_SUCCESS) return std::nullopt;
    return v;
  };
  if (number(L"NukeOnDelete").value_or(0) != 0) return "the Recycle Bin is turned off";
  const std::optional<DWORD> mb = number(L"MaxCapacity");
  SHQUERYRBINFO in{};
  in.cbSize = sizeof in;
  if (!mb || FAILED(SHQueryRecycleBinW(mount, &in)) || in.i64Size < 0) return "how full the Recycle Bin is could not be read";
  if (bytes + static_cast<uint64_t>(in.i64Size) > uint64_t{*mb} << 20) return "there is not enough room left in the Recycle Bin";
  return {};
}

Status recycleHere(const std::vector<std::filesystem::path>& items) {
  const auto refused = [](std::string why) { return Error{ErrorCode::Io, std::move(why), {}}; };
  uint64_t bytes = 0;
  for (const std::filesystem::path& p : items) bytes += bytesUnder(p);
  if (std::string why = binRefuses(items.front(), bytes); !why.empty()) return refused(std::move(why));
  IFileOperation* op = nullptr;
  HRESULT hr = CoCreateInstance(__uuidof(FileOperation), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op));
  if (FAILED(hr)) return refused("the Recycle Bin is not available");
  BinOnly sink;
  hr = op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NO_UI | FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE);
  for (const std::filesystem::path& p : items) {
    if (FAILED(hr)) break;
    IShellItem* item = nullptr;
    std::wstring w = p.wstring();
    for (wchar_t& c : w)
      if (c == L'/') c = L'\\';
    hr = SHCreateItemFromParsingName(w.c_str(), nullptr, IID_PPV_ARGS(&item));
    if (SUCCEEDED(hr)) hr = op->DeleteItem(item, &sink);
    if (item != nullptr) item->Release();
  }
  BOOL aborted = FALSE;
  if (SUCCEEDED(hr)) hr = op->PerformOperations();
  if (SUCCEEDED(hr)) hr = op->GetAnyOperationsAborted(&aborted);
  op->Release();
  if (FAILED(hr) || aborted || sink.lost) return refused("the Recycle Bin did not take everything");
  return Ok{};
}

}  // namespace

Status recycleFiles(const std::vector<std::filesystem::path>& items) {
  if (items.empty()) return Ok{};
  struct Shared {
    std::mutex mutex;
    std::condition_variable done;
    std::optional<Status> result;
  };
  const auto shared = std::make_shared<Shared>();
  std::thread([shared, items] {  // (its own: the shell pumps messages, which must not reach a window that is closing)
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    Status s = recycleHere(items);
    if (SUCCEEDED(com)) CoUninitialize();
    {
      std::lock_guard lock(shared->mutex);
      shared->result.emplace(std::move(s));
    }
    shared->done.notify_all();
  }).detach();
  std::unique_lock lock(shared->mutex);
  if (!shared->done.wait_for(lock, std::chrono::seconds(10), [&] { return shared->result.has_value(); }))
    return Error{ErrorCode::Io, "the Recycle Bin did not answer", {}};
  return *shared->result;
}

std::vector<std::string> filesOfDataObject(void* dataObject) {
  std::vector<std::string> out;
  auto* d = static_cast<IDataObject*>(dataObject);
  if (!d) return out;
  FORMATETC f{};
  f.cfFormat = CF_HDROP;
  f.dwAspect = DVASPECT_CONTENT;
  f.lindex = -1;
  f.tymed = TYMED_HGLOBAL;
  if (d->QueryGetData(&f) != S_OK) return out;
  STGMEDIUM m{};
  if (d->GetData(&f, &m) != S_OK) return out;
  if (m.tymed != TYMED_HGLOBAL) {  // L21: only an HGLOBAL holds an HDROP
    ReleaseStgMedium(&m);
    return out;
  }
  if (auto drop = static_cast<HDROP>(GlobalLock(m.hGlobal))) {
    const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    out.reserve(n);
    std::wstring buf;
    for (UINT i = 0; i < n; ++i) {
      const UINT len = DragQueryFileW(drop, i, nullptr, 0);
      buf.assign(len + 1, L'\0');
      const UINT got = DragQueryFileW(drop, i, buf.data(), len + 1);
      if (got) out.push_back(utf8Of(buf.data(), static_cast<int>(got)));
    }
    GlobalUnlock(m.hGlobal);
  }
  ReleaseStgMedium(&m);
  return out;
}

struct OsDropTarget::Com final : IDropTarget {
  std::atomic<ULONG> refs{1};
  Sink sink;
  ToClient toClient;
  bool active = false;  // the current drag carries files (else every call answers "none")

  // IUnknown
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (!out) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDropTarget) {
      *out = static_cast<IDropTarget*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG r = --refs;
    if (r == 0) delete this;
    return r;
  }

  OsDragEvent event(OsDragEvent::Type t, DWORD keys, POINTL pt) const {
    OsDragEvent e;
    e.type = t;
    e.mods = modsOf(keys);
    toClient(pt.x, pt.y, e.x, e.y);
    return e;
  }

  // IDropTarget
  HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override {
    if (!effect) return E_INVALIDARG;
    if (isOwnDragData(data)) {  // M5 review H9: our own drag out, back over the window: refused, never rendered
      active = false;
      *effect = DROPEFFECT_NONE;
      return S_OK;
    }
    OsDragEvent e = event(OsDragEvent::Type::Enter, keys, pt);
    e.paths = filesOfDataObject(data);
    active = !e.paths.empty();
    *effect = active && sink ? effectOf(sink(e), *effect) : DROPEFFECT_NONE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL pt, DWORD* effect) override {
    if (!effect) return E_INVALIDARG;
    *effect = active && sink ? effectOf(sink(event(OsDragEvent::Type::Over, keys, pt)), *effect) : DROPEFFECT_NONE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DragLeave() override {
    if (active && sink) {
      OsDragEvent e;
      e.type = OsDragEvent::Type::Leave;
      (void)sink(e);
    }
    active = false;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override {
    if (!effect) return E_INVALIDARG;
    if (!active || !sink) {
      *effect = DROPEFFECT_NONE;
      return S_OK;
    }
    OsDragEvent e = event(OsDragEvent::Type::Drop, keys, pt);
    e.paths = filesOfDataObject(data);
    *effect = effectOf(sink(e), *effect);
    active = false;
    return S_OK;
  }
};

Result<std::unique_ptr<OsDropTarget>> OsDropTarget::registerOn(void* hwnd, Sink sink) {
  if (!hwnd) return Error{ErrorCode::Device, "no window to register a drop target on", {}};
  std::unique_ptr<OsDropTarget> t(new OsDropTarget());
  t->com_ = new Com();
  t->com_->sink = std::move(sink);
  HWND h = static_cast<HWND>(hwnd);
  t->com_->toClient = [h](int32_t sx, int32_t sy, float& x, float& y) {
    POINT p{sx, sy};
    ScreenToClient(h, &p);
    x = static_cast<float>(p.x);
    y = static_cast<float>(p.y);
  };
  const HRESULT hr = RegisterDragDrop(h, static_cast<IDropTarget*>(t->com_));
  if (FAILED(hr)) {
    char msg[96];
    std::snprintf(msg, sizeof msg, "RegisterDragDrop failed (0x%08lx)", static_cast<unsigned long>(hr));
    return Error{ErrorCode::Device, msg, {}};
  }
  t->hwnd_ = hwnd;
  return t;
}

std::unique_ptr<OsDropTarget> OsDropTarget::unregistered(Sink sink, ToClient toClient) {
  std::unique_ptr<OsDropTarget> t(new OsDropTarget());
  t->com_ = new Com();
  t->com_->sink = std::move(sink);
  t->com_->toClient = std::move(toClient);
  return t;
}

OsDropTarget::~OsDropTarget() {
  if (hwnd_) RevokeDragDrop(static_cast<HWND>(hwnd_));  // releases OLE's references
  if (com_) {
    com_->sink = nullptr;  // a reference OLE still holds must not call back into a dead owner
    com_->Release();
  }
}

void* OsDropTarget::comTarget() const noexcept { return static_cast<IDropTarget*>(com_); }

}  // namespace pq::app
