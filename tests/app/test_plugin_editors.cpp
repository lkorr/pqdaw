// VP.6 (docs/plans/VP.md "Editors (VP.6)"; ARCHITECTURE "Plugin hosting" → "Editors"): plugin editors through the app's
// editor host and the project patch view, by real dispatch (TestDriver pointer / key events into the shell), with
// pq_test_synth's editor (four quadrants: red, green / blue, white; logs mouse and key messages with client coords;
// opens a popup at the pointer on right-click):
//   picture   the captured texture drawn in the node matches the pattern at zoom 0.5, 1 and 2.3 (GPU path where the
//             renderer has the interop; CLAP draws at 2× after a zoom in: set_scale)
//   input     a click at zoom 2.3 arrives at the client point it was made over; a drag keeps its target outside the
//             node; keys and text reach the editor with its keys button on (KB.2), Esc gives them back
//   popup     the editor's right-click popup is moved to the screen point the node shows (the test maps the screen
//             off the virtual desktop: nothing appears on the user's screen)
//   capture   no session while the node is off screen
//   size      a resize request resizes the node; the node's corner resizes the editor
//   lifetime  deleting the device closes the editor and destroys its windows (none left)
// Every editor window stays off the virtual desktop (alpha 1 of 255); press-follow is off (no window under the user's cursor).
#include <doctest/doctest.h>

#include <windows.h>
#include <windowsx.h>
#include <GL/gl.h>

#include <atomic>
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
#include "pq/app/gl_capture.h"
#include "pq/app/plugin_pool.h"
#include "pq/app/plugin_watchdog.h"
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
  // KB.2: the title strip's keys button (third from the right: keys, pop-out, close) — every key to the editor.
  ui::Vec2 keysButton() const {
    const views::project_patch::Node& n = node();
    return view().canvas().toDevice({n.x + n.w - 46.0f * n.scale, n.y + 10.0f * n.scale});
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

struct PatternPoint {
  float fx, fy;  // fractions of the editor's size
  uint32_t rgb;
};

// The colours at points of a w × h editor (world units), as drawn once every frame the editor sent is on the screen
// (submitted frames: the renderer takes each shared texture's mutex in its submit). `quiet`: until no frame is pending
// for 100 ms (an editor drawing all the time: half a second).
void checkPoints(EditorApp& a, float w, float h, const std::vector<PatternPoint>& q, bool quiet = true) {
  // (WGC sends a frame some ms after the editor painted: settled = no frame pending for 100 ms)
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0, still = 0; i < 400 && still < 20; ++i) {
    a.frames(1);
    (void)a.d.render();
    still = a.host->framePending(a.dev) ? 0 : still + 1;
    if (!quiet && std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(500)) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  a.frames(1);
  auto img = a.d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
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

// The test synth's pattern: four quadrants.
void checkPattern(EditorApp& a, float w, float h) {
  checkPoints(a, w, h, {{0.25f, 0.25f, 0xFF0000u}, {0.75f, 0.25f, 0x00FF00u}, {0.25f, 0.75f, 0x0000FFu}, {0.75f, 0.75f, 0xFFFFFFu}});
}

// VP.6c: draw modes 4 / 5: the upper half by GDI (red | green), the lower half an OpenGL child (its upper half yellow |
// magenta, its lower half cyan | orange: the GL frame is the right way up).
const std::vector<PatternPoint> kGlPattern = {{0.25f, 0.25f, 0xFF0000u}, {0.75f, 0.25f, 0x00FF00u}, {0.25f, 0.625f, 0xFFFF00u},
                                              {0.75f, 0.625f, 0xFF00FFu}, {0.25f, 0.875f, 0x00FFFFu}, {0.75f, 0.875f, 0xFF8000u}};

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
    // The hidden host: a layered, alpha-1 (of 255) popup off the virtual desktop, the editor its child.
    HWND hostWnd = static_cast<HWND>(a.host->hostWindow(a.dev));
    REQUIRE(hostWnd != nullptr);
    CHECK(IsWindow(hostWnd));
    CHECK((GetWindowLongPtrW(hostWnd, GWL_EXSTYLE) & WS_EX_LAYERED) != 0);
    RECT hr{};
    GetWindowRect(hostWnd, &hr);
    // (VP.6c: off the virtual desktop while its node is not shown; shown, its last column over the primary monitor's
    // left edge — editors that draw on a monitor's vertical blank draw only there)
    if (a.host->capturing(a.dev)) CHECK(hr.right == 1);
    else CHECK(hr.right < GetSystemMetrics(SM_XVIRTUALSCREEN));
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
    // Keys and text with the keys button on (KB.2); Esc gives them back: text no longer reaches it.
    a.d.click(a.keysButton());
    a.frames(1);
    pqt::drainLog(a.path);
    a.d.keyDown(static_cast<ui::Key>('k'));
    a.d.keyUp(static_cast<ui::Key>('k'));
    CHECK(a.d.type("x"));
    a.d.keyDown(ui::key::kEscape);
    a.d.keyUp(ui::key::kEscape);
    (void)a.d.type("y");
    bool k = false, x = false, y = false;
    for (const auto& e : pqt::drainLog(a.path))
      if (e.kind == kPqLogKey) {
        k = k || (e.msg == WM_KEYDOWN && e.wparam == 'K');
        x = x || (e.msg == WM_CHAR && e.wparam == 'x');
        y = y || (e.msg == WM_CHAR && e.wparam == 'y');
      }
    CHECK(k);
    CHECK(x);
    CHECK_FALSE(y);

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
      RECT off{};
      GetWindowRect(static_cast<HWND>(a.host->hostWindow(a.dev)), &off);
      CHECK(off.right < GetSystemMetrics(SM_XVIRTUALSCREEN));  // (VP.6c: off the desktop: an editor stops drawing)
      a.zoomTo(1.0);
      CHECK(a.host->capturing(a.dev));
      RECT on{};
      GetWindowRect(static_cast<HWND>(a.host->hostWindow(a.dev)), &on);
      CHECK(on.right == 1);  // one column over the primary monitor's left edge (alpha 1 of 255, click-through)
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
// rest with OpenGL). The test synth draws (0), draws nothing (2), draws one flat colour over and over (3), or has an
// OpenGL child over half of it that never presents (6; VP.6c: an OpenGL child that presents stays in its node).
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
    for (uint32_t mode : {0u, 3u, 2u, 6u}) {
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
      } else {  // nothing (2) / an OpenGL child that sends no frame (6): a Window with the flag and a message
        if (mode == 2) {  // nothing shown while probing
          settle(a, 0.2);
          CHECK_FALSE(a.host->drawn(a.dev));
          CHECK(a.host->stats().framesTaken == 0);
          CHECK(a.host->nodeSize(a.dev).has_value());
        }
        settle(a, 0.6);
        CHECK(a.host->stats().openGlFound == (mode == 6 ? 1u : 0u));
        CHECK(a.host->stats().probesFailed == 1);
        CHECK(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Window);
        HWND w = static_cast<HWND>(a.host->hostWindow(a.dev));
        REQUIRE(w != nullptr);
        CHECK((GetWindowLongPtrW(w, GWL_STYLE) & WS_CAPTION) != 0);
        CHECK(GetParent(a.editorHwnd()) == w);
        CHECK(windowOnly[key]);
        REQUIRE(status.size() == 1);
        CHECK(status[0].find("opens in a window") != std::string::npos);
        CHECK((status[0].find("OpenGL") != std::string::npos) == (mode == 6));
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

// VP.6c: a GL window of the test's own, not in any editor host: its presents pass through the hooks untouched.
namespace {
struct PlainGlWindow {
  HWND w = nullptr;
  HDC dc = nullptr;
  HGLRC rc = nullptr;
  PlainGlWindow() {
    WNDCLASSW wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"pq_test_plain_gl";
    RegisterClassW(&wc);  // (again: already registered)
    w = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"pq_test_plain_gl", L"", WS_POPUP, GetSystemMetrics(SM_XVIRTUALSCREEN) - 9000,
                        GetSystemMetrics(SM_YVIRTUALSCREEN) + 50, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    REQUIRE(w != nullptr);
    ShowWindow(w, SW_SHOWNOACTIVATE);
    dc = GetDC(w);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    REQUIRE(SetPixelFormat(dc, ChoosePixelFormat(dc, &pfd), &pfd));
    rc = wglCreateContext(dc);
    REQUIRE(rc != nullptr);
  }
  // One frame of `rgb`; then the front buffer's centre (the presented frame).
  uint32_t present(uint32_t rgb, bool& swapped) {
    REQUIRE(wglMakeCurrent(dc, rc));
    glViewport(0, 0, 64, 64);
    glClearColor(float(rgb >> 16) / 255.0f, float((rgb >> 8) & 0xFF) / 255.0f, float(rgb & 0xFF) / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    swapped = SwapBuffers(dc) != FALSE;
    uint8_t px[4] = {};
    glReadBuffer(GL_FRONT);
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glReadBuffer(GL_BACK);
    wglMakeCurrent(nullptr, nullptr);
    return (uint32_t(px[0]) << 16) | (uint32_t(px[1]) << 8) | px[2];
  }
  ~PlainGlWindow() {
    wglDeleteContext(rc);
    ReleaseDC(w, dc);
    DestroyWindow(w);
  }
};
}  // namespace

// VP.6c (Q341): an editor with an OpenGL child stays in its node. The child's presents are copied in-process (the swap
// hooks, pq/app/gl_capture.h) — through WGL_NV_DX_interop2 into a D3D11 texture where the driver has it, else read
// back — and composited over the captured picture at the child's offset. The test synth's mode 5: GDI above, a GL child
// below drawn on demand by its own thread (mode 4: every 30 ms). Checked: the picture at zoom 1 / 0.5 / 2.3 (the CLAP
// editor redraws at 2×, its GL child at 800 × 300), no fallback, the synth's GL state unchanged around its swaps, a GL
// window of the test's own swaps normally and is not copied, the hooks removed once the editor closed.
TEST_CASE("VP.6c editors: an OpenGL editor is shown in its node at zoom 0.5 / 1 / 2.3; other GL windows untouched; hooks removed") {
  for (PluginFormat f : {PluginFormat::Clap, PluginFormat::Vst3}) {
    for (uint32_t mode : {5u, 4u}) {
      if (mode == 4 && f == PluginFormat::Vst3) continue;  // (the continuous child once is enough)
      const std::string fmt = f == PluginFormat::Vst3 ? "vst3" : "clap";
      CAPTURE(fmt);
      CAPTURE(mode);
      std::map<std::string, bool> windowOnly;
      std::vector<std::string> status;
      const auto tweak = [&](app::EditorHost::Config& c) {
        c.probeSeconds = 0.5;
        c.windowOnly = [&](const std::string& k) { return windowOnly[k]; };
        c.setWindowOnly = [&](const std::string& k, bool on) { windowOnly[k] = on; };
        c.status = [&](const std::string& m) { status.push_back(m); };
      };
      const uint32_t windowsBefore = app::EditorHost::liveWindows();
      {
        EditorApp a(f, tweak);
        auto draw = pqt::pluginFn<PqTestSetModeFn>(a.path, "pq_test_plugin_set_editor_draw");
        auto glFrames = pqt::pluginFn<PqTestCounterFn>(a.path, "pq_test_plugin_gl_frames");
        auto glErrors = pqt::pluginFn<PqTestCounterFn>(a.path, "pq_test_plugin_gl_state_errors");
        REQUIRE(draw != nullptr);
        REQUIRE(glFrames != nullptr);
        REQUIRE(glErrors != nullptr);
        const uint64_t errors0 = glErrors();
        draw(mode);
        a.host->setMode(a.dev, doc::PluginEditorMode::Node);
        a.frames(2);
        CHECK(app::GlTap::hooksInstalled());
        a.zoomTo(1.0);
        REQUIRE(a.waitPicture(0));
        checkPoints(a, 400.0f, 300.0f, kGlPattern, mode == 5);
        REQUIRE(a.host->glStats(a.dev).has_value());
        CHECK(a.host->glStats(a.dev)->frames > 0);
        CHECK(glFrames() > 0);
        const bool interop = a.d.resources().images != nullptr && a.d.resources().images->sharedSupported();
        // (WGL_NV_DX_interop2 on the dev machine's RTX 3060 Ti: the GL frames never touch the CPU)
        MESSAGE("GL frames " << a.host->glStats(a.dev)->frames << ", through the interop " << a.host->glStats(a.dev)->gpuFrames
                             << ", last copy " << a.host->glStats(a.dev)->lastCopyMicros << " us");
        if (interop) CHECK(a.host->glStats(a.dev)->gpuFrames > 0);
        if (mode == 5) {
          a.zoomTo(0.5);
          checkPoints(a, 400.0f, 300.0f, kGlPattern);
          const uint64_t taken = a.host->stats().framesTaken;
          a.zoomTo(2.3);
          if (f == PluginFormat::Clap) {  // drawn at 2×: the GL child presents again at 800 × 300
            REQUIRE(a.waitPicture(taken));
            RECT rc{};
            GetClientRect(a.editorHwnd(), &rc);
            CHECK(rc.right == 800);
          }
          checkPoints(a, 400.0f, 300.0f, kGlPattern);
        }
        // Past the probe: still in its node, no flag, no message.
        const auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(700)) {
          a.frames(1);
          (void)a.d.render();
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(a.host->stats().glEditors == 1);
        CHECK(a.host->stats().probesFailed == 0);
        CHECK(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Node);
        for (const auto& [k, on] : windowOnly) CHECK_FALSE(on);
        CHECK(status.empty());
        CHECK(glErrors() == errors0);  // its GL state is as it left it after every swap

        // A GL window of the test's own: it presents (its front buffer shows the frame), nothing of it is copied.
        {
          PlainGlWindow g;
          const uint64_t passed = app::GlTap::passedThrough(), copied = a.host->glStats(a.dev)->frames, synth = glFrames();
          for (uint32_t i = 0; i < 4; ++i) {
            bool swapped = false;
            const uint32_t rgb = i % 2 ? 0x2080C0u : 0xC08020u;
            CHECK(nearRgb(g.present(rgb, swapped), rgb, 2));
            CHECK(swapped);
          }
          CHECK(app::GlTap::passedThrough() - passed == 4);
          CHECK(a.host->glStats(a.dev)->frames - copied <= glFrames() - synth);  // (only the synth's own presents)
        }

        // Closed: the context deleted with our objects in it, the hooks removed.
        a.host->setMode(a.dev, doc::PluginEditorMode::Off);
        a.frames(2);
        CHECK(app::GlTap::contexts() == 0);
        CHECK_FALSE(app::GlTap::hooksInstalled());
        {
          PlainGlWindow g;
          const uint64_t passed = app::GlTap::passedThrough();
          bool swapped = false;
          CHECK(nearRgb(g.present(0x40C040u, swapped), 0x40C040u, 2));
          CHECK(swapped);
          CHECK(app::GlTap::passedThrough() == passed);  // (no hook saw it)
        }
        draw(0);
      }
      CHECK(app::EditorHost::liveWindows() == windowsBefore);
    }
  }
}

// VP.6c cost (recorded in PROGRESS / REVIEW): an 800 × 600 OpenGL editor presenting every 30 ms (mode 7: the whole
// editor one GL child) — the GL thread's copy per present (interop blit vs glReadPixels) and the main thread's compose
// (EditorCapture::into) per picture, GPU path vs CPU readback path.
TEST_CASE("VP.6c editors: capture cost of an 800 x 600 OpenGL editor, GPU vs readback" * doctest::test_suite("perf")) {
  EditorApp a(PluginFormat::Clap);
  auto draw = pqt::pluginFn<PqTestSetModeFn>(a.path, "pq_test_plugin_set_editor_draw");
  REQUIRE(draw != nullptr);
  draw(7);
  a.host->setMode(a.dev, doc::PluginEditorMode::Node);
  a.frames(2);
  a.inst().setEditorSize(800, 600);
  a.inst().requests().raiseGuiResize(800, 600);
  a.frames(3);
  a.zoomTo(0.75);
  REQUIRE(a.waitPicture(0));
  for (int path = 0; path < 2; ++path) {
    a.host->setGpuPath(path == 0);
    const auto settle = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - settle < std::chrono::milliseconds(300)) a.frames(1);
    double glUs = 0.0, intoUs = 0.0;
    uint32_t n = 0;
    uint64_t gpu0 = a.host->glStats(a.dev)->gpuFrames, frames0 = a.host->glStats(a.dev)->frames;
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2)) {
      const uint64_t taken = a.host->stats().framesTaken;
      if (!a.waitPicture(taken)) continue;
      glUs += a.host->glStats(a.dev)->lastCopyMicros;
      intoUs += a.host->stats().lastIntoMicros;
      ++n;
    }
    const uint64_t frames = a.host->glStats(a.dev)->frames - frames0, gpu = a.host->glStats(a.dev)->gpuFrames - gpu0;
    MESSAGE(std::string(path == 0 ? "GPU path" : "readback path") << ": " << n << " pictures, " << frames << " GL frames (" << gpu
                                                       << " through the interop); GL thread " << (n ? glUs / n : 0.0)
                                                       << " us per copy, main thread " << (n ? intoUs / n : 0.0) << " us per picture");
    CHECK(n > 20);
  }
  a.host->setMode(a.dev, doc::PluginEditorMode::Off);
  a.frames(2);
  draw(0);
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


// PB.3 (docs/plans/PB.md "PB.3"): in the app the node editors took no input. The editor here hit-tests the screen as
// JUCE editors do (kPqModeHitTest: a mouse message counts only where WindowFromPoint finds the editor), the host has a
// main window (as the app's: the activation and capture rules apply). By real dispatch:
//   hits      a click at zoom 0.5 / 1 / 2.3 arrives at the client point under it (never rejected); without the host's
//             hit scope the same message is rejected (the oracle bites)
//   wheel     after the click (the node holds the keys) a wheel step reaches the editor at the point under it
//   keys      a key and typed text reach it
//   activate  the editor activating its host while the node does not hold the keys gives the activation back to the
//             main window; clicked into, the host keeps it, and the main window taking it back is a click-through
//   capture   real mouse input sent to the editor while it holds the capture goes to the main window (its client point)
namespace {
struct MainProbe {
  HWND hwnd = nullptr;
  std::vector<std::pair<UINT, LPARAM>> mouse;  // mouse messages the stand-in main window got (message, lParam)
  std::vector<POINT> at;                       // GetMessagePos for each
  static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST)
      if (auto* self = reinterpret_cast<MainProbe*>(GetWindowLongPtrW(h, GWLP_USERDATA))) {
        self->mouse.push_back({m, l});
        const DWORD p = GetMessagePos();
        self->at.push_back({GET_X_LPARAM(p), GET_Y_LPARAM(p)});
      }
    return DefWindowProcW(h, m, w, l);
  }
  MainProbe() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"pq_pb3_main";
    RegisterClassW(&wc);
    // Off the virtual desktop (nothing on the user's screen), shown: it can be the active window.
    hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"pq_pb3_main", L"main", WS_POPUP, GetSystemMetrics(SM_XVIRTUALSCREEN) - 9000,
                           GetSystemMetrics(SM_YVIRTUALSCREEN) + 200, 1600, 1000, nullptr, nullptr, wc.hInstance, nullptr);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  }
  ~MainProbe() { DestroyWindow(hwnd); }
};
}  // namespace

TEST_CASE("PB.3 editors: a node editor that hit-tests the screen takes clicks at 3 zooms, the wheel and keys; activation and capture go back to the main window") {
  for (PluginFormat f : {PluginFormat::Clap, PluginFormat::Vst3}) {
    const char* fmt = f == PluginFormat::Vst3 ? "vst3" : "clap";
    CAPTURE(fmt);
    MainProbe main;
    std::vector<bool> through;
    EditorApp a(f, [&](app::EditorHost::Config& c) {
      c.mainWindow = main.hwnd;
      c.clickThrough = [&](bool on) { through.push_back(on); };
    });
    auto setMode = pqt::pluginFn<PqTestSetModeFn>(a.path, "pq_test_plugin_set_mode");
    REQUIRE(setMode != nullptr);
    setMode(kPqModeHitTest);
    a.host->setMode(a.dev, doc::PluginEditorMode::Node);
    a.frames(2);
    HWND hostWnd = static_cast<HWND>(a.host->hostWindow(a.dev));
    REQUIRE(hostWnd != nullptr);
    CHECK((GetWindowLongPtrW(hostWnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);

    // ---- the oracle: outside a forwarded event the screen does not show the editor (click-through) ----
    a.zoomTo(1.0);
    HWND ed = a.editorHwnd();
    REQUIRE(ed != nullptr);
    pqt::drainLog(a.path);
    SendMessageW(ed, WM_MOUSEMOVE, 0, MAKELPARAM(30, 40));
    bool rejected = false;
    for (const auto& e : pqt::drainLog(a.path)) rejected = rejected || e.kind == kPqLogMouseRejected;
    CHECK(rejected);
    CHECK((GetWindowLongPtrW(hostWnd, GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0);  // (and stays click-through)

    // ---- hits at three zooms ----
    for (double z : {0.5, 1.0, 2.3}) {
      CAPTURE(z);
      a.zoomTo(z);
      const float scale = a.host->editorScale(a.dev);
      ed = a.editorHwnd();
      pqt::drainLog(a.path);
      a.d.click(a.at(30.0f, 40.0f));
      a.frames(1);
      bool down = false, up = false, refused = false;
      for (const auto& e : pqt::drainLog(a.path)) {
        refused = refused || e.kind == kPqLogMouseRejected;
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
      CHECK_FALSE(refused);
      CHECK((GetWindowLongPtrW(hostWnd, GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0);  // click-through again after it
    }

    // ---- KB.2b (user 2026-12-05: "i cant click on or interact with vsts"): a plain click (the keys button off) whose
    // press the editor answers by focusing itself keeps its host active until the release (a JUCE editor deactivated
    // between down and up drops the click); after the release the main window has the activation (the app's keys) ----
    a.zoomTo(1.0);
    SetActiveWindow(main.hwnd);
    a.frames(1);
    if (GetActiveWindow() == main.hwnd) {
      a.d.down(a.at(30.0f, 40.0f));
      a.frames(3);
      CHECK(GetActiveWindow() == hostWnd);  // (the test synth focuses itself on a press; nothing gave it back yet)
      a.d.up(a.at(30.0f, 40.0f));
      a.frames(3);
      CHECK(GetActiveWindow() == main.hwnd);
    } else {
      MESSAGE("this thread cannot activate the main probe here: KB.2b activation checks skipped");
    }

    // ---- cost: the hit scope around each forwarded event makes no frames (hovering a static editor captures nothing) ----
    {
      for (int i = 0; i < 30; ++i) {  // (settled: no frame pending for 300 ms)
        a.frames(1);
        (void)a.d.render();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      const uint64_t taken = a.host->stats().framesTaken;
      for (int i = 0; i < 40; ++i) {
        a.d.move(a.at(50.0f + static_cast<float>(i), 50.0f));
        a.frames(1);
        (void)a.d.render();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      for (int i = 0; i < 20; ++i) {
        a.frames(1);
        (void)a.d.render();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      CHECK(a.host->stats().framesTaken == taken);
    }

    // ---- the wheel (clicked into) and keys / text (KB.2: the keys button on, then a click into the editor) ----
    {
      a.d.click(a.keysButton());
      a.frames(1);
      a.d.click(a.at(30.0f, 40.0f));
      a.frames(1);
      const float scale = a.host->editorScale(a.dev);
      pqt::drainLog(a.path);
      CHECK(a.d.wheel(a.at(100.0f, 60.0f), 1.0f));
      a.frames(1);
      bool wheel = false, refused = false;
      for (const auto& e : pqt::drainLog(a.path)) {
        refused = refused || e.kind == kPqLogMouseRejected;
        if (e.kind == kPqLogMouse && e.msg == WM_MOUSEWHEEL) {
          wheel = true;
          CHECK(std::abs(e.x - std::lround(100.0f * scale)) <= 1);
          CHECK(std::abs(e.y - std::lround(60.0f * scale)) <= 1);
          CHECK(static_cast<int16_t>(HIWORD(e.wparam)) == WHEEL_DELTA);
        }
      }
      CHECK(wheel);
      CHECK_FALSE(refused);
      a.d.keyDown(static_cast<ui::Key>('k'));
      a.d.keyUp(static_cast<ui::Key>('k'));
      CHECK(a.d.type("x"));
      bool k = false, x = false;
      for (const auto& e : pqt::drainLog(a.path)) {
        if (e.kind != kPqLogKey) continue;
        k = k || (e.msg == WM_KEYDOWN && e.wparam == 'K');
        x = x || (e.msg == WM_CHAR && e.wparam == 'x');
      }
      CHECK(k);
      CHECK(x);
    }

    // ---- activation: clicked into, the editor took the focus (the test synth sets it on a press): the host may stay
    // active; the main window taking it back is a click-through ----
    a.frames(2);
    if (GetActiveWindow() == hostWnd) {  // (a background test process: the thread's active window)
      through.clear();
      SetActiveWindow(main.hwnd);
      a.frames(2);
      CHECK(GetActiveWindow() == main.hwnd);
      REQUIRE(through.size() == 2);
      CHECK(through[0]);
      CHECK_FALSE(through[1]);
    } else {
      MESSAGE("the editor's SetFocus did not activate its host here (no foreground?): activation checks skipped");
    }
    // Esc: the node gives the keys back; an editor activating its host now gets the activation sent back.
    a.d.keyDown(ui::key::kEscape);
    a.d.keyUp(ui::key::kEscape);
    SetActiveWindow(main.hwnd);
    a.frames(1);
    SetFocus(a.editorHwnd());  // (as Serum 2 / Pigments do when shown or opened)
    const bool stole = GetActiveWindow() == hostWnd;
    a.frames(2);
    if (stole) CHECK(GetActiveWindow() == main.hwnd);

    // ---- capture: real input for an editor holding the capture goes to the main window ----
    {
      ed = a.editorHwnd();
      SetCapture(ed);
      main.mouse.clear();
      main.at.clear();
      pqt::drainLog(a.path);
      PostMessageW(ed, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(5, 6));
      PostMessageW(ed, WM_LBUTTONUP, 0, MAKELPARAM(5, 6));
      pumpWin32();
      ReleaseCapture();
      REQUIRE(main.mouse.size() == 2);
      CHECK(main.mouse[0].first == WM_MOUSEMOVE);
      CHECK(main.mouse[1].first == WM_LBUTTONUP);
      for (size_t i = 0; i < main.mouse.size(); ++i) {  // its client point where the message happened
        POINT p = main.at[i];
        ScreenToClient(main.hwnd, &p);
        CHECK(GET_X_LPARAM(main.mouse[i].second) == p.x);
        CHECK(GET_Y_LPARAM(main.mouse[i].second) == p.y);
      }
      bool editorGot = false;
      for (const auto& e : pqt::drainLog(a.path)) editorGot = editorGot || e.kind == kPqLogMouse || e.kind == kPqLogMouseRejected;
      CHECK_FALSE(editorGot);
    }
    setMode(0);
  }
}

// PB.5 (user 2026-12-05 with Polyverse Wider in a node: "the sizing … adjusts when i zoom in or out … i should be the one
// to resize it"; "clickdragging isnt moving sliders"):
//   size     the node keeps its world size through zooms: an editor's answers to a scale change (resize requests at
//            another scale, or just after one: JUCE's) are not its size; a genuine request at the display scale still is
//   grip     a fixed-size editor is resized by the grip with its aspect kept (it is not asked: the picture is scaled to
//            the node, the pattern fills it), a click in the scaled node reaches the editor at its own point; undo
//   drag     JUCE measures a drag from the press's SCREEN point through the window's live position: with the host
//            following the cursor every drag counted in screen px at any zoom; the host stays put during a press, so the
//            drag counts through the zoom (press-follow on, the cursor the test's: the host stays off the desktop)
//   focus    an editor activating its host on a press: nodeHostActive (the shell then cancels no drag)
TEST_CASE("PB.5 editors: the node keeps its size through zooms; the grip scales a fixed-size editor; a JUCE-style drag counts through the zoom") {
  for (PluginFormat f : {PluginFormat::Clap, PluginFormat::Vst3}) {
    const char* fmt = f == PluginFormat::Vst3 ? "vst3" : "clap";
    CAPTURE(fmt);
    // ---- size ----
    {
      EditorApp a(f);
      a.host->setMode(a.dev, doc::PluginEditorMode::Node);
      a.frames(2);
      a.zoomTo(1.0);
      REQUIRE(a.node().editor);
      const float w = a.node().w, h = a.node().h;
      CHECK(a.node().editorW == doctest::Approx(400.0f));
      a.zoomTo(2.3);
      if (f == PluginFormat::Clap) {
        REQUIRE(a.host->editorScale(a.dev) == doctest::Approx(2.0f));
        a.inst().requests().raiseGuiResize(700, 500);  // (an answer to the scale: not 800 x 600)
        a.frames(3);
        CHECK(a.host->nodeSize(a.dev)->x == doctest::Approx(400.0f));
        CHECK(a.node().editorW == doctest::Approx(400.0f));
        a.zoomTo(1.0);  // back to the display scale; an answer right after it is not its size either
        a.inst().requests().raiseGuiResize(530, 390);
        a.frames(3);
        CHECK(a.node().editorW == doctest::Approx(400.0f));
      }
      for (double z : {0.5, 2.3, 1.0}) {
        a.zoomTo(z);
        CHECK(a.node().w == doctest::Approx(w));
        CHECK(a.node().h == doctest::Approx(h));
      }
    }
    // ---- grip on a fixed-size editor ----
    {
      EditorApp a(f);
      auto setMode = pqt::pluginFn<PqTestSetModeFn>(a.path, "pq_test_plugin_set_mode");
      REQUIRE(setMode != nullptr);
      setMode(kPqModeFixedSize);
      a.host->setMode(a.dev, doc::PluginEditorMode::Node);
      a.frames(2);
      CHECK_FALSE(a.host->canResize(a.dev));
      a.zoomTo(1.0);
      REQUIRE(a.waitPicture(0));
      const views::project_patch::Node& n = a.node();
      const ui::Vec2 corner = a.view().canvas().toDevice({n.x + n.w - 3.0f, n.y + n.h - 3.0f});
      const size_t before = a.ctx->store().history().cursor();
      a.d.drag(corner, {corner.x + 200.0f, corner.y + 20.0f}, 5);
      a.frames(3);
      CHECK(a.ctx->store().history().cursor() == before + 1);
      const doc::Device& d = *doc::findDevice(*a.ctx->doc(), a.dev).device;
      CHECK(d.editorW == doctest::Approx(600.0f));  // 1.5 x, the aspect kept
      CHECK(d.editorH == doctest::Approx(450.0f));
      CHECK(a.node().editorW == doctest::Approx(600.0f));
      RECT rc{};
      GetClientRect(a.editorHwnd(), &rc);
      CHECK(rc.right == 400);  // the editor itself is not asked
      checkPattern(a, 600.0f, 450.0f);  // its picture fills the node
      // A click at the node's (450, 150) is the editor's (300, 100).
      pqt::drainLog(a.path);
      a.d.click(a.at(450.0f, 150.0f));
      a.frames(1);
      bool down = false;
      for (const auto& e : pqt::drainLog(a.path))
        if (e.kind == kPqLogMouse && e.msg == WM_LBUTTONDOWN) {
          down = true;
          CHECK(std::abs(e.x - 300) <= 1);
          CHECK(std::abs(e.y - 100) <= 1);
        }
      CHECK(down);
      // The zoom keeps it; undo gives the editor's own size back.
      a.zoomTo(2.3);
      CHECK(a.node().editorW == doctest::Approx(600.0f));
      a.zoomTo(1.0);
      REQUIRE(a.ctx->store().undo());
      a.frames(3);
      CHECK(a.node().editorW == doctest::Approx(400.0f));
      setMode(0);
    }
    // ---- a JUCE-style drag through the zoom, the host's activation ----
    {
      auto cursor = std::make_shared<ui::Vec2>();
      EditorApp a(f, [cursor](app::EditorHost::Config& c) {
        c.pressFollow = true;
        const ui::Vec2 o = testScreenOrigin();
        c.cursor = [cursor, o] { return ui::Vec2{o.x + cursor->x, o.y + cursor->y}; };
      });
      auto setMode = pqt::pluginFn<PqTestSetModeFn>(a.path, "pq_test_plugin_set_mode");
      REQUIRE(setMode != nullptr);
      setMode(kPqModeScreenDrag);
      a.host->setMode(a.dev, doc::PluginEditorMode::Node);
      a.frames(2);
      for (double z : {0.5, 2.3}) {
        CAPTURE(z);
        a.zoomTo(z);
        const float scale = a.host->editorScale(a.dev);
        const ui::Vec2 from = a.at(100.0f, 100.0f);
        pqt::drainLog(a.path);
        *cursor = from;
        a.d.down(from);
        a.frames(1);
        for (int i = 1; i <= 4; ++i) {  // 40 device px down
          *cursor = {from.x, from.y + 10.0f * static_cast<float>(i)};
          a.d.move(*cursor);
          a.frames(1);
        }
        int lastY = -9999;
        for (const auto& e : pqt::drainLog(a.path))
          if (e.kind == kPqLogDrag) lastY = e.y;
        // 40 device px at zoom z are 40 / z world units, (40 / z) x scale client px (not 40 screen px)
        CHECK(std::abs(lastY - static_cast<int>(std::lround(40.0 / z * scale))) <= 1);
        a.d.up(*cursor);
        a.frames(1);
      }
      setMode(0);
      // The host activated (as an editor's SetFocus on a press does): nodeHostActive.
      HWND hostWnd = static_cast<HWND>(a.host->hostWindow(a.dev));
      REQUIRE(hostWnd != nullptr);
      SetActiveWindow(hostWnd);
      CHECK(a.host->nodeHostActive() == (GetActiveWindow() == hostWnd));
      if (GetActiveWindow() != hostWnd) MESSAGE("the host could not be activated here (no foreground?)");
      {  // another window of this thread active: not a node host
        MainProbe other;
        SetActiveWindow(other.hwnd);
        CHECK(a.host->nodeHostActive() == (GetActiveWindow() == hostWnd));
        if (GetActiveWindow() == other.hwnd) CHECK_FALSE(a.host->nodeHostActive());
      }
    }
  }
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

// PB.4 (bug report 2026-12-05_14-22-01): a plugin block is never an empty box. The test synth's editor refused by the
// node probe (it draws nothing): its block is the PLUGIN FACE (name, vendor and format, "Open editor", its params as
// knobs); the button opens its Window (and raises it when open); the hover text names the plugin, not a subcircuit. A
// plugin device added by a command opens In Node at once; one without an editor shows the face with "No editor".
TEST_CASE("PB.4 editors: a node that refuses the editor shows the plugin face; its button opens the window; added plugins open in their node") {
  std::map<std::string, bool> windowOnly;
  const auto tweak = [&](app::EditorHost::Config& c) {
    c.probeSeconds = 0.5;
    c.windowOnly = [&](const std::string& k) { return windowOnly[k]; };
    c.setWindowOnly = [&](const std::string& k, bool on) { windowOnly[k] = on; };
  };
  EditorApp a(PluginFormat::Vst3, tweak);
  const auto settle = [&](double seconds) {
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::duration<double>(seconds)) {
      a.frames(1);
      (void)a.d.render();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  };
  auto draw = pqt::pluginFn<PqTestSetModeFn>(a.path, "pq_test_plugin_set_editor_draw");
  REQUIRE(draw != nullptr);
  // The device was there before the host: no editor opened for it (a load keeps the modes it has).
  a.frames(2);
  CHECK(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Off);
  CHECK(a.host->hostWindow(a.dev) == nullptr);
  {  // Off: the plugin face, not an empty box
    a.zoomTo(1.0);
    const views::project_patch::Node& n = a.node();
    CHECK(n.pluginFace);
    CHECK_FALSE(n.editor);
    const uint32_t sn = a.view().scene().sceneNode[a.view().patch().nodeOf(a.dev)];
    CHECK(a.view().canvas().panelOn(sn) != nullptr);
    CHECK(n.w >= views::project_patch::metrics::kPluginFaceMinW);
  }
  draw(2);  // draws nothing: the node probe fails, the editor goes to a Window
  doc::PluginEditorView v;  // (the Window off the virtual desktop: nothing shows on the user's screen)
  v.placed = true;
  v.x = GetSystemMetrics(SM_XVIRTUALSCREEN) - 3000;
  v.y = GetSystemMetrics(SM_YVIRTUALSCREEN) + 100;
  a.ctx->store().view().pluginEditors[a.dev.value] = v;
  a.host->setMode(a.dev, doc::PluginEditorMode::Node);
  a.zoomTo(1.0);
  settle(1.2);
  REQUIRE(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Window);
  a.zoomTo(1.0);
  const views::project_patch::Node& n = a.node();
  CHECK(n.pluginFace);
  CHECK_FALSE(n.editor);
  namespace m = views::project_patch::metrics;
  const ui::Vec2 button = a.view().canvas().toDevice(
      {n.x + n.w * 0.5f * n.scale, n.y + (m::kEditorTitleH + m::kPluginFaceInfoH + 2.0f + m::kPluginFaceButtonH * 0.5f) * n.scale});
  const auto infoAt = [&](ui::Vec2 p) {
    a.d.move(p);
    a.frames(1);
    const ui::InfoText t = a.view().canvas().info();
    return std::string(t.title) + " | " + std::string(t.body);
  };
  {  // the hover text: the plugin, its vendor and format, what the button does — never "Subcircuit"
    const std::string t = infoAt(button);
    CAPTURE(t);
    CHECK(t.starts_with("pq_test_synth | "));
    CHECK(t.find("pqdaw tests · VST3 instrument plugin") != std::string::npos);
    CHECK(t.find("Brings its editor window to the front") != std::string::npos);
    CHECK(t.find("Subcircuit") == std::string::npos);
    const std::string frame = infoAt(a.view().canvas().toDevice({n.x + 4.0f * n.scale, n.y + n.h * n.scale - 3.0f * n.scale}));
    CAPTURE(frame);
    CHECK(frame.find("double-click brings its editor window to the front") != std::string::npos);
    CHECK(frame.find("Subcircuit") == std::string::npos);
  }
  // The user closes the window (Editor Off); the face's button opens it again — a Window (the plugin's flag).
  a.host->setMode(a.dev, doc::PluginEditorMode::Off);
  a.frames(2);
  CHECK(a.host->hostWindow(a.dev) == nullptr);
  CHECK(infoAt(button).find("Opens its editor in a window") != std::string::npos);
  a.d.click(button);
  a.frames(3);
  CHECK(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Window);
  HWND w = static_cast<HWND>(a.host->hostWindow(a.dev));
  REQUIRE(w != nullptr);
  CHECK((GetWindowLongPtrW(w, GWL_STYLE) & WS_CAPTION) != 0);
  CHECK(IsWindowVisible(w));
  CHECK(GetParent(a.editorHwnd()) == w);
  // Again: the same window (raised), not a second one.
  const uint32_t windows = app::EditorHost::liveWindows();
  a.d.click(button);
  a.frames(3);
  CHECK(a.host->hostWindow(a.dev) == w);
  CHECK(app::EditorHost::liveWindows() == windows);
  a.host->setMode(a.dev, doc::PluginEditorMode::Off);
  a.frames(2);
  draw(0);

  // A plugin added by a command (a new track's synth) opens its editor in its node at once (its "always in a window"
  // flag, set by the failed probe above, cleared first: with it the new one opens in its Window).
  windowOnly.clear();
  doc::DocumentStore& st = a.ctx->store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Synth 2");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  const plugins::PluginDescriptor desc = pqt::describeOne(a.path);
  auto e = doc::ops::addPluginDevice(*st.current(), st.ids(), t->tracks[0], app::pluginRefOf(desc), true, doc::kAppend);
  REQUIRE(e.ok());
  REQUIRE(st.dispatch(e->command).ok());
  const doc::DeviceId added = e->devices.at(0);
  a.link->flush();
  a.frames(3);
  CHECK(st.view().editorMode(added.value) == doc::PluginEditorMode::Node);
  CHECK(a.host->nodeSize(added).has_value());
  CHECK(st.view().editorMode(a.dev.value) == doc::PluginEditorMode::Off);  // (the other one keeps its mode)
  // One without an editor (the test effect) stays Off: its face says so.
  const std::string fx = pqt::fxPath(PluginFormat::Vst3);
  const plugins::PluginDescriptor fd = pqt::describeOne(fx);
  REQUIRE(!fd.uid.empty());
  auto ef = doc::ops::addPluginDevice(*st.current(), st.ids(), a.track, app::pluginRefOf(fd), false, doc::kAppend);
  REQUIRE(ef.ok());
  REQUIRE(st.dispatch(ef->command).ok());
  const doc::DeviceId fxDev = ef->devices.at(0);
  a.link->flush();
  a.frames(3);
  CHECK(st.view().editorMode(fxDev.value) == doc::PluginEditorMode::Off);
  a.view().sync();
  a.d.tree().layoutNow();
  const uint32_t fn = a.view().patch().nodeOf(fxDev);
  REQUIRE(fn != views::project_patch::kNone);
  CHECK(a.view().patch().nodes[fn].pluginFace);
  // Undo / redo of the add does not open it again after it was closed.
  a.host->setMode(added, doc::PluginEditorMode::Off);
  a.frames(2);
  REQUIRE(st.undo());
  REQUIRE(st.undo());
  REQUIRE(st.redo());
  a.link->flush();
  a.frames(3);
  CHECK(st.view().editorMode(added.value) == doc::PluginEditorMode::Off);
  REQUIRE(st.redo());
}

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
      const uint64_t gl0 = a.host->glStats(a.dev) ? a.host->glStats(a.dev)->frames : 0, passed0 = app::GlTap::passedThrough();
      const auto t1 = std::chrono::steady_clock::now();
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
      // VP.6c: what the OpenGL tap saw (presents copied, through the interop, per second while shown, missed off screen)
      if (const auto gs = a.host->glStats(a.dev); gs && (gs->frames > 0 || gs->missed > 0 || a.host->stats().glEditors > 0)) {
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
        char buf[256];
        std::snprintf(buf, sizeof buf, " [GL child %s: %llu frames, %llu interop, %.0f/s shown, %llu missed off screen, copy %.0f us, %.0f/s other presents]",
                      a.host->stats().glEditors > 0 ? "found" : "not found", static_cast<unsigned long long>(gs->frames),
                      static_cast<unsigned long long>(gs->gpuFrames), double(gs->frames - gl0) / secs,
                      static_cast<unsigned long long>(gs->missed), gs->lastCopyMicros, double(app::GlTap::passedThrough() - passed0) / secs);
        line += buf;
      }
    std::fprintf(stderr, "live: %s: input\n", name.c_str());  // (where a plugin hangs)
      // input: a click in the middle, a drag across, a right-click (a popup / menu closed after 0.6 s)
      const uint64_t taken = a.host->stats().framesTaken, glBefore = a.host->glStats(a.dev) ? a.host->glStats(a.dev)->frames : 0;
      a.d.click(a.at(size.x * 0.5f, size.y * 0.5f));
      a.frames(2);
      a.d.drag(a.at(size.x * 0.4f, size.y * 0.5f), a.at(size.x * 0.6f, size.y * 0.45f), 6);
      a.frames(2);
      const uint64_t popups = a.host->stats().popupsMoved;
      const bool rclick = std::getenv("PQ_REAL_NO_RCLICK") == nullptr;  // (an editor whose own menu loop the test cannot end)
      if (rclick) SetTimer(nullptr, 0, 600, closeMenus);
      if (rclick) a.d.click(a.at(size.x * 0.5f, size.y * 0.5f), ui::mod::kNone, ui::PointerButton::Right);
      a.frames(3);
      for (HWND w = GetTopWindow(nullptr); w != nullptr; w = GetWindow(w, GW_HWNDNEXT))  // popups left open
        if (GetWindowThreadProcessId(w, nullptr) == GetCurrentThreadId() && IsWindowVisible(w) &&
            GetWindow(w, GW_OWNER) != nullptr && GetAncestor(GetWindow(w, GW_OWNER), GA_ROOT) == static_cast<HWND>(a.host->hostWindow(a.dev)))
          PostMessageW(w, WM_CLOSE, 0, 0);
      a.frames(2);
      const HWND cap = GetCapture();
      if (cap != nullptr) ReleaseCapture();
      for (int i = 0; i < 25; ++i) {  // (0.5 s: a GL editor's render thread presents the change)
        a.frames(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
      // PQ_REAL_CLICK="fx,fy": one more click there (fractions of the editor), the picture after it into
      // PQ_REAL_DUMP/<name>_after.png (a control known to change the picture).
      if (std::getenv("PQ_REAL_TREE")) {  // PQ_REAL_TREE: the host's window tree (class, rect, pixel format, hit test) to stderr
        EnumChildWindows(static_cast<HWND>(a.host->hostWindow(a.dev)), [](HWND c, LPARAM) -> BOOL {
          wchar_t cls[128] = {};
          GetClassNameW(c, cls, 128);
          RECT r{};
          GetWindowRect(c, &r);
          HDC dc = GetDC(c);
          const int pf = dc ? GetPixelFormat(dc) : 0;
          if (dc) ReleaseDC(c, dc);
          const LRESULT ht = SendMessageW(c, WM_NCHITTEST, 0, MAKELPARAM((r.left + r.right) / 2, (r.top + r.bottom) / 2));
          std::fprintf(stderr, "TREE %p parent %p %ls %ld,%ld %ldx%ld vis %d pf %d ht %lld style %llx ex %llx thread %lu\n", (void*)c, (void*)GetParent(c), cls, r.left, r.top,
                       r.right - r.left, r.bottom - r.top, IsWindowVisible(c), pf, (long long)ht, (unsigned long long)GetWindowLongPtrW(c, GWL_STYLE),
                       (unsigned long long)GetWindowLongPtrW(c, GWL_EXSTYLE), GetWindowThreadProcessId(c, nullptr));
          return TRUE;
        }, 0);
      }
      if (const char* cl = std::getenv("PQ_REAL_CLICK")) {
        float fx = 0.5f, fy = 0.5f, tx = 0.0f, ty = 0.0f;
        const int n = std::sscanf(cl, "%f,%f,%f,%f", &fx, &fy, &tx, &ty);
        // PB.3: "fx,fy,tx,ty": a drag from one point to the other in 12 steps instead of a click. (A drag on a JUCE knob
        // in unbounded mode moves the REAL cursor: JUCE sets it — measured with Pigments.)
        if (n == 4) {
          a.d.drag(a.at(size.x * fx, size.y * fy), a.at(size.x * tx, size.y * ty), 12);
        } else if (n == 2) {
          a.d.click(a.at(size.x * fx, size.y * fy));
        }
        if (n == 2 || n == 4) {
          for (int i = 0; i < 40; ++i) {
            a.frames(1);
            (void)a.d.render();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
          }
          auto after = a.d.render();
          if (after.ok() && dump != nullptr) {
            const std::vector<uint8_t> png = ui::encodePng(*after);
            if (FILE* fp = std::fopen((std::string(dump) + "/" + name + "_after.png").c_str(), "wb")) {
              std::fwrite(png.data(), 1, png.size(), fp);
              std::fclose(fp);
            }
          }
        }
      }
      line += ", input redrew " + std::string(a.host->stats().framesTaken > taken ? "yes" : "no") + " (GL frames +" +
              std::to_string((a.host->glStats(a.dev) ? a.host->glStats(a.dev)->frames : 0) - glBefore) + "), popups moved " +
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
    line += std::string(", OpenGL hooks after close: ") + (app::GlTap::hooksInstalled() ? "installed" : "removed") + " (" +
            std::to_string(app::GlTap::contexts()) + " contexts)";
    std::fprintf(stderr, "live: %s: closing\n", name.c_str());
    MESSAGE(line);
  }
}

// ---- PB.6: plugins cannot freeze, crash or trap the app through their editors ----------------------------------------

namespace {

// The Win32 queue, at most `max` messages (a queue that never empties fails the test instead of hanging it).
int pumpBounded(int max = 400) {
  MSG m;
  int n = 0;
  while (n < max && PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&m);
    DispatchMessageW(&m);
    ++n;
  }
  return n;
}

// Frames as EditorApp::frames, with the bounded pump; the most messages one pump took.
int boundedFrames(EditorApp& a, int n) {
  int most = 0;
  for (int i = 0; i < n; ++i) {
    most = std::max(most, pumpBounded());
    a.host->pump();
    a.d.advance(1.0 / 60.0);
    a.d.step();
  }
  return most;
}

int keyDowns(const std::vector<PqTestLogEntry>& log, WPARAM vk) {
  int n = 0;
  for (const auto& e : log)
    if (e.kind == kPqLogKey && e.msg == WM_KEYDOWN && e.wparam == vk) ++n;
  return n;
}

}  // namespace

// The 2026-12-05 freeze (Wider, a JUCE VST3, in a node; the user: "tried to resize wider and it froze; can't even close
// it"): a key while the node held the keys went to the editor; JUCE posts every key it does not consume to its parent
// (our host), the host gave it to the app, and the app (the node still holding the keys) sent it to the editor again:
// the queue never emptied, the UI stopped (the window "Responding"), quitting impossible. The stuck main thread (a dump
// of the worker's own repro): WIN_PumpEvents > HostWindowProc (WM_KEYDOWN) > UiTree::dispatchKey > ProjectCanvas::onKey
// > faceKey > EditorHost::key > SendMessage > Wider.vst3 > PostMessage(parent). Now the key reaches the editor once and
// the app once.
TEST_CASE("PB.6 editors: a key the editor passes back to its parent reaches the app once, never the editor again") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE((f == PluginFormat::Vst3 ? "vst3" : "clap"));
    auto self = std::make_shared<EditorApp*>(nullptr);
    auto appKeys = std::make_shared<int>(0);
    EditorApp a(f, [self, appKeys](app::EditorHost::Config& c) {
      c.appKey = [self, appKeys](const ui::KeyEvent& k) {  // as the shell's: into the UI tree
        ++*appKeys;
        if (*self != nullptr) (void)(*self)->d.tree().dispatchKey(k);
      };
    });
    *self = &a;
    auto setMode = pqt::pluginFn<PqTestSetModeFn>(a.path, "pq_test_plugin_set_mode");
    REQUIRE(setMode != nullptr);
    setMode(kPqModeForwardKeys);
    a.host->setMode(a.dev, doc::PluginEditorMode::Node);
    a.frames(2);
    a.zoomTo(1.0);
    a.d.click(a.at(100.0f, 100.0f));  // clicked into: the editor gets the keys the app leaves (KB.2)
    (void)boundedFrames(a, 2);
    for (bool every : {false, true}) {  // KB.2: then the keys button: every key
      CAPTURE(every);
      if (every) {
        a.d.click(a.keysButton());
        (void)boundedFrames(a, 2);
      }
      pqt::drainLog(a.path);
      *appKeys = 0;
      a.d.keyDown(static_cast<ui::Key>('k'));
      a.d.keyUp(static_cast<ui::Key>('k'));
      const int most = boundedFrames(a, 20);
      const auto log = pqt::drainLog(a.path);
      CHECK(keyDowns(log, 'K') == 1);  // (the loop: one per message, without end)
      CHECK(most < 50);                // the queue empties
      CHECK(*appKeys >= 1);            // the app had it back (an unconsumed key is the app's, Q?-VP-l)
    }
    CHECK(a.host->hostWindow(a.dev) != nullptr);
    setMode(0);
    *self = nullptr;
  }
}

// Resize feedback: an editor answering every size with a request for another (from inside onSize / set_size) neither
// recurses (VST3 resizeView > onSize > resizeView ...: a stack overflow before) nor keeps the loop busy; a storm of grip
// sizes ends with the app responsive and the editor alive.
TEST_CASE("PB.6 editors: a resize storm and an editor that answers every size with another stay bounded") {
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    CAPTURE((f == PluginFormat::Vst3 ? "vst3" : "clap"));
    EditorApp a(f);
    auto setMode = pqt::pluginFn<PqTestSetModeFn>(a.path, "pq_test_plugin_set_mode");
    REQUIRE(setMode != nullptr);
    a.host->setMode(a.dev, doc::PluginEditorMode::Node);
    a.frames(2);
    a.zoomTo(1.0);
    REQUIRE(a.host->canResize(a.dev));
    setMode(kPqModeResizeEcho);
    const uint32_t serial0 = a.inst().requests().guiResizeSerial();
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 300; ++i) {  // the grip's sizes as fast as they come, the last one a release
      (void)a.host->resize(a.dev, {300.0f + static_cast<float>(i % 50), 250.0f + static_cast<float>(i % 30)}, i == 299);
      if (i % 10 == 0) (void)boundedFrames(a, 1);
    }
    const int most = boundedFrames(a, 10);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    CHECK(secs < 5.0);
    CHECK(most < 50);
    CHECK(a.inst().editorFault() == plugins::PluginInstance::EditorFault::None);
    CHECK(a.host->hostWindow(a.dev) != nullptr);
    // Each ask answered at most twice (its request, and the request from the onSize that answered it: not again).
    CHECK(a.inst().requests().guiResizeSerial() - serial0 <= 2u * 300u);
    // The grip drag itself, with the echo on: one undo step, the editor alive.
    const views::project_patch::Node& n = a.node();
    const ui::Vec2 corner = a.view().canvas().toDevice({n.x + n.w - 3.0f, n.y + n.h - 3.0f});
    const size_t before = a.ctx->store().history().cursor();
    a.d.drag(corner, {corner.x + 120.0f, corner.y + 40.0f}, 12);
    (void)boundedFrames(a, 5);
    CHECK(a.ctx->store().history().cursor() == before + 1);
    CHECK(a.inst().editorFault() == plugins::PluginInstance::EditorFault::None);
    setMode(0);
  }
}

// A hung editor call: the watchdog (its own thread) asks while the UI thread is still inside the call (the app can
// always be quit), and the call that returns late detaches the editor (mode Off, the plugin face, a status line); the
// plugin is never asked for its editor again. A crash inside an editor call is contained (SEH) the same way.
TEST_CASE("PB.6 editors: a hung editor call can be quit and is detached; a crashing one is contained; a modal one is neither") {
  MainProbe ui;  // the UI thread's window the watchdog probes
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap}) {
    for (const uint32_t bad : {static_cast<uint32_t>(kPqModeBlockEditor), static_cast<uint32_t>(kPqModeCrashEditor),
                               static_cast<uint32_t>(kPqModeModalEditor)}) {
      const bool hang = bad == kPqModeBlockEditor, modal = bad == kPqModeModalEditor;
      CAPTURE(modal);
      CAPTURE((f == PluginFormat::Vst3 ? "vst3" : "clap"));
      CAPTURE(hang);
      auto status = std::make_shared<std::string>();
      EditorApp a(f, [status](app::EditorHost::Config& c) { c.status = [status](const std::string& m) { *status = m; }; });
      // The watchdog as the shell has it; its question answered "quit" while the call still runs, the quit recorded.
      std::atomic<int> asked{0};
      std::atomic<bool> busyAtQuit{false}, quitCalled{false};
      const std::string name = a.inst().descriptor().name;
      app::PluginWatchdog::Config wc;
      wc.limit = 0.4;
      wc.pollSeconds = 0.02;
      wc.window = ui.hwnd;
      wc.ask = [&asked, name](const app::PluginWatchdog::Hang& h, const std::function<bool()>& stillBusy) {
        ++asked;
        return h.plugin == name && h.what == "setEditorSize" && stillBusy();
      };
      wc.quit = [&busyAtQuit, &quitCalled] {
        busyAtQuit = plugins::PluginInstance::editorCallBusy().startedNs != 0;  // the UI thread is still stuck
        quitCalled = true;
      };
      app::PluginWatchdog dog(wc);
      auto setMode = pqt::pluginFn<PqTestSetModeFn>(a.path, "pq_test_plugin_set_mode");
      REQUIRE(setMode != nullptr);
      a.host->setMode(a.dev, doc::PluginEditorMode::Node);
      a.frames(2);
      a.zoomTo(1.0);
      REQUIRE(a.host->hostWindow(a.dev) != nullptr);
      const uint32_t windows = app::EditorHost::liveWindows();
      setMode(bad);
      (void)a.host->resize(a.dev, {480.0f, 360.0f}, true);  // setEditorSize: blocks 1.5 s / crashes / its own loop 1.5 s
      setMode(0);
      a.frames(3);
      if (modal) {  // busy in a loop of its own (a dialog, a menu): not a hang, nothing detached
        CHECK(asked.load() == 0);
        CHECK(a.inst().editorFault() == plugins::PluginInstance::EditorFault::None);
        CHECK(a.host->hostWindow(a.dev) != nullptr);
        CHECK(a.host->stats().editorsFaulted == 0);
        continue;
      }
      CHECK(a.inst().editorFault() == (hang ? plugins::PluginInstance::EditorFault::Hung : plugins::PluginInstance::EditorFault::Crashed));
      if (hang) {
        CHECK(asked.load() == 1);
        CHECK(quitCalled.load());
        CHECK(busyAtQuit.load());
      } else {
        CHECK(asked.load() == 0);
      }
      CHECK(a.host->hostWindow(a.dev) == nullptr);  // detached
      CHECK(a.ctx->store().view().editorMode(a.dev.value) == doc::PluginEditorMode::Off);
      CHECK_FALSE(a.host->hasEditor(a.dev));  // not offered again
      CHECK(a.host->stats().editorsFaulted == 1);
      CHECK(app::EditorHost::liveWindows() == windows - 1);  // its host abandoned (hidden, never destroyed)
      CHECK(status->find(name) != std::string::npos);
      CHECK(status->find(hang ? "stopped responding" : "crashed") != std::string::npos);
      // Asked to open again: refused, the app goes on; no call reaches the editor.
      a.host->setMode(a.dev, doc::PluginEditorMode::Node);
      a.frames(3);
      CHECK(a.host->hostWindow(a.dev) == nullptr);
      CHECK(a.inst().editorSize().width == 0u);
    }
  }
}
