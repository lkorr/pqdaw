// The preferences window, Audio tab (T3.18): pq/views/prefs/audio_prefs.h describes it.
#include "pq/views/prefs/audio_prefs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

#include "../common/paint.h"
#include "form.h"
#include "pq/document/commands.h"
#include "pq/ui/theme.h"
#include "pq/views/audio_clip/audio_clip_view.h"  // T6.8: kWarpModeNames
#include "pq/views/browser/library.h"
#include "pq/views/song_space.h"
#include "pq/views/macro/macro_preset.h"  // T8.1: the MIDI tab's macro preset chooser
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

namespace pq::views {

using namespace pq::ui;

const char* audioDriverTypeName(AudioDriverType t) noexcept {
  switch (t) {
    case AudioDriverType::Asio: return "ASIO";
    case AudioDriverType::WasapiShared: return "WASAPI (shared)";
    case AudioDriverType::WasapiExclusive: return "WASAPI (exclusive)";
  }
  return "?";
}

const char* audioDriverTypeKey(AudioDriverType t) noexcept {
  switch (t) {
    case AudioDriverType::Asio: return "asio";
    case AudioDriverType::WasapiShared: return "wasapi-shared";
    case AudioDriverType::WasapiExclusive: return "wasapi-exclusive";
  }
  return "?";
}

bool parseAudioDriverType(std::string_view key, AudioDriverType& out) noexcept {
  for (AudioDriverType t : {AudioDriverType::Asio, AudioDriverType::WasapiShared, AudioDriverType::WasapiExclusive})
    if (key == audioDriverTypeKey(t)) {
      out = t;
      return true;
    }
  return false;
}

FakeAudioPrefsPort FakeAudioPrefsPort::studio() {
  FakeAudioPrefsPort p;
  p.midi = {{"Launchkey MK2 49", true, true, true, 2.0f}, {"MIDIIN2 (Launchkey MK2 49)", true, false, true, 2.0f},
            {"Arturia KeyStep 37", false, true, false, 12.0f}};  // T6.4
  p.mts.available = true;  // VP.11: LibMTS installed, the master off
  Driver asio{AudioDriverType::Asio, {}, {}, {}};
  asio.outputs = {{"Focusrite USB ASIO", "Focusrite USB ASIO", 2, 2, false},
                  {"ASIO4ALL v2", "ASIO4ALL v2", 2, 2, false},
                  {"Voicemeeter Virtual ASIO", "Voicemeeter Virtual ASIO", 8, 8, false}};
  asio.caps.sampleRates = {44100, 48000, 88200, 96000, 176400, 192000};
  asio.caps.bufferSizes = {16, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024};
  asio.caps.maxInputChannels = 2;
  asio.caps.maxOutputChannels = 2;
  asio.caps.hasControlPanel = true;
  Driver shared{AudioDriverType::WasapiShared, {}, {}, {}};
  shared.outputs = {{"", "System default (Speakers (Focusrite USB Audio))", 0, 2, true},
                    {"{0.0.0.00000000}.{a}", "Speakers (Focusrite USB Audio)", 0, 2, true},
                    {"{0.0.0.00000000}.{b}", "Headphones (Realtek(R) Audio)", 0, 2, false}};
  shared.inputs = {{"", "No input", 0, 0, false}, {"{0.0.1.00000000}.{c}", "Analogue 1 + 2 (Focusrite USB Audio)", 2, 0, true}};
  shared.caps.sampleRates = {48000};
  shared.caps.bufferSizes = {128, 256, 480, 512, 1024};
  shared.caps.maxOutputChannels = 2;
  Driver exclusive = shared;
  exclusive.type = AudioDriverType::WasapiExclusive;
  exclusive.caps.sampleRates = {44100, 48000, 88200, 96000};
  exclusive.caps.bufferSizes = {144, 192, 288, 480, 960};
  p.drivers = {asio, shared, exclusive};
  p.current.driver = AudioDriverType::Asio;
  p.current.outputDevice = "Focusrite USB ASIO";
  p.current.outputName = "Focusrite USB ASIO";
  p.current.sampleRate = 48000;
  p.current.bufferFrames = 64;
  p.current.outputChannels = 2;
  p.running.state = AudioStatus::State::Running;
  p.running.deviceName = "Focusrite USB ASIO";
  p.running.sampleRate = 48000;
  p.running.bufferFrames = 64;
  p.running.inputChannels = 2;
  p.running.outputChannels = 2;
  p.running.inputLatencyMs = 1.646;
  p.running.outputLatencyMs = 3.938;
  p.running.revision = 1;
  p.load = 2.1;
  return p;
}

namespace {

using namespace form;  // kLabelWidth, kRowHeight, Divider, section, row (shared with the Export Audio window)
constexpr float kControlWidth = 320.0f;
constexpr uint32_t kCommonRates[] = {44100, 48000, 88200, 96000, 176400, 192000};
constexpr uint32_t kCommonBuffers[] = {32, 64, 128, 256, 512, 1024, 2048};

// The tab column at the left (Live's Preferences tabs: Audio, and Library with a context): a sunken strip with the
// selected tab highlighted.
class TabColumn : public Widget {
public:
  TabColumn() : Widget("tabs") {
    setLayout(LayoutKind::Column);
    setWidth(Length::fixed(96));
  }
  const Widget* selected = nullptr;
  void paint(PaintContext& ctx) override {
    const Theme* th = ctx.res.theme;
    if (!th) return;
    ctx.dl.addRectFilled(rect().toRect(), th->surface.sunken);
    const int32_t pad = ctx.scale.px(2.0f);
    const IRect sel = selected ? IRect{rect().x, selected->rect().y - pad, rect().w, selected->rect().h + 2 * pad}
                               : IRect{rect().x, rect().y, rect().w, ctx.scale.px(kRowHeight + 4.0f)};
    ctx.dl.addRectFilled(sel.toRect(), th->surface.highlight);
  }
};

// A tab's name in the tab column: a click shows its page.
class TabLabel : public Label {
public:
  TabLabel(std::string name, std::string text)
      : Label(std::move(name), std::move(text), FontRoleId::BodyStrong, TextTone::Primary) {
    setHeight(Length::fixed(kRowHeight));
    setCursor(Cursor::Pointer);
  }
  std::function<void()> onSelect;
  bool onPointer(const PointerEvent& e) override {
    if (e.type != PointerType::Down || e.button != PointerButton::Left) return false;
    if (onSelect) onSelect();
    return true;
  }
};

// The Library tab's Places list: the browser's added folders, one per row; a click selects one (for Remove).
class FolderList : public Control {
public:
  static constexpr float kRow = 20.0f;
  static constexpr int32_t kRows = 9;
  explicit FolderList(Library& lib) : Control("places"), lib_(lib) {
    setHeight(Length::fixed(kRow * kRows + 2.0f));
    setInfo("Places", "Folders the browser shows under Places and indexes (samples, presets, clips). Select one to "
                      "remove it; the files stay where they are.");
  }
  int32_t selected = -1;
  std::function<void()> onSelect;

  void paint(PaintContext& ctx) override {
    const Theme* th = ctx.res.theme;
    const ThemeFonts* f = ctx.res.uiFonts;
    if (!th) return;
    paint::box(ctx.dl, rect(), 0.0f, th->surface.sunken, th->surface.divider);
    if (!f) return;
    const int32_t pad = ctx.scale.px(6.0f);
    const auto& folders = lib_.folders();
    if (folders.empty()) {
      paint::text(ctx, f->small, rowRect(0, ctx.scale.factor),
                  "No folders yet: Add Folder\xE2\x80\xA6, or drop a folder on the browser.", th->text.disabled,
                  TextAlign::Left, pad, pad);
      return;
    }
    for (size_t i = 0; i < folders.size(); ++i) {
      const IRect r = rowRect(i, ctx.scale.factor);
      if (r.bottom() > rect().bottom()) break;
      const bool sel = static_cast<int32_t>(i) == selected;
      if (sel) ctx.dl.addRectFilled(r.toRect(), th->selection.fill);
      paint::text(ctx, f->small, r, folders[i], sel ? th->selection.text : th->text.primary, TextAlign::Left, pad, pad);
    }
  }
  bool onPointer(const PointerEvent& e) override {
    if (e.type != PointerType::Down) return false;
    const float s = tree() ? tree()->scale() : 1.0f;
    const auto row = static_cast<int32_t>(std::floor((e.pos.y - static_cast<float>(rect().y) - 1.0f) / (kRow * s)));
    selected = row >= 0 && static_cast<size_t>(row) < lib_.folders().size() ? row : -1;
    markDirty();
    if (onSelect) onSelect();
    return true;
  }

private:
  IRect rowRect(size_t i, float scale) const noexcept {
    const auto h = static_cast<int32_t>(std::lround(kRow * scale));
    return {rect().x + 1, rect().y + 1 + static_cast<int32_t>(i) * h, rect().w - 2, h};
  }
  Library& lib_;
};

std::string fmtMs(double ms) {
  char b[32];
  std::snprintf(b, sizeof b, "%.2f ms", ms);
  return b;
}

// After a driver or device change: keep the rate and buffer size when the new device can do them, else take the
// nearest it can (48 kHz preferred; the next larger buffer).
void fitToCaps(AudioPrefsPort& port, AudioSettings& s) {
  AudioDeviceCaps c = port.capabilities(s);
  std::sort(c.sampleRates.begin(), c.sampleRates.end());
  std::sort(c.bufferSizes.begin(), c.bufferSizes.end());
  if (!c.sampleRates.empty() && !std::binary_search(c.sampleRates.begin(), c.sampleRates.end(), s.sampleRate))
    s.sampleRate = std::binary_search(c.sampleRates.begin(), c.sampleRates.end(), 48000u) ? 48000u : c.sampleRates.front();
  if (!c.bufferSizes.empty() && !std::binary_search(c.bufferSizes.begin(), c.bufferSizes.end(), s.bufferFrames)) {
    const auto up = std::lower_bound(c.bufferSizes.begin(), c.bufferSizes.end(), s.bufferFrames);
    s.bufferFrames = up != c.bufferSizes.end() ? *up : c.bufferSizes.back();
  }
  if (c.maxOutputChannels > 0) s.outputChannels = std::min(s.outputChannels, std::max(c.maxOutputChannels, 1u));
}

int32_t indexOf(const std::vector<uint32_t>& v, uint32_t x) {
  const auto it = std::find(v.begin(), v.end(), x);
  return it == v.end() ? 0 : static_cast<int32_t>(it - v.begin());
}

}  // namespace

PreferencesWindow::PreferencesWindow(AudioPrefsPort& port, ViewContext* ctx)
    : FloatingWindow("preferences", "Preferences", kWidth, kHeight), port_(port), ctx_(ctx) {
  shown_ = port_.settings();

  closeButton().setInfo("Close", "Closes the preferences (Esc). Settings apply as soon as they are chosen.");

  auto& body = add<Widget>("body");
  body_ = &body;
  body.setLayout(LayoutKind::Row);
  body.setGap(12);
  auto& tabs = body.add<TabColumn>();
  tabs_ = &tabs;
  tabs.setPadding({8, 4, 4, 4});
  tabs.setGap(4);
  auto& audioTab = tabs.add<TabLabel>("audio", "Audio");
  audioTab_ = &audioTab;
  audioTab.setInfo("Audio", "Audio device, sample rate, buffer size, latency and the test tone.");
  audioTab.onSelect = [this] { showTab(Tab::Audio); };
  if (ctx_) {
    auto& libTab = tabs.add<TabLabel>("library", "Library");
    libraryTab_ = &libTab;
    libTab.setInfo("Library", "Where the User Library is, and the folders the browser shows under Places.");
    libTab.onSelect = [this] { showTab(Tab::Library); };
  }
  {  // T6.4
    auto& midiTab = tabs.add<TabLabel>("midi", "MIDI");
    midiTab_ = &midiTab;
    midiTab.setInfo("MIDI", "MIDI input ports: which ones play into the tracks, and their pitch-bend range.");
    midiTab.onSelect = [this] { showTab(Tab::Midi); };
  }
  if (ctx_) {  // T6.8
    auto& warpTab = tabs.add<TabLabel>("warp", "Warp");
    warpTab_ = &warpTab;
    warpTab.setInfo("Warp", "Auto-warp of long samples, and the warp mode a clip gets when it is warped.");
    warpTab.onSelect = [this] { showTab(Tab::Warp); };
    auto& recTab = tabs.add<TabLabel>("record", "Record");  // T6.7b
    recordTab_ = &recTab;
    recTab.setInfo("Record", "The record latency offset: moves recorded audio to line up with what was played.");
    recTab.onSelect = [this] { showTab(Tab::Record); };
    auto& dispTab = tabs.add<TabLabel>("display", "Display");  // OP.2
    displayTab_ = &dispTab;
    dispTab.setInfo("Display", "How often meters and visualisers are redrawn.");
    dispTab.onSelect = [this] { showTab(Tab::Display); };
    if (ctx_->pluginScanPort()) {  // VP.7
      auto& plugTab = tabs.add<TabLabel>("plugins", "Plugins");
      pluginsTab_ = &plugTab;
      plugTab.setInfo("Plugins", "The VST3 / CLAP folders scanned, Rescan, the files that failed, and which plugin "
                                 "editors always open in a window.");
      plugTab.onSelect = [this] { showTab(Tab::Plugins); };
    }
    auto& projTab = tabs.add<TabLabel>("project", "Project");  // OS.1
    projectTab_ = &projTab;
    projTab.setInfo("Project", "Settings saved with the open song (undoable): how feedback loops through "
                               "oversampled modules run.");
    projTab.onSelect = [this] { showTab(Tab::Project); };
  }
  tabs.selected = &audioTab;

  auto& page = body.add<Widget>("audio");
  audioPage_ = &page;
  page.setLayout(LayoutKind::Column);
  page.setGap(5);

  section(page, "device-section", "Audio Device");
  {
    auto& r = row(page, "driver", "Driver Type");
    driver_ = &r.add<Dropdown>("chooser", std::vector<std::string>{}, 0);
    driver_->setWidth(Length::fixed(kControlWidth));
    driver_->setInfo("Driver Type", "ASIO talks to the interface's own driver (lowest latency). WASAPI shared mixes "
                                    "with other programs; WASAPI exclusive takes the device for itself.");
    driver_->onChange = [this](int32_t i) {
      if (i < 0 || static_cast<size_t>(i) >= drivers_.size()) return;
      AudioSettings s = shown_;
      if (s.driver == drivers_[static_cast<size_t>(i)]) return;
      s.driver = drivers_[static_cast<size_t>(i)];
      // Another driver type has other devices: start from its default (the first entry).
      const auto outs = port_.outputDevices(s.driver);
      s.outputDevice = outs.empty() ? std::string() : outs.front().id;
      s.outputName = outs.empty() ? std::string() : outs.front().name;
      s.inputDevice.clear();
      s.inputName.clear();
      fitToCaps(port_, s);
      choose(std::move(s));
    };
  }
  {
    auto& r = row(page, "output", "Audio Output Device", &outputLabel_);
    outputRow_ = &r;
    output_ = &r.add<Dropdown>("chooser", std::vector<std::string>{}, 0);
    output_->setWidth(Length::fixed(kControlWidth));
    output_->setInfo("Audio Device", "The device the master plays on (ASIO: the driver, for input and output).");
    output_->onChange = [this](int32_t i) {
      if (i < 0 || static_cast<size_t>(i) >= outputs_.size()) return;
      AudioSettings s = shown_;
      s.outputDevice = outputs_[static_cast<size_t>(i)].id;
      s.outputName = outputs_[static_cast<size_t>(i)].name;
      fitToCaps(port_, s);
      choose(std::move(s));
    };
  }
  {
    auto& r = row(page, "input", "Audio Input Device");
    inputRow_ = &r;
    input_ = &r.add<Dropdown>("chooser", std::vector<std::string>{}, 0);
    input_->setWidth(Length::fixed(kControlWidth));
    input_->setInfo("Audio Input Device", "The device the tracks' inputs read from (WASAPI shared capture, aligned "
                                          "with the output). The stream opens the inputs the tracks use.");
    input_->onChange = [this](int32_t i) {
      if (i < 0 || static_cast<size_t>(i) >= inputs_.size()) return;
      AudioSettings s = shown_;
      s.inputDevice = inputs_[static_cast<size_t>(i)].id;
      s.inputName = inputs_[static_cast<size_t>(i)].name;
      choose(std::move(s));
    };
  }
  {
    auto& r = row(page, "hardware", "Hardware Setup");
    panelRow_ = &r;
    panel_ = &r.add<Button>("button", "Hardware Setup");
    panel_->setWidth(Length::fixed(140));
    panel_->setInfo("Hardware Setup", "Opens the ASIO driver's control panel (its buffer size, clock source, routing).");
    panel_->onClick = [this] { (void)port_.openControlPanel(); };
  }
  {
    // T6.7b: no input count: the stream opens the inputs the tracks use (AudioPrefsPort's implementation).
    auto& r = row(page, "channels", "Output Channels");
    outChannels_ = &r.add<Dropdown>("outputs", std::vector<std::string>{}, 0);
    outChannels_->setWidth(Length::fixed(156));
    outChannels_->setInfo("Output Channels", "How many of the device's outputs the stream opens. The master plays on "
                                             "outputs 1/2; the others get silence.");
    outChannels_->onChange = [this](int32_t i) {
      if (i < 0 || static_cast<size_t>(i) >= outCounts_.size()) return;
      AudioSettings s = shown_;
      s.outputChannels = outCounts_[static_cast<size_t>(i)];
      choose(std::move(s));
    };
  }
  {
    auto& r = row(page, "cue", "Cue Out");
    cue_ = &r.add<Dropdown>("chooser", std::vector<std::string>{}, 0);
    cue_->setWidth(Length::fixed(156));
    cue_->setInfo("Cue Out", "Where the browser's preview plays: with the master on outputs 1/2, or on another output "
                             "pair (headphones on a second pair: open enough Output Channels first).");
    cue_->onChange = [this](int32_t i) {
      if (i < 0) return;
      AudioSettings s = shown_;
      s.cueOutput = static_cast<uint32_t>(i);
      choose(std::move(s));
    };
  }
  {  // DO.1
    auto& r = row(page, "copy", "Stream Copy");
    copyRow_ = &r;
    copy_ = &r.add<Dropdown>("chooser", std::vector<std::string>{}, 0);
    copy_->setWidth(Length::fixed(kControlWidth));
    copy_->setInfo("Stream Copy", "Plays the master a second time on a Windows output, so that Discord or OBS hear it when "
                                  "they share this window. Choose an output you do not listen to. Your own sound keeps "
                                  "its latency.");
    copy_->onChange = [this](int32_t i) {
      if (i < 0 || static_cast<size_t>(i) >= copies_.size()) return;
      AudioSettings s = shown_;
      s.streamCopy = copies_[static_cast<size_t>(i)].id;
      s.streamCopyName = s.streamCopy.empty() ? std::string() : copies_[static_cast<size_t>(i)].name;
      choose(std::move(s));
    };
  }

  section(page, "rate-section", "Sample Rate");
  {
    auto& r = row(page, "rate", "In/Out Sample Rate");
    rate_ = &r.add<Dropdown>("chooser", std::vector<std::string>{}, 0);
    rate_->setWidth(Length::fixed(156));
    rate_->setInfo("Sample Rate", "The rate the device and the engine run at. Changing it recompiles the project for "
                                  "the new rate (a short pause; playback resumes where it was).");
    rate_->onChange = [this](int32_t i) {
      if (i < 0 || static_cast<size_t>(i) >= rates_.size()) return;
      AudioSettings s = shown_;
      s.sampleRate = rates_[static_cast<size_t>(i)];
      choose(std::move(s));
    };
  }

  section(page, "latency-section", "Latency");
  {
    auto& r = row(page, "buffer", "Buffer Size");
    buffer_ = &r.add<Dropdown>("chooser", std::vector<std::string>{}, 0);
    buffer_->setWidth(Length::fixed(156));
    buffer_->setInfo("Buffer Size", "Frames per device callback: smaller = lower latency, more CPU and a higher risk "
                                    "of dropouts.");
    buffer_->onChange = [this](int32_t i) {
      if (i < 0 || static_cast<size_t>(i) >= buffers_.size()) return;
      AudioSettings s = shown_;
      s.bufferFrames = buffers_[static_cast<size_t>(i)];
      choose(std::move(s));
    };
  }
  {  // MT.1
    auto& r = row(page, "threads", "Audio Threads");
    threads_ = &r.add<Dropdown>("chooser", std::vector<std::string>{}, 0);
    threads_->setWidth(Length::fixed(156));
    threads_->setInfo("Audio Threads", "How many cores the engine's audio may use: tracks that do not feed each other "
                                       "play on different cores. Auto: up to 4, keeping two cores for the window "
                                       "and the compiler. Takes effect when the device restarts (choosing it "
                                       "restarts it).");
    threads_->onChange = [this](int32_t i) {
      if (i < 0) return;
      AudioSettings s = shown_;
      s.audioThreads = static_cast<uint32_t>(i);  // 0: Auto, k: k threads
      choose(std::move(s));
    };
  }
  {
    auto& r = row(page, "latency", "Input / Output / Overall");
    latency_ = &r.add<Label>("value", "", FontRoleId::Small, TextTone::Primary);
    latency_->setInfo("Latency", "As the driver reports it, plus the engine's block FIFO when the buffer size is not a "
                                 "multiple of the engine block.");
  }

  section(page, "test-section", "Test");
  {
    auto& r = row(page, "tone", "Test Tone");
    tone_ = &r.add<Toggle>("toggle", "On", ToggleStyle::Accent, port_.testTone());
    tone_->setOffText("Off");
    tone_->setWidth(Length::fixed(40));
    tone_->setInfo("Test Tone", "Plays a sine on outputs 1/2 (at the volume and frequency to the right).");
    tone_->onToggle = [this](bool) { sendTone(); };
    ValueSpec vs;
    vs.min = -60.0;
    vs.max = -12.0;
    vs.def = -36.0;
    vs.step = 1.0;
    vs.decimals = 0;
    vs.unit = "dB";
    toneDb_ = &r.add<DragBox>("volume", vs);
    toneDb_->setWidth(Length::fixed(72));
    toneDb_->setValue(-36.0);
    toneDb_->setInfo("Tone Volume", "The test tone's level in dBFS (−60 … −12).");
    toneDb_->onChange = [this](double) { sendTone(); };
    ValueSpec fs;
    fs.min = 20.0;
    fs.max = 20000.0;
    fs.def = 440.0;
    fs.step = 1.0;
    fs.decimals = 0;
    fs.unit = "Hz";
    fs.dragPixels = 600.0;
    toneHz_ = &r.add<DragBox>("frequency", fs);
    toneHz_->setWidth(Length::fixed(84));
    toneHz_->setValue(440.0);
    toneHz_->setInfo("Tone Frequency", "The test tone's frequency (20 Hz … 20 kHz).");
    toneHz_->onChange = [this](double) { sendTone(); };
  }
  {
    auto& r = row(page, "cpu", "CPU Usage");
    cpu_ = &r.add<Label>("value", "", FontRoleId::Small, TextTone::Primary);
    cpu_->setInfo("CPU Usage", "Time spent in the audio callback per buffer period, averaged over the last half "
                               "second. 0 while the stream is stopped (an idle DAW runs no audio).");
  }
  // AF.3
  section(page, "flatten-section", "CPU");
  {
    auto& r = row(page, "flatten", "Flatten Heavy Tracks");
    flatten_ = &r.add<Toggle>("toggle", "On");
    flatten_->setOffText("Off");
    flatten_->setWidth(Length::fixed(84));
    flatten_->setInfo("Flatten Heavy Tracks", "A track that needs much CPU and that you leave alone is recorded in the background "
                                              "and plays that recording instead, which costs almost nothing. It sounds the same. "
                                              "Select the track or change anything on it and it plays live again. Nothing in the "
                                              "song changes. Tracks with plugins, or with sounds that are different every time, "
                                              "always play live.");
    flatten_->onToggle = [this](bool) { sendFlatten(); };
  }
  {
    auto& r = row(page, "flatten-from", "Heavy Means");
    auto percent = [&](const char* name, const char* words, float lo, float hi, float def, float step, float width) {
      ValueSpec vs;
      vs.min = lo;
      vs.max = hi;
      vs.def = def;
      vs.step = step;
      vs.unit = "%";
      DragBox& b = r.add<DragBox>(name, vs);
      b.setWidth(Length::fixed(width));
      b.formatter = [words = std::string(words)](double v) {
        char t[48];
        std::snprintf(t, sizeof t, "%s %g %%", words.c_str(), v);
        return std::string(t);
      };
      b.setSpec(vs);  // (the text anew)
      b.onGestureEnd = [this] { sendFlatten(); };
      return &b;
    };
    flattenTrack_ = percent("track", "one track:", FlattenPrefs::kTrackMin, FlattenPrefs::kTrackMax, 0.3f, 0.1f, 122.0f);
    flattenTrack_->setInfo("One Track", "A track that needs at least this much CPU is recorded once it has played for half a "
                                        "minute without a change. When there is more to record it takes longer, and a long "
                                        "recording needs memory, so it is made only for a track that needs more CPU. A muted "
                                        "track is recorded after three seconds, from half of this CPU on.");
    flattenProject_ = percent("project", "whole song:", FlattenPrefs::kProjectMin, FlattenPrefs::kProjectMax, 40.0f, 5.0f, 122.0f);
    flattenProject_->setInfo("Whole Song", "When the CPU meter would go over this, the heaviest tracks play their recordings after 15 "
                                           "seconds without a change, one after the other, until there is room again.");
  }
  {
    auto& r = row(page, "flatten-disk", "Disk Space");
    ValueSpec vs;
    vs.min = FlattenPrefs::kDiskMin;
    vs.max = FlattenPrefs::kDiskMax;
    vs.def = 2.0;
    vs.step = 0.5;
    vs.unit = "GB";
    vs.dragPixels = 600.0;
    flattenDisk_ = &r.add<DragBox>("limit", vs);
    flattenDisk_->setWidth(Length::fixed(122));
    flattenDisk_->formatter = [](double v) {
      char t[32];
      std::snprintf(t, sizeof t, "at most %g GB", v);
      return std::string(t);
    };
    flattenDisk_->setSpec(vs);
    flattenDisk_->setInfo("Disk Space", "The most these recordings may take on your disk, for all songs together. The ones not used "
                                        "for longest are deleted first. When the disk has less than 5 GB left, no new ones are made.");
    flattenDisk_->onGestureEnd = [this] { sendFlatten(); };
    flattenUsed_ = &r.add<Label>("used", "", FontRoleId::Small, TextTone::Primary);
    flattenUsed_->setWidth(Length::fixed(84));
    flattenClear_ = &r.add<Button>("clear", "Clear");
    flattenClear_->setWidth(Length::fixed(56));
    flattenClear_->setInfo("Clear", "Deletes these recordings. Tracks that play one go live first. Songs and the tracks you froze "
                                    "yourself are not touched.");
    flattenClear_->onClick = [this] {
      port_.clearFlattened();
      updateFlatten();
    };
  }
  updateFlatten();
  auto& spacer = page.add<Widget>("spacer");
  spacer.setHeight(Length::flex());
  {
    auto& r = page.add<Widget>("status");
    r.setLayout(LayoutKind::Row);
    r.setHeight(Length::fixed(kRowHeight));
    statusLabel_ = &r.add<Label>("value", "", FontRoleId::Small, TextTone::Secondary);
  }

  if (ctx_) buildLibraryTab(body);
  buildMidiTab(body);  // T6.4
  if (ctx_) buildWarpTab(body);  // T6.8
  if (ctx_) buildRecordTab(body);  // T6.7b
  if (ctx_) buildDisplayTab(body);  // OP.2
  if (ctx_ && ctx_->pluginScanPort()) buildPluginsTab(body);  // VP.7
  if (ctx_) buildProjectTab(body);  // OS.1

  port_.setListener(this, [alive = alive_, this] {
    if (*alive) refresh();
  });
  refresh();
}

void PreferencesWindow::buildLibraryTab(Widget& body) {
  Library& lib = ctx_->library();
  auto& page = body.add<Widget>("library");
  libraryPage_ = &page;
  page.setLayout(LayoutKind::Column);
  page.setGap(5);
  page.setVisible(false);

  section(page, "user-library-section", "User Library");
  {
    auto& r = page.add<Widget>("location");
    r.setLayout(LayoutKind::Row);
    r.setHeight(Length::fixed(kRowHeight));
    userLibrary_ = &r.add<Label>("path", "", FontRoleId::Small, TextTone::Primary);
    userLibrary_->setInfo("User Library", "Where presets, racks, user devices, tunings and clips you save go. The "
                                          "browser shows it as the first of its Places.");
  }
  {
    auto& r = page.add<Widget>("browse-row");
    r.setLayout(LayoutKind::Row);
    r.setHeight(Length::fixed(kRowHeight));
    r.setGap(8);
    browse_ = &r.add<Button>("browse", "Browse\xE2\x80\xA6");
    browse_->setWidth(Length::fixed(88));
    browse_->setInfo("Browse", "Chooses another folder as the User Library. It applies at once: the browser indexes "
                               "it and later saves go there. Files in the old one stay where they are.");
    browse_->onClick = [this] {
      if (FileDialogs* d = ctx_->fileDialogs())
        d->chooseFolder([&l = ctx_->library()](std::string folder) {
          if (!folder.empty()) (void)l.changeUserLibrary(folder);
        });
    };
    r.add<Label>("note", "Saved presets, racks, devices, tunings and clips go here.", FontRoleId::Small,
                 TextTone::Secondary);
  }

  section(page, "samples-section", "Samples Folder");  // T5.x-samples-folder
  {
    auto& r = page.add<Widget>("samples-location");
    r.setLayout(LayoutKind::Row);
    r.setHeight(Length::fixed(kRowHeight));
    samplesFolder_ = &r.add<Label>("path", "", FontRoleId::Small, TextTone::Primary);
    samplesFolder_->setInfo("Samples Folder", "Where new sample files go: clips Alt-dropped on the browser and rendered "
                                              "to WAV, and the samples of clips saved to the User Library. The browser "
                                              "shows it under Places (inside the User Library: there).");
  }
  {
    auto& r = page.add<Widget>("samples-browse-row");
    r.setLayout(LayoutKind::Row);
    r.setHeight(Length::fixed(kRowHeight));
    r.setGap(8);
    browseSamples_ = &r.add<Button>("browse", "Browse\xE2\x80\xA6");
    browseSamples_->setWidth(Length::fixed(88));
    browseSamples_->setInfo("Browse", "Chooses another folder for new samples. It applies at once (the browser indexes "
                                      "it); files already saved stay where they are.");
    browseSamples_->onClick = [this] {
      if (FileDialogs* d = ctx_->fileDialogs())
        d->chooseFolder([&l = ctx_->library()](std::string folder) {
          if (!folder.empty()) (void)l.changeSamplesFolder(folder);
        });
    };
    r.add<Label>("note", "Rendered clips and the samples of saved clips go here.", FontRoleId::Small,
                 TextTone::Secondary);
  }

  if (ctx_->songSpace() != nullptr) {  // SS.1
    section(page, "songs-section", "Songs Folder");
    auto& r = page.add<Widget>("songs-row");
    r.setLayout(LayoutKind::Row);
    r.setHeight(Length::fixed(kRowHeight));
    r.setGap(8);
    browseSongs_ = &r.add<Button>("browse", "Browse\xE2\x80\xA6");
    browseSongs_->setWidth(Length::fixed(88));
    browseSongs_->setInfo("Songs Folder", "Its songs lie as islands around the open one in the circuit (Islands): Q past the Master. It is only read: no "
                                          "file in it is moved or changed.");
    browseSongs_->onClick = [this] {
      if (FileDialogs* d = ctx_->fileDialogs())
        d->chooseFolder([this, alive = std::weak_ptr<bool>(alive_)](std::string folder) {
          if (folder.empty() || alive.expired()) return;
          ctx_->songSpace()->setFolder(std::move(folder));
          updateLibrary();
        });
    };
    songsFolder_ = &r.add<Label>("path", "", FontRoleId::Small, TextTone::Primary);
  }

  section(page, "places-section", "Places");
  {
    auto& list = page.add<FolderList>(lib);
    folderList_ = &list;
    list.onSelect = [this] { updateLibrary(); };
  }
  {
    auto& r = page.add<Widget>("places-buttons");
    r.setLayout(LayoutKind::Row);
    r.setHeight(Length::fixed(kRowHeight));
    r.setGap(8);
    addFolder_ = &r.add<Button>("add", "Add Folder\xE2\x80\xA6");
    addFolder_->setWidth(Length::fixed(104));
    addFolder_->setInfo("Add Folder", "Adds a folder to the browser's Places (sample libraries, other drives). Dropping "
                                      "a folder on the browser does the same.");
    addFolder_->onClick = [this] {
      if (FileDialogs* d = ctx_->fileDialogs())
        d->chooseFolder([c = ctx_](std::string folder) {
          if (!folder.empty() && !c->library().addPlace(folder)) c->setStatus("That folder is already one of the Places.");
        });
    };
    removeFolder_ = &r.add<Button>("remove", "Remove");
    removeFolder_->setWidth(Length::fixed(72));
    removeFolder_->setInfo("Remove", "Removes the selected folder from Places (its files stay on disk).");
    removeFolder_->onClick = [this] {
      const int32_t sel = selectedFolder();
      Library& l = ctx_->library();
      if (sel < 0 || static_cast<size_t>(sel) >= l.folders().size()) return;
      const std::string root = l.folders()[static_cast<size_t>(sel)];
      (void)l.removePlace(root);
    };
  }

  librarySub_ = ctx_->observe([this](uint32_t bits) {
    if (bits & view_change::kLibrary) updateLibrary();
  });
  updateLibrary();
}

void PreferencesWindow::updateLibrary() {
  if (!ctx_ || !folderList_) return;
  const Library& lib = ctx_->library();
  const std::string path = lib.userLibrary().empty() ? std::string("No User Library") : lib.userLibrary();
  if (userLibrary_->text() != path) userLibrary_->setText(path);
  const std::string samples = lib.samplesFolder().empty() ? std::string("No Samples Folder") : lib.samplesFolder();
  if (samplesFolder_->text() != samples) samplesFolder_->setText(samples);
  if (songsFolder_ != nullptr) {
    const std::string& set = ctx_->songSpace()->folder();
    const std::string songs = set.empty() ? std::string("No Songs Folder") : set;
    if (songsFolder_->text() != songs) songsFolder_->setText(songs);
  }
  auto* list = static_cast<FolderList*>(folderList_);
  if (list->selected >= static_cast<int32_t>(lib.folders().size())) list->selected = -1;
  removeFolder_->setEnabled(list->selected >= 0);
  list->markDirty();
}

void PreferencesWindow::showTab(Tab t) {
  if (t == Tab::Library && !libraryPage_) return;
  if (t == Tab::Warp && !warpPage_) return;
  if (t == Tab::Record && !recordPage_) return;
  if (t == Tab::Display && !displayPage_) return;
  if (t == Tab::Plugins && !pluginsPage_) return;
  if (t == Tab::Project && !projectPage_) return;
  tab_ = t;
  audioPage_->setVisible(t == Tab::Audio);
  if (libraryPage_) libraryPage_->setVisible(t == Tab::Library);
  midiPage_->setVisible(t == Tab::Midi);
  if (warpPage_) warpPage_->setVisible(t == Tab::Warp);
  if (recordPage_) recordPage_->setVisible(t == Tab::Record);
  if (displayPage_) displayPage_->setVisible(t == Tab::Display);
  if (pluginsPage_) pluginsPage_->setVisible(t == Tab::Plugins);
  if (projectPage_) projectPage_->setVisible(t == Tab::Project);
  if (t == Tab::Project) updateProject();
  if (t == Tab::Plugins) updatePlugins(true);
  if (t == Tab::Display) updateDisplay();
  if (t == Tab::Midi) updateMidi();
  auto* tabs = static_cast<TabColumn*>(tabs_);
  tabs->selected = t == Tab::Audio     ? static_cast<const Widget*>(audioTab_)
                   : t == Tab::Library ? static_cast<const Widget*>(libraryTab_)
                   : t == Tab::Warp    ? static_cast<const Widget*>(warpTab_)
                   : t == Tab::Record  ? static_cast<const Widget*>(recordTab_)
                   : t == Tab::Display ? static_cast<const Widget*>(displayTab_)
                   : t == Tab::Plugins ? static_cast<const Widget*>(pluginsTab_)
                   : t == Tab::Project ? static_cast<const Widget*>(projectTab_)
                                       : static_cast<const Widget*>(midiTab_);
  tabs->markDirty();
}

// ---- T6.8: the Warp tab ----------------------------------------------------------------------------------------------
// ViewPrefs::autoWarpLongSamples and ::defaultWarpMode (the app keeps them in the settings file).

void PreferencesWindow::buildWarpTab(Widget& body) {
  auto& page = body.add<Widget>("warp");
  warpPage_ = &page;
  page.setLayout(LayoutKind::Column);
  page.setGap(5);
  page.setVisible(false);
  section(page, "warp-section", "Warping");
  {
    auto& r = row(page, "auto-warp", "Auto-Warp Long Samples");
    autoWarp_ = &r.add<Toggle>("toggle", "On");
    autoWarp_->setOffText("Off");
    autoWarp_->setWidth(Length::fixed(84));
    autoWarp_->setInfo("Auto-Warp Long Samples", "A dropped sample longer than 8 s is warped to the song tempo when its tempo "
                                                 "is known: from its tempo tag or file name, else detected (when the "
                                                 "detection is confident). Off: new clips keep their own speed.");
    autoWarp_->onToggle = [this](bool on) {
      ViewPrefs p = ctx_->viewPrefs();
      p.autoWarpLongSamples = on;
      ctx_->setViewPrefs(p);
    };
  }
  {
    auto& r = row(page, "default-warp", "Default Warp Mode");
    std::vector<std::string> modes;
    for (uint8_t w = 1; w <= static_cast<uint8_t>(doc::kLastAudioWarp); ++w) modes.push_back(kWarpModeNames[w]);
    defaultWarp_ = &r.add<Dropdown>("chooser", std::move(modes), 1);
    defaultWarp_->setWidth(Length::fixed(140));
    defaultWarp_->setInfo("Default Warp Mode", "The mode auto-warp and Warp as Loop give a clip that was not warped.");
    defaultWarp_->onChange = [this](int32_t i) {
      ViewPrefs p = ctx_->viewPrefs();
      p.defaultWarpMode = static_cast<doc::AudioWarp>(std::clamp<int32_t>(i + 1, 1, static_cast<int32_t>(doc::kLastAudioWarp)));
      ctx_->setViewPrefs(p);
    };
  }
  updateWarp();
}

void PreferencesWindow::updateWarp() {
  if (!ctx_ || !autoWarp_) return;
  const ViewPrefs& p = ctx_->viewPrefs();
  autoWarp_->setOn(p.autoWarpLongSamples);
  defaultWarp_->setIndex(std::max(0, static_cast<int32_t>(p.defaultWarpMode) - 1));
}

// ---- T6.7b: the Record tab ------------------------------------------------------------------------------------------
// ViewPrefs::recordOffsetMs (the app hands it to the playback link and keeps it in the settings file).

void PreferencesWindow::buildRecordTab(Widget& body) {
  auto& page = body.add<Widget>("record");
  recordPage_ = &page;
  page.setLayout(LayoutKind::Column);
  page.setGap(5);
  page.setVisible(false);
  section(page, "record-section", "Recording");
  auto& r = row(page, "record-offset", "Record Latency Offset");
  ValueSpec vs;
  vs.min = -ViewPrefs::kMaxRecordOffsetMs;
  vs.max = ViewPrefs::kMaxRecordOffsetMs;
  vs.def = 0.0;
  vs.step = 0.01;
  vs.keyStep = 0.1;
  vs.decimals = 2;
  vs.unit = "ms";
  vs.dragPixels = 2000.0;
  recordOffset_ = &r.add<DragBox>("offset", vs);
  recordOffset_->setWidth(Length::fixed(96));
  recordOffset_->setInfo("Record Latency Offset",
                         "Added to the latency the driver reports when recorded audio is placed (−100 … "
                         "100 ms). Positive moves recordings earlier, negative later. Measure it by recording a click "
                         "played out and back in.");
  recordOffset_->onChange = [this](double v) {
    ViewPrefs p = ctx_->viewPrefs();
    p.recordOffsetMs = static_cast<float>(v);
    ctx_->setViewPrefs(p);
  };
  section(page, "saving-section", "Saving");  // AS.1
  {
    auto& a = row(page, "autosave", "Autosave");
    autosave_ = &a.add<Toggle>("toggle", "On");
    autosave_->setOffText("Off");
    autosave_->setWidth(Length::fixed(84));
    autosave_->setInfo("Autosave", "Keeps a copy of the edited song in pqdaw's own folder (never in the project) 10 s "
                                   "after the last change, at least once a minute while editing, for recovery if pqdaw "
                                   "does not close properly. Saving removes it.");
    autosave_->onToggle = [this](bool on) {
      ViewPrefs p = ctx_->viewPrefs();
      p.autosave = on;
      ctx_->setViewPrefs(p);
    };
  }
  updateRecord();
}

void PreferencesWindow::updateRecord() {
  if (!ctx_ || !recordOffset_) return;
  if (!recordOffset_->inGesture()) recordOffset_->setValue(ctx_->viewPrefs().recordOffsetMs);
  if (autosave_) autosave_->setOn(ctx_->viewPrefs().autosave);
}

// ---- OS.1: the Project tab -------------------------------------------------------------------------------------------
// doc::Project::loopOversample: one chooser, Off / ×" "2 / ×4 / ×8 / ×" "16 (doc::kLoopOversampleChoices).

void PreferencesWindow::buildProjectTab(Widget& body) {
  auto& page = body.add<Widget>("project");
  projectPage_ = &page;
  page.setLayout(LayoutKind::Column);
  page.setGap(5);
  page.setVisible(false);
  section(page, "engine-section", "Engine (saved with this project)");
  auto& r = row(page, "loop-oversample", "Feedback-Loop Oversampling");
  std::vector<std::string> items;
  for (const uint8_t f : doc::kLoopOversampleChoices) {
    std::string s = f == 1 ? std::string("Off") : "\xC3\x97" + std::to_string(f);
    if (f == doc::kDefaultLoopOversample) s += " (default)";
    items.push_back(std::move(s));
  }
  loopOversample_ = &r.add<Dropdown>("chooser", std::move(items), 0);
  loopOversample_->setWidth(Length::fixed(156));
  loopOversample_->setInfo(
      "Feedback-Loop Oversampling",
      "The most a module's automatic oversampling runs at when a feedback loop runs through it (a Wavetable on Auto "
      "whose output reaches its own warp, sync or pd, or the oscillator driving it): the whole loop then runs at that "
      "rate, one inner sample per step, so this sets its CPU. Higher = less aliasing and a shorter loop delay, more "
      "CPU (each step up costs the loop about 1.7x). Off runs the loop at the sample rate. Oversampling you chose "
      "(an oversampled group, a Math module's, a Wavetable's own setting) is not changed. "
      "Changing it recompiles the project.");
  loopOversample_->onChange = [this](int32_t i) {
    if (i < 0 || static_cast<size_t>(i) >= std::size(doc::kLoopOversampleChoices)) return;
    (void)ctx_->store().dispatch(doc::SetLoopOversample{doc::kLoopOversampleChoices[static_cast<size_t>(i)]});
    updateProject();
  };
  updateProject();
}

void PreferencesWindow::updateProject() {
  if (!ctx_ || !loopOversample_ || !ctx_->doc()) return;
  const uint8_t f = ctx_->doc()->loopOversample;
  for (size_t i = 0; i < std::size(doc::kLoopOversampleChoices); ++i)
    if (doc::kLoopOversampleChoices[i] == f && loopOversample_->index() != static_cast<int32_t>(i))
      loopOversample_->setIndex(static_cast<int32_t>(i));
}

// ---- OP.2: the Display tab -------------------------------------------------------------------------------------------
// ViewPrefs::readoutHz: two cells, exactly one lit (a click on the lit one changes nothing).

void PreferencesWindow::buildDisplayTab(Widget& body) {
  auto& page = body.add<Widget>("display");
  displayPage_ = &page;
  page.setLayout(LayoutKind::Column);
  page.setGap(5);
  page.setVisible(false);
  // TH.1: the chrome theme (pq/ui/theme.h themePresets); the host swaps it at once (ViewContext::setThemeApplier).
  section(page, "look-section", "Look");
  {
    auto& tr = row(page, "theme", "Theme");
    std::vector<std::string> names;
    for (const ui::ThemePreset& t : ui::themePresets()) names.emplace_back(t.name);
    theme_ = &tr.add<Dropdown>("chooser", std::move(names), 0);
    theme_->setWidth(Length::fixed(140));
    theme_->setInfo("Theme",
                    "The colours of the whole window. Slate is the default; Cream Board is a light theme. The change "
                    "shows at once and is kept for the next start.");
    theme_->onChange = [this](int32_t i) {
      const auto presets = ui::themePresets();
      if (i < 0 || static_cast<size_t>(i) >= presets.size()) return;  // ("… (modified)": what is shown)
      ViewPrefs p = ctx_->viewPrefs();
      p.theme = std::string(presets[static_cast<size_t>(i)].id);
      p.themeParts = {};  // BR20.E: a preset sets every part
      ctx_->setViewPrefs(p);
      updateDisplay();
    };
  }
  // BR20.E: the theme's parts, each on its own over the preset.
  {
    auto& pr = row(page, "palette", "Palette");
    std::vector<std::string> names;
    for (const ui::ThemePreset& t : ui::themePresets()) names.emplace_back(t.name);
    palette_ = &pr.add<Dropdown>("chooser", std::move(names), 0);
    palette_->setWidth(Length::fixed(140));
    palette_->setInfo("Palette", "The colours of the window, from any theme, with the theme's other parts kept (knobs, "
                                 "cables, frames, background, extras). Text stays legible: the colours come as a set.");
    palette_->onChange = [this](int32_t i) {
      const auto presets = ui::themePresets();
      if (i < 0 || static_cast<size_t>(i) >= presets.size()) return;
      ViewPrefs p = ctx_->viewPrefs();
      const std::string_view id = presets[static_cast<size_t>(i)].id;
      p.themeParts.palette = id == ui::themePreset(p.theme).id ? std::string() : std::string(id);
      ctx_->setViewPrefs(p);
      updateDisplay();
    };
  }
  struct PartRow {
    const char* name;
    const char* label;
    ui::ThemeStylePart part;
    std::vector<std::string> values;  // shown names, the enum's order
    const char* info;
  };
  const PartRow parts[] = {
      {"knobs", "Knobs", ui::ThemeStylePart::Knob, {"Arc", "Orb", "Rosette", "LED"},
       "How panel knobs are drawn: an arc, a glossy orb, a hex rosette, or an LED bar."},
      {"cables", "Cables", ui::ThemeStylePart::Cable, {"Plain", "Glow", "Ribbon", "Bundle"},
       "How cables are drawn: a plain tube, a lit glow, a striped ribbon, or a bundle of traces."},
      {"frames", "Group Frames", ui::ThemeStylePart::Frame, {"Rounded", "Toothed", "Ornate"},
       "How group capsules are framed: rounded, a row of teeth, or an ornate tile border."},
      {"background", "Background", ui::ThemeStylePart::Background, {"None", "Etched", "Lines"},
       "The circuit canvas's background art: none, faint etched traces, or a line field."},
  };
  for (const PartRow& pr : parts) {
    auto& r = row(page, pr.name, pr.label);
    const ui::ThemeStylePart part = pr.part;
    Dropdown& dd = r.add<Dropdown>("chooser", pr.values, 0);
    dd.setWidth(Length::fixed(140));
    dd.setInfo(pr.label, pr.info);
    dd.onChange = [this, part](int32_t i) {
      if (i >= 0) setStylePart(part, static_cast<uint8_t>(i));
    };
    styleChooser_[static_cast<size_t>(part)] = &dd;
  }
  {
    auto& er = row(page, "extras", "Extras");
    er.setGap(0);
    er.child(0).setWidth(Length::fixed(form::kLabelWidth + 8.0f));
    const std::pair<ui::ThemeStylePart, const char*> extras[] = {{ui::ThemeStylePart::Device, "Chips"},
                                                                 {ui::ThemeStylePart::Readout, "LED Digits"},
                                                                 {ui::ThemeStylePart::Collapsed, "Medallions"},
                                                                 {ui::ThemeStylePart::Trim, "Hazard"}};
    for (const auto& [part, text] : extras) {
      Toggle& t = er.add<Toggle>(std::string(ui::themeStyleChoices(part)[1]), text);
      t.setWidth(Length::fixed(72));
      t.setInfo("Extras", "Chips: device panels as chips with pins. LED Digits: number readouts in a dark window. "
                          "Medallions: a closed group as a medallion tile. Hazard: a hazard-stripe block on title strips. "
                          "Each one on or off, whatever the theme.");
      t.onToggle = [this, part = part](bool on) { setStylePart(part, on ? 1 : 0); };
      extraCell_[static_cast<size_t>(part)] = &t;
    }
  }
  section(page, "animation-section", "Animation");
  auto& r = row(page, "readout-rate", "Meter & Visualiser Rate");
  r.setGap(0);
  r.child(0).setWidth(Length::fixed(form::kLabelWidth + 8.0f));  // (the row's usual gap, kept before the cells)
  for (size_t i = 0; i < 2; ++i) {
    const uint32_t hz = ViewPrefs::kReadoutRates[i];
    readoutRate_[i] = &r.add<Toggle>(i == 0 ? "rate-30" : "rate-60", i == 0 ? "30 Hz" : "60 Hz");
    readoutRate_[i]->setWidth(Length::fixed(56));
    readoutRate_[i]->setInfo("Meter & Visualiser Rate",
                             "How often meters, visualisers, analysers and modulation rings are redrawn. 30 Hz uses "
                             "less CPU while the song plays. The playhead and anything you drag "
                             "always move at the display's rate.");
    readoutRate_[i]->onToggle = [this, hz](bool) {
      ViewPrefs p = ctx_->viewPrefs();
      p.readoutHz = hz;
      ctx_->setViewPrefs(p);
      updateDisplay();
    };
  }
  // PR.1: the MIDI clip editor docked in the detail view or in a floating window (pq/views/piano_roll/clip_window.h).
  section(page, "windows-section", "Windows");
  auto& ce = row(page, "clip-editor", "Clip Editor");
  ce.setGap(0);
  ce.child(0).setWidth(Length::fixed(form::kLabelWidth + 8.0f));
  for (size_t i = 0; i < 2; ++i) {
    clipEditor_[i] = &ce.add<Toggle>(i == 0 ? "docked" : "floating", i == 0 ? "Docked" : "Floating");
    clipEditor_[i]->setWidth(Length::fixed(64));
    clipEditor_[i]->setInfo("Clip Editor",
                            "Docked: a MIDI clip opens in the detail view at the bottom (as in Live). Floating: it opens "
                            "in a window you can move and resize, which stays open while you work in the arrangement or "
                            "the circuit. Pin a window to keep it on its clip.");
    clipEditor_[i]->onToggle = [this, i](bool) {
      ViewPrefs p = ctx_->viewPrefs();
      p.floatingClipEditor = i == 1;
      ctx_->setViewPrefs(p);
      updateDisplay();
    };
  }
  // ZW.1: the audio clip panel docked, or in a window under the clip (pq/views/audio_clip/sample_window.h).
  auto& se = row(page, "sample-editor", "Sample Editor");
  se.setGap(0);
  se.child(0).setWidth(Length::fixed(form::kLabelWidth + 8.0f));
  for (size_t i = 0; i < 2; ++i) {
    sampleEditor_[i] = &se.add<Toggle>(i == 0 ? "docked" : "zoom", i == 0 ? "Docked" : "Zoom");
    sampleEditor_[i]->setWidth(Length::fixed(64));
    sampleEditor_[i]->setInfo("Sample Editor",
                              "Docked: a selected audio clip shows in the detail view at the bottom, with a small popup around "
                              "the clip. Zoom: a window opens under the clip, joined to its corners like a magnifying glass, "
                              "with the waveform, the warp markers and every setting of the panel. Several clips selected: the "
                              "settings alone, for all of them at once.");
    sampleEditor_[i]->onToggle = [this, i](bool) {
      ViewPrefs p = ctx_->viewPrefs();
      p.sampleWindow = i == 1;
      ctx_->setViewPrefs(p);
      updateDisplay();
    };
  }
  // CW.1: the project's circuit over the track area or in a floating window beside the arrangement.
  auto& cr = row(page, "circuit", "Circuit");
  cr.setGap(0);
  cr.child(0).setWidth(Length::fixed(form::kLabelWidth + 8.0f));
  static constexpr const char* kCircuitCells[kCircuitModes] = {"in-place", "floating", "in-device", "in-track"};
  const bool inDevice = !ctx_->shelved().deviceView;  // SV.1 (pq/views/shelved.h)
  for (size_t i = 0; i < kCircuitModes; ++i) {
    circuit_[i] = &cr.add<Toggle>(kCircuitCells[i], kCircuitModeNames[i]);
    circuit_[i]->setWidth(Length::fixed(64));
    if (static_cast<CircuitMode>(i) == CircuitMode::DeviceStrip) circuit_[i]->setVisible(inDevice);
    circuit_[i]->setInfo("Circuit",
                         std::string("In place: the circuit view takes the track area (the arrangement morphs into it). Floating: it "
                                     "opens in a window you can move and resize beside the arrangement, so the circuit and the "
                                     "tracks are visible at once; selecting a track or a block selects it in both. ") +
                             (inDevice ? "In device: the circuit key widens the selected device in the Device view to show its own "
                                         "circuit. In track: it opens that circuit under the track's row in the arrangement. "
                                       : "In track: the circuit key opens the selected track's instrument (or its first device with "
                                         "a circuit) under the track's row in the arrangement. ") +
                             "Several can be open at once.");
    circuit_[i]->onToggle = [this, i](bool) {
      ViewPrefs p = ctx_->viewPrefs();
      p.circuitMode = static_cast<CircuitMode>(i);
      ctx_->setViewPrefs(p);
      updateDisplay();
    };
  }
  updateDisplay();
}

void PreferencesWindow::updateDisplay() {
  if (!ctx_ || !readoutRate_[0]) return;
  for (size_t i = 0; i < 2; ++i) readoutRate_[i]->setOn(ctx_->viewPrefs().readoutHz == ViewPrefs::kReadoutRates[i]);
  if (clipEditor_[0])
    for (size_t i = 0; i < 2; ++i) clipEditor_[i]->setOn(ctx_->viewPrefs().floatingClipEditor == (i == 1));
  if (sampleEditor_[0])
    for (size_t i = 0; i < 2; ++i) sampleEditor_[i]->setOn(ctx_->viewPrefs().sampleWindow == (i == 1));
  if (circuit_[0])
    for (size_t i = 0; i < kCircuitModes; ++i) circuit_[i]->setOn(ctx_->circuitMode() == static_cast<CircuitMode>(i));
  if (theme_) {
    const auto presets = ui::themePresets();
    const ViewPrefs& vp = ctx_->viewPrefs();
    const std::string_view id = ui::themePreset(vp.theme).id;
    int32_t at = 0;
    for (size_t i = 0; i < presets.size(); ++i)
      if (presets[i].id == id) at = static_cast<int32_t>(i);
    // BR20.E: parts chosen apart from the preset: "<preset> (modified)", an extra last item.
    std::vector<std::string> names;
    for (const ui::ThemePreset& t : presets) names.emplace_back(t.name);
    if (vp.themeParts.custom()) {
      names.push_back(std::string(presets[static_cast<size_t>(at)].name) + " (modified)");
      at = static_cast<int32_t>(names.size()) - 1;
    }
    if (names != theme_->items()) theme_->setItems(std::move(names), at);
    else theme_->setIndex(at);
    // The preset's own style (what a part not chosen shows), read once per preset.
    if (presetStyleOf_ != id) {
      presetStyleOf_ = std::string(id);
      presetStyle_ = {};
      if (auto t = ui::loadTheme(ui::themePresetPath(id)); t.ok())
        for (size_t i = 0; i < ui::kThemeStyleParts; ++i) presetStyle_[i] = ui::themeStyleValue(t->style, static_cast<ui::ThemeStylePart>(i));
    }
    if (palette_) {
      const std::string_view pal = vp.themeParts.palette.empty() ? id : ui::themePreset(vp.themeParts.palette).id;
      for (size_t i = 0; i < presets.size(); ++i)
        if (presets[i].id == pal) palette_->setIndex(static_cast<int32_t>(i));
    }
    for (size_t i = 0; i < ui::kThemeStyleParts; ++i) {
      const int32_t v = vp.themeParts.style[i] >= 0 ? vp.themeParts.style[i] : presetStyle_[i];
      if (styleChooser_[i] != nullptr) styleChooser_[i]->setIndex(v);
      if (extraCell_[i] != nullptr) extraCell_[i]->setOn(v != 0);
    }
  }
}

// BR20.E: one part set; the others kept. The preset's own value is no change (the part follows the preset again).
void PreferencesWindow::setStylePart(ui::ThemeStylePart part, uint8_t value) {
  if (!ctx_) return;
  ViewPrefs p = ctx_->viewPrefs();
  const size_t i = static_cast<size_t>(part);
  const bool presetValue = presetStyleOf_ == ui::themePreset(p.theme).id && presetStyle_[i] == value;
  p.themeParts.style[i] = presetValue ? int8_t{-1} : static_cast<int8_t>(value);
  ctx_->setViewPrefs(p);
  updateDisplay();
}

// ---- T6.4: the MIDI tab ----------------------------------------------------------------------------------------------

namespace {
const float kBendChoices[] = {1, 2, 3, 4, 5, 7, 12, 24, 48};
std::string bendLabel(float st) {
  char b[24];
  std::snprintf(b, sizeof b, "\xC2\xB1%g st", static_cast<double>(st));
  return b;
}
}  // namespace

void PreferencesWindow::buildMidiTab(Widget& body) {
  auto& page = body.add<Widget>("midi");
  midiPage_ = &page;
  page.setLayout(LayoutKind::Column);
  page.setGap(5);
  page.setVisible(false);
  {
    auto& w = page.add<Widget>("ports-section");
    w.setLayout(LayoutKind::Column);
    w.setHeight(Length::fixed(21));
    w.setGap(0);
    auto& head = w.add<Widget>("head");
    head.setLayout(LayoutKind::Row);
    head.setHeight(Length::fixed(20));
    head.setGap(8);
    auto& t = head.add<Label>("title", "MIDI Input Ports", FontRoleId::BodyStrong, TextTone::Primary);
    t.setWidth(Length::flex());
    head.add<Label>("track", "Track", FontRoleId::Small, TextTone::Secondary).setWidth(Length::fixed(48));
    head.add<Label>("remote", "Remote", FontRoleId::Small, TextTone::Secondary).setWidth(Length::fixed(56));  // AQ.15
    head.add<Label>("bend", "Bend", FontRoleId::Small, TextTone::Secondary).setWidth(Length::fixed(84));
    head.add<Label>("mpe", "MPE", FontRoleId::Small, TextTone::Secondary).setWidth(Length::fixed(64));  // VP.10
    w.add<Divider>();
  }
  auto& list = page.add<Widget>("ports");
  midiList_ = &list;
  list.setLayout(LayoutKind::Column);
  list.setGap(3);
  list.setHeight(Length::fixed(kRowHeight));
  section(page, "keyboard-section", "Computer MIDI Keyboard");
  const char* info = "With the computer MIDI keyboard on, the letter rows play the armed tracks that listen to All Ins or to the "
                     "Computer Keyboard, "
                     "in each track's tuning (Keys) or as Hz (Hz).";
  for (const auto& [name, text] : {std::pair<const char*, const char*>{"keyboard-keys", "Its control-bar button turns it on. A W S E D F T G Y H U J K O L P ; "
                                                                                         "play degrees 0 to 16."},
                                   {"keyboard-shift", "Z / X: an equave down / up.   C / V: velocity \xE2\x88\x92" "20 / +20."}}) {
    auto& note = page.add<Label>(name, text, FontRoleId::Small, TextTone::Secondary);
    note.setHeight(Length::fixed(kRowHeight));
    note.setInfo("Computer MIDI Keyboard", info);
  }
  // T8.1: macro mode's key preset (assets/macro/*.json).
  if (ctx_) {
    section(page, "macro-section", "Macro Mode");
    auto& r = row(page, "macro-preset", "Key Preset");
    macroPresets_ = listMacroPresets();
    macroPreset_ = &r.add<Dropdown>("chooser", macroPresets_, 0);
    macroPreset_->setWidth(Length::fixed(140));
    macroPreset_->setInfo("Macro Mode Key Preset",
                          "Which keys macro mode uses (Ctrl+CapsLock, or the MACRO lamp in the control bar). trainer: the "
                          "number row multiplies by 2/1 3/2 5/4 7/4 11/8 13/8 \xE2\x80\xA6" " and Q to P by their reciprocals. "
                          "ahk-numpad: the AHK macro's keypad slots. The presets are files in assets/macro.");
    macroPreset_->onChange = [this](int32_t i) {
      if (i < 0 || static_cast<size_t>(i) >= macroPresets_.size()) return;
      ViewPrefs p = ctx_->viewPrefs();
      p.macroPreset = macroPresets_[static_cast<size_t>(i)];
      ctx_->setViewPrefs(p);
    };
    const auto at = std::find(macroPresets_.begin(), macroPresets_.end(), ctx_->viewPrefs().macroPreset);
    if (at != macroPresets_.end()) macroPreset_->setIndex(static_cast<int32_t>(at - macroPresets_.begin()));
  }
  // VP.11: MTS-ESP (the header comment).
  section(page, "mts-section", "MTS-ESP");
  {
    auto& r = row(page, "mts-master", "Master");
    mtsMaster_ = &r.add<Toggle>("toggle", "On");
    mtsMaster_->setOffText("Off");
    mtsMaster_->setWidth(Length::fixed(84));
    mtsMaster_->setInfo("MTS-ESP Master",
                        "On: pqdaw is the session's MTS-ESP master. MTS-ESP plugins (in any host on this computer) follow "
                        "the project's tuning, tuning automation included; a plugin set to Pitch out \xE2\x86\x92 MTS-ESP "
                        "gets plain keys. Needs ODDSound's free MTS-ESP library (LIBMTS.dll).");
    mtsMaster_->onToggle = [this](bool on) {
      port_.setMtsEsp(on);
      updateMts();
    };
    mtsReinit_ = &r.add<Button>("reinitialise", "Reinitialise");
    mtsReinit_->setWidth(Length::fixed(100));
    mtsReinit_->setInfo("Reinitialise MTS-ESP", "Another master is registered. If it is gone (a host that crashed), this "
                                               "resets MTS-ESP and makes pqdaw the master.");
    mtsReinit_->onClick = [this] {
      port_.reinitialiseMtsEsp();
      updateMts();
    };
    // VP.13b (L22c): the status beside the switch (lit = on), not a line of its own under it.
    mtsStatus_ = &r.add<Label>("mts-status", "", FontRoleId::Small, TextTone::Secondary);
    mtsStatus_->setWidth(Length::flex(1));
  }
  if (ctx_) {
    auto& r = row(page, "mts-source", "Source (this project)");
    mtsSource_ = &r.add<Dropdown>("chooser", std::vector<std::string>{"Default tuning"}, 0);
    mtsSource_->setWidth(Length::fixed(220));
    mtsSource_->setInfo("MTS-ESP Source", "Which tuning the master publishes: the project's default tuning, or a MIDI "
                                          "track's key map. MTS-ESP plugins on other tracks get their track's table on a "
                                          "MIDI channel of their own (if they read channel tables).");
    mtsSource_->onChange = [this](int32_t i) {
      const doc::TrackId t = i >= 1 && static_cast<size_t>(i) <= mtsSources_.size() ? mtsSources_[static_cast<size_t>(i) - 1]
                                                                                    : doc::TrackId{};
      (void)ctx_->store().dispatch(doc::SetMtsEspSource{t});
      updateMts();
    };
  }
  updateMidi();
}

const std::string& PreferencesWindow::mtsStatusText() const {
  static const std::string kNone;  // lint-static-ok: immutable empty string (UI thread)
  return mtsStatus_ ? mtsStatus_->text() : kNone;
}

void PreferencesWindow::updateMts() {  // VP.11
  if (!mtsMaster_) return;
  const MtsEspState m = port_.mtsEsp();
  mtsMaster_->setEnabled(m.available);
  mtsMaster_->setOn(m.enabled && m.available);
  mtsReinit_->setVisible(m.canReinitialise);
  std::string status;
  if (!m.available) status = m.message;
  else if (m.registered) status = "Registered as master \xC2\xB7 " + std::to_string(m.clients) + (m.clients == 1 ? " client" : " clients");
  else if (m.enabled) status = m.message.empty() ? "Not registered" : m.message;
  // (off: the unlit switch says it)
  mtsStatus_->setText(std::move(status));
  if (mtsSource_ && ctx_) {
    const doc::Snapshot& p = ctx_->doc();
    std::vector<std::string> items;
    const doc::TuningSlot* d = doc::defaultTuningOf(*p);
    items.push_back(d != nullptr ? "Default tuning (" + d->name + ")" : std::string("Default tuning"));
    mtsSources_.clear();
    int32_t sel = 0;
    doc::forEachTrack(*p, [&](const doc::Track& t, const doc::Track*) {
      if (t.kind != doc::TrackKind::Midi) return;
      mtsSources_.push_back(t.id);
      items.push_back(t.name.empty() ? "MIDI track " + std::to_string(t.id.value) : t.name);
      if (t.id == p->mtsEspSource) sel = static_cast<int32_t>(mtsSources_.size());
    });
    if (items != mtsSource_->items() || sel != mtsSource_->index()) mtsSource_->setItems(std::move(items), sel);
  }
}

void PreferencesWindow::updateMidi() {
  updateMts();  // VP.11
  if (!midiList_) return;
  std::vector<MidiPortEntry> ports = port_.midiInputs();
  if (ports == midiShown_ && midiList_->childCount() != 0) return;
  const bool sameNames = ports.size() == midiShown_.size() &&
                         std::equal(ports.begin(), ports.end(), midiShown_.begin(),
                                    [](const MidiPortEntry& a, const MidiPortEntry& b) { return a.name == b.name && a.connected == b.connected; });
  midiShown_ = ports;
  if (sameNames && !ports.empty() && midiRows_.size() == ports.size()) {  // only the switches changed: no rebuild
    for (size_t i = 0; i < ports.size(); ++i) {
      midiRows_[i].track->setOn(ports[i].track);
      midiRows_[i].remote->setOn(ports[i].remote);
      int32_t sel = 1;
      for (int32_t k = 0; k < static_cast<int32_t>(std::size(kBendChoices)); ++k)
        if (kBendChoices[k] == ports[i].bendSemitones) sel = k;
      midiRows_[i].bend->setIndex(sel);
      midiRows_[i].mpe->setIndex(static_cast<int32_t>(ports[i].mpe));
    }
    return;
  }
  midiList_->clearChildren();
  midiRows_.clear();
  midiList_->setHeight(Length::fixed(static_cast<float>(std::max<size_t>(ports.size(), 1)) * (kRowHeight + 3.0f)));
  if (ports.empty()) {
    auto& r = midiList_->add<Widget>("none");
    r.setLayout(LayoutKind::Row);
    r.setHeight(Length::fixed(kRowHeight));
    r.add<Label>("label", "No MIDI input ports.", FontRoleId::Small, TextTone::Secondary);
    return;
  }
  for (size_t i = 0; i < ports.size(); ++i) {
    const MidiPortEntry& m = ports[i];
    auto& r = midiList_->add<Widget>("port" + std::to_string(i));
    r.setLayout(LayoutKind::Row);
    r.setHeight(Length::fixed(kRowHeight));
    r.setGap(8);
    auto& l = r.add<Label>("name", m.connected ? m.name : m.name + " (not connected)", FontRoleId::Small,
                           m.connected ? TextTone::Primary : TextTone::Secondary);
    l.setWidth(Length::flex());
    auto& t = r.add<Toggle>("track", "Track", ToggleStyle::Accent, m.track);
    t.setWidth(Length::fixed(48));
    t.setInfo("Track", "On: this port's notes play into the tracks that listen to it (All Ins, or this port by name). Off at "
                       "first for a device's second port (MIDIIN2): keyboards talk to a DAW there, in messages that are no "
                       "notes to play.");
    auto& re = r.add<Toggle>("remote", "Remote", ToggleStyle::Accent, m.remote);
    re.setWidth(Length::fixed(56));
    re.setInfo("Remote", "On: this port's knobs, faders and pads move what they are mapped to, and can be mapped (Ctrl+M).");
    std::vector<std::string> items;
    int32_t sel = 1;
    for (int32_t k = 0; k < static_cast<int32_t>(std::size(kBendChoices)); ++k) {
      items.push_back(bendLabel(kBendChoices[k]));
      if (kBendChoices[k] == m.bendSemitones) sel = k;
    }
    auto& b = r.add<Dropdown>("bend", std::move(items), sel);
    b.setWidth(Length::fixed(84));
    b.setInfo("Pitch Bend Range", "How far the pitch wheel bends a held note, in semitones each way (match the controller).");
    auto& mp = r.add<Dropdown>("mpe", std::vector<std::string>{"Auto", "Off", "On"}, static_cast<int32_t>(m.mpe));
    mp.setWidth(Length::fixed(64));
    mp.setInfo("MPE", "Auto: per-note pitch bend once the controller announces its MPE zones. Off: an ordinary "
                      "controller. On: every channel but 1 is a note channel (bend range 48), channel 1 bends them all.");
    const std::string name = m.name;
    // The port's listener refreshes the tab (a rebuild may destroy these controls): read first, then apply.
    auto apply = [this, name](auto&& change) {
      const auto it = std::find_if(midiShown_.begin(), midiShown_.end(), [&](const MidiPortEntry& e) { return e.name == name; });
      if (it == midiShown_.end()) return;
      MidiPortEntry to = *it;
      change(to);
      port_.setMidiInput(to);
    };
    t.onToggle = [apply](bool on) { apply([on](MidiPortEntry& e) { e.track = on; }); };
    re.onToggle = [apply](bool on) { apply([on](MidiPortEntry& e) { e.remote = on; }); };
    b.onChange = [apply](int32_t k) {
      if (k < 0 || k >= static_cast<int32_t>(std::size(kBendChoices))) return;
      apply([k](MidiPortEntry& e) { e.bendSemitones = kBendChoices[k]; });
    };
    mp.onChange = [apply](int32_t k) {
      if (k < 0 || k > 2) return;
      apply([k](MidiPortEntry& e) { e.mpe = static_cast<MidiMpe>(k); });
    };
    midiRows_.push_back({m.name, &t, &re, &b, &mp});
  }
  markDirty();
}

const std::string& PreferencesWindow::userLibraryText() const {
  static const std::string kNone;
  return userLibrary_ ? userLibrary_->text() : kNone;
}

const std::string& PreferencesWindow::samplesFolderText() const {
  static const std::string kNone;
  return samplesFolder_ ? samplesFolder_->text() : kNone;
}

int32_t PreferencesWindow::selectedFolder() const noexcept {
  return folderList_ ? static_cast<const FolderList*>(folderList_)->selected : -1;
}

void PreferencesWindow::selectFolder(int32_t row) {
  if (!folderList_) return;
  static_cast<FolderList*>(folderList_)->selected = row;
  updateLibrary();
}

PreferencesWindow::~PreferencesWindow() {
  *alive_ = false;
  port_.setListener(this, nullptr);
}

void PreferencesWindow::startPolling() {
  if (timer_ == 0) timer_ = requestTimer(kPollSeconds);
}

void PreferencesWindow::onTimer(uint32_t id) {
  if (id != timer_) return;
  timer_ = 0;
  updateReadouts(false);
  if (pluginsPage_ && tab_ == Tab::Plugins) updatePlugins();  // VP.7: the scan's progress
  if (projectPage_ && tab_ == Tab::Project) updateProject();  // OS.1: an undo, another project opened
  startPolling();
}

void PreferencesWindow::refresh() {
  shown_ = port_.settings();
  rebuildChoosers();
  updateReadouts(true);
  updateMidi();  // T6.4
}

void PreferencesWindow::choose(AudioSettings s) {
  shown_ = std::move(s);
  port_.apply(shown_);
  shown_ = port_.settings();
  rebuildChoosers();
  updateReadouts(true);
}

void PreferencesWindow::sendTone() {
  port_.setTestTone(tone_->on(), static_cast<float>(toneDb_->value()), static_cast<float>(toneHz_->value()));
}

void PreferencesWindow::rebuildChoosers() {
  const bool asio = shown_.driver == AudioDriverType::Asio;
  drivers_ = port_.driverTypes();
  {
    std::vector<std::string> items;
    int32_t sel = 0;
    for (size_t i = 0; i < drivers_.size(); ++i) {
      items.emplace_back(audioDriverTypeName(drivers_[i]));
      if (drivers_[i] == shown_.driver) sel = static_cast<int32_t>(i);
    }
    driver_->setItems(std::move(items), sel);
  }
  outputs_ = port_.outputDevices(shown_.driver);
  {
    int32_t sel = -1;
    for (size_t i = 0; i < outputs_.size(); ++i)
      if (outputs_[i].id == shown_.outputDevice) sel = static_cast<int32_t>(i);
    if (sel < 0) {  // the chosen device is not connected: keep showing it
      outputs_.push_back({shown_.outputDevice, (shown_.outputName.empty() ? shown_.outputDevice : shown_.outputName) +
                                                   " (not connected)", 0, 0, false});
      sel = static_cast<int32_t>(outputs_.size()) - 1;
    }
    std::vector<std::string> items;
    for (const AudioDeviceEntry& e : outputs_) items.push_back(e.name);
    output_->setItems(std::move(items), sel);
  }
  outputLabel_->setText(asio ? "Audio Device" : "Audio Output Device");
  inputRow_->setVisible(!asio);
  panelRow_->setVisible(asio);
  inputs_ = port_.inputDevices(shown_.driver);
  {
    int32_t sel = -1;
    for (size_t i = 0; i < inputs_.size(); ++i)
      if (inputs_[i].id == shown_.inputDevice) sel = static_cast<int32_t>(i);
    if (sel < 0 && !shown_.inputDevice.empty()) {
      inputs_.push_back({shown_.inputDevice, (shown_.inputName.empty() ? shown_.inputDevice : shown_.inputName) +
                                                 " (not connected)", 0, 0, false});
      sel = static_cast<int32_t>(inputs_.size()) - 1;
    }
    std::vector<std::string> items;
    for (const AudioDeviceEntry& e : inputs_) items.push_back(e.name);
    input_->setItems(std::move(items), std::max(sel, 0));
  }
  // DO.1: shared WASAPI needs no copy (those programs hear it), and lists nothing here.
  copyRow_->setVisible(shown_.driver != AudioDriverType::WasapiShared);
  copies_.assign(1, AudioDeviceEntry{"", "Off", 0, 0, false});
  if (shown_.driver != AudioDriverType::WasapiShared) {
    for (AudioDeviceEntry& e : port_.outputDevices(AudioDriverType::WasapiShared))
      if (!e.id.empty() && (asio || e.id != shown_.outputDevice)) copies_.push_back(std::move(e));
    int32_t sel = -1;
    for (size_t i = 0; i < copies_.size(); ++i)
      if (copies_[i].id == shown_.streamCopy) sel = static_cast<int32_t>(i);
    if (sel < 0) {
      copies_.push_back({shown_.streamCopy, shown_.streamCopyName + " (not connected)", 0, 0, false});
      sel = static_cast<int32_t>(copies_.size()) - 1;
    }
    std::vector<std::string> items;
    for (const AudioDeviceEntry& e : copies_) items.push_back(e.name);
    copy_->setItems(std::move(items), sel);
  }
  caps_ = port_.capabilities(shown_);
  panel_->setEnabled(caps_.hasControlPanel);
  rates_ = caps_.sampleRates;
  if (rates_.empty()) rates_.assign(std::begin(kCommonRates), std::end(kCommonRates));
  if (std::find(rates_.begin(), rates_.end(), shown_.sampleRate) == rates_.end()) rates_.push_back(shown_.sampleRate);
  std::sort(rates_.begin(), rates_.end());
  {
    std::vector<std::string> items;
    for (uint32_t r : rates_) items.push_back(std::to_string(r));
    rate_->setItems(std::move(items), indexOf(rates_, shown_.sampleRate));
  }
  buffers_ = caps_.bufferSizes;
  if (buffers_.empty()) buffers_.assign(std::begin(kCommonBuffers), std::end(kCommonBuffers));
  if (std::find(buffers_.begin(), buffers_.end(), shown_.bufferFrames) == buffers_.end()) buffers_.push_back(shown_.bufferFrames);
  std::sort(buffers_.begin(), buffers_.end());
  {
    std::vector<std::string> items;
    for (uint32_t b : buffers_) items.push_back(std::to_string(b) + " Samples");
    buffer_->setItems(std::move(items), indexOf(buffers_, shown_.bufferFrames));
  }
  {  // MT.1: Auto, then 1 … the most threads
    const AudioThreadInfo ti = port_.audioThreads();
    const uint32_t most = std::max(ti.maxThreads, std::max(shown_.audioThreads, 1u));
    std::vector<std::string> items;
    items.push_back("Auto (" + std::to_string(ti.autoThreads) + ")");
    for (uint32_t n = 1; n <= most; ++n) items.push_back(std::to_string(n));
    threads_->setItems(std::move(items), static_cast<int32_t>(shown_.audioThreads));
  }
  outCounts_.clear();
  const uint32_t maxOut = std::max<uint32_t>(caps_.maxOutputChannels, 1);
  outCounts_.push_back(std::min<uint32_t>(2, maxOut));
  for (uint32_t n = 4; n <= maxOut; n += 2) outCounts_.push_back(n);
  if (maxOut > 2 && (maxOut & 1)) outCounts_.push_back(maxOut);
  if (std::find(outCounts_.begin(), outCounts_.end(), shown_.outputChannels) == outCounts_.end()) outCounts_.push_back(shown_.outputChannels);
  std::sort(outCounts_.begin(), outCounts_.end());
  {
    std::vector<std::string> items;
    for (uint32_t n : outCounts_) items.push_back(std::to_string(n) + (n == 1 ? " output" : " outputs"));
    outChannels_->setItems(std::move(items), indexOf(outCounts_, shown_.outputChannels));
  }
  {  // T5.10: the cue pair among the opened outputs
    std::vector<std::string> items{"1/2 (Master)"};
    for (uint32_t k = 1; 2 * k + 2 <= shown_.outputChannels; ++k)
      items.push_back(std::to_string(2 * k + 1) + "/" + std::to_string(2 * k + 2));
    const auto idx = static_cast<int32_t>(shown_.cueOutput < items.size() ? shown_.cueOutput : 0);
    cue_->setItems(std::move(items), idx);
  }
}

void PreferencesWindow::updateReadouts(bool force) {
  const AudioStatus st = port_.status();
  if (force || st.revision != status_.revision || !(st == status_)) {
    status_ = st;
    std::string s;
    char b[160];
    switch (st.state) {
      case AudioStatus::State::Opening: s = "Opening the audio device\xE2\x80\xA6"; break;
      case AudioStatus::State::Running:
      case AudioStatus::State::Suspended:
        std::snprintf(b, sizeof b, "%s \xC2\xB7 %s \xC2\xB7 %u Hz \xC2\xB7 %u samples \xC2\xB7 %u in / %u out",
                      st.state == AudioStatus::State::Running ? "Running" : "Idle (stream stopped)",
                      st.deviceName.c_str(), st.sampleRate, st.bufferFrames, st.inputChannels, st.outputChannels);
        s = b;
        break;
      case AudioStatus::State::NoDevice: s = "No audio device: the engine runs silently"; break;
    }
    if (!st.message.empty()) s += " \xE2\x80\x94 " + st.message;
    statusLabel_->setText(std::move(s));
    const bool known = st.state == AudioStatus::State::Running || st.state == AudioStatus::State::Suspended;
    if (!known) {
      latency_->setText("\xE2\x80\x94");
    } else {
      const std::string in = st.inputChannels > 0 ? fmtMs(st.inputLatencyMs) : std::string("\xE2\x80\x94");
      latency_->setText(in + "  \xC2\xB7  " + fmtMs(st.outputLatencyMs) + "  \xC2\xB7  " +
                        fmtMs((st.inputChannels > 0 ? st.inputLatencyMs : 0.0) + st.outputLatencyMs));
    }
  }
  const CpuLoad load = port_.cpuLoad(cpuCursor_);  // PX.1: its own cursor (the control-bar meter keeps another)
  char b[32];
  if (load.engine < 0.0) std::snprintf(b, sizeof b, "\xE2\x80\x94");  // no stream
  else std::snprintf(b, sizeof b, "%.1f %%", load.engine);
  if (cpu_->text() != b) cpu_->setText(b);
  updateFlatten();
}

void PreferencesWindow::sendFlatten() {  // AF.3 (a box: when it is let go: each change is saved)
  FlattenPrefs p;
  p.on = flatten_->on();
  p.trackPercent = static_cast<float>(flattenTrack_->value());
  p.projectPercent = static_cast<float>(flattenProject_->value());
  p.diskGb = static_cast<float>(flattenDisk_->value());
  if (p != port_.flatten()) port_.setFlatten(p);
}

void PreferencesWindow::updateFlatten() {
  const FlattenPrefs p = port_.flatten();
  flatten_->setOn(p.on);
  const std::pair<DragBox*, float> boxes[] = {{flattenTrack_, p.trackPercent}, {flattenProject_, p.projectPercent}, {flattenDisk_, p.diskGb}};
  for (const auto& [box, v] : boxes)
    if (!box->inGesture()) box->setValue(v);
  const int64_t used = port_.flattenBytes();
  char t[40];
  if (used < 0) std::snprintf(t, sizeof t, "\xE2\x80\x94");
  else if (used < (int64_t{1} << 30)) std::snprintf(t, sizeof t, "%.0f MB used", static_cast<double>(used) / (1 << 20));
  else std::snprintf(t, sizeof t, "%.1f GB used", static_cast<double>(used) / (1 << 30));
  if (flattenUsed_->text() != t) flattenUsed_->setText(t);
}

const std::string& PreferencesWindow::flattenUsedText() const { return flattenUsed_->text(); }

const std::string& PreferencesWindow::statusText() const { return statusLabel_->text(); }
const std::string& PreferencesWindow::latencyText() const { return latency_->text(); }
const std::string& PreferencesWindow::cpuText() const { return cpu_->text(); }

void PreferencesWindow::arrangeBody(LayoutPass& pass, const IRect& r) {
  const int32_t p = pass.px(8.0f);
  pass.place(*body_, {r.x + p, r.y + p, std::max(0, r.w - 2 * p), std::max(0, r.h - 2 * p)});
}

InfoText PreferencesWindow::info() const {
  return {"Preferences", "Audio: device, sample rate, buffer size and latency. Library: the User Library's location "
                         "and the browser's Places. Changes apply at once and are kept for the next start. Esc closes."};
}

PreferencesWindow* openPreferencesWindow(const Widget& w) {
  OverlayLayer* layer = OverlayLayer::of(w);
  if (!layer) return nullptr;
  for (size_t i = 0; i < layer->childCount(); ++i)
    if (auto* p = dynamic_cast<PreferencesWindow*>(&layer->child(i)); p && layer->isOpen(*p)) return p;
  return nullptr;
}

PreferencesWindow* openPreferences(Widget& from, AudioPrefsPort& port, ViewContext* ctx) {
  OverlayLayer* layer = OverlayLayer::of(from);
  if (!layer) return nullptr;
  if (PreferencesWindow* open = openPreferencesWindow(from)) {
    layer->raise(*open);
    return open;
  }
  auto win = std::make_unique<PreferencesWindow>(port, ctx);
  PreferencesWindow* raw = win.get();
  UiTree* tree = layer->tree();
  const float sc = tree ? tree->scale() : 1.0f;
  const float W = tree ? static_cast<float>(tree->width()) / sc : 0.0f, H = tree ? static_cast<float>(tree->height()) / sc : 0.0f;
  const FloatingWindow::Geometry g{std::max(0.0f, std::floor((W - PreferencesWindow::kWidth) * 0.5f)),
                                   std::max(0.0f, std::floor((H - PreferencesWindow::kHeight) * 0.5f)), PreferencesWindow::kWidth,
                                   PreferencesWindow::kHeight};
  raw->setGeometry(g);
  // BR22.A: a window among the others (moved by its title, raised by a press), and a form: it takes the focus.
  OverlayOptions o = FloatingWindow::floatingOptions(g, sc);
  o.takeFocus = true;
  layer->open(std::move(win), std::move(o));
  raw->startPolling();
  return raw;
}

namespace {

// Holds the app.preferences handler for the shell's lifetime (a hidden child of the clip detail slot, like the MOS wheel host).
class PreferencesHost : public Widget {
public:
  explicit PreferencesHost(Shell& shell) : Widget("preferences-host"), ctx_(shell.context()) {
    setVisible(false);
    OverlayLayer* layer = &shell.overlay();
    ctx_.setViewAction(
        "app.preferences",
        [this, layer] {
          if (PreferencesWindow* open = openPreferencesWindow(*layer)) {  // the hotkey toggles the window
            layer->close(*open);
            return;
          }
          if (AudioPrefsPort* port = ctx_.audioPrefs()) (void)openPreferences(*layer, *port, &ctx_);
        },
        [this] { return ctx_.audioPrefs() != nullptr; });
  }
  ~PreferencesHost() override { ctx_.clearViewAction("app.preferences"); }

private:
  ViewContext& ctx_;
};

}  // namespace

void installPreferences(Shell& shell) { shell.slot(ShellSlot::ClipDetail).add<PreferencesHost>(shell); }

}  // namespace pq::views
