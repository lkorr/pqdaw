// DR.4 (docs/plans/DR.md "DR.4"; pq/document/note_devices.h the Drum Sequencer's panel): the element kind the Drum
// Sequencer's panel adds — general: bound to a note device by a Data binding, never to the sequencer by name.
//
//   drumpattern  the BAR a Drum Sequencer plays (slot 0: a Data binding naming the device): doc::drumPattern — the
//                stage's own functions run offline over the device's values, the kit after it and the track's groove
//                section at the song position (PanelTarget::songTick). A row per role that has a pad (cymbals on top,
//                the kick at the bottom), time across at the PLAYED places: a tick per step of the figure (long steps
//                bright, short ones faint), beat lines, a dot per note — its size the velocity, ghosts faint, notes
//                between steps (subdivisions, a fill's extra notes) hollow —, the fill's stretch and notes tinted.
//                While the device's stage plays (PanelTarget::noteStatus: its step, its bar in the phrase) the playing
//                step is lit and the view follows the bar of the phrase; idle it shows the bar its chip names ("Bar
//                1 / 4", top left: a click steps through the phrase — view state). Recomputed only when its input key
//                (the device's values, the track, the timeline, the tempo, the bar) moved.
//
// DS.3 (docs/plans/BR14.md "DS.3"):
//   drummix      the SELECTED drum's values (slot 0: a Data binding naming the device): a column per value — Density,
//                Level, Nudge, Chance (vertical sliders), Bars (a vertical stack of the phrase's bar cells), Follow (a
//                three-cell switch). The drum is picked by a click on its name in the drumpattern's grid (Kick until
//                then): VIEW state the two share through the target (PanelTarget::viewValue, element 0), not saved.
//                The panel puts it in a fold under the grid (closed by default; DF.2): closed, the device is only
//                the top row and the grid's one-line readout says the values.
//
// DF.2: the grid's steps and beat lines sit where the bar plays them — through the track's composed groove (both
// layers, GL.6's nested grid, GL.7's automated values at the shown cycle), the compile the engine plays (doc::
// RegionWarps via views/common/region_warp.h TrackRegionWarp), kept per groove version: a groove edit (on another
// track's lane too) recomputes the bar; a playing frame compiles nothing.
//
// Cost: the status is read only while painted: per host frame tick a few relaxed loads. DQ.1b: what the view reads
// from the document (the device, the key of its values, the page params' specs) is resolved once per target revision
// (a new snapshot), not per frame: a playing frame (the song position moved) costs the bar lookup and a hash, a paint
// no device lookups. UI thread only.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../common/region_warp.h"
#include "elements_internal.h"
#include "pq/core/note_stage_status.h"
#include "pq/document/drum_kit.h"
#include "pq/document/note_devices.h"
#include "pq/document/note_pattern.h"
#include "pq/document/panel.h"
#include "pq/views/panel/drum_seq_elements.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::array<std::string_view, 1> kPatternSlots = {"device"};

uint64_t hmix(uint64_t h, uint64_t v) noexcept {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  return h;
}
uint64_t bitsOf(double v) noexcept {
  uint64_t b = 0;
  std::memcpy(&b, &v, sizeof b);
  return b;
}

// DS.2 / DS.3: the per-drum values (docs/plans/BR13.md "DS.2", BR14.md "DS.3"): the drummix element's columns, one per
// value of the selected drum. DS.4: the pitch columns — Pitch, Var(iation), Fill (the fill ramp), Bend and its Time.
enum class Value : uint8_t { Density, Level, Nudge, Chance, Bars, Follow, Pitch, Var, Fill, Bend, BendTime, Count };
// DS.4: a value that sounds only through the kit's Pitch from notes (an edit of it switches that on: drum_kit.h).
constexpr bool pitchValue(Value v) noexcept { return v == Value::Pitch || v == Value::Var || v == Value::Fill || v == Value::Bend; }
// (views never include the engine: its DrumRole count, the Bars mask's length and the Phrase menu's bars (1 << index,
// kDrumPhraseBars), as pq/engine/drum_pattern.h has them)
constexpr int32_t kDrumRoles = 11, kRegionBars = 16, kPhraseChoices = 5;
constexpr std::array<std::string_view, static_cast<size_t>(Value::Count)> kValueName = {
    "Density", "Level", "Nudge", "Chance", "Bars", "Follow", "Pitch", "Var", "Fill", "Bend", "Time"};
constexpr std::array<std::string_view, static_cast<size_t>(Value::Count)> kRolePrefix = {
    "mix", "level", "nudge", "chance", "bars", "follow", "pitch", "pitchVar", "fillPitch", "bend", "bendMs"};
// engine::DrumRole's param suffixes and the names the panel shows for them.
constexpr std::array<std::string_view, kDrumRoles> kRoleParam = {"Kick", "Snare", "Hat",   "OpenHat", "Ride",  "Bell",
                                                                 "Tom",  "Perc",  "Perc2", "Shaker",  "Crash"};
constexpr std::array<std::string_view, kDrumRoles> kRoleName = {"Kick", "Snare",  "Hat",    "Open Hat", "Ride", "Bell",
                                                                "Tom",  "Perc 1", "Perc 2", "Shaker",   "Crash"};
constexpr std::array<std::string_view, 3> kFollowWord = {"Both", "Bar", "Beat"};
enum class Look : uint8_t { Fader, Bars, Follow };
struct Column {
  Value value;
  Look look;
};
constexpr std::array<Column, 11> kColumns = {{{Value::Density, Look::Fader},
                                              {Value::Level, Look::Fader},
                                              {Value::Nudge, Look::Fader},
                                              {Value::Chance, Look::Fader},
                                              {Value::Bars, Look::Bars},
                                              {Value::Follow, Look::Follow},
                                              {Value::Pitch, Look::Fader},
                                              {Value::Var, Look::Fader},
                                              {Value::Fill, Look::Fader},
                                              {Value::Bend, Look::Fader},
                                              {Value::BendTime, Look::Fader}}};

// The view state the pattern view and the values share (PanelTarget::viewValue under element 0: no element has id 0):
// the selected drum (an engine::DrumRole; Kick by default) and the bar of the phrase the pattern view shows (−1: none).
constexpr uint32_t kShared = 0;
constexpr std::string_view kRoleKey = "drumRole", kBarKey = "drumBar";
int32_t selectedRole(const PanelTarget& t) {
  return std::clamp(static_cast<int32_t>(std::lround(t.viewValue(kShared, kRoleKey, 0.0))), 0, kDrumRoles - 1);
}

// The document param value `v` is for engine::DrumRole `role` ("mixKick", "barsTom", "followHat" …).
std::string valueParam(Value v, int32_t role) {
  if (role < 0 || role >= kDrumRoles) return {};
  return std::string(kRolePrefix[static_cast<size_t>(v)]) + std::string(kRoleParam[static_cast<size_t>(role)]);
}
const doc::NoteParamSpec* paramSpec(std::string_view name) {
  const doc::NoteDeviceType* type = doc::findNoteDeviceType("drum_sequencer");
  return type != nullptr ? type->param(name) : nullptr;
}
// DQ.1b: the specs of the per-drum values, looked up once per element (the type table's specs live as long as the
// program).
class ValueSpecs {
public:
  const doc::NoteParamSpec* of(Value v, int32_t role) const {
    if (role < 0 || role >= kDrumRoles) return nullptr;
    if (!ready_) {
      for (size_t k = 0; k < specs_.size(); ++k)
        for (int32_t r = 0; r < kDrumRoles; ++r) specs_[k][static_cast<size_t>(r)] = paramSpec(valueParam(static_cast<Value>(k), r));
      phrase_ = paramSpec("phrase");
      ready_ = true;
    }
    return specs_[static_cast<size_t>(v)][static_cast<size_t>(role)];
  }
  const doc::NoteParamSpec* phrase() const {
    (void)of(Value::Density, 0);
    return phrase_;
  }

private:
  mutable std::array<std::array<const doc::NoteParamSpec*, kDrumRoles>, static_cast<size_t>(Value::Count)> specs_{};
  mutable const doc::NoteParamSpec* phrase_ = nullptr;
  mutable bool ready_ = false;
};

std::string valueHelp(Value v) {
  switch (v) {
    case Value::Density: return "How much this drum plays: 0 none, 1 as the pattern makes it, up to 2. The Density knob scales every drum.";
    case Value::Level: return "This drum's loudness: its velocities scaled (1: as made).";
    case Value::Nudge: return "This drum moved earlier (down) or later (up) in time, up to 50 ms.";
    case Value::Chance: return "The chance each of this drum's notes plays (the Seed decides which: the same every time).";
    case Value::Bars: return "The bars of the phrase this drum plays in: click a cell (bar 1 at the top) to switch it.";
    case Value::Follow: return "Which layers of the track's groove this drum follows: both, the bar layer or the beat layer.";
    case Value::Pitch: return "This drum's notes moved up or down in pitch, in cents (± two octaves). Needs the Drum Sampler's Pitch from notes: an edit here switches it on.";
    case Value::Var: return "Each of this drum's notes moved by up to this many cents, up or down (the Seed decides how far: the same every time). Needs Pitch from notes.";
    case Value::Fill: return "In a fill, this drum's notes bend from 0 at the fill's first note to this many cents at its end. Needs Pitch from notes.";
    case Value::Bend: return "How far each of this drum's notes glides in pitch after it starts, in cents (down: a tom's drop). Needs Pitch from notes.";
    case Value::BendTime: return "How long this drum's Bend takes, in milliseconds.";
    case Value::Count: break;
  }
  return {};
}

class DrumPatternView final : public Element {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {"colour", StyleSpec::Type::Token, 0, "value"},
  };
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return th.device.display; }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    p.roundedRect({0.0f, 0.0f, desc_.w, desc_.h}, 4.0f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    if (env.target != nullptr) {
      if (const NoteStageStatus* st = status(*env.target)) (void)read(*st);
      ensure(*env.target);
      publishBar(*env.target);
    }
    const Rgba accent = colour(th, "colour", "value", th.face.value);
    const Rgba ink = th.device.displayText;
    const Rgba tint = th.face.signal;
    if (!pat_.valid) {
      p.text({desc_.w * 0.5f, desc_.h * 0.5f}, "No pattern", 7.5f, ink);
      return;
    }
    // The bar chip and the figure.
    const Rect c = barChip();
    outlineRect(p, c, 2.5f, 1.0f, live() ? accent : (hoverChip_ ? th.face.hover : ink));
    char s[160];
    std::snprintf(s, sizeof s, "Bar %d / %d", pat_.bar + 1, pat_.phrase);
    p.text({(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f}, s, 6.0f, live() ? accent : ink);
    std::snprintf(s, sizeof s, "%s \xC2\xB7 %u note%s%s", pat_.figure.c_str(), pat_.count, pat_.count == 1 ? "" : "s",
                  pat_.fill ? " \xC2\xB7 fill" : "");
    p.textAligned({c.x1 + 6.0f, 8.5f}, s, 6.0f, ink, 0.0f);
    const Rect r = plot();
    if (!pat_.kit || pat_.rows.empty()) {
      p.text({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f - 5.0f}, "No kit to play", 7.5f, ink);
      p.text({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f + 6.0f},
             "Put a Drum Sampler after this device, load pads and give them roles (Kick, Snare, Hat \xE2\x80\xA6)", 6.0f,
             ui::mulAlpha(ink, 0.8f));
      return;
    }
    auto X = [&](float x) { return r.x0 + x * (r.x1 - r.x0); };
    const auto rows = static_cast<float>(pat_.rows.size());
    const float rowH = (r.y1 - r.y0) / rows;
    auto Y = [&](size_t row) { return r.y0 + (static_cast<float>(row) + 0.5f) * rowH; };
    // The selected drum's rows (their names lit, a faint band across the grid; the Toms share one role).
    const int32_t role = env.target != nullptr ? selectedRole(*env.target) : -1;
    for (size_t i = 0; i < pat_.rows.size(); ++i)
      if (pat_.rows[i].role == role)
        p.roundedRect({2.0f, r.y0 + static_cast<float>(i) * rowH, r.x1, r.y0 + static_cast<float>(i + 1) * rowH}, 1.5f,
                      ui::mulAlpha(accent, 0.10f));
    // The fill's stretch.
    if (pat_.fill && pat_.fillFrom >= 0.0f) p.roundedRect({X(pat_.fillFrom) - 3.0f, r.y0, r.x1, r.y1}, 2.0f, ui::mulAlpha(tint, 0.10f));
    // The playing step.
    const int32_t lit = live() ? litStep_ : -1;
    if (lit >= 0 && lit < static_cast<int32_t>(pat_.steps.size())) {
      const float x0 = X(pat_.steps[static_cast<size_t>(lit)]);
      const float x1 = lit + 1 < static_cast<int32_t>(pat_.steps.size()) ? X(pat_.steps[static_cast<size_t>(lit) + 1]) : r.x1;
      p.roundedRect({x0 - 1.0f, r.y0, std::max(x1 - 1.0f, x0 + 1.0f), r.y1}, 1.5f, ui::mulAlpha(accent, 0.16f));
    }
    // Rows, beats, steps.
    for (size_t i = 0; i < pat_.rows.size(); ++i) {
      const bool sel = pat_.rows[i].role == role, hov = static_cast<int32_t>(i) == hoverRow_;
      p.textAligned({r.x0 - 7.0f, Y(i)}, pat_.rows[i].name, std::min(6.5f, rowH * 0.8f), sel ? accent : (hov ? th.face.hover : ink), 1.0f);
      if (i > 0) p.line({r.x0, r.y0 + static_cast<float>(i) * rowH}, {r.x1, r.y0 + static_cast<float>(i) * rowH}, 0.5f, ui::mulAlpha(th.device.displayGrid, 0.5f));
    }
    // GL.6: the beats at their played places when the steps are the groove's beats × sub-beats; the beat groups'
    // starts (where kick and snare anchor) drawn strong, the other beats faint; a sub-group start inside a beat (5 =
    // 3+2) gets a long tick like a long step.
    const auto beats = static_cast<size_t>(std::max(pat_.beats, 1)), sub = static_cast<size_t>(std::max(pat_.sub, 1));
    const bool grid = pat_.steps.size() == beats * sub;
    std::vector<uint8_t> groupStart(beats + 1, 0), subStart(sub, 0);
    groupStart[0] = groupStart[beats] = 1;
    for (size_t g = 0, b = 0; g < pat_.groups.size() && b < beats; b += static_cast<size_t>(std::max(pat_.groups[g], 1)), ++g) groupStart[b] = 1;
    if (pat_.groups.empty()) std::fill(groupStart.begin(), groupStart.end(), uint8_t{1});
    for (size_t g = 0, j = 0; g + 1 < pat_.subGroups.size(); ++g) {
      j += static_cast<size_t>(std::max(pat_.subGroups[g], 1));
      if (j < sub) subStart[j] = 1;
    }
    // DF.2: every beat at its played place (doc::drumPattern's beatAt: through the track's composed groove).
    for (size_t b = 0; b <= beats; ++b) {
      const float x = b == beats ? r.x1 : X(b < pat_.beatAt.size() ? pat_.beatAt[b] : static_cast<float>(b) / static_cast<float>(beats));
      const bool strong = groupStart[b] != 0;
      p.line({x, r.y0}, {x, r.y1}, strong ? 0.8f : 0.5f, strong ? th.device.displayGridMajor : ui::mulAlpha(th.device.displayGridMajor, 0.55f));
    }
    for (size_t k = 0; k < pat_.steps.size(); ++k) {
      const float x = X(pat_.steps[k]);
      const bool lng = pat_.cls[k] == 0 || (grid && subStart[k % sub] != 0);
      p.line({x, r.y1}, {x, r.y1 + (lng ? 5.0f : 3.0f)}, lng ? 1.0f : 0.7f, ui::mulAlpha(ink, lng ? 0.9f : 0.55f));
    }
    // The notes.
    const float maxR = std::clamp(rowH * 0.42f, 1.6f, 4.2f);
    for (size_t i = 0; i < pat_.rows.size(); ++i)
      for (const doc::DrumPatternHit& h : pat_.rows[i].hits) {
        const Vec2 at{X(h.x), Y(i)};
        const float rad = std::max(1.1f, maxR * (0.35f + 0.65f * h.velocity));
        const bool on = lit >= 0 && h.step == lit;
        const Rgba col = h.fill ? tint : accent;
        if (on) {
          p.beginGlow();
          p.glow(at, rad + 5.0f, ui::mulAlpha(col, 0.45f));
          p.endGlow();
        }
        if (h.step < 0) p.ring(at, rad, 0.9f, ui::mulAlpha(col, h.ghost ? 0.6f : 0.95f));  // between steps: hollow
        else p.disc(at, rad, ui::mulAlpha(col, on ? 1.0f : (h.ghost ? 0.5f : 0.9f)));
      }
    // The selected drum's values on one line, under the grid (what shows of them while the values' fold is closed).
    if (env.target != nullptr) p.textAligned({4.0f, desc_.h - 5.5f}, selectionText(*env.target), 5.6f, accent, 0.0f);
  }
  uint64_t liveKey(const PanelTarget& t) const override {
    uint64_t h = hmix(hmix(0x44525054ull, serial_), static_cast<uint64_t>(litStep_ + 2) | (static_cast<uint64_t>(barLive_ + 2) << 16));
    h = hmix(h, (hoverChip_ ? 1u : 0u) | (static_cast<uint64_t>(shownBar_) << 8));
    h = hmix(h, static_cast<uint64_t>(selectedRole(t) + 1) | static_cast<uint64_t>(hoverRow_ + 1) << 16);
    h = hmix(h, inputKey(t));
    return h == kAnyChange ? h - 1 : h;
  }
  bool frameTick(PanelTarget& t) override {
    playing_ = t.transportPlaying();
    const Ticks at = t.songTick();
    const bool moved = at != tick_;  // (the bar under the playhead: the figure follows the groove section there)
    const NoteStageStatus* st = status(t);
    const bool changed = st != nullptr && read(*st);
    if (changed) publishBar(t);
    return changed || (moved && inputKey(t) != key_);
  }
  bool ticking() const noexcept override { return status_ != nullptr && (playing_ || litStep_ >= 0); }
  void tellShown(PanelTarget& t, const Rect& part) const override {  // CP.13a
    if (const doc::Binding* b = binding(); b != nullptr) t.liveStage(b->device);
    Element::tellShown(t, part);
  }
  void describe(const PanelTarget&, std::string& title, std::string& body) const override {
    if (hoverRow_ >= 0 && static_cast<size_t>(hoverRow_) < pat_.rows.size()) {
      title = pat_.rows[static_cast<size_t>(hoverRow_)].name;
      body = "Click to pick this drum: its values on the line under the grid, and as sliders below it (the chevron on the right opens them).";
      return;
    }
    title = "Pattern";
    body = std::string(txt("help", "The bar the sequencer plays."));
  }
  bool hit(Vec2 l) const noexcept override { return l.x >= 0.0f && l.y >= 0.0f && l.x <= desc_.w && l.y <= desc_.h; }
  bool interactive() const noexcept override { return true; }
  ui::Cursor cursor() const noexcept override { return hoverChip_ || hoverRow_ >= 0 ? ui::Cursor::Pointer : ui::Cursor::Inherit; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    const Vec2 l = e.local;
    if (e.kind == K::Move || e.kind == K::Leave) {
      const bool leave = e.kind == K::Leave;
      const bool chip = !leave && inside(barChip(), l);
      const int32_t rw = leave ? -1 : rowNameAt(l);
      const bool changed = chip != hoverChip_ || rw != hoverRow_;
      hoverChip_ = chip;
      hoverRow_ = rw;
      return changed;
    }
    if (e.kind != K::Down || e.button != ui::PointerButton::Left) return false;
    ensure(t);
    if (inside(barChip(), l)) {
      shownBar_ = (shownBar_ + 1) % std::max(pat_.phrase, 1);  // the next bar of the phrase (idle: what the view shows)
      ensure(t);
      publishBar(t);
      return true;
    }
    if (const int32_t rw = rowNameAt(l); rw >= 0) {
      if (const int32_t role = pat_.rows[static_cast<size_t>(rw)].role; role >= 0 && role < kDrumRoles)
        t.setViewValue(kShared, kRoleKey, static_cast<double>(role));
      return true;
    }
    return false;
  }
  // tests
  const doc::DrumPattern& pattern(const PanelTarget& t) {
    ensure(t);
    return pat_;
  }
  int32_t litStep() const noexcept { return live() ? litStep_ : -1; }
  uint64_t computes() const noexcept { return computes_; }
  uint64_t resolves() const noexcept { return resolves_; }
  Vec2 chipCentre() const noexcept {
    const Rect c = barChip();
    return {(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f};
  }
  Vec2 rowName(size_t row) const noexcept {
    const Rect r = plot();
    const float rowH = (r.y1 - r.y0) / static_cast<float>(std::max<size_t>(1, pat_.rows.size()));
    return {r.x0 - 14.0f, r.y0 + (static_cast<float>(row) + 0.5f) * rowH};
  }
  std::string selectedLine(const PanelTarget& t) const { return selectionText(t); }

private:
  static constexpr float kTop = 19.0f, kLine = 11.0f;
  Rect barChip() const noexcept { return {5.0f, 3.0f, 55.0f, 14.0f}; }
  Rect plot() const noexcept { return {46.0f, kTop, desc_.w - 14.0f, desc_.h - kLine - 8.0f}; }
  static bool inside(const Rect& r, Vec2 l) noexcept { return l.x >= r.x0 && l.x <= r.x1 && l.y >= r.y0 && l.y <= r.y1; }
  int32_t rowNameAt(Vec2 l) const noexcept {
    const Rect r = plot();
    if (!pat_.kit || pat_.rows.empty() || l.x < 0.0f || l.x >= r.x0 || l.y < r.y0 || l.y >= r.y1) return -1;
    const auto i = static_cast<int32_t>((l.y - r.y0) / ((r.y1 - r.y0) / static_cast<float>(pat_.rows.size())));
    return std::clamp(i, 0, static_cast<int32_t>(pat_.rows.size()) - 1);
  }
  int32_t cells() const noexcept { return std::clamp(pat_.phrase, 1, kRegionBars); }
  // The bar of the phrase the view shows, for the values' Bars column (it lights that bar's cell).
  void publishBar(PanelTarget& t) const {
    const int32_t bar = pat_.valid ? barNow() % std::max(pat_.phrase, 1) : -1;
    if (t.viewValue(kShared, kBarKey, -1.0) != static_cast<double>(bar)) t.setViewValue(kShared, kBarKey, static_cast<double>(bar));
  }
  // DQ.1b: the document as the view reads it, resolved once per target revision (PanelTarget::revision moves with
  // every new snapshot): the device and the key of everything of it the pattern depends on.
  struct DocView {
    uint64_t rev = ~0ull;
    const doc::Project* project = nullptr;
    const doc::Device* device = nullptr;
    uint64_t key = 0;
  };
  const DocView& docView(const PanelTarget& t) const {
    const uint64_t rev = t.revision();
    const doc::Project* pr = t.project();
    if (rev == doc_.rev && pr == doc_.project) return doc_;
    ++resolves_;
    doc_ = DocView{rev, pr, nullptr, 0};
    const doc::Binding* b = binding();
    if (b == nullptr || pr == nullptr) return doc_;
    const doc::DeviceLoc loc = doc::findDevice(*pr, b->device);
    if (loc.device == nullptr) return doc_;
    doc_.device = loc.device;
    uint64_t h = hmix(0xD7u, reinterpret_cast<uintptr_t>(loc.track));  // (a track edit: the kit's pads, roles, samples)
    h = hmix(h, reinterpret_cast<uintptr_t>(loc.device));
    h = hmix(h, reinterpret_cast<uintptr_t>(pr->timeline.get()));  // the signatures
    // DF.2: the track's groove (its sections, layers, GL.7 lanes on any track): recompiled only when its key moved
    if (warp_.update(*pr, loc.track->id)) ++warpVersion_;
    h = hmix(h, warpVersion_);
    if (const doc::NoteDeviceType* type = doc::noteDeviceTypeOf(*loc.device))
      for (const doc::NoteParamSpec& s : type->params) h = hmix(h, bitsOf(doc::noteDeviceValue(*loc.device, s)));
    doc_.key = h;
    return doc_;
  }
  double value(const PanelTarget& t, const doc::NoteParamSpec& spec) const {
    const doc::Device* d = docView(t).device;
    return d != nullptr ? doc::noteDeviceValue(*d, spec) : spec.def;
  }
  // "Kick · density 1.00 · level 1.00 · nudge +0 ms · chance 1.00 · bars 1 2 3 4 · follows Bar" (the selected drum's).
  std::string selectionText(const PanelTarget& t) const {
    const int32_t role = selectedRole(t);
    auto v = [&](Value p) {
      const doc::NoteParamSpec* s = specs_.of(p, role);
      return s != nullptr ? value(t, *s) : 0.0;
    };
    const auto mask = static_cast<uint32_t>(std::lround(v(Value::Bars)));
    std::string bars;
    for (int32_t k = 0; k < cells(); ++k)
      if ((mask >> static_cast<uint32_t>(k) & 1u) != 0) bars += (bars.empty() ? "" : " ") + std::to_string(k + 1);
    if (bars.empty()) bars = "none";
    char buf[200];
    std::snprintf(buf, sizeof buf, "%s \xC2\xB7 density %.2f \xC2\xB7 level %.2f \xC2\xB7 nudge %+.0f ms \xC2\xB7 chance %.2f \xC2\xB7 bars %s \xC2\xB7 follows %s",
                  std::string(kRoleName[static_cast<size_t>(role)]).c_str(), v(Value::Density), v(Value::Level), v(Value::Nudge),
                  v(Value::Chance), bars.c_str(),
                  std::string(kFollowWord[static_cast<size_t>(std::clamp<long>(std::lround(v(Value::Follow)), 0, 2))]).c_str());
    return buf;
  }
  bool live() const noexcept { return litStep_ >= 0; }
  const NoteStageStatus* status(const PanelTarget& t) {
    const doc::Binding* b = binding();
    if (!status_ && b != nullptr && b->device.valid()) status_ = t.noteStatus(b->device);
    return status_.get();
  }
  // The bar shown: the stage's bar of the phrase while it plays, else the chip's.
  int32_t barNow() const noexcept { return live() && barLive_ >= 0 ? barLive_ : shownBar_; }
  uint64_t inputKey(const PanelTarget& t) const {
    const DocView& dv = docView(t);
    if (dv.device == nullptr) return 0;
    const doc::Project* pr = dv.project;
    uint64_t h = dv.key;
    // the cycle under the song position: the bar (a signature's bars; sections start on bars)
    const Ticks at = t.songTick();
    const int64_t bar = pr->timeline ? pr->timeline->sigMap.ticksToBarBeat(at).bar : at / kTicksPerWhole;
    h = hmix(h, static_cast<uint64_t>(bar));
    h = hmix(h, static_cast<uint64_t>(barNow() + 1));
    return hmix(h, bitsOf(t.tempoBpm()));
  }
  void ensure(const PanelTarget& t) {
    const uint64_t k = inputKey(t);
    if (k == key_ && computes_ > 0) return;
    key_ = k;
    tick_ = t.songTick();
    ++computes_;
    const doc::Binding* b = binding();
    const doc::Project* pr = t.project();
    pat_ = b != nullptr && pr != nullptr
               ? doc::drumPattern(*pr, b->device, tick_, barNow(), 100.0f / 127.0f, t.tempoBpm(), &warp_.compiled())
               : doc::DrumPattern{};
    if (pat_.valid) shownBar_ = std::clamp(shownBar_, 0, pat_.phrase - 1);
  }
  // A new status (its serial moved): the step played last and the bar of the phrase (−1: idle).
  bool read(const NoteStageStatus& st) {
    const uint64_t s = st.serial.load(std::memory_order_acquire);
    if (s == serial_) return false;
    serial_ = s;
    litStep_ = st.position.load(std::memory_order_relaxed);
    barLive_ = st.lane[0].load(std::memory_order_relaxed);
    return true;
  }
  std::shared_ptr<const NoteStageStatus> status_;
  uint64_t serial_ = 0;
  int32_t litStep_ = -1, barLive_ = -1;
  int32_t shownBar_ = 0;
  bool playing_ = false, hoverChip_ = false;
  int32_t hoverRow_ = -1;
  doc::DrumPattern pat_;
  uint64_t key_ = 0, computes_ = 0;
  mutable DocView doc_;            // DQ.1b
  mutable TrackRegionWarp warp_;   // DF.2: the track's groove compiled, per groove version
  mutable uint64_t warpVersion_ = 0;
  mutable uint64_t resolves_ = 0;  // DQ.1b (tests): document resolutions
  ValueSpecs specs_;
  Ticks tick_ = 0;
};

// DS.3: the selected drum's values — a column per value (kColumns), each the drum's one control: a vertical slider, the
// Bars cells, the Follow switch. A press on a slider sets it there and a drag follows (one undo step); a cell click is
// one step. Its document reads are resolved once per target revision.
class DrumMixView final : public Element {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {"colour", StyleSpec::Type::Token, 0, "value"},
  };
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return th.device.display; }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    p.roundedRect({0.0f, 0.0f, desc_.w, desc_.h}, 4.0f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    if (env.target == nullptr) return;
    const PanelTarget& t = *env.target;
    const ui::Theme& th = *env.theme;
    const Rgba accent = colour(th, "colour", "value", th.face.value);
    const Rgba ink = th.device.displayText;
    const int32_t role = selectedRole(t);
    p.textAligned({7.0f, 8.5f}, kRoleName[static_cast<size_t>(role)], 6.5f, accent, 0.0f);
    const doc::Device* d = device(t);
    p.textAligned({desc_.w - 7.0f, 8.5f},
                  kitPitch_ == KitPitch::Off ? "Pitch from notes is off: a pitch edit switches it on" : "pick a drum by its name",
                  5.2f, ui::mulAlpha(ink, 0.55f), 1.0f);
    if (d == nullptr) return;
    const int32_t n = cells(*d), shownBar = static_cast<int32_t>(std::lround(t.viewValue(kShared, kBarKey, -1.0)));
    for (size_t i = 0; i < kColumns.size(); ++i) {
      const Column& col = kColumns[i];
      const Rect c = column(i);
      const bool hov = static_cast<int32_t>(i) == hoverCol_ || static_cast<int32_t>(i) == drag_;
      const float cx = (c.x0 + c.x1) * 0.5f;
      if (i > 0) p.line({c.x0, c.y0 + 2.0f}, {c.x0, c.y1 - 2.0f}, 0.5f, ui::mulAlpha(th.device.displayGrid, 0.5f));
      p.text({cx, c.y0 + 4.5f}, kValueName[static_cast<size_t>(col.value)], 5.6f, hov ? th.face.hover : ink);
      const doc::NoteParamSpec* spec = specs_.of(col.value, role);
      if (spec == nullptr) continue;
      const double v = doc::noteDeviceValue(*d, *spec);
      const Rect tr = track(c);
      if (col.look == Look::Bars) {  // the phrase's bars top to bottom
        const auto mask = static_cast<uint32_t>(std::lround(v));
        const float h = (tr.y1 - tr.y0) / static_cast<float>(n);
        for (int32_t k = 0; k < n; ++k) {
          const Rect cell{tr.x0, tr.y0 + h * static_cast<float>(k) + 0.6f, tr.x1, tr.y0 + h * static_cast<float>(k + 1) - 0.6f};
          const bool on = (mask >> static_cast<uint32_t>(k) & 1u) != 0, here = k == shownBar;
          p.roundedRect(cell, 1.0f, on ? ui::mulAlpha(accent, here ? 0.95f : 0.6f) : ui::mulAlpha(ink, here ? 0.3f : 0.12f));
          if (h >= 7.0f)
            p.text({cx, (cell.y0 + cell.y1) * 0.5f}, std::to_string(k + 1), std::min(5.0f, h * 0.6f), on ? th.device.display : ink);
        }
        continue;
      }
      if (col.look == Look::Follow) {  // three cells: Both, Bar, Beat
        const float h = (tr.y1 - tr.y0) / 3.0f;
        const auto which = static_cast<int32_t>(std::lround(v));
        for (int32_t k = 0; k < 3; ++k) {
          const Rect cell{tr.x0, tr.y0 + h * static_cast<float>(k) + 1.0f, tr.x1, tr.y0 + h * static_cast<float>(k + 1) - 1.0f};
          const bool on = k == which;
          p.roundedRect(cell, 1.5f, on ? ui::mulAlpha(accent, 0.75f) : ui::mulAlpha(ink, 0.12f));
          p.text({cx, (cell.y0 + cell.y1) * 0.5f}, kFollowWord[static_cast<size_t>(k)], 5.2f, on ? th.device.display : ink);
        }
        continue;
      }
      // a slider: the track, the neutral mark, the fill from the neutral value to the value, the handle, the value
      const double f = std::clamp(doc::noteParamPosition(*spec, v), 0.0, 1.0);
      const double neutral = std::clamp(doc::noteParamPosition(*spec, spec->def), 0.0, 1.0);
      const float x0 = cx - 1.5f, x1 = cx + 1.5f;
      p.roundedRect({x0, tr.y0, x1, tr.y1}, 1.5f, ui::mulAlpha(ink, 0.18f));
      auto yOf = [&](double q) { return tr.y1 - static_cast<float>(q) * (tr.y1 - tr.y0); };
      const float yv = yOf(f), yn = yOf(neutral);
      p.roundedRect({x0, std::min(yv, yn), x1, std::max(yv, yn)}, 1.5f, ui::mulAlpha(accent, hov ? 0.95f : 0.8f));
      p.line({tr.x0 + 3.0f, yn}, {tr.x1 - 3.0f, yn}, 0.6f, ui::mulAlpha(ink, 0.45f));
      p.roundedRect({tr.x0 + 1.0f, yv - 1.6f, tr.x1 - 1.0f, yv + 1.6f}, 1.0f, std::abs(f - neutral) > 1e-6 ? accent : ink);
      char buf[24];
      if (col.value == Value::Nudge) std::snprintf(buf, sizeof buf, "%+.0f ms", v);
      else if (col.value == Value::BendTime) std::snprintf(buf, sizeof buf, "%.0f ms", v);
      else if (pitchValue(col.value)) std::snprintf(buf, sizeof buf, col.value == Value::Var ? "\xC2\xB1%.0f c" : "%+.0f c", v);
      else std::snprintf(buf, sizeof buf, "%.2f", v);
      p.text({cx, c.y1 - 4.0f}, buf, 5.0f, ui::mulAlpha(ink, 0.85f));
    }
  }
  uint64_t liveKey(const PanelTarget& t) const override {
    uint64_t h = hmix(0x44524D58ull, t.revision());
    h = hmix(h, static_cast<uint64_t>(selectedRole(t) + 1) | static_cast<uint64_t>(hoverCol_ + 1) << 16 |
                    static_cast<uint64_t>(drag_ + 1) << 24);
    h = hmix(h, bitsOf(t.viewValue(kShared, kBarKey, -1.0)));
    return h == kAnyChange ? h - 1 : h;
  }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    const int32_t col = drag_ >= 0 ? drag_ : hoverCol_;
    if (col >= 0) {
      const Value v = kColumns[static_cast<size_t>(col)].value;
      title = std::string(kRoleName[static_cast<size_t>(selectedRole(t))]) + " " + std::string(kValueName[static_cast<size_t>(v)]);
      body = valueHelp(v);
      return;
    }
    title = "Drum values";
    body = std::string(txt("help", "The selected drum's values."));
  }
  bool interactive() const noexcept override { return true; }
  ui::Cursor cursor() const noexcept override {
    if (drag_ >= 0) return ui::Cursor::ResizeNS;
    if (hoverCol_ < 0) return ui::Cursor::Inherit;
    return kColumns[static_cast<size_t>(hoverCol_)].look == Look::Fader ? ui::Cursor::ResizeNS : ui::Cursor::Pointer;
  }
  bool dragging() const noexcept override { return drag_ >= 0; }
  void cancelDrag(PanelTarget& t) override {
    if (drag_ < 0) return;
    t.cancel();
    drag_ = -1;
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    const Vec2 l = e.local;
    if (drag_ >= 0) {  // a slider drag
      if (e.kind != K::Move && e.kind != K::Up) return false;
      t.setPosition(dragBinding_, sliderPosition(static_cast<size_t>(drag_), l.y));
      if (e.kind == K::Up) {
        t.end();
        drag_ = -1;
      }
      return true;
    }
    if (e.kind == K::Move || e.kind == K::Leave) {
      const int32_t c = e.kind == K::Leave ? -1 : columnAt(l);
      const bool changed = c != hoverCol_;
      hoverCol_ = c;
      return changed;
    }
    if (e.kind != K::Down || e.button != ui::PointerButton::Left) return false;
    const int32_t col = columnAt(l);
    const doc::Device* d = device(t);
    if (col < 0 || d == nullptr) return false;
    const Column& c = kColumns[static_cast<size_t>(col)];
    const int32_t role = selectedRole(t);
    const doc::NoteParamSpec* spec = specs_.of(c.value, role);
    if (spec == nullptr) return true;
    const doc::Binding b = doc::controlBinding(deviceId(), valueParam(c.value, role));
    const std::string label = std::string(kRoleName[static_cast<size_t>(role)]) + " " + std::string(kValueName[static_cast<size_t>(c.value)]);
    const Rect tr = track(column(static_cast<size_t>(col)));
    if (c.look == Look::Bars) {  // a click on a bar's cell toggles it
      const int32_t n = cells(*d);
      if (l.y < tr.y0 || l.y > tr.y1) return true;
      const int32_t bar = std::clamp(static_cast<int32_t>((l.y - tr.y0) / ((tr.y1 - tr.y0) / static_cast<float>(n))), 0, n - 1);
      const auto mask = static_cast<uint32_t>(std::lround(doc::noteDeviceValue(*d, *spec)));
      t.setOnce(b, doc::noteParamPosition(*spec, static_cast<double>(mask ^ (1u << static_cast<uint32_t>(bar)))), label.c_str());
      return true;
    }
    if (c.look == Look::Follow) {  // three cells: Both, Bar, Beat
      if (l.y < tr.y0 || l.y > tr.y1) return true;
      const int32_t which = std::clamp(static_cast<int32_t>((l.y - tr.y0) / ((tr.y1 - tr.y0) / 3.0f)), 0, 2);
      t.setOnce(b, doc::noteParamPosition(*spec, static_cast<double>(which)), label.c_str());
      return true;
    }
    // DS.4: a pitch value while the kit's Pitch from notes is off — the press sets it there and switches Pitch from notes
    // on, one undo step (a drag starts with the next press)
    if (pitchValue(c.value) && kitPitch_ == KitPitch::Off) {
      const doc::DeviceId dev = deviceId();
      const std::string name = valueParam(c.value, role);
      const double pos = sliderPosition(static_cast<size_t>(col), l.y);
      (void)t.run([dev, name, pos](const doc::Project& p, doc::IdSource&) { return doc::ops::setDrumSeqPitch(p, dev, name, pos); });
      return true;
    }
    // a slider: the press sets it there, the drag follows (one undo step)
    drag_ = col;
    dragBinding_ = b;
    dragLabel_ = label;
    t.begin(b, dragLabel_.c_str());
    t.setPosition(b, sliderPosition(static_cast<size_t>(col), l.y));
    return true;
  }
  // tests: column `col`'s slider at value fraction `f` (0 bottom … 1 top), the centre of its cell `k` of `n`.
  Vec2 sliderAt(size_t col, float f) const noexcept {
    const Rect c = column(col);
    const Rect tr = track(c);
    return {(c.x0 + c.x1) * 0.5f, tr.y1 - f * (tr.y1 - tr.y0)};
  }
  Vec2 cellAt(size_t col, int32_t k, int32_t n) const noexcept {
    const Rect c = column(col);
    const Rect tr = track(c);
    const float h = (tr.y1 - tr.y0) / static_cast<float>(std::max(n, 1));
    return {(c.x0 + c.x1) * 0.5f, tr.y0 + (static_cast<float>(k) + 0.5f) * h};
  }
  int32_t barCells(const PanelTarget& t) const {
    const doc::Device* d = device(t);
    return d != nullptr ? cells(*d) : 0;
  }

private:
  static constexpr float kHead = 16.0f;
  Rect column(size_t i) const noexcept {
    const float x0 = 4.0f, x1 = desc_.w - 4.0f, w = (x1 - x0) / static_cast<float>(kColumns.size());
    return {x0 + w * static_cast<float>(i), kHead, x0 + w * static_cast<float>(i + 1), desc_.h - 4.0f};
  }
  static Rect track(const Rect& c) noexcept { return {c.x0 + 6.0f, c.y0 + 11.0f, c.x1 - 6.0f, c.y1 - 11.0f}; }
  int32_t columnAt(Vec2 l) const noexcept {
    for (size_t i = 0; i < kColumns.size(); ++i) {
      const Rect c = column(i);
      if (l.x >= c.x0 && l.x < c.x1 && l.y >= c.y0 && l.y <= c.y1) return static_cast<int32_t>(i);
    }
    return -1;
  }
  double sliderPosition(size_t col, float y) const noexcept {
    const Rect tr = track(column(col));
    return std::clamp(static_cast<double>((tr.y1 - y) / std::max(1.0f, tr.y1 - tr.y0)), 0.0, 1.0);
  }
  // The phrase's bars (the Bars column's cells): the Phrase menu's index → 1, 2, 4, 8, 16 bars.
  int32_t cells(const doc::Device& d) const {
    const doc::NoteParamSpec* s = specs_.phrase();
    const int32_t idx = s != nullptr ? std::clamp(static_cast<int32_t>(std::lround(doc::noteDeviceValue(d, *s))), 0, kPhraseChoices - 1) : 2;
    return std::min(1 << idx, kRegionBars);
  }
  doc::DeviceId deviceId() const noexcept {
    const doc::Binding* b = binding();
    return b != nullptr ? b->device : doc::DeviceId{};
  }
  // The device, resolved once per target revision.
  const doc::Device* device(const PanelTarget& t) const {
    const uint64_t rev = t.revision();
    const doc::Project* pr = t.project();
    if (rev == rev_ && pr == project_) return device_;
    rev_ = rev;
    project_ = pr;
    device_ = nullptr;
    kitPitch_ = KitPitch::NoKit;
    if (pr == nullptr || !deviceId().valid()) return device_;
    const doc::DeviceLoc loc = doc::findDevice(*pr, deviceId());
    device_ = loc.device;
    if (loc.track != nullptr)  // DS.4: the kit it plays, and whether its Pitch from notes is on
      if (const std::optional<doc::DrumKit> kit = doc::drumKitAfter(*pr, loc.track->id, deviceId()))
        kitPitch_ = kit->pitchFromNotes() ? KitPitch::On : KitPitch::Off;
    return device_;
  }
  enum class KitPitch : uint8_t { NoKit, Off, On };
  mutable KitPitch kitPitch_ = KitPitch::NoKit;
  int32_t hoverCol_ = -1, drag_ = -1;
  doc::Binding dragBinding_;
  std::string dragLabel_;
  ValueSpecs specs_;
  mutable uint64_t rev_ = ~0ull;
  mutable const doc::Project* project_ = nullptr;
  mutable const doc::Device* device_ = nullptr;
};

template <class T>
std::unique_ptr<Element> make(const doc::PanelElement& d) {
  return std::make_unique<T>(d);
}

}  // namespace

void registerDrumSeqElements(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                         float, float, ElementFactory)) {
  reg("drumpattern", "Drum Pattern View", DrumPatternView::kStyle, kPatternSlots, 400, 160, &make<DrumPatternView>);
  reg("drummix", "Drum Values", DrumMixView::kStyle, kPatternSlots, 280, 160, &make<DrumMixView>);  // DS.3
}

namespace test {

const doc::DrumPattern* drumPatternOf(Element& e, const PanelTarget& t) {
  auto* v = dynamic_cast<DrumPatternView*>(&e);
  return v != nullptr ? &v->pattern(t) : nullptr;
}
int32_t drumPatternLit(const Element& e) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? v->litStep() : -2;
}
uint64_t drumPatternComputes(const Element& e) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? v->computes() : 0;
}
uint64_t drumPatternResolves(const Element& e) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? v->resolves() : 0;
}
std::optional<ui::Vec2> drumPatternBarChip(const Element& e) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? std::optional<ui::Vec2>(v->chipCentre()) : std::nullopt;
}
std::optional<ui::Vec2> drumPatternRowName(const Element& e, size_t row) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? std::optional<ui::Vec2>(v->rowName(row)) : std::nullopt;
}
std::string drumPatternSelectionLine(const Element& e, const PanelTarget& t) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? v->selectedLine(t) : std::string();
}
int32_t drumSelectedRole(const PanelTarget& t) { return selectedRole(t); }
void drumSelectRole(PanelTarget& t, int32_t role) {
  t.setViewValue(kShared, kRoleKey, static_cast<double>(std::clamp(role, 0, kDrumRoles - 1)));
}
int32_t drumMixColumn(std::string_view name) {
  for (size_t i = 0; i < kColumns.size(); ++i)
    if (kValueName[static_cast<size_t>(kColumns[i].value)] == name) return static_cast<int32_t>(i);
  return -1;
}
std::optional<ui::Vec2> drumMixSlider(const Element& e, size_t column, float fraction) {
  const auto* v = dynamic_cast<const DrumMixView*>(&e);
  return v != nullptr && column < kColumns.size() ? std::optional<ui::Vec2>(v->sliderAt(column, fraction)) : std::nullopt;
}
std::optional<ui::Vec2> drumMixBarCell(const Element& e, const PanelTarget& t, int32_t bar) {
  const auto* v = dynamic_cast<const DrumMixView*>(&e);
  const int32_t col = drumMixColumn("Bars");
  if (v == nullptr || col < 0) return std::nullopt;
  return v->cellAt(static_cast<size_t>(col), bar, v->barCells(t));
}
std::optional<ui::Vec2> drumMixFollowCell(const Element& e, int32_t which) {
  const auto* v = dynamic_cast<const DrumMixView*>(&e);
  const int32_t col = drumMixColumn("Follow");
  if (v == nullptr || col < 0) return std::nullopt;
  return v->cellAt(static_cast<size_t>(col), which, 3);
}

}  // namespace test

}  // namespace pq::views::panel
