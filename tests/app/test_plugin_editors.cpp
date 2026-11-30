// VP.6 (docs/plans/VP.md "Editors (VP.6)"; ARCHITECTURE "Plugin hosting" → "Editors"): plugin editors through the app's
// editor host and the project patch view, by real dispatch (TestDriver pointer / key events into the shell), with
// pq_test_synth's editor (four quadrants: red, green / blue, white; logs mouse and key messages with client coords;
// opens a popup at the pointer on right-click):
//   picture   the captured texture drawn in the node matches the pattern at zoom 0.5, 1 and 2.3 (GPU path where the
//             renderer has the interop; CLAP draws at 2× after a zoom in: set_scale)
//   input     a click at zoom 2.3 arrives at the client point it was made over; a drag keeps its target outside the
//             node; keys reach the editor once clicked into, Esc gives them back
//   popup     the editor's right-click popup is moved to the screen point the node shows (the test maps the screen
//             off the virtual desktop: nothing appears on the user's screen)
//   capture   no session while the node is off screen
//   size      a resize request resizes the node; the node's corner resizes the editor
//   lifetime  deleting the device closes the editor and destroys its windows (none left)
// Every editor window stays off the virtual desktop (alpha 0); press-follow is off (no window under the user's cursor).
#include <doctest/doctest.h>

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../plugins/plugin_test_util.h"
#include "pq/app/editor_host.h"
#include "pq/app/plugin_pool.h"
#include "pq/app/project_link.h"
#include "pq/document/edit_ops.h"
#include "pq/document/plugin_devices.h"
#include "pq/plugins/hosted_plugin.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/texture_pool.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

using namespace pq;
using pq::plugins::PluginFormat;

namespace {

// Where the test's "screen" is: off the virtual desktop (popups moved there stay invisible).
ui::Vec2 testScreenOrigin() {
  return {static_cast<float>(GetSystemMetrics(SM_XVIRTUALSCREEN) - 6000), static_cast<float>(GetSystemMetrics(SM_YVIRTUALSCREEN) + 300)};
}

void pumpWin32() {
  MSG m;
  while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
}

struct EditorApp {
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  ui::TestDriver d{1600, 1000};
  std::unique_ptr<views::Shell> shell;
  std::unique_ptr<app::EditorHost> host;
  std::string path;
  doc::TrackId track;
  doc::DeviceId dev;

  using Tweak = std::function<void(app::EditorHost::Config&)>;
  explicit EditorApp(PluginFormat f, const Tweak& tweak = {}) : EditorApp(pqt::synthPath(f), tweak) {}
  explicit EditorApp(std::string pluginPath, const Tweak& tweak = {}) : path(std::move(pluginPath)) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    doc::IdSource ids;
    auto l = app::ProjectLink::create(c, doc::makeDefaultProject(ids));
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(*l);
    ctx = std::make_unique<views::ViewContext>(*link);
    link->attach(*ctx);
    ctx->setDeviceLibrary(&link->devices());
    doc::DocumentStore& st = ctx->store();
    auto t = doc::ops::createTrack(*ctx->doc(), st.ids(), doc::TrackKind::Midi, {}, "Synth");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    track = t->tracks[0];
    const plugins::PluginDescriptor desc = pqt::describeOne(path);
    REQUIRE_MESSAGE(!desc.uid.empty(), path);
    auto e = doc::ops::addPluginDevice(*st.current(), st.ids(), track, app::pluginRefOf(desc),
                                       desc.category == plugins::PluginCategory::Instrument, doc::kAppend);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    dev = e->devices.at(0);
    link->flush();
    REQUIRE(link->pluginPool()->find(dev) != nullptr);
    REQUIRE(link->pluginPool()->find(dev)->instance() != nullptr);

    app::EditorHost::Config ec;
    ec.displayScale = 1.0f;
    const ui::Vec2 o = testScreenOrigin();
    ec.toScreen = [o](ui::Vec2 p) { return ui::Vec2{o.x + p.x, o.y + p.y}; };
    ec.pressFollow = false;
    ec.printWindow = std::getenv("PQ_EDITOR_PRINT") != nullptr;  // the live check: the PrintWindow fallback
    if (tweak) tweak(ec);
    host = std::make_unique<app::EditorHost>(st, *link->pluginPool(), std::move(ec));
    ctx->setPluginEditors(host.get());

    auto s = views::Shell::create(d.tree(), *ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    REQUIRE(d.enableGpu().ok());
    d.step();
  }
  ~EditorApp() {
    d.tree().setRoot(std::make_unique<ui::Widget>());
    shell.reset();
    ctx->setPluginEditors(nullptr);
    host.reset();
    link->detach();
  }
  views::project_patch::ProjectPatchView& view() const {
    auto* v = views::findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const views::project_patch::Node& node() const {
    const uint32_t n = view().patch().nodeOf(dev);
    REQUIRE(n != views::project_patch::kNone);
    return view().patch().nodes[n];
  }
  plugins::PluginInstance& inst() const { return *link->pluginPool()->find(dev)->instance(); }
  HWND editorHwnd() const {
    auto fn = pqt::pluginFn<PqTestHwndFn>(path, "pq_test_plugin_editor_hwnd");
    return fn ? static_cast<HWND>(fn()) : nullptr;
  }
  HWND popupHwnd() const {
    auto fn = pqt::pluginFn<PqTestHwndFn>(path, "pq_test_plugin_popup_hwnd");
    return fn ? static_cast<HWND>(fn()) : nullptr;
  }
  // A few frames with the Win32 queue and the host pumped in between.
  void frames(int n = 3) {
    for (int i = 0; i < n; ++i) {
      pumpWin32();
      host->pump();
      d.advance(1.0 / 60.0);
      d.step();
    }
  }
  // Frames until a captured frame was drawn after `taken` (WGC delivers on its own thread; ≤ 3 s).
  bool waitPicture(uint64_t taken) {
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3)) {
      frames(1);
      (void)d.render();  // a submitted frame (the renderer takes the shared texture's mutex in its submit)
      if (host->stats().framesTaken > taken) {
        frames(2);
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }
  // Zoom `z` with the node's editor at the canvas's top-left + 40 px.
  void zoomTo(double z) {
    const views::project_patch::Node& n = node();
    views::circuit::CircuitCanvas::View v;
    v.zoom = z;
    v.x = n.x - 40.0 / z;
    v.y = n.y - 40.0 / z;
    view().canvas().setView(v);
    d.tree().layoutNow();
    frames(2);
    d.advance(0.5);  // the zoom settles (the faces prepare at it)
    frames(3);
  }
  // Device px of editor point (x, y) in world units from the editor's top-left.
  ui::Vec2 at(float x, float y) const {
    const views::project_patch::Node& n = node();
    return view().canvas().toDevice({n.x + x * n.scale, n.y + (views::project_patch::metrics::kEditorTitleH + y) * n.scale});
  }
};

uint32_t rgbAt(const ui::Image& img, ui::Vec2 p) {
  const uint32_t x = static_cast<uint32_t>(std::lround(p.x)), y = static_cast<uint32_t>(std::lround(p.y));
  REQUIRE(x < img.width);
  REQUIRE(y < img.height);
  const uint8_t* px = &img.rgba[(size_t(y) * img.width + x) * 4];
  return (uint32_t(px[0]) << 16) | (uint32_t(px[1]) << 8) | px[2];
}

bool nearRgb(uint32_t a, uint32_t b, int tol = 24) {
  for (int s = 0; s < 24; s += 8)
    if (std::abs(int((a >> s) & 0xFF) - int((b >> s) & 0xFF)) > tol) return false;
  return true;
}

// The pattern at the centres of the four quadrants of a w × h editor (world units), as drawn once every frame the
// editor sent is on the screen (submitted frames: the renderer takes each shared texture's mutex in its submit).
void checkPattern(EditorApp& a, float w, float h) {
  // (WGC sends a frame some ms after the editor painted: settled = no frame pending for 100 ms)
  for (int i = 0, quiet = 0; i < 400 && quiet < 20; ++i) {
    a.frames(1);
    (void)a.d.render();
    quiet = a.host->framePending(a.dev) ? 0 : quiet + 1;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  a.frames(1);
  auto img = a.d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const struct {
    float fx, fy;
    uint32_t rgb;
  } q[] = {{0.25f, 0.25f, 0xFF0000u}, {0.75f, 0.25f, 0x00FF00u}, {0.25f, 0.75f, 0x0000FFu}, {0.75f, 0.75f, 0xFFFFFFu}};
  for (const auto& c : q) {
    const uint32_t got = rgbAt(*img, a.at(c.fx * w, c.fy * h));
    CAPTURE(c.fx);
    CAPTURE(c.fy);
    CHECK_MESSAGE(nearRgb(got, c.rgb), "got 0x" << std::hex << got << " want 0x" << c.rgb);
    if (!nearRgb(got, c.rgb) && std::getenv("PQ_EDITOR_DUMP")) {
      const std::vector<uint8_t> png = ui::encodePng(*img);
      FILE* fp = std::fopen(std::getenv("PQ_EDITOR_DUMP"), "wb");
      if (fp) {
        std::fwrite(png.data(), 1, png.size(), fp);
        std::fclose(fp);
      }
      std::fprintf(stderr, "scale %g node %g %g %g %g at %g %g\n", a.host->editorScale(a.dev), a.node().x, a.node().y, a.node().w, a.node().h,
                   a.at(c.fx * w, c.fy * h).x, a.at(c.fx * w, c.fy * h).y);
    }
  }
}

}  // namespace

TEST_CASE("VP.6 editors: a node editor is captured, drawn at zoom 0.5 / 1 / 2.3, takes input, places popups, resizes, closes") {
  for (PluginFormat f : {PluginFormat::Clap, PluginFormat::Vst3}) {
    const char* fmt = f == PluginFormat::Vst3 ? "vst3" : "clap";
    CAPTURE(fmt);
    const uint32_t windowsBefore = app::EditorHost::liveWindows();
    EditorApp a(f);
    REQUIRE(a.host->hasEditor(a.dev));
    a.host->setMode(a.dev, doc::PluginEditorMode::Node);
    CHECK(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Node);
    a.frames(2);
    // The hidden host: a layered, alpha-0 popup off the virtual desktop, the editor its child.
    HWND hostWnd = static_cast<HWND>(a.host->hostWindow(a.dev));
    REQUIRE(hostWnd != nullptr);
    CHECK(IsWindow(hostWnd));
    CHECK((GetWindowLongPtrW(hostWnd, GWL_EXSTYLE) & WS_EX_LAYERED) != 0);
    RECT hr{};
    GetWindowRect(hostWnd, &hr);
    CHECK(hr.right < GetSystemMetrics(SM_XVIRTUALSCREEN));
    HWND ed = a.editorHwnd();
    REQUIRE(ed != nullptr);
    CHECK(GetParent(ed) == hostWnd);
    REQUIRE(a.host->nodeSize(a.dev).has_value());
    CHECK(a.host->nodeSize(a.dev)->x == doctest::Approx(400.0f));
    CHECK(a.host->nodeSize(a.dev)->y == doctest::Approx(300.0f));
    // The view lays the block out at the editor's size, drawn as its face.
    CHECK(a.node().editor);
    CHECK(a.node().editorW == doctest::Approx(400.0f));

    // ---- picture at zoom 1, 0.5, 2.3 ----
    a.zoomTo(1.0);
    CHECK(a.host->capturing(a.dev));
    REQUIRE(a.waitPicture(0));
    checkPattern(a, 400.0f, 300.0f);
    const bool interop = a.d.resources().images != nullptr && a.d.resources().images->sharedSupported();
    a.zoomTo(0.5);
    checkPattern(a, 400.0f, 300.0f);

    // ---- size: a resize request (VST3 resizeView / CLAP request_resize land here), the node follows ----
    a.zoomTo(1.0);
    uint64_t taken = a.host->stats().framesTaken;
    a.inst().setEditorSize(500, 350);
    a.inst().requests().raiseGuiResize(500, 350);
    a.frames(3);
    CHECK(a.host->nodeSize(a.dev)->x == doctest::Approx(500.0f));
    CHECK(a.node().editorW == doctest::Approx(500.0f));
    CHECK(a.node().editorH == doctest::Approx(350.0f));
    REQUIRE(a.waitPicture(taken));
    checkPattern(a, 500.0f, 350.0f);
    // (VP.6b: the first frame was looked at on the CPU (the probe); every later one is copied on the GPU)
    if (interop) CHECK(a.host->stats().gpuFrames > 0);
    // ... and the node's corner resizes the editor (by real dispatch: a drag of the grip).
    {
      const views::project_patch::Node& n = a.node();
      const ui::Vec2 corner = a.view().canvas().toDevice({n.x + n.w - 3.0f, n.y + n.h - 3.0f});
      a.d.drag(corner, {corner.x - 100.0f, corner.y - 50.0f}, 4);
      a.frames(3);
      CHECK(a.host->nodeSize(a.dev)->x == doctest::Approx(400.0f).epsilon(0.02));
      CHECK(a.host->nodeSize(a.dev)->y == doctest::Approx(300.0f).epsilon(0.02));
      RECT rc{};
      GetClientRect(a.editorHwnd(), &rc);
      CHECK(rc.right == 400);
      CHECK(rc.bottom == 300);
    }

    // ---- zoom 2.3: the CLAP editor draws at 2× (the cap: 2 × the display scale), the VST3 one is magnified ----
    taken = a.host->stats().framesTaken;
    a.zoomTo(2.3);
    const float scale = a.host->editorScale(a.dev);
    if (f == PluginFormat::Clap) {
      CHECK(scale == doctest::Approx(2.0f));
      RECT rc{};
      GetClientRect(a.editorHwnd(), &rc);
      CHECK(rc.right == 800);  // more texels, the same node
      CHECK(rc.bottom == 600);
    } else {
      CHECK(scale == doctest::Approx(1.0f));
    }
    CHECK(a.host->nodeSize(a.dev)->x == doctest::Approx(400.0f).epsilon(0.02));
    if (f == PluginFormat::Clap) REQUIRE(a.waitPicture(taken));
    a.frames(3);
    checkPattern(a, 400.0f, 300.0f);

    // ---- input at zoom 2.3: a click arrives at the client point under it ----
    ed = a.editorHwnd();
    pqt::drainLog(a.path);
    a.d.click(a.at(30.0f, 40.0f));
    a.frames(1);
    bool down = false, up = false;
    for (const auto& e : pqt::drainLog(a.path)) {
      if (e.kind != kPqLogMouse) continue;
      if (e.msg == WM_LBUTTONDOWN) {
        down = true;
        CHECK(std::abs(e.x - std::lround(30.0f * scale)) <= 1);
        CHECK(std::abs(e.y - std::lround(40.0f * scale)) <= 1);
      }
      if (e.msg == WM_LBUTTONUP) up = true;
    }
    CHECK(down);
    CHECK(up);
    // Keys after the click (the node holds them); Esc gives them back.
    pqt::drainLog(a.path);
    a.d.keyDown(static_cast<ui::Key>('k'));
    a.d.keyUp(static_cast<ui::Key>('k'));
    a.d.keyDown(ui::key::kEscape);
    a.d.keyUp(ui::key::kEscape);
    a.d.keyDown(static_cast<ui::Key>('j'));
    a.d.keyUp(static_cast<ui::Key>('j'));
    bool k = false, j = false;
    for (const auto& e : pqt::drainLog(a.path))
      if (e.kind == kPqLogKey && e.msg == WM_KEYDOWN) {
        k = k || e.wparam == 'K';
        j = j || e.wparam == 'J';
      }
    CHECK(k);
    CHECK_FALSE(j);

    // A drag keeps its target: pressed in the editor, moved out past the node's right edge, released there.
    pqt::drainLog(a.path);
    {
      const ui::Vec2 from = a.at(380.0f, 100.0f), to = a.at(470.0f, 120.0f);
      a.d.down(from);
      a.d.move({(from.x + to.x) * 0.5f, (from.y + to.y) * 0.5f});
      a.d.move(to);
      a.d.up(to);
      a.frames(1);
      bool outside = false, released = false;
      for (const auto& e : pqt::drainLog(a.path)) {
        if (e.kind != kPqLogMouse) continue;
        if (e.msg == WM_MOUSEMOVE && e.x > std::lround(400.0f * scale)) outside = true;
        if (e.msg == WM_LBUTTONUP && e.x > std::lround(400.0f * scale)) released = true;
      }
      CHECK(outside);
      CHECK(released);
    }

    // ---- popup: the right-click menu goes where the node shows the point it opened at ----
    {
      a.zoomTo(1.0);
      const uint64_t moved = a.host->stats().popupsMoved;
      const ui::Vec2 p = a.at(60.0f, 50.0f);
      a.d.click(p, ui::mod::kNone, ui::PointerButton::Right);
      a.frames(2);
      HWND pop = a.popupHwnd();
      REQUIRE(pop != nullptr);
      CHECK(a.host->stats().popupsMoved > moved);
      RECT pr{};
      GetWindowRect(pop, &pr);
      const ui::Vec2 o = testScreenOrigin();
      CHECK(std::abs(pr.left - std::lround(o.x + p.x)) <= 2);
      CHECK(std::abs(pr.top - std::lround(o.y + p.y)) <= 2);
      SendMessageW(pop, WM_KEYDOWN, VK_ESCAPE, 0);  // closes itself
      a.frames(1);
      CHECK(a.popupHwnd() == nullptr);
    }

    // ---- capture: none while the node is off screen ----
    {
      views::circuit::CircuitCanvas::View v = a.view().canvas().view();
      v.x += 20000.0;
      a.view().canvas().setView(v);
      a.d.tree().layoutNow();
      a.frames(3);
      CHECK_FALSE(a.host->capturing(a.dev));
      a.zoomTo(1.0);
      CHECK(a.host->capturing(a.dev));
    }

    // ---- lifetime: the device deleted → the editor closed, its windows gone, before the instance ----
    {
      const doc::DeviceId one[1] = {a.dev};
      auto e = doc::ops::deleteDevices(*a.ctx->doc(), one);
      REQUIRE(e.ok());
      REQUIRE(a.ctx->store().dispatch(e->command).ok());
      a.link->flush();
      a.frames(2);
      CHECK_FALSE(IsWindow(hostWnd));
      CHECK(a.host->hostWindow(a.dev) == nullptr);
      CHECK(app::EditorHost::liveWindows() == windowsBefore);
      // Undo brings the device back with its editor in its node.
      REQUIRE(a.ctx->store().undo());
      a.link->flush();
      a.frames(2);
      CHECK(a.host->hostWindow(a.dev) != nullptr);
    }
  }
}

TEST_CASE("VP.6 editors: Window mode — an owned top-level window at its saved place; closing it turns the editor off") {
  EditorApp a(PluginFormat::Clap);
  const uint32_t windowsBefore = app::EditorHost::liveWindows();
  // Placed off the virtual desktop (the test shows nothing on the user's screen).
  doc::PluginEditorView v;
  v.mode = doc::PluginEditorMode::Off;
  v.placed = true;
  v.x = GetSystemMetrics(SM_XVIRTUALSCREEN) - 3000;
  v.y = GetSystemMetrics(SM_YVIRTUALSCREEN) + 100;
  a.ctx->store().view().pluginEditors[a.dev.value] = v;
  a.host->setMode(a.dev, doc::PluginEditorMode::Window);
  HWND w = static_cast<HWND>(a.host->hostWindow(a.dev));
  REQUIRE(w != nullptr);
  CHECK(IsWindowVisible(w));
  CHECK((GetWindowLongPtrW(w, GWL_STYLE) & WS_CAPTION) != 0);
  RECT r{};
  GetWindowRect(w, &r);
  CHECK(r.left == v.x);
  CHECK(r.top == v.y);
  RECT c{};
  GetClientRect(w, &c);
  CHECK(c.right == 400);
  CHECK(c.bottom == 300);
  CHECK(GetParent(a.editorHwnd()) == w);
  CHECK_FALSE(a.host->nodeSize(a.dev).has_value());  // not a node: the block stays a plain block
  a.frames(2);
  CHECK_FALSE(a.node().editor);
  SendMessageW(w, WM_CLOSE, 0, 0);
  a.frames(2);
  CHECK(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Off);
  CHECK_FALSE(IsWindow(w));
  CHECK(app::EditorHost::liveWindows() == windowsBefore);
  CHECK(a.ctx->store().view().pluginEditors.at(a.dev.value).placed);  // its place kept for the next time
}

// VP.6b (Q339): OpenGL editors (MeldaProduction, Addictive Drums 2, Squash, Poly Flanger, LHI st1b / st4b) send nothing
// to a hidden host — layered, cloaked or plain on the screen alike (measured, REVIEW). Until a node editor shows it
// draws (a frame not one flat colour, or kLiveFrames frames arriving: a meter drawing a flat picture) its frames are
// looked at on the CPU and not shown; probeSeconds without that → a Window, the plugin's "always in a window" flag and
// a status message; so does an editor with an OpenGL child (a pixel format set; Pigments draws its frame with GDI, the
// rest with OpenGL). The test synth draws (0), draws nothing (2), draws one flat colour over and over (3), or draws
// with an OpenGL child over half of it (4).
TEST_CASE("VP.6b editors: a node editor that draws nothing opens in a Window; a flat but live one stays") {
  for (PluginFormat f : {PluginFormat::Clap, PluginFormat::Vst3}) {
    const char* fmt = f == PluginFormat::Vst3 ? "vst3" : "clap";
    CAPTURE(fmt);
    std::map<std::string, bool> windowOnly;
    std::vector<std::string> status;
    const auto tweak = [&](app::EditorHost::Config& c) {
      c.probeSeconds = 0.5;
      c.windowOnly = [&](const std::string& k) { return windowOnly[k]; };
      c.setWindowOnly = [&](const std::string& k, bool on) { windowOnly[k] = on; };
      c.status = [&](const std::string& m) { status.push_back(m); };
    };
    const auto settle = [](EditorApp& a, double seconds) {
      const auto t0 = std::chrono::steady_clock::now();
      while (std::chrono::steady_clock::now() - t0 < std::chrono::duration<double>(seconds)) {
        a.frames(1);
        (void)a.d.render();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    };
    const uint32_t windowsBefore = app::EditorHost::liveWindows();
    for (uint32_t mode : {0u, 3u, 2u, 4u}) {
      CAPTURE(mode);
      windowOnly.clear();
      status.clear();
      EditorApp a(f, tweak);
      auto draw = pqt::pluginFn<PqTestSetModeFn>(a.path, "pq_test_plugin_set_editor_draw");
      REQUIRE(draw != nullptr);
      draw(mode);
      // (a Window placed off the virtual desktop: nothing shows on the user's screen)
      doc::PluginEditorView v;
      v.placed = true;
      v.x = GetSystemMetrics(SM_XVIRTUALSCREEN) - 3000;
      v.y = GetSystemMetrics(SM_YVIRTUALSCREEN) + 100;
      a.ctx->store().view().pluginEditors[a.dev.value] = v;
      a.host->setMode(a.dev, doc::PluginEditorMode::Node);
      a.zoomTo(1.0);
      const std::string key = std::string(fmt) + ":" + pqt::describeOne(a.path).uid;
      if (mode == 0) {  // draws: shown from its first frame (looked at on the CPU once), the GPU path after
        REQUIRE(a.waitPicture(0));
        CHECK(a.host->drawn(a.dev));
        CHECK(a.host->stats().probeFrames == 1);
        settle(a, 0.7);
        CHECK(a.host->stats().probesFailed == 0);
        CHECK(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Node);
      } else if (mode == 3) {  // flat, but redrawn all the time: drawn, it stays in its node
        settle(a, 0.9);
        CHECK(a.host->drawn(a.dev));
        CHECK(a.host->stats().probesFailed == 0);
        CHECK(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Node);
        CHECK_FALSE(windowOnly[key]);
      } else {  // nothing (2) / an OpenGL child (4): a Window with the flag and a message
        if (mode == 2) {  // nothing shown while probing
          settle(a, 0.2);
          CHECK_FALSE(a.host->drawn(a.dev));
          CHECK(a.host->stats().framesTaken == 0);
          CHECK(a.host->nodeSize(a.dev).has_value());
        }
        settle(a, 0.6);
        CHECK(a.host->stats().openGlFound == (mode == 4 ? 1u : 0u));
        CHECK(a.host->stats().probesFailed == 1);
        CHECK(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Window);
        HWND w = static_cast<HWND>(a.host->hostWindow(a.dev));
        REQUIRE(w != nullptr);
        CHECK((GetWindowLongPtrW(w, GWL_STYLE) & WS_CAPTION) != 0);
        CHECK(GetParent(a.editorHwnd()) == w);
        CHECK(windowOnly[key]);
        REQUIRE(status.size() == 1);
        CHECK(status[0].find("opens in a window") != std::string::npos);
        CHECK((status[0].find("OpenGL") != std::string::npos) == (mode == 4));
        // The flag holds: In Node opens a Window.
        a.host->setMode(a.dev, doc::PluginEditorMode::Off);
        a.frames(2);
        a.host->setMode(a.dev, doc::PluginEditorMode::Node);
        CHECK(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Window);
      }
      a.host->setMode(a.dev, doc::PluginEditorMode::Off);
      a.frames(2);
      draw(0);
    }
    CHECK(app::EditorHost::liveWindows() == windowsBefore);
  }
}

// Cost (recorded in PROGRESS / REVIEW): an 800 × 600 editor redrawn every frame — the CPU time of taking a captured
// frame onto the GPU (EditorCapture::into + the renderer's queueing; the copy and the mips run on the GPU) on the GPU
// path and on the CPU readback path — and a static editor: no frames arrive, nothing is taken, nothing uploaded.
TEST_CASE("VP.6 editors: capture cost of an 800 x 600 editor; a static editor costs nothing" * doctest::test_suite("perf")) {
  EditorApp a(PluginFormat::Clap);
  a.host->setMode(a.dev, doc::PluginEditorMode::Node);
  a.frames(2);
  a.inst().setEditorSize(800, 600);
  a.inst().requests().raiseGuiResize(800, 600);
  a.frames(3);
  a.zoomTo(0.75);
  REQUIRE(a.waitPicture(0));
  HWND ed = a.editorHwnd();
  REQUIRE(ed != nullptr);
  for (int path = 0; path < 2; ++path) {
    double us = 0.0;
    uint32_t n = 0;
    const uint64_t gpu0 = a.host->stats().gpuFrames;
    for (int i = 0; i < 60; ++i) {
      const uint64_t taken = a.host->stats().framesTaken;
      InvalidateRect(ed, nullptr, TRUE);
      UpdateWindow(ed);
      if (!a.waitPicture(taken)) continue;
      us += a.host->stats().lastIntoMicros;
      ++n;
    }
    MESSAGE((path == 0 ? "GPU path" : "CPU path") << ": " << n << " frames, " << (n ? us / n : 0.0)
                                                  << " us CPU per frame (capture -> texture), gpu frames " << a.host->stats().gpuFrames - gpu0);
    CHECK(n > 40);
    a.host->setGpuPath(false);  // the CPU readback path next
  }
  // Static: one second with nothing redrawn.
  a.frames(3);
  const uint64_t taken = a.host->stats().framesTaken;
  const auto t0 = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1)) {
    a.frames(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
  }
  MESSAGE("static editor: " << a.host->stats().framesTaken - taken << " frames taken in 1 s");
  CHECK(a.host->stats().framesTaken - taken <= 1);
}


// The live check with the machine's own plugins (VP.6, VP.6b; not in any tier: PQ_REAL_PLUGINS="<file>;<file>…",
// pictures into PQ_REAL_DUMP/<name>.png). Each file: described and inserted in this process (a crash here is a host
// bug to find), an instrument played (a note on key 60 for 0.5 s on the calling thread, the output's peak), its editor
// as a node — the placement that drew, how much of it is lit, a click in the middle, a drag from 40 % to 60 % width, a
// right-click (a popup or menu: counted, then closed), a zoom to 1.5 (the editor's scale) — and as a Window. One line
// per plugin.
namespace {
VOID CALLBACK closeMenus(HWND, UINT, UINT_PTR id, DWORD) {
  KillTimer(nullptr, id);
  EndMenu();  // a context menu's modal loop (TrackPopupMenu) started by the right-click
}
}  // namespace

TEST_CASE("VP.6 editors: live check with installed plugins (PQ_REAL_PLUGINS)" * doctest::skip(std::getenv("PQ_REAL_PLUGINS") == nullptr)) {
  std::string list = std::getenv("PQ_REAL_PLUGINS");
  const char* dump = std::getenv("PQ_REAL_DUMP");
  for (size_t at = 0; at < list.size();) {
    size_t end = list.find(';', at);
    if (end == std::string::npos) end = list.size();
    const std::string file = list.substr(at, end - at);
    at = end + 1;
    if (file.empty()) continue;
    CAPTURE(file);
    const plugins::PluginDescriptor desc = pqt::describeOne(file);
    if (desc.uid.empty()) {
      MESSAGE(file << ": not described (not loadable here)");
      continue;
    }
    std::vector<std::string> status;
    EditorApp a(file, [&](app::EditorHost::Config& c) { c.status = [&](const std::string& m) { status.push_back(m); }; });
    const std::string name = desc.name;
    std::string line = name + ":";
    // ---- notes (an instrument): key 60 for 0.5 s, the peak of its output ----
    if (desc.category == plugins::PluginCategory::Instrument) {
      std::vector<float> l(64), r(64);
      float* out[2] = {l.data(), r.data()};
      float peak = 0.0f;
      plugins::ProcessStatus st = plugins::ProcessStatus::Ok;
      for (int b = 0; b < 750; ++b) {  // 1 s at 48 kHz / 64 (within any engine block)
        plugins::PluginEvent ev;
        ev.key = 60;
        ev.value = 0.8;
        ev.kind = b == 0 ? plugins::PluginEvent::Kind::NoteOn : plugins::PluginEvent::Kind::NoteOff;
        plugins::ProcessBlock blk;
        blk.frames = 64;
        blk.out = out;
        blk.outChannels = 2;
        blk.events = &ev;
        blk.eventCount = (b == 0 || b == 375) ? 1 : 0;
        blk.transport.playing = true;
        blk.transport.tempo = 120.0;
        const plugins::ProcessStatus got = a.inst().process(blk);
        if (got != plugins::ProcessStatus::Ok) st = got;
        for (float s : l) peak = std::max(peak, std::fabs(s));
        if (b % 64 == 0) a.frames(1);  // plugins that load samples on their main thread
      }
      char buf[64];
      std::snprintf(buf, sizeof buf, " note peak %.3f%s", peak, st == plugins::ProcessStatus::Ok ? "" : " (a block not Ok)");
      line += buf;
    }
    if (!a.host->hasEditor(a.dev)) {
      MESSAGE(line << ", no editor");
      continue;
    }
    std::fprintf(stderr, "live: %s: node\n", name.c_str());  // (where a plugin hangs)
    // ---- node ----
    a.host->setMode(a.dev, doc::PluginEditorMode::Node);
    a.frames(3);
    if (!a.host->nodeSize(a.dev)) {
      MESSAGE(line << ", the node editor did not open");
      continue;
    }
    std::fprintf(stderr, "live: %s: zoom\n", name.c_str());  // (where a plugin hangs)
    a.zoomTo(0.75);
    for (int i = 0; i < 400 && !a.host->drawn(a.dev) && a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Node; ++i) {
      a.frames(1);  // ≤ 8 s: the probe tries every placement
      (void)a.d.render();
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (a.ctx->store().view().editorMode(a.dev.value) != doc::PluginEditorMode::Node) {
      line += " node: nothing drawn, a Window (" + (status.empty() ? std::string("no message") : status[0]) + ")";
    } else {
      const auto size = *a.host->nodeSize(a.dev);
      for (int i = 0; i < 50; ++i) {  // 1 s more: editors that draw late
        a.frames(1);
        (void)a.d.render();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
      auto img = a.d.render();
      REQUIRE(img.ok());
      uint32_t lit = 0, total = 0;
      for (float y = 0.05f; y < 1.0f; y += 0.05f)
        for (float x = 0.05f; x < 1.0f; x += 0.05f) {
          ++total;
          if (rgbAt(*img, a.at(x * size.x, y * size.y)) > 0x101010u) ++lit;
        }
      if (dump != nullptr) {
        const std::vector<uint8_t> png = ui::encodePng(*img);
        if (FILE* fp = std::fopen((std::string(dump) + "/" + name + ".png").c_str(), "wb")) {
          std::fwrite(png.data(), 1, png.size(), fp);
          std::fclose(fp);
        }
      }
      line += std::string(" node ") + std::to_string(int(size.x)) + "x" + std::to_string(int(size.y)) + " " +
              (a.host->drawn(a.dev) ? "drawn" : "NOT drawn") +
              ", lit " + std::to_string(100 * lit / total) + " %";
    std::fprintf(stderr, "live: %s: input\n", name.c_str());  // (where a plugin hangs)
      // input: a click in the middle, a drag across, a right-click (a popup / menu closed after 0.6 s)
      const uint64_t taken = a.host->stats().framesTaken;
      a.d.click(a.at(size.x * 0.5f, size.y * 0.5f));
      a.frames(2);
      a.d.drag(a.at(size.x * 0.4f, size.y * 0.5f), a.at(size.x * 0.6f, size.y * 0.45f), 6);
      a.frames(2);
      const uint64_t popups = a.host->stats().popupsMoved;
      SetTimer(nullptr, 0, 600, closeMenus);
      a.d.click(a.at(size.x * 0.5f, size.y * 0.5f), ui::mod::kNone, ui::PointerButton::Right);
      a.frames(3);
      for (HWND w = GetTopWindow(nullptr); w != nullptr; w = GetWindow(w, GW_HWNDNEXT))  // popups left open
        if (GetWindowThreadProcessId(w, nullptr) == GetCurrentThreadId() && IsWindowVisible(w) &&
            GetWindow(w, GW_OWNER) != nullptr && GetAncestor(GetWindow(w, GW_OWNER), GA_ROOT) == static_cast<HWND>(a.host->hostWindow(a.dev)))
          PostMessageW(w, WM_CLOSE, 0, 0);
      a.frames(2);
      const HWND cap = GetCapture();
      if (cap != nullptr) ReleaseCapture();
      line += ", input redrew " + std::string(a.host->stats().framesTaken > taken ? "yes" : "no") + ", popups moved " +
              std::to_string(a.host->stats().popupsMoved - popups);
    std::fprintf(stderr, "live: %s: zoom 1.5\n", name.c_str());  // (where a plugin hangs)
      // zoom: the editor asked to draw at 1.5
      a.zoomTo(1.5);
      a.frames(5);
      char buf[48];
      std::snprintf(buf, sizeof buf, ", scale at zoom 1.5: %.2f", a.host->editorScale(a.dev));
      line += buf;
    }
    std::fprintf(stderr, "live: %s: window\n", name.c_str());  // (where a plugin hangs)
    // ---- window (off the virtual desktop) ----
    a.host->setMode(a.dev, doc::PluginEditorMode::Off);
    a.frames(2);
    doc::PluginEditorView v;
    v.placed = true;
    v.x = GetSystemMetrics(SM_XVIRTUALSCREEN) - 4000;
    v.y = GetSystemMetrics(SM_YVIRTUALSCREEN) + 100;
    a.ctx->store().view().pluginEditors[a.dev.value] = v;
    a.host->setMode(a.dev, doc::PluginEditorMode::Window);
    a.frames(5);
    HWND w = static_cast<HWND>(a.host->hostWindow(a.dev));
    RECT rc{};
    if (w != nullptr) GetClientRect(w, &rc);
    if (w != nullptr) {
      // Evidence for a black node: a child window with a pixel format set (an OpenGL surface) in the editor.
      struct Gl {
        int windows = 0;
      } gl;
      EnumChildWindows(w, [](HWND c, LPARAM p) -> BOOL {
        HDC dc = GetDC(c);
        if (dc != nullptr && GetPixelFormat(dc) != 0) ++reinterpret_cast<Gl*>(p)->windows;
        if (dc != nullptr) ReleaseDC(c, dc);
        return TRUE;
      }, reinterpret_cast<LPARAM>(&gl));
      line += gl.windows > 0 ? " [OpenGL child]" : "";
    }
    line += ", window " + (w != nullptr && IsWindowVisible(w) ? std::to_string(rc.right) + "x" + std::to_string(rc.bottom) : std::string("NOT opened"));
    std::fprintf(stderr, "live: %s: off\n", name.c_str());
    a.host->setMode(a.dev, doc::PluginEditorMode::Off);
    a.frames(2);
    std::fprintf(stderr, "live: %s: closing\n", name.c_str());
    MESSAGE(line);
  }
}
