// SW.B2: a seeded gesture fuzz through the shell's real event dispatch (TestDriver → UiTree, as the window loop feeds
// it): pointer clicks (left / right, modifiers, double), drags, wheel turns and key presses (Tab, Shift+Tab, Ctrl+Z,
// Ctrl+Shift+Z, Delete, Escape, Ctrl+D, Ctrl+G, arrows, letters, typed text …) over the arrangement, the project patch,
// the mixer, the detail view and whatever floating windows and menus those open. Over the sketch project and some of the
// user's projects (bug_reports/*/project.pqd, git-ignored: skipped when absent). Asserts on:
//   - no crash, no assert (the test exe would die);
//   - Escape (pressed a few times, the pointer released) leaves no menu or popover open — only floating windows
//     (independent popups) may stay;
//   - no gesture left open once the pointer is up and Escape was pressed;
//   - the document's invariants: save → load gives an equal document (the loader re-validates everything the commands
//     guarantee), and undo / redo of the latest step walk back and forth to equal documents.
// Deterministic: fixed seeds, a fixed generator; no file dialog answers (they all cancel), the menu bar and file keys
// are left out (open / new / export / record would leave the document or write files).

#include <doctest/doctest.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/serialize.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "../ui/thread_cpu.h"
#include "../user_projects.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

struct Rng {
  uint64_t s;
  uint64_t next() noexcept {
    uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  uint32_t below(uint32_t n) noexcept { return n == 0 ? 0 : static_cast<uint32_t>(next() % n); }
  bool chance(uint32_t percent) noexcept { return below(100) < percent; }
  float in(int32_t lo, int32_t hi) noexcept { return static_cast<float>(lo) + static_cast<float>(below(static_cast<uint32_t>(hi - lo))) + 0.5f; }
};

// Keys of the default keymap and the views' own (the file / record / preferences ones left out, see the file comment).
constexpr const char* kKeys[] = {
    "Tab", "Shift+Tab", "Escape", "Escape", "Delete", "Backspace", "Ctrl+Z", "Ctrl+Z", "Ctrl+Shift+Z", "Ctrl+Y",
    "Ctrl+D", "Ctrl+G", "Ctrl+Shift+G", "Ctrl+A", "Ctrl+C", "Ctrl+X", "Ctrl+V", "Ctrl+E", "Ctrl+J", "Ctrl+L",
    "Ctrl+R", "Ctrl+I", "Ctrl+U", "Ctrl+Q", "Ctrl+Space", "Ctrl+Shift+M", "Ctrl+Shift+D", "Ctrl+Shift+X",
    "Ctrl+Alt+M", "Ctrl+W", "Ctrl+W", "Ctrl+Alt+L", "Ctrl+Alt+C", "Ctrl+Alt+B", "Ctrl+Shift+T", "Ctrl+T",
    "Ctrl+Alt+T", "Ctrl+1", "Ctrl+2", "Ctrl+3", "Ctrl+4", "B", "A", "G", "R", "J", "0", "Z", "X", "=", "-",
    "Up", "Down", "Left", "Right", "Shift+Up", "Shift+Down", "Shift+Left", "Shift+Right", "Alt+Up", "Alt+Left",
    "Home", "End", "Enter", "Space", "F2", "Ctrl+F", "Ctrl+Shift+W", "Ctrl+K"};
constexpr Mods kMods[] = {mod::kNone, mod::kNone, mod::kNone, mod::kShift, mod::kCtrl, mod::kAlt, mod::kCtrl | mod::kShift};

struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  pq::views::test::ScriptedDialogs dialogs;  // every path "": each dialog cancels
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;

  explicit Ui(const std::string& projectDir = {}, const ShelvedViews& shelved = {}) {
    ctx.setShelved(shelved);
    ctx.setDeviceLibrary(&library());
    ctx.setFileDialogs(&dialogs);
    if (projectDir.empty()) {
      const Status built = project_patch::buildSketchProject(ctx.store());
      REQUIRE_MESSAGE(built.ok(), (built.ok() ? std::string() : built.error().message));
    } else {
      const Status opened = ctx.openProject(projectDir);
      REQUIRE_MESSAGE(opened.ok(), (opened.ok() ? std::string() : opened.error().message));
    }
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }
};

class GestureFuzzer {
public:
  GestureFuzzer(Ui& ui, uint64_t seed) : ui_(ui), rng_{seed}, seed_(seed) {}
  uint32_t edits = 0, escapes = 0;

  // Returns the steps done: fewer than `steps` when they took more than `cpuSeconds` of this thread's time (0: no limit).
  uint32_t go(uint32_t steps, double cpuSeconds = 0.0) {
    const double t0 = pq::test::threadCpuUs();
    for (step_ = 0; step_ < steps; ++step_) {
      if (cpuSeconds > 0.0 && (pq::test::threadCpuUs() - t0) * 1e-6 > cpuSeconds) break;
      what_.clear();
      oneStep();
      ui_.d.advance(0.02);
      trace_.push_back(std::to_string(step_) + ": " + what_ + " (focus " + path(ui_.d.tree().focus()) + "; popups " +
                       popupNames() + ")");
      if (verbose_) std::printf("%s\n", trace_.back().c_str());
      if (trace_.size() > 14) trace_.pop_front();
      if (step_ % 15 == 14) check();
    }
    const uint32_t done = step_;
    escapeAll();
    check();
    return done;
  }

private:
  // Somewhere in the shell's body (below the menu bar), weighted towards the track area (arrangement / patch / mixer)
  // and over whatever is open on top (floating windows, menus).
  Vec2 somewhere() {
    Widget& top = ui_.shell->overlay();
    if (ui_.shell->overlay().openCount() > 0 && rng_.chance(50)) {
      if (Widget* w = ui_.shell->overlay().top()) {
        const IRect r = w->rect();
        if (r.w > 2 && r.h > 2) return {rng_.in(r.x, r.x + r.w), rng_.in(r.y, r.y + r.h)};
      }
    }
    (void)top;
    const IRect area = ui_.d.rect("main/body/top/track-area");
    if (rng_.chance(70) && area.w > 2 && area.h > 2) return {rng_.in(area.x, area.x + area.w), rng_.in(area.y, area.y + area.h)};
    return {rng_.in(0, 1280), rng_.in(22, 800)};  // the control bar, the detail view, the status line (not the menu bar)
  }

  void oneStep() {
    const uint32_t k = rng_.below(100);
    const Mods m = kMods[rng_.below(static_cast<uint32_t>(std::size(kMods)))];
    const Vec2 p = somewhere();
    if (k < 30) {
      what_ = "click " + at(p, m);
      ui_.d.click(p, m, rng_.chance(20) ? PointerButton::Right : PointerButton::Left);
    } else if (k < 36) {
      what_ = "doubleClick " + at(p, m);
      ui_.d.doubleClick(p, m);
    } else if (k < 56) {
      const Vec2 q = rng_.chance(50) ? Vec2{p.x + rng_.in(-120, 120), p.y + rng_.in(-80, 80)} : somewhere();
      what_ = "drag " + at(p, m) + " -> " + at(q, mod::kNone);
      ui_.d.drag(p, q, 2 + static_cast<int>(rng_.below(5)), m, rng_.chance(10) ? PointerButton::Right : PointerButton::Left);
    } else if (k < 64) {
      what_ = "wheel " + at(p, m);
      ui_.d.wheel(p, static_cast<float>(static_cast<int32_t>(rng_.below(5)) - 2), rng_.chance(20) ? 1.0f : 0.0f, m);
    } else if (k < 66) {
      what_ = "move " + at(p, m);
      ui_.d.move(p, m);
      if (verbose_) what_ += " [after move: focus " + path(ui_.d.tree().focus()) + "]";
      for (int i = 0; i < 8; ++i) {  // a hover rest: tooltips and hover help
        ui_.d.advance(0.1);
        if (verbose_) what_ += " [+" + std::to_string(i + 1) + ": " + path(ui_.d.tree().focus()) + "]";
      }
    } else if (k < 69) {
      what_ = "type";
      static const char* const texts[] = {"a", "12", "-3.5", "x", " ", "\xC3\xA9"};
      ui_.d.type(texts[rng_.below(6)]);
    } else if (k < 72) {
      what_ = "escape all";
      escapeAll();
      check();
    } else {
      what_ = kKeys[rng_.below(static_cast<uint32_t>(std::size(kKeys)))];
      INFO("seed " << seed_ << " step " << step_ << " key " << what_);
      INFO(traceText());
      (void)ui_.d.press(what_);
    }
    if (ui_.ctx.store().history().cursor() != cursor_) {
      ++edits;
      cursor_ = ui_.ctx.store().history().cursor();
    }
  }

  // Escape a few times with the pointer released: every menu and popover closes, no gesture stays open.
  void escapeAll() {
    INFO("seed " << seed_ << " step " << step_ << " after " << what_);
    ++escapes;
    ui_.d.leave();
    if (verbose_) std::printf("  escape: after leave: %s (focus %s)\n", popupNames().c_str(), path(ui_.d.tree().focus()).c_str());
    for (int i = 0; i < 6; ++i) {
      const KeyResult r = ui_.d.press("Escape");
      ui_.d.step();
      if (verbose_) std::printf("  escape %d -> %d: %s (focus %s)\n", i, static_cast<int>(r), popupNames().c_str(), path(ui_.d.tree().focus()).c_str());
    }
    ui_.d.advance(0.05);
    OverlayLayer& layer = ui_.shell->overlay();
    // A modeless popup (no focus, no outside dismiss: a panel attached to a selection, its owner closes it) may stay
    // while the focus is elsewhere: Escape in the arrangement (deselect) must then close it.
    bool attached = false;
    for (size_t i = 0; i < layer.childCount(); ++i)
      if (const OverlayOptions* o = layer.optionsOf(layer.child(i)); o != nullptr && !o->independent && !o->takeFocus && !o->dismissOnOutsideClick)
        attached = true;
    if (attached) {
      // The arrangement's clip popup (SX.6) follows the clip selection on whichever surface shows the clip (the
      // arrangement, a band's lane in the project patch): its owner's deselect (Escape in the arrangement) closes it.
      if (Widget* arr = ui_.shell->slot(ShellSlot::TrackArea).find("arrangement"); arr != nullptr && arr->visible()) {
        ui_.d.tree().setFocus(arr);
        for (int i = 0; i < 3; ++i) (void)ui_.d.press("Escape");  // (the first may end a time selection, a rename …)
      } else {
        const ActionIndex a = ui_.ctx.actions().find("arrangement.deselect");
        REQUIRE(a != kNoAction);
        (void)ui_.ctx.actions().invoke(a);
      }
      ui_.d.step();
    }
    for (size_t i = 0; i < layer.childCount(); ++i) {
      const Widget& w = layer.child(i);
      const OverlayOptions* o = layer.optionsOf(w);
      if (o == nullptr) continue;  // closed, destroyed at the next frame
      CHECK_MESSAGE(o->independent, "a popup left open after Escape: " << w.name() << "\n" << traceText());
    }
    CHECK_FALSE(ui_.ctx.store().inGesture());
  }

  void check() {
    INFO("seed " << seed_ << " step " << step_ << " after " << what_);
    INFO(traceText());
    const doc::DocumentStore& store = ui_.ctx.store();
    if (store.inGesture()) return;  // mid-drag documents are previews; checked once the gesture ends
    auto text = doc::serializeProject(*store.current(), store.view());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    auto loaded = doc::parseProject(*text, doc::LoadOptions{"fuzz.pqd"});
    REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
    REQUIRE(*loaded->project == *store.current());
    // Undo / redo of the latest step through the context (as Ctrl+Z / Ctrl+Shift+Z do) walk to equal documents.
    if (store.history().canUndo()) {
      const doc::Snapshot now = store.current();
      const doc::Snapshot before = store.history().entries()[store.history().cursor() - 1].before;
      REQUIRE(ui_.ctx.undo());
      REQUIRE(*ui_.ctx.store().current() == *before);
      REQUIRE(ui_.ctx.store().redo());
      ui_.d.step();
      REQUIRE(*ui_.ctx.store().current() == *now);
    }
  }

  Ui& ui_;
  Rng rng_;
  uint64_t seed_;
  uint32_t step_ = 0;
  size_t cursor_ = 0;
  std::string what_;
  std::deque<std::string> trace_;  // the last steps, for a failure's message
  bool verbose_ = std::getenv("PQ_FUZZ_VERBOSE") != nullptr;  // every step on stdout (debugging a failure)

  std::string popupNames() const {
    std::string popups;
    const OverlayLayer& layer = ui_.shell->overlay();
    for (size_t i = 0; i < layer.childCount(); ++i)
      if (layer.optionsOf(layer.child(i)) != nullptr) popups += (popups.empty() ? "" : " ") + layer.child(i).name();
    return popups.empty() ? std::string("none") : popups;
  }
  std::string at(Vec2 p, Mods m) const {
    Widget* w = const_cast<TestDriver&>(ui_.d).widgetAt(p);
    return "(" + std::to_string(static_cast<int>(p.x)) + "," + std::to_string(static_cast<int>(p.y)) + " mods " +
           std::to_string(static_cast<int>(m)) + " on " + path(w) + ")";
  }
  static std::string path(const Widget* w) {
    std::string s;
    for (; w != nullptr; w = w->parent()) s = w->name() + (s.empty() ? "" : "/" + s);
    return s.empty() ? "-" : s;
  }
  std::string traceText() const {
    std::string s;
    for (const std::string& t : trace_) s += "  " + t + "\n";
    return s;
  }
};

void fuzzSketch(uint64_t seed, uint32_t steps) {
  Ui ui;
  GestureFuzzer f(ui, seed);
  f.go(steps);
  MESSAGE("seed " << seed << ": " << f.edits << " document edits");
}

}  // namespace

// SW.B2 (found by the fuzz): Escape in the MOS wheel's temperament search reverts the typed text, and the next Escape
// closes the wheel. The field held every Escape, so a wheel whose search had the focus could not be closed by keyboard.
TEST_CASE("SW.B2: Escape in the MOS wheel's temperament field reverts, then closes the wheel") {
  Ui ui;
  REQUIRE(ui.d.press("Ctrl+Shift+W") == KeyResult::Action);
  ui.d.step();
  REQUIRE(ui.d.find("overlay/mos-wheel") != nullptr);
  REQUIRE(ui.d.find("overlay/mos-wheel/header/temperament") != nullptr);
  ui.d.click(ui.d.center("overlay/mos-wheel/header/temperament"));
  ui.d.type("mea");
  auto& field = dynamic_cast<TextEdit&>(*ui.d.find("overlay/mos-wheel/header/temperament"));
  CHECK(field.text() == "mea");
  (void)ui.d.press("Escape");
  ui.d.step();
  CHECK(field.text().empty());                             // reverted
  CHECK(ui.shell->overlay().isOpen(*ui.d.find("overlay/mos-wheel")));  // still open
  (void)ui.d.press("Escape");
  ui.d.step();
  ui.d.step();
  CHECK(ui.shell->overlay().openCount() == 0);  // closed
}

// SW.B2 (found by the fuzz): a view toggle (Ctrl+Alt+M) while the MOS wheel is open moves the focus to the mixer; the
// wheel stayed open and no Escape reached it. An Escape nothing takes now closes the newest menu / popover. BR21.F: the
// wheel is a floating window now (as the circuit window): it stays open while the app under it works — an Escape
// elsewhere leaves it, its hotkey (Ctrl+Shift+W) closes it.
TEST_CASE("SW.B2: Escape closes a popover whose focus a view toggle took; the floating MOS wheel stays (BR21.F)") {
  Ui ui({}, kNothingShelved);  // SV.1: the view toggle that takes the focus is the mixer view's
  REQUIRE(ui.d.press("Ctrl+Shift+W") == KeyResult::Action);
  ui.d.step();
  Widget* wheel = ui.d.find("overlay/mos-wheel");
  REQUIRE(wheel != nullptr);
  REQUIRE(ui.d.press("Ctrl+Alt+M") == KeyResult::Action);
  ui.d.step();
  REQUIRE(ui.shell->overlay().isOpen(*wheel));
  const Widget* f = ui.d.tree().focus();
  bool inWheel = false;
  for (; f != nullptr; f = f->parent()) inWheel = inWheel || f == wheel;
  REQUIRE_FALSE(inWheel);  // the mixer took the focus
  (void)ui.d.press("Escape");
  ui.d.step();
  ui.d.step();
  CHECK(ui.shell->overlay().isOpen(*wheel));  // BR21.F: a floating window
  REQUIRE(ui.d.press("Ctrl+Shift+W") == KeyResult::Action);
  ui.d.step();
  ui.d.step();
  CHECK(ui.shell->overlay().openCount() == 0);
}

// SW.B2 (found by the fuzz, seed 1013): the project patch's morph (Ctrl+W) ending 0.36 s later put the focus on its
// canvas even when a menu had opened meanwhile — the canvas then took every Escape and the menu stayed open.
TEST_CASE("SW.B2: a popup opened during the patch view's morph keeps the focus when the morph ends") {
  for (const bool in : {true, false}) {
    INFO((in ? "into the patch view" : "back to the arrangement"));
    Ui ui;
    if (!in) {
      REQUIRE(ui.d.press("Ctrl+W") == KeyResult::Action);
      ui.d.advance(1.0);
    }
    REQUIRE(ui.d.press("Ctrl+W") == KeyResult::Action);  // the morph starts
    ui.d.advance(0.05);
    REQUIRE(ui.d.press("Ctrl+Shift+W") == KeyResult::Action);  // a popover that takes the focus, mid-morph
    ui.d.step();
    Widget* wheel = ui.d.find("overlay/mos-wheel");
    REQUIRE(wheel != nullptr);
    ui.d.advance(1.0);  // the morph ends
    const Widget* f = ui.d.tree().focus();
    REQUIRE(f != nullptr);
    CHECK((f == wheel || wheel->isAncestorOf(*f)));
    (void)ui.d.press("Escape");
    ui.d.step();
    ui.d.step();
    CHECK(ui.shell->overlay().openCount() == 0);
  }
}

TEST_CASE("SW.B2 gesture fuzz: the shell over the sketch project (short)") { fuzzSketch(11, 400); }

TEST_CASE("SW.B2 gesture fuzz: the shell over the sketch project, several seeds" * doctest::test_suite("slow")) {
  if (std::getenv("PQ_FUZZ_SEED") == nullptr)
    for (const uint64_t seed : {12ull, 13ull, 14ull, 15ull}) fuzzSketch(seed, 2500);
  // PQ_FUZZ_EXTRA=n: n more seeds (a hunt, not the regular run).
  if (const char* one = std::getenv("PQ_FUZZ_SEED")) {  // PQ_FUZZ_SEED=n: only that seed (with PQ_FUZZ_VERBOSE: a trace)
    fuzzSketch(std::strtoull(one, nullptr, 10), 2500);
    return;
  }
  if (const char* extra = std::getenv("PQ_FUZZ_EXTRA"))
    for (uint64_t seed = 1000, n = std::strtoull(extra, nullptr, 10); seed < 1000 + n; ++seed) fuzzSketch(seed, 2500);
}

TEST_CASE("SW.B2 gesture fuzz: the shell over some of the user's projects" * doctest::test_suite("slow")) {
  const std::vector<std::string> dirs = pq::test::userProjectDirs();
  if (dirs.empty()) {
    MESSAGE("no user projects (bug_reports/*/project.pqd): skipped");
    return;
  }
  // Each one, opened from a copy (an autosave or a save never touches the
  // user's file).
  // A song has 400 steps, or as many as fit into its time: this thread's own, so that a busy PC cuts none short. Of 144 songs
  // the longest took 6.3 s (2026-12-24, on a busy PC); a Live set of 134 tracks and 50,000 devices more than all of them. It is
  // looked at between two steps: one step that takes minutes is not cut short.
  constexpr uint32_t kSteps = 400;
  constexpr double kSongSeconds = 30.0;
  uint32_t fuzzed = 0, unloadable = 0;
  std::string cut;  // the songs that did not get all their steps, by name
  double most = 0.0;
  std::string mostName;
  for (size_t i = 0; i < dirs.size(); ++i) {
    if (const char* only = std::getenv("PQ_FUZZ_ONLY"); only != nullptr && dirs[i].find(only) == std::string::npos) continue;
    INFO("project " << dirs[i]);
    if (!doc::loadProject(dirs[i]).ok()) {  // an older format (no compatibility): not this test's subject
      ++unloadable;
      continue;
    }
    const std::string copy = pq::views::test::tempDir("fuzz_user_" + std::to_string(i));
    std::error_code ec;
    std::filesystem::copy_file(std::filesystem::path(dirs[i]) / "project.pqd", std::filesystem::path(copy) / "project.pqd",
                               std::filesystem::copy_options::overwrite_existing, ec);
    REQUIRE(!ec);
    Ui ui(copy);
    GestureFuzzer f(ui, 200 + i);
    const double t0 = pq::test::threadCpuUs();
    const uint32_t done = f.go(kSteps, kSongSeconds);
    const double took = (pq::test::threadCpuUs() - t0) * 1e-6;
    const std::string name = std::filesystem::path(dirs[i]).filename().string();
    if (done < kSteps) cut += "\n  " + name + ": " + std::to_string(done) + " of " + std::to_string(kSteps) + " steps";
    else if (took > most) most = took, mostName = name;
    ++fuzzed;
  }
  MESSAGE(fuzzed << " user projects fuzzed, " << unloadable << " not loadable (an older format); the longest whole one took " << most
                 << " s (" << mostName << ")");
  if (!cut.empty()) MESSAGE("cut short after " << kSongSeconds << " s:" << cut);
}

// What the node view of a large song costs the UI thread: an edit of a value and a structural one (a device removed), each with its
// undo and its redo, then the frame after it. PQ_VIEW_PROJECT=<folder with a project.pqd>; it is opened from a copy.
TEST_CASE("the node view over one song: an edit, its undo and its redo, timed (PQ_VIEW_PROJECT)" * doctest::skip(std::getenv("PQ_VIEW_PROJECT") == nullptr)) {
  const std::string from = std::getenv("PQ_VIEW_PROJECT"), copy = pq::views::test::tempDir("view_project");
  std::error_code ec;
  std::filesystem::copy_file(std::filesystem::path(from) / "project.pqd", std::filesystem::path(copy) / "project.pqd",
                             std::filesystem::copy_options::overwrite_existing, ec);
  REQUIRE(!ec);
  const auto timed = [](const char* what, auto&& f) {
    const double t0 = pq::test::threadCpuUs();
    f();
    std::printf("%-34s %9.1f ms\n", what, (pq::test::threadCpuUs() - t0) * 1e-3);
    std::fflush(stdout);  // (a step may take minutes: what is done shows)
  };
  std::unique_ptr<Ui> ui;
  timed("open", [&] { ui = std::make_unique<Ui>(copy); });
  timed("node view", [&] {
    REQUIRE(ui->d.press("Ctrl+W") == KeyResult::Action);
    ui->d.advance(1.0);
  });
  const doc::Track* track = nullptr;  // the one with the most devices
  size_t devices = 0;
  doc::forEachTrack(*ui->ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (t.devices.size() > devices) devices = t.devices.size(), track = &t;
  });
  REQUIRE(track != nullptr);
  const doc::TrackId id = track->id;
  const doc::DeviceId device = track->devices.back()->id;
  const auto edit = [&](const std::string& name, const doc::Command& c) {
    const doc::Snapshot before = ui->ctx.store().current();
    timed((name + ": edit").c_str(), [&] { REQUIRE(ui->ctx.store().dispatch(c).ok()); });
    const doc::Snapshot after = ui->ctx.store().current();
    timed("  the frame after it", [&] { ui->d.step(); });
    timed("  undo", [&] { REQUIRE(ui->ctx.undo()); });
    timed("  the frame after it", [&] { ui->d.step(); });
    CHECK(*ui->ctx.store().current() == *before);
    timed("  redo", [&] { REQUIRE(ui->ctx.redo()); });
    timed("  the frame after it", [&] { ui->d.step(); });
    CHECK(*ui->ctx.store().current() == *after);
  };
  edit("volume", doc::SetTrackVolume{id, -7.5f});
  edit("a device removed", doc::RemoveDevice{device});
}
