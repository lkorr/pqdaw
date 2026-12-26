// T3.2: theme file (load, round trip, named errors, contrast, hot reload), default keymap file, and scripted
// TestDriver tests of the base controls: drag box (coarse / fine / type-in / reset), fader, knob, text edit
// (caret, selection, word moves, clipboard, Enter / Esc), dropdown, context-menu keyboard navigation, popover
// dismiss, tooltip, scrollbar, meter damage, info text; the `widgets` golden at scale 1 and 1.5.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/ui/actions.h"
#include "pq/ui/controls.h"
#include "pq/ui/fine_drag.h"
#include "pq/ui/image.h"
#include "pq/ui/keymap_file.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/overlay.h"
#include "pq/ui/scenes.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/ui/widget.h"

#include "golden_check.h"

using namespace pq::ui;

namespace {

std::string readFile(const std::string& path) {
  std::ifstream f(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

std::string stripCr(std::string s) {
  s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
  return s;
}

// A root (Stack) holding `content` and the overlay layer on top, like an app root.
struct Fixture {
  TestDriver d;
  Widget* root = nullptr;
  Widget* content = nullptr;
  OverlayLayer* overlay = nullptr;
  explicit Fixture(uint32_t w = 400, uint32_t h = 300, float scale = 1.0f) : d(w, h, scale) {
    root = &d.setRoot<Widget>();
    content = &root->add<Widget>("content");
    content->setLayout(LayoutKind::Column).setPadding(Insets::all(10)).setGap(10);
    overlay = &root->add<OverlayLayer>("overlay");
    d.tree().layoutNow();
  }
  template <class W, class... A>
  W& add(float w, float h, A&&... args) {
    W& x = content->add<W>(std::forward<A>(args)...);
    x.setSize(Length::fixed(w), Length::fixed(h));
    d.tree().layoutNow();
    return x;
  }
};

Vec2 centre(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }

struct GestureLog {
  int begins = 0, ends = 0, changes = 0;
  double last = 0;
  void attach(ValueControl& c) {
    c.onGestureBegin = [this] { ++begins; };
    c.onGestureEnd = [this] { ++ends; };
    c.onChange = [this](double v) {
      ++changes;
      last = v;
    };
  }
};

ValueSpec spec0to100(double def = 50) {
  ValueSpec s;
  s.min = 0;
  s.max = 100;
  s.def = def;
  s.dragPixels = 200;
  s.fineFactor = 0.1;
  s.decimals = 1;
  return s;
}

}  // namespace

// --- theme ----------------------------------------------------------------------------------------------

TEST_CASE("theme: the default file loads with every token and the full clip palette") {
  auto t = loadTheme(defaultThemePath());
  REQUIRE_MESSAGE(t.ok(), (t.ok() ? "" : t.error().message));
  CHECK(t->clipPalette.size() == kClipPaletteSize);
  // T3.x-fix-look (Q107.4 B): 11-px roles, SemiBold 11 track names, SemiBold 12 titles (were 12 / 12 / 13).
  CHECK(t->fonts.small.px == 11);
  CHECK(t->fonts.body.px == 11);
  CHECK(t->fonts.bodyStrong.px == 11);
  CHECK(t->fonts.bodyStrong.face == ThemeFace::SemiBold);
  CHECK(t->fonts.title.px == 12);
  CHECK(t->size.gutter == 6.0f);
  CHECK(alphaOf(t->surface.panel) == 255);
  CHECK(themeTokenNames().size() == 1 + 57 + 16 + 19 + 7 + 20 + 25 + 17 + 17 + 29 + 18 + 24 + 5 + 15 + 4 + 1 + 14 + 2 + 1 - 1 - 3 + 4 + 3 + 4 + 2 - 3);  // - 3 track.headerSelected, device.curveFill, spacing.lg (OPT K12)  // + 2 accent.automationMode, face.on (BR22.B)  // + 4 style.device / readout / collapsed / trim (TH.3)  // + 3 face.text* (SW.U1)  // + 4: style.* (TH.2)  // − 3: roll.offGrid, roll.noteLineHead / HeadWidth went with the note head (bug-ji-melody-bends)  // − 1: roll.jiRide went with the ride curve (T7.14)  // + 4 metrics roll.noteLine* (T7.12)  // + 7 roll.ji* (T7.4)  // + 1 track.frozen (FZ.3)  // + 2 device.response / responseGrid (EQ.4); + 13 face.* (TMM.4), + face.ink and circuit.wireMod / wireNotes (TMM.13-fix2); metrics: + size.gutter (T3.x-fix-look)  // + arrangement.* (T3.8), roll.* (T3.11 + 7 T3.12), mosChart.* (T3.13), mosCircle.* (T3.14), mixer.* (T3.10), automation.* (T3.15), circuit.* (T4.2; + 6 probe / cost tokens T4.5), code.* (T4.4), device.* (T4.6)
}

TEST_CASE("theme: the file round-trips (struct and bytes)") {
  const std::string text = stripCr(readFile(defaultThemePath()));
  auto a = parseTheme(text);
  REQUIRE(a.ok());
  const std::string out = serializeTheme(*a);
  CHECK(out == text);  // the committed file is in canonical form
  auto b = parseTheme(out);
  REQUIRE(b.ok());
  CHECK(*a == *b);
  // A modified theme survives too (alpha colours, fractional metrics, tabular flags).
  Theme m = *a;
  m.surface.panel = rgba(1, 2, 3, 4);
  m.spacing.md = 7.25f;
  m.fonts.body.tabular = true;
  m.fonts.title.face = ThemeFace::Regular;
  auto c = parseTheme(serializeTheme(m));
  REQUIRE(c.ok());
  CHECK(*c == m);
}

TEST_CASE("theme: a missing, unknown or malformed token fails with its name") {
  const std::string text = stripCr(readFile(defaultThemePath()));
  // Every token in turn: removing its line (or entry) must fail naming it.
  auto removeLine = [&](const std::string& needle) {
    const size_t at = text.find(needle);
    REQUIRE(at != std::string::npos);
    const size_t b = text.rfind('\n', at) + 1, e = text.find('\n', at);
    std::string s = text.substr(0, b) + text.substr(e + 1);
    // Fix a dangling comma before a closing brace.
    for (const char* close : {",\n  }", ",\n  ]"}) {
      size_t p;
      while ((p = s.find(close)) != std::string::npos) s.erase(p, 1);
    }
    return s;
  };
  int checked = 0;
  for (std::string_view tok : themeTokenNames()) {
    const std::string name(tok);
    if (name == "name" || name == "clipPalette") continue;
    const std::string leaf = name.substr(name.find('.') + 1);
    auto r = parseTheme(removeLine("\"" + leaf + "\":"));
    REQUIRE_FALSE(r.ok());
    CHECK_MESSAGE(r.error().message.find("missing token \"" + name + "\"") != std::string::npos, r.error().message);
    ++checked;
  }
  CHECK(checked == 57 + 16 + 19 + 7 + 20 + 25 + 17 + 17 + 29 + 18 + 24 + 5 + 15 + 4 + 14 + 2 + 1 - 1 - 3 + 4 + 3 + 4 + 2 - 3);  // - 3 track.headerSelected, device.curveFill, spacing.lg (OPT K12)  // + 2 accent.automationMode, face.on (BR22.B)  // + 4 style.* (TH.3)  // + 3 face.text* (SW.U1)  // + 4 style.* (TH.2)  // − 3: roll.offGrid, roll.noteLineHead* (bug-ji-melody-bends)  // − 1: roll.jiRide (T7.14)  // + 4 metrics roll.noteLine* (T7.12)  // + 7 roll.ji* (T7.4)  // + 1 track.frozen (FZ.3)  // + 2 device.* (EQ.4)  // + 13 face.* (TMM.4), + 3 (TMM.13-fix2: face.ink, circuit.wireMod, circuit.wireNotes), + size.gutter (T3.x-fix-look), + 16 arrangement.* (T3.8), 19 roll.* (T3.11, T3.12), 20 mosChart.* (T3.13), 25 mosCircle.* (T3.14), 17 mixer.* (T3.10), 17 automation.* (T3.15), 27 circuit.* (T4.2, T4.5), 18 code.* (T4.4), 24 device.* (T4.6)
  {
    auto r = parseTheme(removeLine("\"name\":"));
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.find("missing token \"name\"") != std::string::npos);
  }
  {
    std::string s = text;
    s.replace(s.find("\"surface.panel\""), 15, "\"surface.panelx\"");
    auto r = parseTheme(s);
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.find("colors.surface.panel") != std::string::npos);
  }
  {
    std::string s = text;
    const size_t at = s.find("\"text.disabled\": \"#") + 18;
    s.replace(at, 7, "#80808Z");
    auto r = parseTheme(s);
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.find("\"colors.text.disabled\"") != std::string::npos);
  }
  {
    std::string s = text;
    s.insert(s.find("\"colors\""), "\"extra\": 1,\n  ");
    auto r = parseTheme(s);
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.find("unknown token \"extra\"") != std::string::npos);
  }
  {
    std::string s = text;
    s.insert(s.find("\"surface.panel\""), "\"surface.panel\": \"#000000\",\n    ");
    auto r = parseTheme(s);
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.find("duplicate key \"surface.panel\"") != std::string::npos);
  }
  {
    auto r = parseTheme("{ not json");
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.rfind("theme: invalid JSON", 0) == 0);
  }
  {
    auto r = loadTheme("does/not/exist.json");
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.find("does/not/exist.json") != std::string::npos);
  }
}

// M0 review M10: contrast targets computed from the theme file. Panel steps ≥ 1.15:1, small text ≥ 4.5:1,
// disabled text ≥ 3:1.
// TH.1: every preset (Cream Board, the light one, included).
TEST_CASE("theme: contrast ratios meet the M10 targets") {
  for (const ThemePreset& preset : themePresets()) {
  CAPTURE(preset.id);
  auto th = loadTheme(themePresetPath(preset.id));
  REQUIRE_MESSAGE(th.ok(), (th.ok() ? "" : th.error().message));
  const Theme& t = *th;
  struct Pair {
    const char* what;
    Rgba fg, bg;
    double min;
  };
  // SW.U2: the mixer box's digits over its value bar (views mixer LiveBox::paint's rule).
  auto onBar = [&t](Rgba fill) { return contrastRatio(t.mixer.fieldText, fill) >= 4.5 ? t.mixer.fieldText : textOn(t, fill); };
  const Pair pairs[] = {
      {"surface: panel vs background", t.surface.panel, t.surface.background, 1.15},
      {"surface: raised vs panel", t.surface.raised, t.surface.panel, 1.15},
      {"surface: panel vs sunken", t.surface.panel, t.surface.sunken, 1.15},
      {"track: lane vs background", t.track.lane, t.surface.background, 1.15},
      {"text.primary on panel", t.text.primary, t.surface.panel, 4.5},
      {"text.primary on raised", t.text.primary, t.surface.raised, 4.5},
      {"text.primary on control.fill", t.text.primary, t.control.fill, 4.5},
      {"text.primary on control.fillHover", t.text.primary, t.control.fillHover, 4.5},
      {"text.primary on control.fillPressed", t.text.primary, t.control.fillPressed, 4.5},
      {"text.primary on field.fill", t.text.primary, t.field.fill, 4.5},
      {"text.primary on menu.fill", t.text.primary, t.menu.fill, 4.5},
      {"text.primary on track.header", t.text.primary, t.track.header, 4.5},
      {"text.secondary on panel", t.text.secondary, t.surface.panel, 4.5},
      {"text.secondary on raised", t.text.secondary, t.surface.raised, 4.5},
      {"text.secondary on menu.fill", t.text.secondary, t.menu.fill, 4.5},
      {"text.secondary on field.fill", t.text.secondary, t.field.fill, 4.5},
      {"text.disabled on panel", t.text.disabled, t.surface.panel, 3.0},
      {"text.disabled on control.fillDisabled", t.text.disabled, t.control.fillDisabled, 3.0},
      {"text.disabled on menu.fill", t.text.disabled, t.menu.fill, 3.0},
      {"text.onAccent on accent.primary", t.text.onAccent, t.accent.primary, 4.5},
      {"text.onAccent on accent.activator", t.text.onAccent, t.accent.activator, 4.5},
      {"text.onAccent on accent.solo", t.text.onAccent, t.accent.solo, 4.5},
      {"text.onAccent on accent.arm", t.text.onAccent, t.accent.arm, 4.5},
      {"selection.text on selection.fill", t.selection.text, t.selection.fill, 4.5},
      {"text.primary on text.selection", t.text.primary, t.text.selection, 4.5},
      {"tooltip.text on tooltip.fill", t.tooltip.text, t.tooltip.fill, 4.5},
      {"accent.focus vs control.fill (focus ring, non-text 3:1)", t.accent.focus, t.control.fill, 3.0},
      {"accent.focus vs field.fill", t.accent.focus, t.field.fill, 3.0},
      // SW.U4: the keyboard focus ring wherever it is drawn — on panels (face.body: a module panel's plate, on the
      // canvas and in the Device view), the chrome's panels and raised surfaces, menus.
      {"accent.focus vs face.body (panel control ring)", t.accent.focus, t.face.body, 3.0},
      {"accent.focus vs surface.panel", t.accent.focus, t.surface.panel, 3.0},
      {"accent.focus vs surface.raised", t.accent.focus, t.surface.raised, 3.0},
      {"accent.focus vs surface.background", t.accent.focus, t.surface.background, 3.0},
      {"accent.focus vs menu.fill", t.accent.focus, t.menu.fill, 3.0},
      // SW.U1: the Tab menus' text on their dark face panel (Cream Board drew the chrome's dark ink there).
      {"face.text on face.body", t.face.text, t.face.body, 4.5},
      {"face.text on face.hub", t.face.text, t.face.hub, 4.5},
      {"face.textDim on face.body", t.face.textDim, t.face.body, 4.5},
      {"face.textOff on face.body", t.face.textOff, t.face.body, 3.0},
      // SW.U2: the mixer boxes' digits — on the field, and over their value bar in the ink textOn picks (Cream Board
      // drew dark digits on its teal volume bar: 3.3:1).
      {"mixer.fieldText on mixer.field", t.mixer.fieldText, t.mixer.field, 4.5},
      {"digits on mixer.volumeFill (fieldText, else textOn)", onBar(t.mixer.volumeFill), t.mixer.volumeFill, 4.5},
      {"digits on mixer.sendFill (fieldText, else textOn)", onBar(t.mixer.sendFill), t.mixer.sendFill, 4.5},
  };
  std::string table;
  for (const Pair& p : pairs) {
    const double r = contrastRatio(p.fg, p.bg);
    char line[160];
    std::snprintf(line, sizeof line, "  %-58s %6.2f:1 (min %.2f)\n", p.what, r, p.min);
    table += line;
    CHECK_MESSAGE(r >= p.min, p.what << ": " << r);
  }
  // A clip name must be readable on every palette colour, in the colour textOn() picks for it.
  double worst = 99;
  uint32_t worstAt = 0, light = 0;
  for (uint32_t i = 0; i < kClipPaletteSize; ++i) {
    const Rgba ink = textOn(t, t.clipPalette[i]);
    light += ink == t.clip.textLight;
    const double r = contrastRatio(ink, t.clipPalette[i]);
    if (r < worst) {
      worst = r;
      worstAt = i;
    }
  }
  char line[200];
  std::snprintf(line, sizeof line, "  clip name on its palette colour (worst: #%u)                %6.2f:1 (min 4.50; %u of %u take light text)\n",
                worstAt, worst, light, kClipPaletteSize);
  table += line;
  MESSAGE(preset.id << " contrast ratios:\n" << table);
  CHECK(worst >= 4.5);
  CHECK(light == kClipPaletteColumns);  // the dark row
  }
}

// TH.1: the presets are complete theme files (strict loader), the first is the default file, ids are unique, and an
// unknown id falls back to the default.
TEST_CASE("theme: every preset loads; unknown ids fall back to the default") {
  REQUIRE(themePresets().size() == 9);
  CHECK(themePresetPath(themePresets()[0].id) == defaultThemePath());
  for (const ThemePreset& p : themePresets()) {
    CAPTURE(p.id);
    auto t = loadTheme(themePresetPath(p.id));
    REQUIRE_MESSAGE(t.ok(), (t.ok() ? "" : t.error().message));
    if (&p != &themePresets()[0]) CHECK(t->name == p.name);
    CHECK(&themePreset(p.id) == &p);
  }
  CHECK(themePreset("no-such-theme").id == themePresets()[0].id);
}

// TH.2: the style flags parse by name (the default all plain), round-trip, and an unknown value fails naming the
// choices.
TEST_CASE("theme: style flags parse, round-trip and reject unknown values") {
  auto slate = loadTheme(defaultThemePath());
  REQUIRE(slate.ok());
  CHECK(slate->style == Theme::Style{});
  auto mandala = loadTheme(themePresetPath("mandala-tiles"));
  REQUIRE(mandala.ok());
  CHECK(mandala->style.cable == Theme::CableStyle::Bundle);
  CHECK(mandala->style.frame == Theme::FrameStyle::Ornate);
  CHECK(mandala->style.knob == Theme::KnobStyle::Rosette);
  CHECK(mandala->style.background == Theme::BackgroundArt::Lines);
  CHECK(mandala->style.collapsed == Theme::CollapsedStyle::Medallion);  // TH.3
  CHECK(mandala->style.device == Theme::DeviceStyle::Plate);
  auto ribbon = loadTheme(themePresetPath("ribbon-silicon"));
  REQUIRE(ribbon.ok());
  CHECK(ribbon->style.device == Theme::DeviceStyle::Chip);
  CHECK(ribbon->style.readout == Theme::ReadoutStyle::Led);
  CHECK(ribbon->style.trim == Theme::TrimStyle::Hazard);
  CHECK(ribbon->style.collapsed == Theme::CollapsedStyle::Miniature);
  auto again = parseTheme(serializeTheme(*mandala));
  REQUIRE(again.ok());
  CHECK(*again == *mandala);
  std::string text = serializeTheme(*slate);
  const size_t at = text.find("\"knob\": \"arc\"");
  REQUIRE(at != std::string::npos);
  text.replace(at, 13, "\"knob\": \"dial\"");
  auto bad = parseTheme(text);
  REQUIRE_FALSE(bad.ok());
  CHECK(bad.error().message.find("style.knob") != std::string::npos);
  CHECK(bad.error().message.find("rosette") != std::string::npos);
}

TEST_CASE("theme: contrast helpers match WCAG reference values") {
  CHECK(contrastRatio(rgba(0, 0, 0), rgba(255, 255, 255)) == doctest::Approx(21.0));
  CHECK(contrastRatio(rgba(255, 255, 255), rgba(255, 255, 255)) == doctest::Approx(1.0));
  CHECK(contrastRatio(hex(0x777777), hex(0xFFFFFF)) == doctest::Approx(4.48).epsilon(0.01));
  CHECK(compositeOver(rgba(255, 255, 255, 128), rgba(0, 0, 0)) == rgba(128, 128, 128));
}

TEST_CASE("theme: the file watcher reloads a changed file, keeps the theme on a bad one, and idles otherwise") {
  namespace fs = std::filesystem;
  const fs::path p = fs::temp_directory_path() / "pq_t32_theme_watch.json";
  const std::string good = stripCr(readFile(defaultThemePath()));
  auto write = [&](const std::string& s, int secondsAhead) {
    {
      std::ofstream f(p, std::ios::binary | std::ios::trunc);
      f << s;
    }
    fs::last_write_time(p, fs::file_time_type::clock::now() + std::chrono::seconds(secondsAhead));
  };
  write(good, 0);
  const std::u8string u8 = p.u8string();
  ThemeFileWatcher w(std::string(u8.begin(), u8.end()), 0.5);
  Theme t;
  std::string err;
  CHECK(w.poll(0.0, t, err) == ThemeFileWatcher::Poll::Unchanged);
  CHECK(w.poll(0.2, t, err) == ThemeFileWatcher::Poll::NotDue);  // at most one query per interval
  std::string changed = good;
  changed.replace(changed.find("\"surface.panel\": \"#") + 18, 7, "#303030");
  write(changed, 2);
  CHECK(w.poll(0.6, t, err) == ThemeFileWatcher::Poll::Reloaded);
  CHECK(t.surface.panel == hex(0x303030));
  CHECK(w.poll(1.2, t, err) == ThemeFileWatcher::Poll::Unchanged);
  write("{ broken", 4);
  CHECK(w.poll(1.8, t, err) == ThemeFileWatcher::Poll::Failed);
  CHECK(err.find("invalid JSON") != std::string::npos);
  CHECK(t.surface.panel == hex(0x303030));  // untouched
  CHECK(w.poll(2.4, t, err) == ThemeFileWatcher::Poll::Unchanged);  // reported once per change
  fs::remove(p);
}

// --- keymap ---------------------------------------------------------------------------------------------

TEST_CASE("keymap: the default file parses, chords are unique per scope, actions resolve or are deferred") {
  auto k = loadKeymapFile(defaultKeymapPath());
  REQUIRE_MESSAGE(k.ok(), (k.ok() ? "" : k.error().message));
  CHECK(k->entries.size() >= 50);
  std::set<std::pair<std::string, std::string>> seen;
  for (const KeymapEntry& e : k->entries) {
    auto c = parseChord(e.keys);  // every chord parses (also checked by the reader)
    REQUIRE_MESSAGE(c.ok(), e.keys);
    CHECK(*c == e.chord);
    CHECK_MESSAGE(seen.insert({e.scope, formatChord(e.chord)}).second, "duplicate " << e.keys << " in " << e.scope);
    CHECK((e.status == "implemented" || e.deferred()));
  }
  // SPEC §6.1's examples are all there.
  auto has = [&](std::string_view scope, std::string_view keys, std::string_view action) {
    return std::any_of(k->entries.begin(), k->entries.end(),
                       [&](const KeymapEntry& e) { return e.scope == scope && e.keys == keys && e.action == action; });
  };
  CHECK(has("global", "Space", "transport.playStop"));
  CHECK(has("global", "Shift+Space", "transport.continue"));
  CHECK(has("global", "F9", "transport.record"));
  CHECK(has("global", "Ctrl+Shift+T", "track.newMidi"));  // Live 12 (T3.x-fix-look, M3 review L15)
  CHECK(has("global", "Ctrl+T", "track.newAudio"));
  CHECK(has("arrangement", "Ctrl+G", "track.group"));
  CHECK(has("arrangement", "Ctrl+R", "arrangement.rename"));
  CHECK(has("arrangement", "0", "arrangement.toggleActive"));
  CHECK(has("arrangement", "Ctrl+E", "arrangement.split"));
  CHECK(has("arrangement", "Ctrl+J", "arrangement.consolidate"));
  CHECK(has("arrangement", "Ctrl+D", "arrangement.duplicate"));
  CHECK(has("arrangement", "Ctrl+L", "arrangement.loopSelection"));
  for (const char* g : {"Ctrl+1", "Ctrl+2", "Ctrl+3", "Ctrl+4", "Ctrl+5"})
    CHECK(std::any_of(k->entries.begin(), k->entries.end(), [&](const KeymapEntry& e) { return e.keys == g; }));
  CHECK(has("global", "B", "edit.toggleDrawMode"));
  CHECK(has("arrangement", "A", "arrangement.toggleAutomationMode"));
  // T3.8: Z / X act on the focused editor, so they live in its scope (the piano roll binds its own).
  CHECK(has("arrangement", "Z", "arrangement.zoomToSelection"));
  CHECK(has("arrangement", "X", "arrangement.zoomBack"));
  CHECK(has("global", "Ctrl+Alt+B", "view.toggleBrowser"));
  CHECK(has("global", "Shift+Tab", "view.toggleClipDevice"));
  CHECK(has("arrangement", "Ctrl+Shift+M", "arrangement.insertMidiClip"));
  // KB.help: the computer MIDI keyboard has no default key (its control-bar button and its action stay).
  CHECK(std::none_of(k->entries.begin(), k->entries.end(), [](const KeymapEntry& e) { return e.action == "keyboard.toggleComputerMidi"; }));
  CHECK(has("global", "Ctrl+CapsLock", "macro.toggle"));  // T8.1: macro mode (SPEC §6.2)
  CHECK(has("pianoroll", "Up", "pianoroll.stepUp"));
  CHECK(has("pianoroll", "Shift+Up", "pianoroll.equaveUp"));

  // Applying it: since T3.7 the global shell actions are implemented, so an empty registry fails (naming one) and
  // a registry with exactly the implemented ids binds exactly the implemented entries (the rest stay deferred).
  ActionRegistry none;
  Keymap km;
  CHECK_FALSE(applyKeymapFile(*k, none, km).ok());
  ActionRegistry some;
  size_t implemented = 0;
  for (const KeymapEntry& e : k->entries) {
    if (e.deferred()) continue;
    ++implemented;
    if (some.find(e.action) == kNoAction) REQUIRE(some.add(e.action, [] {}).ok());
  }
  CHECK(implemented >= 11);
  Keymap km2;
  REQUIRE(applyKeymapFile(*k, some, km2).ok());
  CHECK(km2.bindings().size() == implemented);
}

TEST_CASE("keymap: implemented entries must resolve; bad files fail with a precise error") {
  const std::string ok = R"({"name": "t", "bindings": [
    {"scope": "global", "keys": "Ctrl+D", "action": "edit.duplicate", "status": "implemented"},
    {"scope": "arrangement", "keys": "Ctrl+D", "action": "arrangement.duplicate", "status": "deferred:M3", "task": "T3.9"}]})";
  auto k = parseKeymapFile(ok);
  REQUIRE(k.ok());
  ActionRegistry reg;
  int ran = 0;
  REQUIRE(reg.add("edit.duplicate", [&] { ++ran; }).ok());
  Keymap km;
  REQUIRE(applyKeymapFile(*k, reg, km).ok());
  REQUIRE(km.bindings().size() == 1);  // the deferred one is not bound
  CHECK(km.lookup(kGlobalScope, *parseChord("Ctrl+D")) == "edit.duplicate");
  ActionRegistry empty;
  Keymap km2;
  auto bad = applyKeymapFile(*k, empty, km2);
  REQUIRE_FALSE(bad.ok());
  CHECK(bad.error().message.find("\"edit.duplicate\"") != std::string::npos);

  auto fails = [](const std::string& s, const char* needle) {
    auto r = parseKeymapFile(s);
    REQUIRE_FALSE(r.ok());
    CHECK_MESSAGE(r.error().message.find(needle) != std::string::npos, r.error().message);
  };
  fails(R"({"name": "t", "bindings": [{"scope": "g", "keys": "Ctrl+Hyper+D", "action": "a", "status": "implemented"}]})",
        "bindings[0]: chord \"Ctrl+Hyper+D\"");
  fails(R"({"name": "t", "bindings": [{"scope": "g", "keys": "Ctrl+D", "action": "a", "status": "implemented"},
         {"scope": "g", "keys": "ctrl+d", "action": "b", "status": "implemented"}]})",
        "bindings[1]: chord \"Ctrl+D\" is bound twice in scope \"g\"");
  fails(R"({"name": "t", "bindings": [{"scope": "g", "keys": "D", "action": "a", "status": "later"}]})", "status \"later\"");
  fails(R"({"name": "t", "bindings": [{"scope": "g", "keys": "D", "action": "a", "status": "deferred:3"}]})", "status \"deferred:3\"");
  fails(R"({"name": "t", "bindings": [{"scope": "g", "keys": "Shift", "action": "a", "status": "implemented"}]})", "bindings[0]");
  fails(R"({"name": "t", "bindings": [{"scope": "g", "keys": "D", "action": "a", "status": "implemented", "x": 1}]})", "unknown key \"x\"");
  fails(R"({"name": "t", "bindings": [{"scope": "g", "keys": "D", "status": "implemented"}]})", "\"action\" must be a non-empty string");
}

TEST_CASE("keymap: docs/HOTKEYS.md lists every binding") {
  auto k = loadKeymapFile(defaultKeymapPath());
  REQUIRE(k.ok());
  const std::string doc = readFile(std::string(PQ_TEST_DATA_DIR) + "/../docs/HOTKEYS.md");
  REQUIRE(!doc.empty());
  for (const KeymapEntry& e : k->entries) {
    // Each row: | `action` | `keys` | scope | ... — matched by action, keys and scope on one line.
    bool found = false;
    size_t pos = 0;
    const std::string a = "`" + e.action + "`", keys = "`" + e.keys + "`";
    while ((pos = doc.find(a, pos)) != std::string::npos) {
      const size_t b = doc.rfind('\n', pos) + 1, en = doc.find('\n', pos);
      const std::string row = doc.substr(b, en - b);
      if (row.find(keys) != std::string::npos && row.find("| " + e.scope + " |") != std::string::npos) found = true;
      pos = en;
    }
    CHECK_MESSAGE(found, e.action << " " << e.keys << " (" << e.scope << ") missing from docs/HOTKEYS.md");
  }
}

// --- drag box -------------------------------------------------------------------------------------------

TEST_CASE("drag box: coarse drag, Shift fine, one gesture per drag") {
  Fixture f;
  auto& box = f.add<DragBox>(64, 18, "box", spec0to100());
  GestureLog g;
  g.attach(box);
  const Vec2 c = centre(box.rect());
  f.d.drag(c, {c.x, c.y - 20}, 5);  // 20 px up × (100 / 200 px) = +10
  CHECK(box.value() == doctest::Approx(60.0));
  CHECK(box.valueText() == "60.0");
  CHECK(g.begins == 1);
  CHECK(g.ends == 1);
  CHECK(g.changes == 5);
  f.d.drag(c, {c.x, c.y - 20}, 4, mod::kShift);  // fine: × 0.1
  CHECK(box.value() == doctest::Approx(61.0));
  f.d.drag(c, {c.x, c.y + 400}, 4);  // past the minimum: clamps...
  CHECK(box.value() == 0.0);
  // ...and the accumulator was clamped too: turning back responds immediately (Live).
  f.d.drag(c, {c.x, c.y - 2}, 1);
  CHECK(box.value() == doctest::Approx(1.0));
  CHECK(g.begins == 4);
  CHECK(g.ends == 4);
  // Shift pressed mid-drag changes the rate without a jump.
  f.d.move(c);
  f.d.down(c);
  f.d.move({c.x, c.y - 10});
  f.d.move({c.x, c.y - 20}, mod::kShift);
  f.d.up({c.x, c.y - 20});
  CHECK(box.value() == doctest::Approx(1.0 + 5.0 + 0.5));
  // A click without movement is not a gesture.
  const int before = g.begins;
  f.d.click(c);
  CHECK(g.begins == before);
}

TEST_CASE("drag box: quantised steps and keys") {
  Fixture f;
  ValueSpec s = spec0to100(10);
  s.step = 1;
  auto& box = f.add<DragBox>(64, 18, "box", s);
  GestureLog g;
  g.attach(box);
  const Vec2 c = centre(box.rect());
  f.d.drag(c, {c.x, c.y - 3}, 3);  // +1.5 → snaps to 12 (accumulates unquantised)
  CHECK(box.value() == 12.0);
  f.d.tree().setFocus(&box);
  f.d.press("Up");
  CHECK(box.value() == 13.0);
  f.d.press("Shift+Down");  // fine, but never below one step
  CHECK(box.value() == 12.0);
  const int ends = g.ends;
  f.d.press("Delete");  // Live: Delete returns to the default
  CHECK(box.value() == 10.0);
  CHECK(g.ends == ends + 1);
}

TEST_CASE("drag box: Ctrl+click type-in commits with Enter, cancels with Esc, rejects junk; double-click resets (SW.7)") {
  Fixture f;
  ValueSpec s = spec0to100(50);
  s.unit = "Hz";
  auto& box = f.add<DragBox>(64, 18, "box", s);
  GestureLog g;
  g.attach(box);
  const Vec2 c = centre(box.rect());
  f.d.click(c, mod::kCtrl);
  REQUIRE(box.editing());
  CHECK(box.editBuffer().text() == "50.0");  // the number, no unit
  CHECK(box.editBuffer().selBegin() == 0);
  CHECK(box.editBuffer().selEnd() == 4);
  CHECK(g.begins == 0);  // the Ctrl+click changed nothing
  CHECK(f.d.press("B") == KeyResult::TextSwallowed);  // printable keys stay in the field
  f.d.type("42.5 hz");
  f.d.press("Enter");
  CHECK_FALSE(box.editing());
  CHECK(box.value() == doctest::Approx(42.5));
  CHECK(box.valueText() == "42.5 Hz");
  CHECK(g.begins == 1);
  CHECK(g.ends == 1);

  f.d.click(c, mod::kCtrl);
  f.d.type("7");
  f.d.press("Escape");
  CHECK_FALSE(box.editing());
  CHECK(box.value() == doctest::Approx(42.5));

  f.d.click(c, mod::kCtrl);
  f.d.type("abc");
  f.d.press("Enter");
  CHECK(box.value() == doctest::Approx(42.5));  // unparsable: reverted
  f.d.click(c, mod::kCtrl);
  f.d.type("250");
  f.d.press("Enter");
  CHECK(box.value() == 100.0);  // clamped

  // Focus loss commits (clicking elsewhere).
  f.d.click(c, mod::kCtrl);
  f.d.type("12");
  f.d.click({390, 290});
  CHECK_FALSE(box.editing());
  CHECK(box.value() == doctest::Approx(12.0));
  // Enter starts a type-in from the keyboard.
  f.d.tree().setFocus(&box, true);
  f.d.press("Enter");
  CHECK(box.editing());
  f.d.press("Escape");

  // SW.7 (SW-A-14): a double-click is the default (50), one gesture; no type-in.
  REQUIRE(box.value() != 50.0);
  const int ends = g.ends;
  f.d.doubleClick(c);
  CHECK_FALSE(box.editing());
  CHECK(box.value() == 50.0);
  CHECK(g.ends > ends);
}

TEST_CASE("fine drag (audit ux-5): Shift scales the way from where it was pressed, within the limits") {
  FineValue v;
  v.press({10, 100}, 0.5);
  CHECK(v.move({10, 60}, mod::kNone, 0.0, -0.01, 0.0, 1.0) == doctest::Approx(0.9));
  CHECK(v.move({10, 60}, mod::kShift, 0.0, -0.01, 0.0, 1.0) == doctest::Approx(0.9));
  CHECK(v.move({10, 70}, mod::kShift, 0.0, -0.01, 0.0, 1.0) == doctest::Approx(0.89));
  CHECK(v.move({10, 70}, mod::kNone, 0.0, -0.01, 0.0, 1.0) == doctest::Approx(0.89));
  CHECK(v.move({10, 20}, mod::kNone, 0.0, -0.01, 0.0, 1.0) == 1.0);
  CHECK(v.move({10, 30}, mod::kShift, 0.0, -0.01, 0.0, 1.0) == doctest::Approx(0.99));  // (counts from the end it reached)
  v.press({0, 0}, 0.0);  // Shift from the press on
  CHECK(v.move({10, 0}, mod::kShift, 1.0, 0.0) == doctest::Approx(1.0));
  FineDrag d;
  d.press({0, 0});
  CHECK_FALSE(d.turned({5, 0}, mod::kNone));
  CHECK(d.turned({7, 0}, mod::kShift));
  CHECK_FALSE(d.turned({7, 0}, mod::kShift));  // (a second slot asks with the same event)
  CHECK(d.x() == 2.0);
}

TEST_CASE("typed numbers (audit ux-1): a decimal comma, a unit behind it, nothing else") {
  const auto read = [](std::string_view s) { return readNumber(s); };
  REQUIRE(read(" 1,5 ms ").has_value());
  CHECK(read(" 1,5 ms ")->value == 1.5);
  CHECK(read(" 1,5 ms ")->rest == "ms");
  CHECK(read("+.5")->value == 0.5);
  CHECK(read("+1")->value == 1.0);
  CHECK(read("-1")->value == -1.0);
  CHECK(read("-3.")->value == -3.0);
  CHECK(read("1e3Hz")->value == 1000.0);
  CHECK(read("1e3Hz")->rest == "Hz");
  CHECK(read("2 e")->rest == "e");
  for (const char* no : {"", " ", "-", ".", ",", "ms", "inf", "nan", "+-1", "++1", "-+1", "--1", "+ -1"}) {
    CAPTURE(no);
    CHECK_FALSE(read(no).has_value());
  }
  Fixture f;
  auto& box = f.add<DragBox>(64, 18, "box", spec0to100(50));
  const Vec2 c = centre(box.rect());
  f.d.click(c, mod::kCtrl);
  f.d.type("42,5");
  f.d.press("Enter");
  CHECK(box.value() == doctest::Approx(42.5));
  f.d.click(c, mod::kCtrl);
  f.d.type("1,000.5");
  f.d.press("Enter");
  CHECK(box.value() == doctest::Approx(42.5));  // unreadable: it stays
  f.d.click(c, mod::kCtrl);
  f.d.type("-inf");
  f.d.press("Enter");
  CHECK(box.value() == 0.0);  // (its lowest)
}

TEST_CASE("drag box: a drag frame allocates nothing") {
  Fixture f;
  auto& box = f.add<DragBox>(64, 18, "box", spec0to100());
  box.onChange = [](double) {};
  const Vec2 c = centre(box.rect());
  f.d.move(c);
  f.d.down(c);
  f.d.move({c.x, c.y - 1});
  float y = c.y - 1;
  const uint64_t n = pq::alloc_trap::countRtViolations([&] {
    for (int i = 0; i < 50; ++i) {
      y -= 1;
      PointerEvent e;
      e.type = PointerType::Move;
      e.pos = {c.x, y};
      f.d.tree().dispatchPointer(e);
      f.d.tree().deliverHeldMove();  // what the next frame does first (Widget::holdsMoves)
    }
  });
  CHECK(n == 0);
  f.d.up({c.x, y});
  CHECK(box.value() == doctest::Approx(75.5));
}

// --- fader / knob ---------------------------------------------------------------------------------------

TEST_CASE("fader: track press jumps, thumb drag is relative, Shift fine, Delete resets") {
  Fixture f;
  ValueSpec s;
  s.min = 0;
  s.max = 1;
  s.def = 0.75;
  auto& fd = f.add<Fader>(22, 108, "fader", s, Fader::Orientation::Vertical);
  GestureLog g;
  g.attach(fd);
  const IRect r = fd.rect();
  CHECK(fd.value() == 0.75);
  // Travel = 108 − 8 px thumb = 100 px. Press at the top of the track: jumps to the top (1.0).
  const Vec2 top{static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + 2)};
  f.d.move(top);
  f.d.down(top);
  CHECK(fd.value() == doctest::Approx(1.0));
  f.d.move({top.x, top.y + 50});  // relative: 50 px of 100 = −0.5
  f.d.up({top.x, top.y + 50});
  CHECK(fd.value() == doctest::Approx(0.5));
  CHECK(g.begins == 1);
  CHECK(g.ends == 1);
  // Drag the thumb itself: no jump.
  const Vec2 t = centre(fd.thumbRect());
  f.d.drag(t, {t.x, t.y - 20}, 4);
  CHECK(fd.value() == doctest::Approx(0.7));
  f.d.drag(centre(fd.thumbRect()), {t.x, t.y - 120}, 4, mod::kShift);  // fine
  CHECK(fd.value() == doctest::Approx(0.8));
  f.d.tree().setFocus(&fd);
  f.d.press("Delete");
  CHECK(fd.value() == 0.75);
  // Horizontal: right = more.
  auto& h = f.add<Fader>(108, 14, "h", s, Fader::Orientation::Horizontal);
  h.setValue(0.0);
  const Vec2 ht = centre(h.thumbRect());
  f.d.drag(ht, {ht.x + 25, ht.y}, 5);
  CHECK(h.value() == doctest::Approx(0.25));
}

TEST_CASE("knob: vertical drag over dragPixels sweeps the range; modulation ring hook repaints") {
  Fixture f;
  ValueSpec s;
  s.min = -50;
  s.max = 50;
  s.def = 0;
  s.dragPixels = 100;
  auto& k = f.add<Knob>(40, 40, "knob", s);
  GestureLog g;
  g.attach(k);
  const Vec2 c = centre(k.rect());
  f.d.drag(c, {c.x, c.y - 30}, 3);  // 30 px of 100 → +30
  CHECK(k.value() == doctest::Approx(30.0));
  f.d.drag(c, {c.x + 300, c.y}, 3);  // horizontal movement does nothing
  CHECK(k.value() == doctest::Approx(30.0));
  f.d.drag(c, {c.x, c.y + 50}, 5, mod::kShift);
  CHECK(k.value() == doctest::Approx(25.0));
  CHECK(g.begins == 2);  // the horizontal drag changed nothing: no gesture
  f.d.tree().setFocus(&k);
  f.d.press("Backspace");
  CHECK(k.value() == 0.0);
  f.d.step();
  f.d.tree().damage().clear();
  k.setModulation({true, 0.2f, 0.6f, 0.4f});
  CHECK(f.d.tree().needsPaint());
  f.d.step();
  k.setModulation({true, 0.2f, 0.6f, 0.4f});  // unchanged: no damage
  CHECK_FALSE(f.d.tree().needsPaint());
}

// T4.17: a number typed into a focused knob or fader opens a type-in with it; Enter sets the value (one gesture), Esc
// cancels, focus loss commits, junk reverts; while typing no step keys or shortcuts run.
TEST_CASE("knob and fader: typing a number opens a type-in (Enter commits one gesture, Esc cancels, focus loss commits)") {
  Fixture f;
  ValueSpec s;
  s.min = -50;
  s.max = 50;
  s.def = 0;
  auto& k = f.add<Knob>(40, 40, "knob", s);
  auto& fd = f.add<Fader>(20, 100, "fader", spec0to100(10));
  GestureLog g;
  g.attach(k);
  f.d.tree().setFocus(&k);
  CHECK(f.d.press("1") == KeyResult::Widget);
  REQUIRE(k.typingIn());
  CHECK(k.typeInBuffer().text() == "1");
  CHECK(f.d.press("Up") == KeyResult::Widget);  // no step while typing
  CHECK(k.value() == 0.0);
  f.d.type("2.5");
  CHECK(k.typeInBuffer().text() == "12.5");
  f.d.press("Enter");
  CHECK_FALSE(k.typingIn());
  CHECK(k.value() == doctest::Approx(12.5));
  CHECK(g.begins == 1);
  CHECK(g.ends == 1);
  f.d.press("-");
  f.d.type("7");
  f.d.press("Escape");
  CHECK_FALSE(k.typingIn());
  CHECK(k.value() == doctest::Approx(12.5));
  f.d.press("4");
  f.d.type("x");
  f.d.press("Enter");
  CHECK(k.value() == doctest::Approx(12.5));  // unparsable: reverted
  CHECK(g.begins == 1);
  // A fader: focus loss commits.
  f.d.tree().setFocus(&fd);
  f.d.press("6");
  f.d.type("6");
  REQUIRE(fd.typingIn());
  f.d.tree().setFocus(&k);
  CHECK_FALSE(fd.typingIn());
  CHECK(fd.value() == doctest::Approx(66.0));
}

// --- buttons / toggles ----------------------------------------------------------------------------------

TEST_CASE("button and toggle: click semantics, keyboard, disabled, focus ring only after keyboard focus") {
  Fixture f;
  auto& b = f.add<Button>(72, 18, "b", "Freeze");
  int clicks = 0;
  b.onClick = [&] { ++clicks; };
  const Vec2 c = centre(b.rect());
  f.d.click(c);
  CHECK(clicks == 1);
  f.d.move(c);
  f.d.down(c);
  CHECK(b.visualState().pressed);
  f.d.move({c.x + 200, c.y});  // dragged off: not pressed, release does nothing
  CHECK_FALSE(b.visualState().pressed);
  f.d.up({c.x + 200, c.y});
  CHECK(clicks == 1);
  CHECK_FALSE(b.visualState().focus);  // pointer focus: no ring
  f.d.tree().setFocus(&b, true);
  CHECK(b.visualState().focus);
  f.d.press("Space");
  CHECK(clicks == 2);
  b.setEnabled(false);
  f.d.click(c);
  CHECK(clicks == 2);
  CHECK(b.visualState().disabled);

  auto& t = f.add<Toggle>(18, 18, "solo", "S", ToggleStyle::Solo);
  bool last = false;
  int toggles = 0;
  t.onToggle = [&](bool on) {
    last = on;
    ++toggles;
  };
  const Vec2 tc = centre(t.rect());
  f.d.move(tc);
  f.d.down(tc);  // Live switches on press
  CHECK(t.on());
  CHECK(last);
  f.d.up(tc);
  f.d.click(tc);
  CHECK_FALSE(t.on());
  CHECK(toggles == 2);
  t.setOn(true);  // programmatic: no callback
  CHECK(toggles == 2);
}

TEST_CASE("toggle: one whose text is its state says Off while it is off; one that names a thing keeps its text") {
  Fixture f;
  auto& t = f.add<Toggle>(40, 20, "loop", "On");
  CHECK(t.shownText() == "On");  // (one text for both states, as "Track" or "S")
  t.setOffText("Off");
  CHECK(t.shownText() == "Off");
  f.d.click(centre(t.rect()));
  CHECK(t.on());
  CHECK(t.shownText() == "On");
  f.d.click(centre(t.rect()));
  CHECK(t.shownText() == "Off");
}

// --- text edit ------------------------------------------------------------------------------------------

TEST_CASE("text edit: caret moves, selection, words, clipboard, Enter commits, Esc reverts") {
  Fixture f;
  auto& te = f.add<TextEdit>(160, 18, "name", "Bass Track 2");
  std::vector<std::string> commits;
  int cancels = 0, changes = 0;
  te.onCommit = [&](const std::string& s) { commits.push_back(s); };
  te.onCancel = [&] { ++cancels; };
  te.onChange = [&](const std::string&) { ++changes; };
  f.d.tree().setFocus(&te, true);  // Tab-like focus selects all
  const TextBuffer& b = te.buffer();
  CHECK(b.selBegin() == 0);
  CHECK(b.selEnd() == 12);
  f.d.press("End");
  CHECK(b.caret() == 12);
  CHECK_FALSE(b.hasSelection());
  f.d.press("Ctrl+Left");
  CHECK(b.caret() == 11);  // before "2"
  f.d.press("Ctrl+Left");
  CHECK(b.caret() == 5);  // before "Track"
  f.d.press("Ctrl+Shift+Right");
  CHECK(b.selected() == "Track ");
  f.d.press("Shift+Left");
  CHECK(b.selected() == "Track");
  f.d.press("Ctrl+C");
  CHECK(f.d.tree().clipboard().text() == "Track");
  f.d.type("Lead");  // typing replaces the selection
  CHECK(te.text() == "Bass Lead 2");
  f.d.press("Home");
  f.d.press("Ctrl+V");
  CHECK(te.text() == "TrackBass Lead 2");
  f.d.press("Ctrl+Backspace");  // nothing before the caret... caret is after "Track": deletes the word
  CHECK(te.text() == "Bass Lead 2");
  f.d.press("Ctrl+Delete");
  CHECK(te.text() == "Lead 2");
  f.d.press("Delete");
  CHECK(te.text() == "ead 2");
  f.d.press("Ctrl+A");
  f.d.press("Ctrl+X");
  CHECK(te.text().empty());
  CHECK(f.d.tree().clipboard().text() == "ead 2");
  f.d.type("Pad");
  // Printable keys are claimed by the field: a "B" chord never reaches a keymap.
  CHECK(f.d.press("B") == KeyResult::TextSwallowed);
  f.d.press("Enter");
  REQUIRE(commits.size() == 1);
  CHECK(commits[0] == "Pad");
  f.d.type("dle");
  CHECK(te.text() == "Paddle");
  f.d.press("Escape");  // reverts to the last commit
  CHECK(te.text() == "Pad");
  CHECK(cancels == 1);
  CHECK(changes > 5);
  // UTF-8: the caret steps over whole code points.
  te.setText("a\xC2\xA2" "b");  // a¢b
  f.d.press("End");
  f.d.press("Left");
  CHECK(te.buffer().caret() == 3);
  f.d.press("Left");
  CHECK(te.buffer().caret() == 1);
  f.d.press("Delete");
  CHECK(te.text() == "ab");
  // Leaving the field commits.
  f.d.type("c");
  f.d.tree().setFocus(nullptr);
  REQUIRE(commits.size() == 2);
  CHECK(commits[1] == "acb");
  // SW-A-15: Shift held from a capital does not stop Backspace / Delete; Shift+Delete on a selection cuts it.
  f.d.tree().setFocus(&te);
  te.setText("AB");
  f.d.press("End");
  CHECK(f.d.press("Shift+Backspace") == KeyResult::Widget);
  CHECK(te.text() == "A");
  f.d.press("Home");
  f.d.press("Shift+Delete");
  CHECK(te.text().empty());
  te.setText("XY");
  f.d.press("Ctrl+A");
  f.d.press("Shift+Delete");
  CHECK(te.text().empty());
  CHECK(f.d.tree().clipboard().text() == "XY");
}

TEST_CASE("text edit: clicks place the caret through TextRun hit testing; double-click selects a word") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  auto& te = f.add<TextEdit>(200, 20, "name", "Bass Track");
  f.d.step();
  const PaintResources& res = f.d.resources();
  REQUIRE(res.uiFonts);
  const TextRun run = res.text->shape(res.uiFonts->body, "Bass Track");
  const int32_t pad = f.d.tree().uiScale().px(res.theme->spacing.sm);
  const float y = centre(te.rect()).y;
  const float xAfterBass = static_cast<float>(te.rect().x + pad + run.caretX(4));
  f.d.click({xAfterBass + 0.4f, y});
  CHECK(te.focused());
  CHECK(te.buffer().caret() == 4);
  f.d.drag({xAfterBass, y}, {static_cast<float>(te.rect().x + pad + run.caretX(10)) + 3, y}, 3);
  CHECK(te.buffer().selected() == " Track");
  f.d.doubleClick({static_cast<float>(te.rect().x + pad + run.caretX(1)), y});
  CHECK(te.buffer().selected() == "Bass");
  // Shift+click extends.
  f.d.click({static_cast<float>(te.rect().x + pad + run.caretX(7)), y}, mod::kShift);
  CHECK(te.buffer().selected() == "Bass Tr");
  // TI.1: a triple-click selects all.
  f.d.down({xAfterBass, y}, PointerButton::Left, mod::kNone, 3);
  f.d.up({xAfterBass, y}, PointerButton::Left, mod::kNone, 3);
  CHECK(te.buffer().selected() == "Bass Track");
}

TEST_CASE("TI.1 text buffer undo: a run of typing or of Backspace is one step, a move ends a run, paste / cut / a word "
          "erase are steps of their own; Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z through a TextEdit; a new edit drops the redo") {
  Fixture f;
  auto& te = f.add<TextEdit>(200, 18, "name", "");
  f.d.tree().setFocus(&te);
  int changes = 0;
  te.onChange = [&](const std::string&) { ++changes; };
  f.d.type("A");
  f.d.type("*");
  f.d.type("B");  // one run
  f.d.press("Left");  // a move ends it
  f.d.type("C");
  CHECK(te.text() == "A*CB");
  f.d.press("End");
  f.d.press("Backspace");
  f.d.press("Backspace");  // one erase run
  CHECK(te.text() == "A*");
  f.d.tree().clipboard().setText("xy");
  f.d.press("Ctrl+V");
  CHECK(te.text() == "A*xy");
  const int before = changes;
  CHECK(f.d.press("Ctrl+Z") == KeyResult::Widget);  // the paste
  CHECK(te.text() == "A*");
  CHECK(changes == before + 1);  // onChange per undo
  f.d.press("Ctrl+Z");  // the erase run
  CHECK(te.text() == "A*CB");
  CHECK(te.buffer().caret() == 4);  // the caret where it was before the step
  f.d.press("Ctrl+Z");  // "C"
  CHECK(te.text() == "A*B");
  f.d.press("Ctrl+Z");  // "A*B"
  CHECK(te.text().empty());
  CHECK_FALSE(te.buffer().canUndo());
  f.d.press("Ctrl+Z");  // nothing more: no change
  CHECK(te.text().empty());
  f.d.press("Ctrl+Y");
  CHECK(te.text() == "A*B");
  f.d.press("Ctrl+Shift+Z");
  CHECK(te.text() == "A*CB");
  CHECK(te.buffer().caret() == 4);
  f.d.type("!");  // a new edit: no redo
  CHECK_FALSE(te.buffer().canRedo());
  f.d.press("Ctrl+Y");
  CHECK(te.text() == "A*CB!");
  // A word erase is a step of its own; so is a cut.
  te.setText("alpha beta");
  CHECK_FALSE(te.buffer().canUndo());  // setText: a new history
  f.d.press("End");
  f.d.press("Ctrl+Backspace");
  CHECK(te.text() == "alpha ");
  f.d.press("Ctrl+A");
  f.d.press("Ctrl+X");
  CHECK(te.text().empty());
  f.d.press("Ctrl+Z");
  CHECK(te.text() == "alpha ");
  f.d.press("Ctrl+Z");
  CHECK(te.text() == "alpha beta");
}

TEST_CASE("text edit (BR22.H): selectAllOnClick — the entering click selects a short value, so typing replaces it; the "
          "next click places the caret; Enter starts over") {
  Fixture f;
  auto& te = f.add<TextEdit>(60, 18, "edo", "12");
  te.selectAllOnClick = true;
  const IRect r = te.rect();
  const Vec2 at{static_cast<float>(r.right() - 4), static_cast<float>(r.y + r.h / 2)};
  f.d.click(at);
  f.d.type("31");
  CHECK(te.text() == "31");
  f.d.advance(1.0);
  f.d.click(at);  // the field is entered: a caret at the end
  f.d.type("1");
  CHECK(te.text() == "311");
  f.d.press("Enter");
  f.d.advance(1.0);
  f.d.click(at);
  f.d.type("19");
  CHECK(te.text() == "19");
}

TEST_CASE("text edit: the caret blinks on a timer only while focused") {
  Fixture f;
  auto& te = f.add<TextEdit>(120, 18, "t", "x");
  f.d.advance(1.0);
  const uint64_t idle = f.d.framesDrawn();
  f.d.advance(2.0);
  CHECK(f.d.framesDrawn() == idle);  // unfocused: nothing
  f.d.tree().setFocus(&te);
  f.d.advance(2.0);
  const uint64_t blinking = f.d.framesDrawn() - idle;
  CHECK(blinking >= 3);
  CHECK(blinking <= 5);  // ≈ 2 / 0.53 s, never per frame
  f.d.tree().setFocus(nullptr);
  f.d.advance(0.1);
  const uint64_t after = f.d.framesDrawn();
  f.d.advance(2.0);
  CHECK(f.d.framesDrawn() == after);
}

// --- menus ----------------------------------------------------------------------------------------------

TEST_CASE("context menu: keyboard navigation through separators, disabled items and a nested submenu") {
  Fixture f;
  auto& host = f.add<Widget>(300, 200, "host");
  ActionRegistry reg;
  int ranD = 0, ranS2 = 0, ranA = 0;
  REQUIRE(reg.add("test.d", [&] { ++ranD; }).ok());
  bool eEnabled = false;
  REQUIRE(reg.add("test.e", [] {}, [&] { return eEnabled; }).ok());
  Keymap km;
  f.d.tree().setKeymap(&reg, &km);
  auto items = [&] {
    std::vector<MenuItem> m = {MenuItem::item("A", [&] { ++ranA; }), MenuItem::sep(), MenuItem::item("B"), MenuItem::item("C"),
                               MenuItem::sub("Sub", {MenuItem::item("S1"), MenuItem::item("S2", [&] { ++ranS2; }),
                                                     MenuItem::sub("Deeper", {MenuItem::item("X")})}),
                               MenuItem::item("D", {}, "Ctrl+D"), MenuItem::item("E")};
    m[2].enabled = false;
    m[5].action = "test.d";
    m[6].action = "test.e";  // disabled action: greyed, skipped
    return m;
  };
  Menu* m = openContextMenu(host, {50, 50}, items());
  REQUIRE(m);
  f.d.tree().layoutNow();
  CHECK(f.overlay->openCount() == 1);
  CHECK(f.d.tree().focus() == m);
  CHECK(m->rect().x == 50);
  CHECK(m->rect().y == 50);
  CHECK(m->highlighted() == -1);
  f.d.press("Down");
  CHECK(m->highlighted() == 0);
  f.d.press("Down");
  CHECK(m->highlighted() == 3);  // skipped the separator and disabled B
  f.d.press("Down");
  CHECK(m->highlighted() == 4);
  f.d.press("Right");  // opens Sub, focus moves in, first item highlighted
  Menu* sub = m->submenu();
  REQUIRE(sub);
  CHECK(f.overlay->openCount() == 2);
  CHECK(f.d.tree().focus() == sub);
  CHECK(sub->highlighted() == 0);
  CHECK(sub->rect().x == m->rect().right());  // to the right of the parent
  f.d.press("Down");
  f.d.press("Down");
  f.d.press("Right");  // a third level
  REQUIRE(sub->submenu());
  CHECK(f.overlay->openCount() == 3);
  f.d.press("Left");  // closes one level
  CHECK(f.overlay->openCount() == 2);
  CHECK(f.d.tree().focus() == sub);
  f.d.press("Up");
  CHECK(sub->highlighted() == 1);
  f.d.press("Escape");  // Esc in a submenu closes only it
  CHECK(f.overlay->openCount() == 1);
  CHECK(f.d.tree().focus() == m);
  CHECK(m->highlighted() == 4);
  f.d.press("Down");
  CHECK(m->highlighted() == 5);
  f.d.press("Down");  // E is disabled by its action's predicate: wraps to A
  CHECK(m->highlighted() == 0);
  f.d.press("End");
  CHECK(m->highlighted() == 5);
  f.d.press("Home");
  CHECK(m->highlighted() == 0);
  CHECK(f.d.press("Ctrl+D") == KeyResult::Widget);  // modal: chords do not reach keymaps underneath
  f.d.press("End");
  f.d.press("Enter");  // D: runs the action and closes the menu
  CHECK(ranD == 1);
  CHECK(f.overlay->openCount() == 0);

  // Enter on a submenu item opens it; Enter on a leaf inside closes the whole chain.
  m = openContextMenu(host, {50, 50}, items());
  f.d.tree().layoutNow();
  f.d.press("Down");
  f.d.press("Down");
  f.d.press("Down");
  f.d.press("Enter");
  REQUIRE(m->submenu());
  f.d.press("Down");
  f.d.press("Space");
  CHECK(ranS2 == 1);
  CHECK(f.overlay->openCount() == 0);
  f.d.step();  // the closed menus are destroyed at the next frame

  // Esc on the root menu closes it; the disabled action, once enabled, becomes selectable.
  eEnabled = true;
  m = openContextMenu(host, {50, 50}, items());
  f.d.tree().layoutNow();
  f.d.press("End");
  CHECK(m->highlighted() == 6);
  f.d.press("Escape");
  CHECK(f.overlay->openCount() == 0);
  CHECK(ranA == 0);
}

TEST_CASE("context menu (BR.Q, real key dispatch): typing jumps to the first match (prefix, word start, inside); "
          "Backspace, the 1 s reset, Space inside a buffer, Enter picks; a submenu matches its own items") {
  Fixture f;
  auto& host = f.add<Widget>(300, 260, "host");
  int chosen = 0;
  auto items = [&] {
    std::vector<MenuItem> v = {MenuItem::item("Ext. In", [&] { chosen = 1; }),      MenuItem::item("Resampling", [&] { chosen = 2; }),
                               MenuItem::item("No Input", [&] { chosen = 3; }),     MenuItem::sep(),
                               MenuItem::item("1 MIDI", [&] { chosen = 4; }),       MenuItem::item("Reverb Return", [&] { chosen = 5; }),
                               MenuItem::item("Remote", [&] { chosen = 6; }),
                               MenuItem::sub("More", {MenuItem::item("Alpha", [&] { chosen = 7; }), MenuItem::item("Beta", [&] { chosen = 8; })})};
    v[6].enabled = false;
    return v;
  };
  Menu* m = openContextMenu(host, {20, 20}, items());
  REQUIRE(m);
  f.d.tree().layoutNow();
  REQUIRE(f.d.tree().focus() == m);
  // The ticket: "res" jumps straight to Resampling, Enter picks it.
  CHECK(f.d.press("R") == KeyResult::Widget);
  CHECK(m->highlighted() == 1);
  f.d.press("E");
  f.d.press("S");
  CHECK(m->highlighted() == 1);
  CHECK(m->typed() == "res");
  f.d.press("Enter");
  CHECK(chosen == 2);
  CHECK(f.overlay->openCount() == 0);
  f.d.step();

  m = openContextMenu(host, {20, 20}, items());
  f.d.tree().layoutNow();
  // A longer buffer moves on; Backspace goes back; a key that matches nothing enabled is dropped (Remote is disabled).
  f.d.press("Shift+R");  // case-insensitive
  f.d.press("E");
  CHECK(m->highlighted() == 1);
  f.d.press("V");
  CHECK(m->highlighted() == 5);
  CHECK(m->typed() == "rev");
  f.d.press("Backspace");
  CHECK(m->typed() == "re");
  CHECK(m->highlighted() == 1);
  f.d.press("M");
  CHECK(m->typed() == "re");
  CHECK(m->highlighted() == 1);
  // The buffer empties after kTypeReset without a key; the arrows still work and empty it too.
  f.d.advance(Menu::kTypeReset + 0.1);
  CHECK(m->typed().empty());
  CHECK(m->highlighted() == 1);
  f.d.press("N");
  CHECK(m->highlighted() == 2);
  f.d.press("Down");
  CHECK(m->highlighted() == 4);
  CHECK(m->typed().empty());
  // No label starts with "in": the first with a word starting with it (Ext. In, before No Input); "inp": No Input.
  f.d.press("I");
  f.d.press("N");
  CHECK(m->highlighted() == 0);
  f.d.press("P");
  CHECK(m->highlighted() == 2);
  f.d.advance(Menu::kTypeReset + 0.1);
  // Neither a prefix nor a word start: inside a label.
  f.d.press("A");
  f.d.press("M");
  f.d.press("P");
  CHECK(m->highlighted() == 1);
  f.d.advance(Menu::kTypeReset + 0.1);
  // A digit; Space inside a started buffer is text ("no i"), not a choice.
  f.d.press("1");
  CHECK(m->highlighted() == 4);
  f.d.advance(Menu::kTypeReset + 0.1);
  f.d.press("N");
  f.d.press("O");
  f.d.press("Space");
  CHECK(f.overlay->openCount() == 1);
  CHECK(chosen == 2);
  f.d.press("I");
  CHECK(m->typed() == "no i");
  CHECK(m->highlighted() == 2);
  f.d.advance(Menu::kTypeReset + 0.1);
  // A prefix beats an earlier word start ("m": More, not 1 MIDI); in its submenu the keys match the submenu's items.
  f.d.press("M");
  CHECK(m->highlighted() == 7);
  f.d.press("Right");
  Menu* sub = m->submenu();
  REQUIRE(sub);
  REQUIRE(f.d.tree().focus() == sub);
  CHECK(sub->highlighted() == 0);
  f.d.press("B");
  CHECK(sub->highlighted() == 1);
  CHECK(m->highlighted() == 7);
  CHECK(m->typed().empty());
  f.d.advance(Menu::kTypeReset + 0.1);
  f.d.press("Space");  // an empty buffer: Space chooses, as before
  CHECK(chosen == 8);
  CHECK(f.overlay->openCount() == 0);
}

TEST_CASE("context menu: mouse hover opens a submenu after a rest; a click chooses; outside press dismisses") {
  Fixture f;
  auto& host = f.add<Widget>(300, 220, "host");
  int chosen = 0;
  Menu* m = openContextMenu(host, {20, 20}, {MenuItem::item("One", [&] { ++chosen; }), MenuItem::sub("More", {MenuItem::item("Two", [&] { chosen += 10; })})});
  REQUIRE(m);
  f.d.tree().layoutNow();
  f.d.move(centre(m->itemRect(1)));
  CHECK(m->highlighted() == 1);
  CHECK_FALSE(m->submenu());
  f.d.advance(0.3);  // hover rest
  REQUIRE(m->submenu());
  Menu* sub = m->submenu();
  f.d.move(centre(sub->itemRect(0)));
  f.d.click(centre(sub->itemRect(0)));
  CHECK(chosen == 10);
  CHECK(f.overlay->openCount() == 0);

  m = openContextMenu(host, {20, 20}, {MenuItem::item("One", [&] { ++chosen; })});
  f.d.tree().layoutNow();
  f.d.click({380, 280});  // outside: closes, nothing chosen
  CHECK(f.overlay->openCount() == 0);
  CHECK(chosen == 10);
  // Near the right/bottom edges the menu flips to stay on screen.
  m = openContextMenu(host, {395, 295}, {MenuItem::item("One"), MenuItem::item("Two")});
  f.d.tree().layoutNow();
  CHECK(m->rect().right() <= 400);
  CHECK(m->rect().bottom() <= 300);
  f.d.press("Escape");
}

// WT.7: an item's context items open at a right-click on it as a child menu at the pointer (the menu stays open
// under it); choosing one runs it and closes the chain. An item without any chooses on a right-click as before.
TEST_CASE("context menu (WT.7): a right-click on an item opens its context items at the pointer; choosing one closes all") {
  Fixture f;
  auto& host = f.add<Widget>(300, 220, "host");
  int chosen = 0, deleted = 0;
  MenuItem a = MenuItem::item("Alpha", [&] { ++chosen; });
  a.context.push_back(MenuItem::item("Delete Alpha", [&] { ++deleted; }));
  Menu* m = openContextMenu(host, {20, 20}, {std::move(a), MenuItem::item("Beta", [&] { chosen += 10; })});
  REQUIRE(m);
  f.d.tree().layoutNow();
  const Vec2 at = centre(m->itemRect(0));
  f.d.click(at, mod::kNone, PointerButton::Right);
  REQUIRE(m->submenu() != nullptr);
  CHECK(f.overlay->openCount() == 2);
  CHECK(chosen == 0);
  Menu* ctx = m->submenu();
  CHECK(ctx->items().at(0).label == "Delete Alpha");
  f.d.tree().layoutNow();
  CHECK(std::abs(ctx->rect().x - static_cast<int32_t>(at.x)) <= 1);  // at the pointer
  f.d.click(centre(ctx->itemRect(0)));
  CHECK(deleted == 1);
  CHECK(chosen == 0);
  CHECK(f.overlay->openCount() == 0);
  // Beta has none: a right-click chooses it.
  m = openContextMenu(host, {20, 20}, {MenuItem::item("Alpha"), MenuItem::item("Beta", [&] { chosen += 10; })});
  f.d.tree().layoutNow();
  f.d.click(centre(m->itemRect(1)), mod::kNone, PointerButton::Right);
  CHECK(chosen == 10);
  CHECK(f.overlay->openCount() == 0);
}

// SW.6 (SW-A-32): a menu taller than the window is placed at the window's height and scrolls: the wheel, and the arrow
// keys keep the highlight in view; a click chooses the item under the pointer after a scroll.
TEST_CASE("context menu (SW.6): taller than the window it scrolls by wheel and keys; a click picks what is under it") {
  Fixture f;
  auto& host = f.add<Widget>(300, 220, "host");
  int chosen = -1;
  std::vector<MenuItem> items;
  for (int i = 0; i < 40; ++i) {
    if (i == 10) items.push_back(MenuItem::sep());
    items.push_back(MenuItem::item("Item " + std::to_string(i), [&chosen, i] { chosen = i; }));
  }
  Menu* m = openContextMenu(host, {20, 20}, std::move(items));
  REQUIRE(m);
  f.d.tree().layoutNow();
  CHECK(m->rect().y >= 0);
  CHECK(m->rect().bottom() <= 300);
  REQUIRE(m->scrollable());
  CHECK(m->scroll() == 0);
  const Vec2 mid{static_cast<float>(m->rect().x + 20), static_cast<float>(m->rect().y + m->rect().h / 2)};
  // The wheel scrolls down (and not past the end).
  f.d.wheel(mid, -2.0f);
  CHECK(m->scroll() > 0);
  for (int i = 0; i < 40; ++i) f.d.wheel(mid, -2.0f);
  const int32_t end = m->scroll();
  const auto last = static_cast<int32_t>(m->items().size()) - 1;
  CHECK(m->itemRect(last).bottom() <= m->rect().bottom());
  CHECK(m->itemRect(last).bottom() >= m->rect().bottom() - 8);
  f.d.wheel(mid, -2.0f);
  CHECK(m->scroll() == end);
  // A click chooses the item drawn under the pointer: the last one.
  f.d.move(centre(m->itemRect(last)));
  CHECK(m->highlighted() == last);
  f.d.click(centre(m->itemRect(last)));
  CHECK(chosen == 39);
  // Keys: Home scrolls back to the top, End to the bottom (the highlight stays in view).
  m = openContextMenu(host, {20, 20}, [&] {
    std::vector<MenuItem> v;
    for (int i = 0; i < 40; ++i) v.push_back(MenuItem::item("Item " + std::to_string(i), [&chosen, i] { chosen = i; }));
    return v;
  }());
  f.d.tree().layoutNow();
  f.d.press("End");
  CHECK(m->highlighted() == 39);
  CHECK(m->scroll() > 0);
  CHECK(m->itemRect(39).bottom() <= m->rect().bottom());
  f.d.press("Home");
  CHECK(m->highlighted() == 0);
  CHECK(m->scroll() == 0);
  f.d.press("Up");  // wraps to the last: scrolled into view again
  CHECK(m->highlighted() == 39);
  CHECK(m->itemRect(39).y >= m->rect().y);
  f.d.press("Return");
  CHECK(chosen == 39);
  // A short menu never scrolls.
  m = openContextMenu(host, {20, 20}, {MenuItem::item("One"), MenuItem::item("Two")});
  f.d.tree().layoutNow();
  CHECK_FALSE(m->scrollable());
  f.d.wheel(centre(m->itemRect(0)), -3.0f);
  CHECK(m->scroll() == 0);
  f.d.press("Escape");
}

TEST_CASE("dropdown: click opens a menu below it, keyboard chooses; Up/Down change it directly") {
  Fixture f;
  auto& dd = f.add<Dropdown>(120, 18, "grid", std::vector<std::string>{"Adaptive", "1/16", "1/8", "Off"}, 0);
  std::vector<int32_t> changes;
  dd.onChange = [&](int32_t i) { changes.push_back(i); };
  f.d.click(centre(dd.rect()));
  REQUIRE(dd.menuOpen());
  auto* menu = dynamic_cast<Menu*>(f.overlay->top());
  REQUIRE(menu);
  f.d.tree().layoutNow();
  CHECK(menu->rect().y == dd.rect().bottom());
  CHECK(menu->rect().w >= dd.rect().w);
  CHECK(menu->highlighted() == 0);
  CHECK(menu->items()[0].checked);
  f.d.press("Down");
  f.d.press("Down");
  f.d.press("Enter");
  CHECK_FALSE(dd.menuOpen());
  CHECK(dd.index() == 2);
  REQUIRE(changes.size() == 1);
  CHECK(f.d.tree().focus() == &dd);  // focus returns to the dropdown
  f.d.press("Up");
  CHECK(dd.index() == 1);
  f.d.press("Up");
  f.d.press("Up");
  CHECK(dd.index() == 0);
  CHECK(changes.size() == 3);
  // Destroying the dropdown while its menu is open closes the menu.
  f.d.press("Enter");
  REQUIRE(dd.menuOpen());
  f.content->removeChild(dd);
  CHECK(f.overlay->openCount() == 0);
}

// --- popover / tooltip ----------------------------------------------------------------------------------

// PR.1: floating windows are independent popups: closing one (×) leaves the other windows open, also those opened after
// it, and takes along the menu opened after it; closeAll closes every one.
TEST_CASE("floating windows (PR.1): closing one keeps the others open; its later menu goes with it; closeAll closes all") {
  Fixture f(600, 400);
  int closedA = 0, closedB = 0;
  auto openWindow = [&](const char* name, float x, int& closed) {
    auto w = std::make_unique<FloatingWindow>(name, name, 120.0f, 80.0f);
    w->setGeometry({x, 20.0f, 160.0f, 120.0f});
    OverlayOptions o = FloatingWindow::floatingOptions(w->geometry(), 1.0f);
    o.onClosed = [&closed] { ++closed; };
    return static_cast<FloatingWindow*>(&f.overlay->open(std::move(w), std::move(o)));
  };
  FloatingWindow* a = openWindow("a", 20.0f, closedA);
  FloatingWindow* b = openWindow("b", 300.0f, closedB);
  Menu* menu = openContextMenu(*f.content, {100.0f, 300.0f}, {MenuItem::item("One"), MenuItem::item("Two")});
  REQUIRE(menu != nullptr);
  f.d.step();
  REQUIRE(f.overlay->openCount() == 3);
  // BR20.C: while the menu is open a press on a window under it is outside the menu: it closes the menu only.
  f.d.click(centre(b->closeButton().rect()));
  f.d.step();
  CHECK(closedB == 0);
  CHECK_FALSE(f.overlay->isOpen(*menu));
  REQUIRE(f.overlay->openCount() == 2);
  menu = openContextMenu(*f.content, {100.0f, 300.0f}, {MenuItem::item("One"), MenuItem::item("Two")});
  REQUIRE(menu != nullptr);
  f.d.step();
  REQUIRE(f.overlay->openCount() == 3);
  // The older window closed (what its × does): it and the menu after it close, the newer window stays.
  f.overlay->close(*a);
  f.d.step();
  CHECK(closedA == 1);
  CHECK(closedB == 0);
  CHECK(f.overlay->isOpen(*b));
  CHECK(f.overlay->openCount() == 1);
  // closeAll: every one.
  a = openWindow("a", 20.0f, closedA);
  f.d.step();
  REQUIRE(f.overlay->openCount() == 2);
  f.overlay->closeAll();
  CHECK(f.overlay->openCount() == 0);
  CHECK(closedA == 2);
  CHECK(closedB == 1);
}

// NV.2: as large as the layer and back; which window the key means.
TEST_CASE("floating windows (NV.2): filled = as large as the layer, back = where it was; no place of its own; current() is the one used last") {
  Fixture f(600, 400);
  CHECK(FloatingWindow::current(*f.content) == nullptr);
  const auto openWindow = [&](const char* name, FloatingWindow::Geometry g) {
    auto w = std::make_unique<FloatingWindow>(name, name, 120.0f, 80.0f);
    w->add<Button>("in", "In");
    w->setGeometry(g);
    return static_cast<FloatingWindow*>(&f.overlay->open(std::move(w), FloatingWindow::floatingOptions(g, 1.0f)));
  };
  FloatingWindow* a = openWindow("a", {20.0f, 30.0f, 200.0f, 120.0f});
  FloatingWindow* b = openWindow("b", {300.0f, 30.0f, 200.0f, 120.0f});
  f.d.step();
  int told = 0;
  a->onGeometry = [&](FloatingWindow&) { ++told; };
  // The one with the focus, else the topmost; a menu over it is no window.
  f.d.tree().setFocus(a);
  CHECK(FloatingWindow::current(*f.content) == a);
  f.d.tree().setFocus(nullptr);
  CHECK(FloatingWindow::current(*f.content) == b);

  const IRect was = a->rect(), all = f.overlay->rect();
  const FloatingWindow::Geometry g = a->geometry();
  a->setFilled(true);
  f.d.step();
  CHECK(a->filled());
  CHECK(a->rect() == all);
  CHECK(a->geometry() == g);
  CHECK(b->rect() != all);
  CHECK(f.overlay->top() == a);  // over b, which had been above it
  // Nothing drags it or makes it smaller: not its title, not its corner.
  f.d.drag({80.0f, 8.0f}, {140.0f, 60.0f}, 4);
  f.d.step();
  f.d.drag({597.0f, 397.0f}, {400.0f, 300.0f}, 4);
  f.d.step();
  CHECK(a->rect() == all);
  CHECK(a->geometry() == g);
  a->setFilled(false);
  f.d.step();
  CHECK(a->rect() == was);
  CHECK(told == 0);
  // A double click on the title, there and back; the title still drags it after that.
  const Vec2 title{static_cast<float>(was.x) + 60.0f, static_cast<float>(was.y) + 9.0f};
  f.d.doubleClick(title);
  f.d.step();
  CHECK(a->rect() == all);
  f.d.doubleClick(title);  // (inside it, but below its title now)
  f.d.step();
  CHECK(a->rect() == all);
  f.d.doubleClick({60.0f, 9.0f});
  f.d.step();
  CHECK(a->rect() == was);
  f.d.drag(title, {title.x + 30.0f, title.y + 20.0f}, 4);
  f.d.step();
  CHECK(a->rect().x == was.x + 30);
  CHECK(a->rect().y == was.y + 20);
  CHECK(a->rect().w == was.w);
  CHECK(told > 0);
}

// Its title bar has another colour while it has the keys: a menu opened over it took them, and when that closed only the part of the
// title that had been under the menu was painted again.
TEST_CASE("floating windows: the title bar is painted again when the focus comes in or goes, also by a menu; the rest of the window is not") {
  Fixture f(600, 400);
  auto w = std::make_unique<FloatingWindow>("a", "a", 120.0f, 80.0f);
  Button& in = w->add<Button>("in", "In");
  Button& in2 = w->add<Button>("in2", "In 2");
  w->setGeometry({20.0f, 20.0f, 300.0f, 200.0f});
  FloatingWindow& a = static_cast<FloatingWindow&>(f.overlay->open(std::move(w), FloatingWindow::floatingOptions({20.0f, 20.0f, 300.0f, 200.0f}, 1.0f)));
  UiTree& tree = f.d.tree();
  tree.setFocus(nullptr);
  f.d.step();
  const ClipRect r{a.rect().x, a.rect().y, a.rect().right(), a.rect().bottom()};
  const auto painted = [&](Widget* to) {  // what a move of the focus alone leaves to paint: the title bar's width?, its height
    tree.damage().clear();
    tree.setFocus(to);
    int32_t width = 0, bottom = r.y0;
    for (const ClipRect& q : tree.damage().rects())
      if (q.y0 <= r.y0 + 1) width = std::max(width, q.x1 - q.x0), bottom = std::max(bottom, q.y1);
    return std::pair{width >= r.x1 - r.x0, bottom - r.y0};
  };
  const auto [came, high] = painted(&in);
  CHECK(came);
  CHECK(high < (r.y1 - r.y0) / 2);
  CHECK_FALSE(painted(&in2).first);  // within it: nothing of the title changes
  CHECK(painted(nullptr).first);
  tree.setFocus(&in);
  f.d.step();
  tree.damage().clear();
  Menu* menu = openContextMenu(in, {200.0f, 300.0f}, {MenuItem::item("One")});
  REQUIRE(menu != nullptr);
  REQUIRE((tree.focus() == menu || menu->isAncestorOf(*tree.focus())));
  int32_t width = 0;
  for (const ClipRect& q : tree.damage().rects())
    if (q.y0 <= r.y0 + 1) width = std::max(width, q.x1 - q.x0);
  CHECK(width >= r.x1 - r.x0);
}

TEST_CASE("popover: anchored below, presses inside keep it, a press outside or Esc dismisses it") {
  Fixture f;
  auto& anchor = f.add<Button>(80, 18, "anchor", "Tuning");
  auto& under = f.add<Button>(80, 18, "under", "Under");
  int underClicks = 0;
  under.onClick = [&] { ++underClicks; };
  auto& field = f.add<TextEdit>(80, 18, "field", "x");
  int closed = 0;
  auto open = [&] {
    auto p = std::make_unique<Popover>("pop");
    p->setSize(Length::fixed(150), Length::fixed(80));
    p->add<Toggle>("snap", "Snap").setSize(Length::fixed(40), Length::fixed(18));
    OverlayOptions o;
    o.anchor = anchor.rect();
    o.onClosed = [&] { ++closed; };
    return &f.overlay->open(std::move(p), std::move(o));
  };
  f.d.tree().setFocus(&field);
  Widget* pop = open();
  f.d.tree().layoutNow();
  CHECK(pop->rect().x == anchor.rect().x);
  CHECK(pop->rect().y == anchor.rect().bottom());
  CHECK(f.d.tree().focus() == pop);
  // Inside (empty area and a child control): stays open.
  f.d.click({static_cast<float>(pop->rect().right() - 5), static_cast<float>(pop->rect().bottom() - 5)});
  auto* snap = dynamic_cast<Toggle*>(pop->find("snap"));
  REQUIRE(snap);
  f.d.click(centre(snap->rect()));
  CHECK(snap->on());
  CHECK(f.overlay->isOpen(*pop));
  // Outside, over another button: dismissed, and the press does not reach the button.
  f.d.click({390, 290});
  CHECK(closed == 1);
  CHECK(f.overlay->openCount() == 0);
  CHECK(f.d.tree().focus() == &field);  // focus restored
  CHECK(underClicks == 0);

  pop = open();
  f.d.tree().layoutNow();
  f.d.press("Escape");
  CHECK(closed == 2);
  CHECK(f.overlay->openCount() == 0);
  // Esc with focus on a control inside the popover also dismisses (bubbles to the popover).
  pop = open();
  f.d.tree().layoutNow();
  f.d.tree().setFocus(pop->find("snap"));
  f.d.press("Escape");
  CHECK(closed == 3);
  f.d.step();
}

TEST_CASE("tooltip: shown after the hover delay, hidden on move away or press") {
  Fixture f;
  auto& b = f.add<Button>(80, 18, "b", "Solo");
  b.setTooltip("Solo this track");
  auto& other = f.add<Button>(80, 18, "o", "Other");
  f.d.move(centre(b.rect()));
  f.d.advance(0.3);
  CHECK_FALSE(f.overlay->tooltipVisible());
  f.d.advance(0.4);
  CHECK(f.overlay->tooltipVisible());
  f.d.move(centre(other.rect()));
  CHECK_FALSE(f.overlay->tooltipVisible());
  f.d.move(centre(b.rect()));
  f.d.advance(0.7);
  CHECK(f.overlay->tooltipVisible());
  f.d.down(centre(b.rect()));
  CHECK_FALSE(f.overlay->tooltipVisible());
  f.d.up(centre(b.rect()));
  f.d.advance(2.0);
  CHECK_FALSE(f.overlay->tooltipVisible());  // no re-show without a new hover
}

TEST_CASE("info text: a control's info, inherited by children that have none") {
  Fixture f;
  auto& k = f.add<Knob>(40, 40, "k", ValueSpec{});
  k.setInfo("Track Pan", "Pans the track.");
  CHECK(infoFor(&k).title == "Track Pan");
  auto& group = f.add<Widget>(100, 30, "group");
  auto& inner = group.add<Label>("inner", "x");
  CHECK(infoFor(&inner).empty());
  auto& nested = k.add<Label>("nested", "y");  // a child without info inherits the knob's
  CHECK(infoFor(&nested).title == "Track Pan");
  CHECK(infoFor(nullptr).empty());
  f.d.move(centre(k.rect()));
  CHECK(infoFor(f.d.tree().hovered()).body == "Pans the track.");
}

// --- scrollbar / meter ----------------------------------------------------------------------------------

namespace {
class Tall : public Widget {
public:
  Tall() : Widget("content") { setSize(Length::fixed(50), Length::fixed(400)); }
};
}  // namespace

TEST_CASE("scrollbar: thumb follows the view, drags scroll it, track presses page") {
  Fixture f;
  auto& row = f.add<Widget>(70, 100, "row");
  row.setLayout(LayoutKind::Row);
  auto& view = row.add<ScrollView>("view", false, true);
  view.add<Tall>();
  auto& sb = row.add<Scrollbar>("bar", view);
  sb.setWidth(Length::fixed(10));
  f.d.tree().layoutNow();
  IRect t = sb.thumbRect();
  CHECK(t.h == 25);  // 100 / 400 of the 100 px track
  CHECK(t.y == sb.rect().y);
  view.scrollTo(0, 150);  // half way
  f.d.tree().layoutNow();
  t = sb.thumbRect();
  CHECK(t.y == sb.rect().y + 37);  // 75 px travel × 150 / 300
  f.d.drag(centre(t), {centre(t).x, centre(t).y + 20}, 4);
  CHECK(view.scrollY() == 228);  // thumb at 37 + 20 px of 75 px travel × 300 px of scroll
  f.d.click({centre(t).x, static_cast<float>(sb.rect().y + 2)});  // above the thumb: one page (view − 10 %) up
  CHECK(view.scrollY() == 228 - 90);
  // Wheel scrolling the view repaints the scrollbar.
  f.d.step();
  f.d.wheel(centre(view.rect()), -1);
  CHECK(f.d.tree().needsPaint());
}

TEST_CASE("meter: repaints only when a drawn pixel changes") {
  Fixture f;
  auto& m = f.add<Meter>(11, 103, "m");
  MeterLevels l;
  l.rmsDb[0] = -20, l.rmsDb[1] = -22, l.peakDb[0] = -12, l.peakDb[1] = -13;
  m.setLevels(l);
  f.d.step();
  CHECK_FALSE(f.d.tree().needsPaint());
  l.rmsDb[0] = -20.01f;  // well under a pixel (100 px for 60 dB)
  m.setLevels(l);
  CHECK_FALSE(f.d.tree().needsPaint());
  l.rmsDb[0] = -19.0f;
  m.setLevels(l);
  CHECK(f.d.tree().needsPaint());
  f.d.step();
  l.clip[1] = true;
  m.setLevels(l);
  CHECK(f.d.tree().needsPaint());
  int resets = 0;
  m.onResetClip = [&] { ++resets; };
  f.d.click({static_cast<float>(m.rect().x + 2), static_cast<float>(m.rect().y + 1)});
  CHECK(resets == 1);
}

// --- gallery --------------------------------------------------------------------------------------------

TEST_CASE("widgets gallery: idle draws nothing; every control kind is present") {
  TestDriver d(1040, 720);
  buildWidgetsGallery(d.tree());
  d.advance(0.5);
  const uint64_t frames = d.framesDrawn();
  d.advance(2.0);
  CHECK(d.framesDrawn() == frames);
  for (const char* p : {"body/left/states/label/c0/ctl", "body/left/states/button/c1/ctl", "body/left/states/toggles-on/c2/group/solo",
                        "body/left/states/dragbox/c3/ctl", "body/left/states/fader/c4/ctl", "body/left/states/knob/c0/ctl",
                        "body/left/states/textedit/c3/ctl", "body/left/states/dropdown/c0/ctl", "body/left/states/scrollbar/c0/group/bar",
                        "body/right/mixer/strip/meter-hot", "body/right/mixer/strip/volume", "body/left/bottom/colours/palette"})
    CHECK_MESSAGE(d.find(p) != nullptr, p);
  auto* overlay = dynamic_cast<OverlayLayer*>(d.find("overlay"));
  REQUIRE(overlay);
  CHECK(overlay->openCount() == 3);  // context menu, its submenu, the popover
  CHECK(overlay->tooltipVisible());
}

namespace {
void checkWidgetsGolden(float scale, const char* scaleName) {
  uint32_t w = 0, h = 0;
  sceneDefaultSize("widgets", w, h);
  const std::string file = scaleName ? std::string("widgets@") + scaleName + "x" : std::string("widgets");
  GpuOptions o;
  o.validation = true;
  auto img = renderSceneImage("widgets", w, h, o, UiScale(scale));
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/ui/golden/" + file + ".png");
  if (!ref) (void)writePng(file + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  // T0.7-fix5: the shared golden rule (tests/ui/golden_check.h).
  ImageDiff d;
  const bool pass = pq::ui::test::matchesGolden(file, *img, *ref, true, &d);
  REQUIRE(d.sameSize);
  MESSAGE(file << ": " << pq::ui::test::describe(d));
  CHECK(pass);
}
}  // namespace

TEST_CASE("render: widgets matches the golden image") { checkWidgetsGolden(1.0f, nullptr); }
TEST_CASE("render: widgets matches the golden image at UI scale 1.5") { checkWidgetsGolden(1.5f, "1.5"); }

// TMM.13-fix1 L16: a context menu opened from a tree drawn inside another tree's widget (a hosted PanelFace) opens in
// the outer tree's layer AT the point where the host shows it, as a Dropdown's menu does (OverlayLayer::anchorRect);
// it used the inner tree's coordinates in the outer tree.
TEST_CASE("context menu: from a hosted tree, placed where the host shows the point") {
  Fixture f;
  auto& host = f.add<Widget>(300, 200, "host");
  struct Host final : TreeHost {
    Widget* w = nullptr;
    Widget* hostWidget() const noexcept override { return w; }
    IRect toHost(const IRect& r) const noexcept override { return {r.x + 100, r.y + 40, r.w, r.h}; }
    void treeNeedsUpdate() noexcept override {}
  } link;
  link.w = &host;
  TestDriver inner(200, 100);
  Widget& innerRoot = inner.setRoot<Widget>();
  inner.tree().setHost(&link);
  inner.tree().layoutNow();
  Menu* m = openContextMenu(innerRoot, {10, 12}, {MenuItem::item("One")});
  REQUIRE(m);
  f.d.tree().layoutNow();
  CHECK(f.overlay->openCount() == 1);  // the outer tree's layer
  CHECK(m->rect().x == 110);
  CHECK(m->rect().y == 52);
  inner.tree().setHost(nullptr);
}

// TX.node-menu-fix1 (the user's crash in the node menu): a popup that closes itself on the press that chooses (a click
// on a row) leaves the tree inside its own onPointer(Down). The tree must not capture it: the overlay frees it at the
// next frame, and a capture outliving it made the next cursor query call through a freed vtable. Freed memory is
// poisoned while the press, the frames and the release run (the app's loop: update, then cursor()).
TEST_CASE("overlay: a popup closed by its own press is not captured; frames, the cursor and the release are safe") {
  struct ClosesOnPress : Widget {
    int presses = 0;
    bool onPointer(const PointerEvent& e) override {
      if (e.type != PointerType::Down) return true;
      ++presses;
      if (OverlayLayer* l = OverlayLayer::of(*this)) l->close(*this);
      return true;  // consumed: the press is this popup's
    }
  };
  Fixture f;
  Button& behind = f.add<Button>(120, 30, "behind", "Behind");
  auto popup = std::make_unique<ClosesOnPress>();
  popup->setSize(Length::fixed(100), Length::fixed(60));
  OverlayOptions o;
  o.anchor = {40, 40, 0, 0};
  o.placement = Placement::AtPoint;
  int closed = 0;
  o.onClosed = [&] { ++closed; };
  auto& p = static_cast<ClosesOnPress&>(f.overlay->open(std::move(popup), std::move(o)));
  f.d.tree().layoutNow();
  const Vec2 at = centre(p.rect());
  f.d.move(at);
  {
    pq::alloc_trap::PoisonFrees poison;
    f.d.down(at);
    CHECK(p.presses == 1);  // (p is alive until the next frame: the overlay's graveyard)
    CHECK(closed == 1);
    CHECK(f.d.tree().captured() == nullptr);
    for (int i = 0; i < 3; ++i) {
      f.d.step();
      (void)f.d.tree().cursor();
    }
    f.d.move({at.x + 4.0f, at.y});
    (void)f.d.tree().cursor();
    f.d.up({at.x + 4.0f, at.y});
    f.d.step();
    (void)f.d.tree().cursor();
  }
  CHECK(f.overlay->openCount() == 0);
  // The tree works on: a click on the button behind.
  int clicks = 0;
  behind.onClick = [&] { ++clicks; };
  f.d.click(centre(behind.rect()));
  CHECK(clicks == 1);
}
