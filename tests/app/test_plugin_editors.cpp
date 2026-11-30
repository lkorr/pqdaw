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

  explicit EditorApp(PluginFormat f) : EditorApp(pqt::synthPath(f)) {}
  explicit EditorApp(std::string pluginPath) : path(std::move(pluginPath)) {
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
    if (interop) CHECK(a.host->stats().gpuFrames > 0);  // zero CPU copies on this machine's GPU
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

// The live check with the machine's own plugins (not in any tier: PQ_REAL_PLUGINS="<file>;<file>…", pictures into
// PQ_REAL_DUMP/<name>.png): each opened as a node editor in this test process — opened, its size, frames captured,
// how much of the picture is not black, whether a click into it makes it take the mouse capture (an editor that then
// reads real mouse input: the press-follow serves it) or opens windows.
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
    if (pqt::describeOne(file).uid.empty()) {
      MESSAGE(file << ": not described (not loadable here)");
      continue;
    }
    std::fputs("live: described\n", stderr);
    EditorApp a(file);
    std::fputs("live: device added\n", stderr);
    const std::string name = pqt::describeOne(file).name;
    if (!a.host->hasEditor(a.dev)) {
      MESSAGE(name << ": no editor");
      continue;
    }
    std::fputs("live: opening the editor\n", stderr);
    a.host->setMode(a.dev, doc::PluginEditorMode::Node);
    std::fputs("live: opened\n", stderr);
    a.frames(3);
    const auto size = a.host->nodeSize(a.dev);
    if (!size) {
      MESSAGE(name << ": the editor did not open");
      continue;
    }
    a.zoomTo(0.75);
    const bool pic = a.waitPicture(0);
    for (int i = 0; i < 150; ++i) {  // 3 s: editors that draw late (GPU, async loading)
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
        if (rgbAt(*img, a.at(x * size->x, y * size->y)) > 0x101010u) ++lit;
      }
    if (dump != nullptr) {
      const std::vector<uint8_t> png = ui::encodePng(*img);
      std::string out = std::string(dump) + "/" + name + ".png";
      if (FILE* fp = std::fopen(out.c_str(), "wb")) {
        std::fwrite(png.data(), 1, png.size(), fp);
        std::fclose(fp);
      }
    }
    // A click in the middle: does the editor take the mouse capture or open windows?
    const uint64_t popups = a.host->stats().popupsMoved;
    a.d.click(a.at(size->x * 0.5f, size->y * 0.5f));
    a.frames(2);
    const HWND cap = GetCapture();
    const bool took = cap != nullptr && IsChild(static_cast<HWND>(a.host->hostWindow(a.dev)), cap);
    if (cap != nullptr) ReleaseCapture();
    MESSAGE(name << ": editor " << size->x << " x " << size->y << ", frames taken " << a.host->stats().framesTaken
                 << " (gpu " << a.host->stats().gpuFrames << "), picture " << std::string(pic ? "yes" : "NO") << ", lit "
                 << (100 * lit / total) << " %, scale settable " << (a.host->editorScale(a.dev)) << ", capture on click "
                 << std::string(took ? "YES" : "no") << ", popups moved " << a.host->stats().popupsMoved - popups);
    a.host->setMode(a.dev, doc::PluginEditorMode::Off);
    a.frames(2);
  }
}
