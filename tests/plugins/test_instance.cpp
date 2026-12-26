// pq_tests_plugins: PluginInstance against pq_test_synth / pq_test_fx in both formats (VP.3): descriptors, 1000
// blocks under RtScope (only the plugin call trap-suspended), events with sample offsets, pitch with tuning / bend,
// state round trip, params, latency, the main-thread pump, sidechain, the editor.

#include <doctest/doctest.h>

#include <windows.h>
#include <objbase.h>

#include <cmath>
#include <thread>
#include <vector>

#include "plugin_test_util.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/rt_scope.h"
#include "pq/plugins/instance.h"

using namespace pq::plugins;

namespace {

constexpr double kRate = 48000;
constexpr uint32_t kBlock = 256;

std::string fmtName(PluginFormat f) { return f == PluginFormat::Vst3 ? "vst3" : "clap"; }

std::unique_ptr<PluginInstance> make(const std::string& path) {
  const PluginDescriptor d = pqt::describeOne(path);
  REQUIRE(!d.uid.empty());
  auto r = PluginInstance::create(d);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
  return std::move(*r);
}

struct Stereo {
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  float* ptrs[2] = {l.data(), r.data()};
};

ProcessBlock block(Stereo& out, const PluginEvent* ev = nullptr, uint32_t n = 0, uint32_t frames = kBlock) {
  ProcessBlock b;
  b.frames = frames;
  b.out = out.ptrs;
  b.outChannels = 2;
  b.events = ev;
  b.eventCount = n;
  return b;
}

PluginEvent noteOn(uint32_t off, int key, int id) {
  PluginEvent e;
  e.offset = off;
  e.kind = PluginEvent::Kind::NoteOn;
  e.key = int16_t(key);
  e.noteId = id;
  e.value = 1.0;
  return e;
}
PluginEvent noteOff(uint32_t off, int key, int id) {
  PluginEvent e = noteOn(off, key, id);
  e.kind = PluginEvent::Kind::NoteOff;
  e.value = 0;
  return e;
}

// Frequency from rising zero crossings over a rendered span (one note sounding).
double measureHz(PluginInstance& p, uint32_t blocks) {
  Stereo out;
  std::vector<float> all;
  for (uint32_t i = 0; i < blocks; ++i) {
    p.process(block(out));
    all.insert(all.end(), out.l.begin(), out.l.end());
  }
  int first = -1, last = -1, n = 0;
  for (size_t i = 1; i < all.size(); ++i)
    if (all[i - 1] <= 0 && all[i] > 0) {
      if (first < 0) first = int(i);
      last = int(i);
      ++n;
    }
  return n > 1 ? kRate * (n - 1) / double(last - first) : 0;
}

}  // namespace

TEST_CASE("plugins: describe the test synth and fx in both formats") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    const std::string fmt = fmtName(f);
    CAPTURE(fmt);
    const PluginDescriptor s = pqt::describeOne(pqt::synthPath(f));
    CHECK(s.format == f);
    CHECK(s.name == "pq_test_synth");
    CHECK(s.vendor == "pqdaw tests");
    CHECK(s.category == PluginCategory::Instrument);
    CHECK(s.mainIn == 0);
    CHECK(s.mainOut == 2);
    CHECK(s.noteIn == 1);
    CHECK(s.hasEditor);
    CHECK(s.noteExpressionTuning);
    CHECK(s.noteTuningVerified);  // VP.13a: VST3 kTuningTypeID; the CLAP heard following the expression (review M2)
    CHECK(s.latency == 0);
    CHECK(s.tail == 0);
    bool gain = false, latency = false, state = false;
    for (const ParamInfo& p : s.params) {
      if (p.id == 1) gain = p.name == "Gain" && (p.flags & ParamInfo::Automatable) && std::abs(p.defaultValue - 0.5) < 1e-9;
      if (p.id == 2) latency = p.name == "Latency";
      if (p.id == 3) state = p.name == "State" && (p.flags & ParamInfo::ReadOnly);
    }
    CHECK(gain);
    CHECK(latency);
    CHECK(state);

    const PluginDescriptor x = pqt::describeOne(pqt::fxPath(f));
    CHECK(x.name == "pq_test_fx");
    CHECK(x.category == PluginCategory::Effect);
    CHECK(x.mainIn == 2);
    CHECK(x.sidechainIn == 2);
    CHECK(x.mainOut == 2);
    CHECK(x.noteIn == 0);
    CHECK_FALSE(x.hasEditor);
    // VP.4: the VST3 fx also has a Latency param (2) for the PDC tests; VP.4b a Tail param (3) for the idle tests;
    // VP.13a a read-only Peak (4) it reports as an output parameter change (the controller-sync test); BR22.M an Echo (5).
    REQUIRE(x.params.size() == (f == PluginFormat::Vst3 ? 5u : 1u));
    CHECK(x.params[0].id == 1);
  }
}

// VP.6b: Serum 2, Lucid and LHI st1b crashed loading in a process whose thread had no OLE (the test exe; any thread
// without SDL's OleInitialize). The host enters an OLE STA before plugin code runs on a thread; the test synth refuses
// to initialise without one. A thread already in the MTA gets a clear refusal instead of a plugin crash.
TEST_CASE("plugins: loading on a thread without OLE enters an STA; an MTA thread is refused") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    const std::string fmt = fmtName(f);
    CAPTURE(fmt);
    bool described = false, created = false, sta = false;
    std::string error;
    std::thread([&] {
      const PluginDescriptor d = pqt::describeOne(pqt::synthPath(f));
      described = !d.uid.empty();
      if (!described) return;
      auto r = PluginInstance::create(d);
      created = r.ok();
      if (!r) error = r.error().message;
      APTTYPE t{};
      APTTYPEQUALIFIER q{};
      sta = SUCCEEDED(CoGetApartmentType(&t, &q)) && (t == APTTYPE_STA || t == APTTYPE_MAINSTA);
    }).join();
    CHECK(described);
    CHECK_MESSAGE(created, error);
    CHECK(sta);

    const PluginDescriptor d = pqt::describeOne(pqt::synthPath(f));
    REQUIRE(!d.uid.empty());
    bool mta = false;
    std::thread([&] {
      mta = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
      auto r = PluginInstance::create(d);  // nothing of the plugin's code runs on an MTA thread
      created = r.ok();
      error = r ? std::string() : r.error().message;
      if (mta) CoUninitialize();
    }).join();
    REQUIRE(mta);
    CHECK_FALSE(created);
    CHECK(error.find("single-threaded apartment") != std::string::npos);
  }
}

// VP.6b: LHI st1b / st4b crashed in the scanner: it opened an editor and destroyed it with no message pumped in
// between (their GUI finishes initialising in a posted message). Describing now never opens one. Lucid's createView
// overflowed the default 1 MB main-thread stack: plugin hosts link with an 8 MB reservation (the test synth's editor
// takes 3 MB of stack, so describing it here — createView for hasEditor — and every editor test depend on it).
TEST_CASE("plugins: describing opens no editor window; plugin hosts reserve 8 MB of stack") {
  ULONG_PTR lo = 0, hi = 0;
  GetCurrentThreadStackLimits(&lo, &hi);
  CHECK(hi - lo >= (ULONG_PTR(8) << 20));
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    const std::string fmt = fmtName(f);
    CAPTURE(fmt);
    auto keep = make(pqt::synthPath(f));  // the file stays loaded: its counter is readable across the describe
    auto created = pqt::pluginFn<PqTestCounterFn>(pqt::synthPath(f), "pq_test_plugin_editors_created");
    REQUIRE(created != nullptr);
    const uint64_t before = created();
    const PluginDescriptor d = pqt::describeOne(pqt::synthPath(f));
    CHECK(d.hasEditor);
    CHECK(keep->hasEditor());
    CHECK(created() == before);
  }
}

TEST_CASE("plugins: 1000 blocks under RtScope; events arrive with their sample offsets") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    const std::string fmt = fmtName(f);
    CAPTURE(fmt);
    const std::string path = pqt::synthPath(f);
    auto p = make(path);
    REQUIRE(p->activate(kRate, kBlock).ok());
    pqt::drainLog(path);  // activation noise

    // A fixed script: note on (block 0, offset 10), tuning +1 st (block 1, offset 5), bend 0.25 on channel 0
    // (block 2, offset 7), gain param point (block 3, offset 3), then a note on / off every 10 blocks.
    std::vector<std::vector<PluginEvent>> script(1000);
    script[0] = {noteOn(10, 69, 1)};
    PluginEvent tune;
    tune.offset = 5;
    tune.kind = PluginEvent::Kind::NoteExpression;
    tune.expr = NoteExpr::Tuning;
    tune.key = 69;
    tune.noteId = 1;
    tune.value = 1.0;
    script[1] = {tune};
    PluginEvent bend;
    bend.offset = 7;
    bend.kind = PluginEvent::Kind::ChannelBend;
    bend.channel = 0;
    bend.value = 0.25;
    script[2] = {bend};
    PluginEvent gain;
    gain.offset = 3;
    gain.kind = PluginEvent::Kind::Param;
    gain.paramId = 1;
    gain.value = 0.75;
    script[3] = {gain};
    for (uint32_t b = 10; b < 1000; b += 10) script[b] = {noteOff(0, 69, int(b / 10)), noteOn(100, 69, int(b / 10) + 1)};

    Stereo out;
    pq::alloc_trap::ExpectViolations expect;
    bool trappedAfterEachCall = true;
    uint32_t bad = 0;
    {
      pq::RtScope rt;
      for (uint32_t b = 0; b < 1000; ++b) {
        const auto& ev = script[b];
        if (p->process(block(out, ev.data(), uint32_t(ev.size()))) != ProcessStatus::Ok) ++bad;
        trappedAfterEachCall &= pq::inRtScope();
      }
    }
    CHECK(expect.count() == 0);  // pqdaw's side of 1000 blocks did not allocate
    CHECK(trappedAfterEachCall);
    CHECK(bad == 0);
    CHECK(p->droppedEvents() == 0);

    const auto log = pqt::drainLog(path);
    bool sawOn = false, sawTune = false, sawBend = false, sawGain = false;
    uint32_t ons = 0;
    for (const PqTestLogEntry& e : log) {
      if (e.kind == kPqLogNoteOn) {
        ++ons;
        if (e.block == 0) sawOn = e.offset == 10 && e.key == 69 && e.noteId == 1;
      }
      if (e.kind == kPqLogExpression && e.block == 1)
        sawTune = e.offset == 5 && e.expr == 2 && std::abs(e.value - 1.0) < 1e-6;
      if (e.kind == kPqLogBend && e.block == 2) sawBend = e.offset == 7 && e.channel == 0 && std::abs(e.value - 0.25) < 1e-3;
      if (e.kind == kPqLogParam && e.block == 3 && e.paramId == 1) sawGain = e.offset == 3 && std::abs(e.value - 0.75) < 1e-9;
    }
    CHECK(sawOn);
    CHECK(sawTune);
    CHECK(sawBend);
    CHECK(sawGain);
    CHECK(ons == 100);
    p->deactivate();
  }
}

TEST_CASE("plugins: pitch follows note-expression tuning and channel bend") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    const std::string fmt = fmtName(f);
    CAPTURE(fmt);
    auto p = make(pqt::synthPath(f));
    REQUIRE(p->activate(kRate, kBlock).ok());
    Stereo out;
    const PluginEvent on = noteOn(0, 69, 7);
    p->process(block(out, &on, 1));
    CHECK(measureHz(*p, 188) == doctest::Approx(440.0).epsilon(0.002));
    PluginEvent tune;
    tune.kind = PluginEvent::Kind::NoteExpression;
    tune.expr = NoteExpr::Tuning;
    tune.key = 69;
    tune.noteId = 7;
    tune.value = 0.5;  // +50 cents
    p->process(block(out, &tune, 1));
    CHECK(measureHz(*p, 188) == doctest::Approx(440.0 * std::exp2(0.5 / 12)).epsilon(0.002));
    PluginEvent bend;
    bend.kind = PluginEvent::Kind::ChannelBend;
    bend.value = 0.25;  // × 48 st = +12 st
    p->process(block(out, &bend, 1));
    CHECK(measureHz(*p, 188) == doctest::Approx(880.0 * std::exp2(0.5 / 12)).epsilon(0.002));
  }
}

TEST_CASE("plugins: state round trip and params") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    const std::string fmt = fmtName(f);
    CAPTURE(fmt);
    auto p = make(pqt::synthPath(f));
    REQUIRE(p->activate(kRate, kBlock).ok());
    REQUIRE(p->paramCount() >= 3);
    auto info = p->paramInfo(0);
    REQUIRE(info.ok());
    CHECK(info->id == 1);
    Stereo out;
    for (int i = 0; i < 5; ++i) {
      const PluginEvent on = noteOn(0, 60 + i, i);
      p->process(block(out, &on, 1));
    }
    p->setParam(1, 0.8);
    p->process(block(out));
    CHECK(p->getParam(1) == doctest::Approx(0.8));
    CHECK(p->getParam(3) == doctest::Approx(0.005));  // 5 note-ons

    auto blob = p->saveState();
    REQUIRE(blob.ok());
    CHECK(blob->size() > 4);
    for (int i = 0; i < 3; ++i) {
      const PluginEvent on = noteOn(0, 70 + i, 10 + i);
      p->process(block(out, &on, 1));
    }
    p->setParam(1, 0.3);
    p->process(block(out));
    CHECK(p->getParam(3) == doctest::Approx(0.008));
    CHECK(p->getParam(1) == doctest::Approx(0.3));

    REQUIRE(p->loadState(*blob).ok());
    CHECK(p->getParam(3) == doctest::Approx(0.005));
    CHECK(p->getParam(1) == doctest::Approx(0.8));

    // A second instance restores the same state.
    auto q = make(pqt::synthPath(f));
    REQUIRE(q->loadState(*blob).ok());
    CHECK(q->getParam(1) == doctest::Approx(0.8));
    CHECK(q->getParam(3) == doctest::Approx(0.005));
    // The other format's state is refused.
    std::vector<uint8_t> junk = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK_FALSE(q->loadState(junk).ok());
  }
}

TEST_CASE("plugins: latency change is requested, applied on restart, and delays the output") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    const std::string fmt = fmtName(f);
    CAPTURE(fmt);
    auto p = make(pqt::synthPath(f));
    REQUIRE(p->activate(kRate, kBlock).ok());
    CHECK(p->latency() == 0);
    p->pumpMainThread();
    p->setParam(2, 64.0 / 4096.0);
    Stereo out;
    p->process(block(out));
    const uint32_t flags = p->pumpMainThread();
    // VST3: restartComponent(kLatencyChanged); CLAP: request_restart (latency changes need a restart while active).
    CHECK((flags & (request::kLatencyChanged | request::kRestart)) != 0);
    p->deactivate();
    REQUIRE(p->activate(kRate, kBlock).ok());
    CHECK(p->latency() == 64);
    // The note starts 64 frames late.
    const PluginEvent on = noteOn(0, 69, 1);
    p->process(block(out, &on, 1));
    int firstNonZero = -1;
    for (int i = 0; i < int(kBlock); ++i)
      if (out.l[size_t(i)] != 0.0f) { firstNonZero = i; break; }
    CHECK(firstNonZero == 65);  // sin(0) = 0 at frame 64, the first non-zero sample one later
    CHECK(p->tail() == 0);
  }
}

TEST_CASE("plugins: CLAP request_callback reaches on_main_thread through the pump") {
  const std::string path = pqt::synthPath(PluginFormat::Clap);
  auto p = make(path);
  REQUIRE(p->activate(kRate, kBlock).ok());
  pqt::drainLog(path);
  Stereo out;
  const PluginEvent on = noteOn(0, 69, 1);
  p->process(block(out, &on, 1));
  CHECK((p->requests().peekFlags() & request::kCallback) != 0);
  CHECK((p->pumpMainThread() & request::kCallback) != 0);
  bool ran = false;
  for (const auto& e : pqt::drainLog(path)) ran |= e.kind == kPqLogMainThread;
  CHECK(ran);
  CHECK(p->requests().peekFlags() == 0);
}

TEST_CASE("plugins: fx sums the sidechain into the gained input") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    const std::string fmt = fmtName(f);
    CAPTURE(fmt);
    auto p = make(pqt::fxPath(f));
    REQUIRE(p->activate(kRate, kBlock).ok());
    std::vector<float> in(kBlock, 0.5f), sc(kBlock, 0.25f);
    const float* ins[2] = {in.data(), in.data()};
    const float* scs[2] = {sc.data(), sc.data()};
    Stereo out;
    ProcessBlock b = block(out);
    b.in = ins;
    b.inChannels = 2;
    b.sidechain = scs;
    b.sidechainChannels = 2;
    REQUIRE(p->process(b) == ProcessStatus::Ok);
    CHECK(out.l[17] == doctest::Approx(0.75f));
    CHECK(out.r[200] == doctest::Approx(0.75f));
    p->setParam(1, 1.0);  // ×2
    p->process(b);
    CHECK(out.l[3] == doctest::Approx(1.25f));
    // In place: the output buffers are the input buffers.
    std::vector<float> l(kBlock, 0.5f), r(kBlock, 0.5f);
    float* io[2] = {l.data(), r.data()};
    ProcessBlock ip = b;
    ip.in = io;
    ip.out = io;
    p->process(ip);
    CHECK(l[100] == doctest::Approx(1.25f));
    CHECK(r[100] == doctest::Approx(1.25f));
  }
}

// Its Peak comes as a ramp of 17 points in a block of 256: more than the host keeps of what a plugin reports.
TEST_CASE("OPT I6 plugins: of the values a plugin reports in a block the last one arrives, however many points it wrote") {
  auto p = make(pqt::fxPath(PluginFormat::Vst3));
  REQUIRE(p->activate(kRate, kBlock).ok());
  for (const float level : {0.5f, 0.25f}) {
    CAPTURE(level);
    std::vector<float> in(kBlock, level);
    const float* ins[2] = {in.data(), in.data()};
    Stereo out;
    ProcessBlock b = block(out);
    b.in = ins;
    b.inChannels = 2;
    REQUIRE(p->process(b) == ProcessStatus::Ok);
    uint32_t reported = 0;
    ParamEdit e;
    while (p->requests().popEdit(e)) {
      if (e.kind != ParamEdit::Kind::Output) continue;
      ++reported;
      CHECK(e.paramId == 4);
      CHECK(e.value == doctest::Approx(level));
    }
    CHECK(reported == 1);
  }
}

TEST_CASE("AQ.13 plugins: a mono input hears both channels, a mono output is heard in both; stereo is asked for") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap})
    for (const uint32_t mode : {uint32_t(kPqFxMonoOnly), uint32_t(kPqFxMonoAtFirst)}) {
      const std::string fmt = fmtName(f);
      CAPTURE(fmt);
      CAPTURE(mode);
      auto loaded = make(pqt::fxPath(f));  // (the file stays loaded: its mode)
      auto setMono = pqt::pluginFn<PqTestFxMonoFn>(pqt::fxPath(f), "pq_test_fx_set_mono");
      REQUIRE(setMono != nullptr);
      setMono(mode);
      auto p = make(pqt::fxPath(f));
      setMono(kPqFxStereo);
      CHECK(p->descriptor().mainIn == 1);
      REQUIRE(p->activate(kRate, kBlock).ok());
      std::vector<float> l(kBlock, 0.0f), r(kBlock, 0.5f), sl(kBlock, 0.0f);
      const float* ins[2] = {l.data(), r.data()};
      const float* scs[2] = {sl.data(), sl.data()};
      Stereo out;
      ProcessBlock b = block(out);
      b.in = ins;
      b.inChannels = 2;
      b.sidechain = scs;
      b.sidechainChannels = 2;
      ProcessStatus status = ProcessStatus::Error;
      const uint64_t violations = pq::alloc_trap::countRtViolations([&] { status = p->process(b); });
      CHECK(status == ProcessStatus::Ok);
      CHECK(violations == 0);
      const bool stereo = f == PluginFormat::Vst3 && mode == kPqFxMonoAtFirst;
      CHECK(out.l[100] == doctest::Approx(stereo ? 0.0f : 0.25f));
      CHECK(out.r[100] == doctest::Approx(stereo ? 0.5f : 0.25f));
      // The same signal in both keeps its level, in place too.
      std::vector<float> a(kBlock, 0.5f), c(kBlock, 0.5f);
      float* io[2] = {a.data(), c.data()};
      ProcessBlock ip = b;
      ip.in = io;
      ip.out = io;
      REQUIRE(p->process(ip) == ProcessStatus::Ok);
      CHECK(a[100] == doctest::Approx(0.5f));
      CHECK(c[100] == doctest::Approx(0.5f));
      // Off and on again (a new block size): as before.
      p->deactivate();
      REQUIRE(p->activate(kRate, kBlock).ok());
      REQUIRE(p->process(b) == ProcessStatus::Ok);
      CHECK(out.r[100] == doctest::Approx(stereo ? 0.5f : 0.25f));
    }
}

namespace {
struct HostWindow {
  HWND hwnd = nullptr;
  HostWindow() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"pq_tests_plugins_host";
    RegisterClassW(&wc);
    hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, -30000, -30000, 600,
                           400, nullptr, nullptr, wc.hInstance, nullptr);
  }
  ~HostWindow() { DestroyWindow(hwnd); }
};
}  // namespace

TEST_CASE("plugins: the test synth's editor attaches, resizes, logs input and opens a popup") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    const std::string fmt = fmtName(f);
    CAPTURE(fmt);
    const std::string path = pqt::synthPath(f);
    auto p = make(path);
    HostWindow host;
    REQUIRE(host.hwnd);
    REQUIRE(p->hasEditor());
    REQUIRE(p->openEditor(host.hwnd).ok());
    CHECK(p->editorOpen());
    CHECK(p->editorSize().width == 400);
    CHECK(p->editorSize().height == 300);
    CHECK(p->editorCanResize());
    const EditorSize s = p->setEditorSize(100, 500);
    CHECK(s.width == 200);  // the plugin's minimum
    CHECK(s.height == 500);

    auto editorHwnd = pqt::pluginFn<PqTestHwndFn>(path, "pq_test_plugin_editor_hwnd");
    auto popupHwnd = pqt::pluginFn<PqTestHwndFn>(path, "pq_test_plugin_popup_hwnd");
    auto pattern = pqt::pluginFn<PqTestPatternFn>(path, "pq_test_plugin_pattern_rgb");
    REQUIRE(editorHwnd);
    REQUIRE(popupHwnd);
    REQUIRE(pattern);
    HWND ed = static_cast<HWND>(editorHwnd());
    REQUIRE(ed);
    CHECK(GetParent(ed) == host.hwnd);
    RECT rc{};
    GetClientRect(ed, &rc);
    CHECK(rc.right == 200);
    CHECK(rc.bottom == 500);
    CHECK(pattern(10, 10, 200, 500) == 0xFF0000u);
    CHECK(pattern(150, 400, 200, 500) == 0xFFFFFFu);

    pqt::drainLog(path);
    SendMessageW(ed, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 20));
    SendMessageW(ed, WM_KEYDOWN, 'A', 0);
    SendMessageW(ed, WM_RBUTTONUP, 0, MAKELPARAM(30, 40));
    HWND pop = static_cast<HWND>(popupHwnd());
    REQUIRE(pop);
    CHECK(GetWindow(pop, GW_OWNER) == host.hwnd);  // owned by the editor's root window
    SendMessageW(pop, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 6));
    CHECK(popupHwnd() == nullptr);  // closed itself
    bool click = false, key = false, opened = false, popClick = false;
    for (const auto& e : pqt::drainLog(path)) {
      if (e.kind == kPqLogMouse && e.msg == WM_LBUTTONDOWN) click = e.x == 10 && e.y == 20;
      if (e.kind == kPqLogKey) key = e.msg == WM_KEYDOWN && e.wparam == 'A';
      if (e.kind == kPqLogPopupOpen) opened = true;
      if (e.kind == kPqLogPopupClick) popClick = e.x == 5 && e.y == 6;
    }
    CHECK(click);
    CHECK(key);
    CHECK(opened);
    CHECK(popClick);
    p->closeEditor();
    CHECK_FALSE(p->editorOpen());
    CHECK(editorHwnd() == nullptr);
  }
}

// VP.13a (review M2): a CLAP note-dialect plugin is Tuning by default only when the scan heard it follow the tuning
// expression: pq_test_synth in its "ignore tuning" mode still offers the note dialect but is left unverified (MPE).
TEST_CASE("VP.13a plugins: the scan hears whether a CLAP follows the tuning expression") {
  const std::string path = pqt::synthPath(PluginFormat::Clap);
  HMODULE keep = LoadLibraryW(pqt::binaryPath(path).wstring().c_str());  // (the mode lives in the loaded file)
  REQUIRE(keep != nullptr);
  auto setMode = pqt::pluginFn<PqTestSetModeFn>(path, "pq_test_plugin_set_mode");
  REQUIRE(setMode != nullptr);
  setMode(kPqModeIgnoreTuning);
  const PluginDescriptor deaf = pqt::describeOne(path);
  setMode(0);
  const PluginDescriptor hears = pqt::describeOne(path);
  FreeLibrary(keep);
  CHECK(deaf.noteExpressionTuning);  // it still takes CLAP note events
  CHECK_FALSE(deaf.noteTuningVerified);
  CHECK(hears.noteTuningVerified);
}

// VP.13a (review H1): a state blob names its plugin; another plugin's blob is refused before that plugin sees it (the
// fx's own check never fires), whatever the format; the plugin's own blob still loads.
TEST_CASE("VP.13a plugins: a state blob is refused by any other plugin") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    const std::string fmt = fmtName(f);
    CAPTURE(fmt);
    auto synth = make(pqt::synthPath(f));
    auto fx = make(pqt::fxPath(f));
    auto life = pqt::pluginFn<PqTestFxLifeFn>(pqt::fxPath(f), "pq_test_fx_lifecycle");
    REQUIRE(life != nullptr);
    PqTestFxLife buf[64];
    while (life(buf, 64) > 0) {
    }
    auto synthState = synth->saveState();
    auto fxState = fx->saveState();
    REQUIRE(synthState.ok());
    REQUIRE(fxState.ok());
    CHECK(stateIdentity(*synthState) == synth->descriptor().key());
    CHECK(stateIdentity(*fxState) == fx->descriptor().key());
    const pq::Status foreign = fx->loadState(*synthState);
    CHECK_FALSE(foreign.ok());
    CHECK(foreign.error().message.find("another plugin") != std::string::npos);
    CHECK(fx->loadState(*fxState).ok());
    uint32_t loads = 0, foreignSeen = 0;
    for (uint32_t n; (n = life(buf, 64)) > 0;)
      for (uint32_t i = 0; i < n; ++i) {
        loads += buf[i].kind == kPqFxLoadState ? 1u : 0u;
        foreignSeen += buf[i].kind == kPqFxForeignState ? 1u : 0u;
      }
    CHECK(loads == 1);
    CHECK(foreignSeen == 0);  // the synth's bytes never reached the fx
    // A blob of the same plugin in the other format is refused as well.
    auto other = make(pqt::fxPath(f == PluginFormat::Vst3 ? PluginFormat::Clap : PluginFormat::Vst3));
    CHECK_FALSE(other->loadState(*fxState).ok());
  }
}

// VP.13a (review L1): CLAP stop_processing on the audio thread — requestStop makes the next process call stop the
// plugin (marked as an audio thread) instead of processing; deactivate then has nothing to stop.
TEST_CASE("VP.13a plugins: a CLAP is stopped by its next process call after requestStop") {
  auto p = make(pqt::synthPath(PluginFormat::Clap));
  REQUIRE(p->activate(kRate, kBlock).ok());
  Stereo out;
  CHECK(p->process(block(out)) == ProcessStatus::Ok);
  CHECK(p->processingStarted());
  p->requestStop();
  CHECK(p->stopPending());
  {
    pq::alloc_trap::ExpectViolations expect;
    {
      pq::RtScope rt;
      CHECK(p->process(block(out)) == ProcessStatus::NotActive);
    }
    CHECK(expect.count() == 0);
  }
  CHECK_FALSE(p->processingStarted());
  p->deactivate();
  REQUIRE(p->activate(kRate, kBlock).ok());
  CHECK_FALSE(p->stopPending());
  CHECK(p->process(block(out)) == ProcessStatus::Ok);  // a new activation processes again
  p->deactivate();
}
