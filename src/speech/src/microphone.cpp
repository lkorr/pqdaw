#include "pq/speech/microphone.h"

#include <windows.h>

#include <mmdeviceapi.h>  // before the property keys: it brings their types

#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <cstdio>
#include <optional>

#include "pq/speech/segmenter.h"

namespace pq::speech {
namespace {

using Microsoft::WRL::ComPtr;

std::string utf8(const wchar_t* w) {
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  if (n <= 1) return {};
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  s.resize(static_cast<size_t>(n - 1));
  return s;
}

Error failed(const char* what, HRESULT hr) {
  if (hr == E_ACCESSDENIED)
    return {ErrorCode::Device, "Windows blocks the microphone: Settings > Privacy & security > Microphone > let desktop apps use it.", {}};
  if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) return {ErrorCode::NotFound, "No microphone: Windows has no recording device switched on.", {}};
  if (hr == AUDCLNT_E_DEVICE_IN_USE) return {ErrorCode::Device, "Another program uses the microphone exclusively.", {}};
  if (hr == AUDCLNT_E_DEVICE_INVALIDATED) return {ErrorCode::Device, "The microphone was unplugged or switched off.", {}};
  char b[96];
  std::snprintf(b, sizeof b, "The microphone failed (%s, 0x%08lX).", what, static_cast<unsigned long>(hr));
  return {ErrorCode::Device, b, {}};
}

struct ComScope {
  HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ComScope() = default;
  ComScope(const ComScope&) = delete;
  ComScope& operator=(const ComScope&) = delete;
  ~ComScope() {
    if (SUCCEEDED(hr)) CoUninitialize();
  }
};

class WasapiMicrophone final : public Microphone {
public:
  ~WasapiMicrophone() override {
    if (client_) client_->Stop();
    capture_.Reset();
    client_.Reset();
    if (event_ != nullptr) CloseHandle(event_);
  }

  Result<std::string> open() override {
    com_.emplace();
    ComPtr<IMMDeviceEnumerator> devices;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices));
    if (FAILED(hr)) return failed("device list", hr);
    ComPtr<IMMDevice> device;
    if (hr = devices->GetDefaultAudioEndpoint(eCapture, eConsole, &device); FAILED(hr)) return failed("default device", hr);
    std::string name = "microphone";
    if (ComPtr<IPropertyStore> props; SUCCEEDED(device->OpenPropertyStore(STGM_READ, &props))) {
      PROPVARIANT v;
      PropVariantInit(&v);
      if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal != nullptr) name = utf8(v.pwszVal);
      PropVariantClear(&v);
    }
    if (hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client_); FAILED(hr)) return failed("activate", hr);
    WAVEFORMATEX f{};
    f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    f.nChannels = 1;
    f.nSamplesPerSec = kSampleRate;
    f.wBitsPerSample = 32;
    f.nBlockAlign = 4;
    f.nAvgBytesPerSec = kSampleRate * 4;
    constexpr REFERENCE_TIME kBuffer = 5'000'000;  // 0.5 s: a busy machine may keep this thread waiting
    constexpr DWORD kFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, kFlags, kBuffer, 0, &f, nullptr); FAILED(hr)) return failed("format", hr);
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (event_ == nullptr) return failed("event", HRESULT_FROM_WIN32(GetLastError()));
    if (hr = client_->SetEventHandle(event_); FAILED(hr)) return failed("event", hr);
    if (hr = client_->GetService(IID_PPV_ARGS(&capture_)); FAILED(hr)) return failed("capture", hr);
    if (hr = client_->Start(); FAILED(hr)) return failed("start", hr);
    return name;
  }

  Status read(std::vector<float>& out) override {
    WaitForSingleObject(event_, 100);
    for (;;) {
      BYTE* data = nullptr;
      UINT32 frames = 0;
      DWORD flags = 0;
      const HRESULT hr = capture_->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
      if (hr == AUDCLNT_S_BUFFER_EMPTY) return Ok{};
      if (FAILED(hr)) return failed("read", hr);
      if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0) {
        out.insert(out.end(), frames, 0.0f);
      } else {
        const auto* x = reinterpret_cast<const float*>(data);
        out.insert(out.end(), x, x + frames);
      }
      if (const HRESULT done = capture_->ReleaseBuffer(frames); FAILED(done)) return failed("read", done);
    }
  }

private:
  std::optional<ComScope> com_;  // first: the interfaces go before COM does
  ComPtr<IAudioClient> client_;
  ComPtr<IAudioCaptureClient> capture_;
  HANDLE event_ = nullptr;
};

}  // namespace

std::unique_ptr<Microphone> makeWasapiMicrophone() { return std::make_unique<WasapiMicrophone>(); }

}  // namespace pq::speech
