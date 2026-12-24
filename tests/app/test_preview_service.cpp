// T5.10: the browser's preview through the app (pq/app/preview_service.h): a selected file's head is loaded, so a
// click produces its first nonzero sample within the next device callback (a manual NullDevice: the test makes each
// callback); a cold WAV start (no selection first) and the time it takes; the cue output pair (outputs 3/4 with the
// master on 1/2); stop = a fade, then the cue source is detached and the output may sleep; every device callback
// RT-clean. Also the user settings the browser adds (Cue Out, the library's folders, where its data lives).

#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "pq/app/audio_output.h"
#include "pq/app/preview_service.h"
#include "pq/app/project_link.h"
#include "pq/app/tone_service.h"
#include "pq/app/user_settings.h"
#include "pq/core/alloc_trap.h"
#include "pq/document/model.h"
#include "pq/engine/null_device.h"
#include "pq/media/wav_file.h"

using namespace pq;
using namespace pq::app;
namespace fs = std::filesystem;

namespace {

// A NullDevice the test drives (start() starts no thread; the stream counts as running).
class ManualDevice final : public engine::AudioDevice {
public:
  engine::Backend backend() const noexcept override { return engine::Backend::Wasapi; }
  Result<std::vector<engine::DeviceInfo>> enumerate() override { return dev_.enumerate(); }
  Result<engine::StreamInfo> open(const engine::StreamConfig& c, engine::AudioCallback cb) override { return dev_.open(c, cb); }
  Status start() override {
    running_ = true;
    return Ok{};
  }
  Status stop() override {
    running_ = false;
    return Ok{};
  }
  void close() noexcept override { dev_.close(); }
  bool isOpen() const noexcept override { return dev_.isOpen(); }
  bool isRunning() const noexcept override { return running_; }
  const engine::CallbackStats& stats() const noexcept override { return dev_.stats(); }
  engine::NullDevice& null() noexcept { return dev_; }

private:
  engine::NullDevice dev_;
  bool running_ = false;
};

struct Rig {
  fs::path dir;
  std::unique_ptr<ProjectLink> link;
  std::unique_ptr<AudioOutput> out;
  ManualDevice* dev = nullptr;
  uint64_t callbacks = 0;
  explicit Rig(uint32_t outputs = 2) {
    dir = fs::temp_directory_path() / "pq_preview_service";
    std::error_code ec;
    fs::create_directories(dir, ec);
    LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    doc::IdSource ids;
    auto l = ProjectLink::create(c, doc::makeDefaultProject(ids));
    REQUIRE(l.ok());
    link = std::move(*l);
    DeviceFactory f;
    f.create = [this](engine::Backend) -> Result<std::unique_ptr<engine::AudioDevice>> {
      auto d = std::make_unique<ManualDevice>();
      dev = d.get();
      return std::unique_ptr<engine::AudioDevice>(std::move(d));
    };
    f.watchHardware = false;
    f.allowEnvDisable = false;
    f.keepResident = false;  // PF.9b: no working-set floor on the test process (test_resident_memory.cpp tests it)
    OutputConfig oc;
    oc.bufferFrames = 128;
    oc.outputChannels = outputs;
    out = std::make_unique<AudioOutput>(link->engine(), oc, f);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (out->status().state != OutputStatus::State::Running && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    REQUIRE(out->status().state == OutputStatus::State::Running);
    REQUIRE(dev != nullptr);
    // AU.stream: a driver start pre-rolls silence before the output runs anything.
    for (int i = 0; i < 4000 && out->prerolling(); ++i) dev->null().processBlock();
    REQUIRE_FALSE(out->prerolling());
    for (int i = 0; i < 2; ++i) dev->null().processBlock();  // and its 5 ms ramp in (silent here)
  }
  ~Rig() {
    out.reset();
    link.reset();
  }
  std::string wav(const char* name, double seconds, float level = 0.5f) {
    const auto n = static_cast<size_t>(seconds * 48000.0);
    std::vector<std::vector<float>> ch(2, std::vector<float>(n, level));
    const fs::path p = dir / name;
    REQUIRE(media::writeWav(p, ch, 48000).ok());
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
  }
  // One device callback (RT-clean); returns the peak of output channel `ch`.
  float callback(uint32_t ch = 0) {
    CHECK(alloc_trap::countRtViolations([&] { dev->null().processBlock(); }) == 0);
    ++callbacks;
    float pk = 0;
    for (uint32_t i = 0; i < 128; ++i) pk = std::max(pk, std::fabs(dev->null().output(ch)[i]));
    return pk;
  }
};

}  // namespace

TEST_CASE("preview service: with the head loaded on selection, the next device callback carries the sample") {
  Rig r;
  PreviewService svc(r.link->samplePool(), r.link->engine().config().sampleRate, r.out.get());
  const std::string a = r.wav("a.wav", 1.0);
  svc.select(a);
  for (int i = 0; i < 1000 && !svc.loaded(a); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  REQUIRE(svc.loaded(a));
  CHECK(r.callback() == 0.0f);  // nothing plays yet
  CHECK_FALSE(svc.attached());   // no cue source while stopped (the output may suspend)
  const uint64_t before = r.callbacks;
  views::PreviewRequest req;
  req.path = a;
  svc.setVolumeDb(0.0f);
  svc.play(req);
  CHECK(svc.attached());
  const float first = r.callback();
  CHECK(r.callbacks == before + 1);
  CHECK(first > 0.1f);  // the very next callback (after the 2 ms declick's first frames)
  CHECK(svc.playing());
  // Stop: a 2 ms fade (within the next callback), then the cue source goes.
  svc.stop();
  (void)r.callback();
  CHECK(r.callback() == 0.0f);
  CHECK_FALSE(svc.playing());
  CHECK_FALSE(svc.attached());
}

TEST_CASE("BR25 changed file: a preview plays the file as it is now, also one that was heard before") {
  Rig r;
  PreviewService svc(r.link->samplePool(), r.link->engine().config().sampleRate, r.out.get());
  views::PreviewRequest req;
  const auto peak = [&] {
    svc.play(req);
    float pk = 0.0f;
    for (int i = 0; i < 4; ++i) pk = std::max(pk, r.callback());
    svc.stop();
    for (int i = 0; i < 2; ++i) (void)r.callback();
    return pk;
  };
  req.path = r.wav("again.wav", 1.0, 0.5f);
  const float loud = peak();
  CHECK(loud > 0.1f);
  CHECK(peak() == doctest::Approx(loud));
  (void)r.wav("again.wav", 1.0, 0.05f);
  CHECK(peak() == doctest::Approx(0.1f * loud).epsilon(0.01));
}

TEST_CASE("preview service (TB.5): a tab switched away from while it plays is stopped for good: no cue source, no stream kept, not playing") {
  Rig r;
  PreviewService svc(r.link->samplePool(), r.link->engine().config().sampleRate, r.out.get());
  const std::string a = r.wav("a.wav", 1.0);
  svc.select(a);
  for (int i = 0; i < 1000 && !svc.loaded(a); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  views::PreviewRequest req;
  req.path = a;
  svc.play(req);
  (void)r.callback();
  REQUIRE(svc.playing());
  svc.stop();  // ProjectTab::park: no callback comes between these
  svc.setOutput(nullptr);
  CHECK_FALSE(svc.attached());
  CHECK_FALSE(svc.playing());
  svc.setOutput(r.out.get());  // shown again
  CHECK_FALSE(svc.playing());
  CHECK(r.callback() == 0.0f);
  svc.play(req);
  CHECK(r.callback() != 0.0f);
}

TEST_CASE("preview service: a cold start (no selection first) and the cue pair") {
  Rig r(4);
  PreviewService svc(r.link->samplePool(), r.link->engine().config().sampleRate, r.out.get());
  const std::string b = r.wav("b.wav", 2.0);
  views::PreviewRequest req;
  req.path = b;
  const auto t0 = std::chrono::steady_clock::now();
  svc.play(req);  // no UI poster: loads here, then plays
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  MESSAGE("cold WAV start (2 s stereo, load + start): " << ms << " ms");
  CHECK(svc.playing());
  CHECK(r.callback(0) > 0.1f);
  // Cue Out 3/4: the preview leaves 1/2 (the master) alone.
  r.out->setCuePair(1);
  CHECK(r.callback(0) == 0.0f);
  CHECK(r.callback(2) > 0.1f);
  svc.stop();
  (void)r.callback(2);
  (void)svc.playing();
}

// VZ.3: the displays' tone preview goes out of the output's monitor (cue) pair, at the device's buffer — never through
// the engine — RT-clean (Rig::callback counts allocations / locks), and fades out after the release.
TEST_CASE("tone service: a held tone sounds in the cue pair, not through the engine; the release fades it out") {
  Rig r(4);
  ToneService tone(*r.out);
  int owner = 0;
  CHECK(r.callback(0) == 0.0f);
  tone.hold(&owner, 440.0f, -12.0f, dsp::ToneWave::Sine);
  CHECK(r.out->tonePreview().sounding());
  float pk = 0.0f;
  for (int i = 0; i < 20; ++i) pk = std::max(pk, r.callback(0));
  CHECK(pk == doctest::Approx(std::pow(10.0f, -12.0f / 20.0f)).epsilon(0.02));
  // Cue Out 3/4: the tone moves to the monitor pair and the master (the engine's mix, what a render or a recording
  // hears) is silent: the tone never went through the engine.
  r.out->setCuePair(1);
  (void)r.callback(0);
  CHECK(r.callback(0) == 0.0f);
  CHECK(r.callback(2) > 0.1f);
  tone.release(&owner);
  for (int i = 0; i < 16; ++i) (void)r.callback(2);  // 30 ms = 1440 frames < 16 × 128
  CHECK(r.callback(2) == 0.0f);
  CHECK_FALSE(r.out->tonePreview().sounding());
}

// VZ.9 (L5): the monitor pair moved under a sounding tone crossfades: no step out of the old pair or into the new.
TEST_CASE("tone service: moving the cue pair under a sounding tone does not click") {
  Rig r(4);
  ToneService tone(*r.out);
  int owner = 0;
  tone.hold(&owner, 440.0f, -12.0f, dsp::ToneWave::Sine);
  for (int i = 0; i < 20; ++i) (void)r.callback(0);
  const float last0 = r.dev->null().output(0)[127];
  r.out->setCuePair(1);
  (void)r.callback(0);
  const float* a = r.dev->null().output(0);
  const float* b = r.dev->null().output(2);
  const float slope = static_cast<float>(2.0 * 3.14159265358979 * 440.0 / 48000.0) * std::pow(10.0f, -12.0f / 20.0f);
  float worstA = std::fabs(a[0] - last0), worstB = std::fabs(b[0]);
  for (uint32_t i = 1; i < 128; ++i) {
    worstA = std::max(worstA, std::fabs(a[i] - a[i - 1]));
    worstB = std::max(worstB, std::fabs(b[i] - b[i - 1]));
  }
  CHECK(worstA < 1.5f * slope + 0.25f / 64.0f);  // the tone's own slope and the fade's
  CHECK(worstB < 1.5f * slope + 0.25f / 64.0f);
  CHECK(std::fabs(a[127]) < 0.01f);  // out of the old pair by the block's end
  CHECK(r.callback(2) > 0.1f);
  CHECK(r.callback(0) == 0.0f);
  tone.release(&owner);
}

TEST_CASE("preview service: a cold WAV start within 30 ms" * doctest::test_suite("perf")) {
  Rig r;
  PreviewService svc(r.link->samplePool(), r.link->engine().config().sampleRate, r.out.get());
  double best = 1e9;
  for (int i = 0; i < 5; ++i) {
    const std::string p = r.wav(("cold" + std::to_string(i) + ".wav").c_str(), 3.0);
    views::PreviewRequest req;
    req.path = p;
    const auto t0 = std::chrono::steady_clock::now();
    svc.play(req);
    best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    svc.stop();
    (void)r.callback();
    (void)svc.playing();
  }
  MESSAGE("cold WAV start, best of 5: " << best << " ms");
  CHECK(best <= 30.0);
}

TEST_CASE("user settings: Cue Out and the browser's folders round-trip; the library's data stays out of %LOCALAPPDATA%") {
  const fs::path dir = fs::temp_directory_path() / "pq_settings_browser";
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir);
  const std::string path = (dir / "settings.json").string();
  views::AudioSettings s;
  s.outputChannels = 4;
  s.cueOutput = 1;
  REQUIRE(saveAudioSettings(path, s).ok());
  REQUIRE(saveLibraryFolders(path, {"C:\\Samples", "D:\\Kits"}).ok());
  auto loaded = loadAudioSettings(path);
  REQUIRE(loaded.ok());
  CHECK(loaded->settings.cueOutput == 1);
  CHECK(loadLibraryFolders(path) == std::vector<std::string>{"C:\\Samples", "D:\\Kits"});
  // VP.3: the plugin folders are their own section and keep the others.
  REQUIRE(savePluginFolders(path, {"D:\\VST3", "E:\\CLAP"}).ok());
  CHECK(loadPluginFolders(path) == std::vector<std::string>{"D:\\VST3", "E:\\CLAP"});
  CHECK(loadLibraryFolders(path) == std::vector<std::string>{"C:\\Samples", "D:\\Kits"});
  // Under $PQ_SETTINGS_DIR (how the exe is tested) the index and tags live there, and no User Library is made.
  const std::string d = dir.string();
  _putenv_s("PQ_SETTINGS_DIR", d.c_str());
  const std::string lib = libraryDataDir();
  CHECK(lib.find(d) == 0);
  CHECK(userLibraryDir().empty());
  _putenv_s("PQ_SETTINGS_DIR", "");
  fs::remove_all(dir, ec);
}

TEST_CASE("user settings: the User Library location round-trips next to the folders; $PQ_USER_LIBRARY wins over it") {
  const fs::path dir = fs::temp_directory_path() / "pq_settings_userlib";
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir);
  const std::string path = (dir / "settings.json").string();
  CHECK(loadUserLibrarySetting(path).empty());
  const std::string chosen = (dir / "Chosen Library").string(), env = (dir / "Env Library").string();
  REQUIRE(saveLibraryFolders(path, {"C:\\Samples"}).ok());
  REQUIRE(saveUserLibrarySetting(path, chosen).ok());
  REQUIRE(saveLibraryFolders(path, {"C:\\Samples", "D:\\Kits"}).ok());  // keeps the location
  CHECK(loadUserLibrarySetting(path) == chosen);
  CHECK(loadLibraryFolders(path) == std::vector<std::string>{"C:\\Samples", "D:\\Kits"});
  // Precedence: $PQ_USER_LIBRARY, then the setting (made when missing), then the default (none under $PQ_SETTINGS_DIR).
  _putenv_s("PQ_SETTINGS_DIR", dir.string().c_str());
  CHECK(userLibraryDir() == chosen);
  CHECK(fs::is_directory(chosen));
  _putenv_s("PQ_USER_LIBRARY", env.c_str());
  CHECK(userLibraryDir() == env);
  _putenv_s("PQ_USER_LIBRARY", "");
  REQUIRE(saveUserLibrarySetting(path, "").ok());
  CHECK(userLibraryDir().empty());
  _putenv_s("PQ_SETTINGS_DIR", "");
  fs::remove_all(dir, ec);
}

TEST_CASE("user settings: the Samples folder round-trips next to the User Library; $PQ_SAMPLES_DIR wins over it") {
  const fs::path dir = fs::temp_directory_path() / "pq_settings_samples";
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir);
  const std::string path = (dir / "settings.json").string();
  CHECK(loadSamplesFolderSetting(path).empty());
  const std::string chosen = (dir / "Chosen Samples").string(), env = (dir / "Env Samples").string();
  REQUIRE(saveUserLibrarySetting(path, "D:\\Library").ok());
  REQUIRE(saveSamplesFolderSetting(path, chosen).ok());
  REQUIRE(saveLibraryFolders(path, {"C:\\Kits"}).ok());  // keeps both
  CHECK(loadSamplesFolderSetting(path) == chosen);
  CHECK(loadUserLibrarySetting(path) == "D:\\Library");
  // Precedence: $PQ_SAMPLES_DIR, then the setting (made when missing), then "" (the default: <User Library>\Samples).
  _putenv_s("PQ_SETTINGS_DIR", dir.string().c_str());
  CHECK(samplesFolderDir() == chosen);
  CHECK(fs::is_directory(chosen));
  _putenv_s("PQ_SAMPLES_DIR", env.c_str());
  CHECK(samplesFolderDir() == env);
  _putenv_s("PQ_SAMPLES_DIR", "");
  REQUIRE(saveSamplesFolderSetting(path, "").ok());
  CHECK(samplesFolderDir().empty());
  _putenv_s("PQ_SETTINGS_DIR", "");
  fs::remove_all(dir, ec);
}
