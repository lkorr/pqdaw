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

#include "elements_internal.h"
#include "pq/core/note_stage_status.h"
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

// DS.2: the per-drum pages (docs/plans/BR13.md "DS.2"), drawn by the pattern view beside its grid so their columns
// are the grid's rows: a tab per page, a column per row (cymbals left … kick right, as the rows top … bottom).
enum class Page : uint8_t { Density, Level, Nudge, Chance, Bars, Follow, Count };
// (views never include the engine: its DrumRole count and the Bars mask's length, as pq/engine/drum_pattern.h has them)
constexpr int32_t kDrumRoles = 11, kRegionBars = 16;
constexpr std::array<std::string_view, static_cast<size_t>(Page::Count)> kPageName = {"Density", "Level", "Nudge", "Chance", "Bars", "Follow"};
constexpr std::array<std::string_view, static_cast<size_t>(Page::Count)> kRolePrefix = {"mix", "level", "nudge", "chance", "bars", "follow"};

// The document param a page edits for engine::DrumRole `role` ("mixKick", "barsTom", "followHat" …).
std::string pageParam(Page page, int32_t role) {
  static constexpr std::array<std::string_view, kDrumRoles> kRole = {"Kick", "Snare", "Hat",   "OpenHat", "Ride",  "Bell",
                                                                                 "Tom",  "Perc",  "Perc2", "Shaker",  "Crash"};  // lint-static-ok: constant
  if (role < 0 || role >= kDrumRoles) return {};
  return std::string(kRolePrefix[static_cast<size_t>(page)]) + std::string(kRole[static_cast<size_t>(role)]);
}

// A column's short name ("Kick", "Snr", "T2", "P1" …).
std::string shortName(const std::string& n) {
  if (n.starts_with("Tom ")) return "T" + n.substr(4);
  if (n.starts_with("Perc ")) return "P" + n.substr(5);
  if (n == "Snare") return "Snr";
  if (n == "Crash") return "Crsh";
  if (n == "Shaker") return "Shk";
  if (n == "Open") return "Open";
  return n.substr(0, 4);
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
    // The page tabs over the columns.
    for (size_t i = 0; i < kPageName.size(); ++i) {
      const Rect t = tab(i);
      const bool on = static_cast<size_t>(page_) == i;
      if (on) p.roundedRect(t, 2.5f, ui::mulAlpha(accent, 0.22f));
      outlineRect(p, t, 2.5f, 1.0f, on ? accent : (hoverTab_ == static_cast<int32_t>(i) ? th.face.hover : ui::mulAlpha(ink, 0.6f)));
      p.text({(t.x0 + t.x1) * 0.5f, (t.y0 + t.y1) * 0.5f}, kPageName[i], 5.6f, on ? accent : ink);
    }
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
    // The selected row (its name lit, a faint band across the grid).
    if (selected_ >= 0 && static_cast<size_t>(selected_) < pat_.rows.size())
      p.roundedRect({2.0f, r.y0 + static_cast<float>(selected_) * rowH, r.x1, r.y0 + static_cast<float>(selected_ + 1) * rowH}, 1.5f,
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
      const bool sel = static_cast<int32_t>(i) == selected_, hov = static_cast<int32_t>(i) == hoverRow_;
      p.textAligned({r.x0 - 5.0f, Y(i)}, pat_.rows[i].name, std::min(6.5f, rowH * 0.8f), sel ? accent : (hov ? th.face.hover : ink), 1.0f);
      if (i > 0) p.line({r.x0, r.y0 + static_cast<float>(i) * rowH}, {r.x1, r.y0 + static_cast<float>(i) * rowH}, 0.5f, ui::mulAlpha(th.device.displayGrid, 0.5f));
    }
    for (int32_t b = 0; b <= pat_.beats; ++b) {
      const float x = X(static_cast<float>(b) / static_cast<float>(pat_.beats));
      p.line({x, r.y0}, {x, r.y1}, b == 0 || b == pat_.beats ? 0.8f : 0.5f, th.device.displayGridMajor);
    }
    for (size_t k = 0; k < pat_.steps.size(); ++k) {
      const float x = X(pat_.steps[k]);
      const bool lng = pat_.cls[k] == 0;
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
    paintColumns(p, th, accent, ink, env.target);
  }
  uint64_t liveKey(const PanelTarget& t) const override {
    uint64_t h = hmix(hmix(0x44525054ull, serial_), static_cast<uint64_t>(litStep_ + 2) | (static_cast<uint64_t>(barLive_ + 2) << 16));
    h = hmix(h, (hoverChip_ ? 1u : 0u) | (static_cast<uint64_t>(shownBar_) << 8));
    h = hmix(h, static_cast<uint64_t>(page_) | static_cast<uint64_t>(selected_ + 1) << 8 | static_cast<uint64_t>(hoverRow_ + 1) << 16 |
                    static_cast<uint64_t>(hoverTab_ + 1) << 24 | static_cast<uint64_t>(hoverCol_ + 1) << 32);
    h = hmix(h, inputKey(t));
    return h == kAnyChange ? h - 1 : h;
  }
  bool frameTick(PanelTarget& t) override {
    playing_ = t.transportPlaying();
    const Ticks at = t.songTick();
    const bool moved = at != tick_;  // (the bar under the playhead: the figure follows the groove section there)
    const NoteStageStatus* st = status(t);
    const bool changed = st != nullptr && read(*st);
    return changed || (moved && inputKey(t) != key_);
  }
  bool ticking() const noexcept override { return status_ != nullptr && (playing_ || litStep_ >= 0); }
  void describe(const PanelTarget&, std::string& title, std::string& body) const override {
    if (hoverTab_ >= 0) {
      title = std::string(kPageName[static_cast<size_t>(hoverTab_)]);
      body = pageHelp(static_cast<Page>(hoverTab_));
      return;
    }
    if (hoverCol_ >= 0 && static_cast<size_t>(hoverCol_) < pat_.rows.size()) {
      title = pat_.rows[static_cast<size_t>(hoverCol_)].name + " " + std::string(kPageName[static_cast<size_t>(page_)]);
      body = pageHelp(page_);
      return;
    }
    title = "Pattern";
    body = std::string(txt("help", "The bar the sequencer plays."));
  }
  bool hit(Vec2 l) const noexcept override { return l.x >= 0.0f && l.y >= 0.0f && l.x <= desc_.w && l.y <= desc_.h; }
  bool interactive() const noexcept override { return true; }
  ui::Cursor cursor() const noexcept override {
    if (drag_ >= 0) return ui::Cursor::ResizeNS;
    if (hoverCol_ >= 0) return page_ == Page::Bars || page_ == Page::Follow ? ui::Cursor::Pointer : ui::Cursor::ResizeNS;
    return hoverChip_ || hoverTab_ >= 0 || hoverRow_ >= 0 ? ui::Cursor::Pointer : ui::Cursor::Inherit;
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
    if (drag_ >= 0) {  // a fader drag
      if (e.kind == K::Move) {
        t.setPosition(doc::controlBinding(device(), dragParam_), faderPosition(l.y));
        return true;
      }
      if (e.kind == K::Up) {
        t.setPosition(doc::controlBinding(device(), dragParam_), faderPosition(l.y));
        t.end();
        drag_ = -1;
        return true;
      }
      return false;
    }
    if (e.kind == K::Move || e.kind == K::Leave) {
      const bool leave = e.kind == K::Leave;
      const bool chip = !leave && inside(barChip(), l);
      const int32_t tb = leave ? -1 : tabAt(l), rw = leave ? -1 : rowNameAt(l), cl = leave ? -1 : columnAt(l);
      const bool changed = chip != hoverChip_ || tb != hoverTab_ || rw != hoverRow_ || cl != hoverCol_;
      hoverChip_ = chip;
      hoverTab_ = tb;
      hoverRow_ = rw;
      hoverCol_ = cl;
      return changed;
    }
    if (e.kind != K::Down || e.button != ui::PointerButton::Left) return false;
    ensure(t);
    if (inside(barChip(), l)) {
      shownBar_ = (shownBar_ + 1) % std::max(pat_.phrase, 1);  // the next bar of the phrase (idle: what the view shows)
      ensure(t);
      return true;
    }
    if (const int32_t tb = tabAt(l); tb >= 0) {
      page_ = static_cast<Page>(tb);
      return true;
    }
    if (const int32_t rw = rowNameAt(l); rw >= 0) {
      selected_ = rw;
      return true;
    }
    const int32_t col = columnAt(l);
    if (col < 0) return false;
    selected_ = col;
    const int32_t role = pat_.rows[static_cast<size_t>(col)].role;
    const std::string name = pageParam(page_, role);
    const doc::NoteParamSpec* spec = paramSpec(name);
    if (spec == nullptr) return true;
    const doc::Binding b = doc::controlBinding(device(), name);
    if (page_ == Page::Bars) {  // a click on a bar's cell toggles it
      const int32_t bar = barCellAt(l.y);
      if (bar < 0) return true;
      const auto mask = static_cast<uint32_t>(std::lround(value(t, *spec)));
      const uint32_t next = mask ^ (1u << static_cast<uint32_t>(bar));
      t.setOnce(b, doc::noteParamPosition(*spec, static_cast<double>(next)), (pat_.rows[static_cast<size_t>(col)].name + " Bars").c_str());
      return true;
    }
    if (page_ == Page::Follow) {  // three cells: Both, Bar, Beat
      const int32_t which = followCellAt(l.y);
      if (which < 0) return true;
      t.setOnce(b, doc::noteParamPosition(*spec, static_cast<double>(which)), (pat_.rows[static_cast<size_t>(col)].name + " Follow").c_str());
      return true;
    }
    // a fader: the press sets it there, the drag follows (one undo step)
    drag_ = col;
    dragParam_ = name;
    dragLabel_ = pat_.rows[static_cast<size_t>(col)].name + " " + std::string(kPageName[static_cast<size_t>(page_)]);
    t.begin(b, dragLabel_.c_str());
    t.setPosition(b, faderPosition(l.y));
    return true;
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
  int32_t page() const noexcept { return static_cast<int32_t>(page_); }
  void show(int32_t page, int32_t row) noexcept {
    page_ = static_cast<Page>(std::clamp(page, 0, static_cast<int32_t>(Page::Count) - 1));
    selected_ = row;
  }
  int32_t selectedRow() const noexcept { return selected_; }
  Vec2 tabCentre(size_t i) const noexcept {
    const Rect t = tab(i);
    return {(t.x0 + t.x1) * 0.5f, (t.y0 + t.y1) * 0.5f};
  }
  // Column `row`'s fader at value fraction `f` (0 bottom … 1 top); a bar cell / follow cell centre.
  Vec2 faderAt(size_t row, float f) const noexcept {
    const Rect c = column(row);
    const Rect tr = faderTrack(c);
    return {(c.x0 + c.x1) * 0.5f, tr.y1 - f * (tr.y1 - tr.y0)};
  }
  Vec2 barCell(size_t row, int32_t bar) const noexcept {
    const Rect c = column(row);
    const Rect tr = faderTrack(c);
    const float h = (tr.y1 - tr.y0) / static_cast<float>(cells());
    return {(c.x0 + c.x1) * 0.5f, tr.y0 + (static_cast<float>(bar) + 0.5f) * h};
  }
  Vec2 rowName(size_t row) const noexcept {
    const Rect r = plot();
    const float rowH = (r.y1 - r.y0) / static_cast<float>(std::max<size_t>(1, pat_.rows.size()));
    return {r.x0 - 14.0f, r.y0 + (static_cast<float>(row) + 0.5f) * rowH};
  }
  std::string selectedLine(const PanelTarget& t) const { return selectionText(&t); }

private:
  static constexpr float kColumnsW = 300.0f;  // the pages' area right of the grid
  static constexpr float kTop = 19.0f, kLine = 11.0f;
  Rect barChip() const noexcept { return {5.0f, 3.0f, 55.0f, 14.0f}; }
  Rect plot() const noexcept { return {46.0f, kTop, desc_.w - kColumnsW - 14.0f, desc_.h - kLine - 8.0f}; }
  Rect columns() const noexcept { return {desc_.w - kColumnsW - 4.0f, kTop, desc_.w - 6.0f, desc_.h - kLine - 8.0f}; }
  Rect tab(size_t i) const noexcept {
    const Rect a = columns();
    const float w = (a.x1 - a.x0) / static_cast<float>(kPageName.size());
    return {a.x0 + w * static_cast<float>(i) + 1.0f, 3.0f, a.x0 + w * static_cast<float>(i + 1) - 1.0f, 14.0f};
  }
  Rect column(size_t row) const noexcept {
    const Rect a = columns();
    const float w = (a.x1 - a.x0) / static_cast<float>(std::max<size_t>(1, pat_.rows.size()));
    return {a.x0 + w * static_cast<float>(row), a.y0, a.x0 + w * static_cast<float>(row + 1), a.y1};
  }
  static Rect faderTrack(const Rect& c) noexcept { return {c.x0 + 3.0f, c.y0 + 11.0f, c.x1 - 3.0f, c.y1 - 9.0f}; }
  static bool inside(const Rect& r, Vec2 l) noexcept { return l.x >= r.x0 && l.x <= r.x1 && l.y >= r.y0 && l.y <= r.y1; }
  int32_t tabAt(Vec2 l) const noexcept {
    for (size_t i = 0; i < kPageName.size(); ++i)
      if (inside(tab(i), l)) return static_cast<int32_t>(i);
    return -1;
  }
  int32_t rowNameAt(Vec2 l) const noexcept {
    const Rect r = plot();
    if (!pat_.kit || pat_.rows.empty() || l.x < 0.0f || l.x >= r.x0 || l.y < r.y0 || l.y >= r.y1) return -1;
    const auto i = static_cast<int32_t>((l.y - r.y0) / ((r.y1 - r.y0) / static_cast<float>(pat_.rows.size())));
    return std::clamp(i, 0, static_cast<int32_t>(pat_.rows.size()) - 1);
  }
  int32_t columnAt(Vec2 l) const noexcept {
    if (!pat_.kit || pat_.rows.empty()) return -1;
    for (size_t i = 0; i < pat_.rows.size(); ++i)
      if (inside(column(i), l)) return static_cast<int32_t>(i);
    return -1;
  }
  int32_t cells() const noexcept { return std::clamp(pat_.phrase, 1, kRegionBars); }
  int32_t barCellAt(float y) const noexcept {
    const Rect tr = faderTrack(column(0));
    if (y < tr.y0 || y > tr.y1) return -1;
    return std::clamp(static_cast<int32_t>((y - tr.y0) / ((tr.y1 - tr.y0) / static_cast<float>(cells()))), 0, cells() - 1);
  }
  int32_t followCellAt(float y) const noexcept {
    const Rect tr = faderTrack(column(0));
    if (y < tr.y0 || y > tr.y1) return -1;
    return std::clamp(static_cast<int32_t>((y - tr.y0) / ((tr.y1 - tr.y0) / 3.0f)), 0, 2);
  }
  double faderPosition(float y) const noexcept {
    const Rect tr = faderTrack(column(0));
    return std::clamp(static_cast<double>((tr.y1 - y) / std::max(1.0f, tr.y1 - tr.y0)), 0.0, 1.0);
  }
  doc::DeviceId device() const noexcept {
    const doc::Binding* b = binding();
    return b != nullptr ? b->device : doc::DeviceId{};
  }
  static const doc::NoteParamSpec* paramSpec(std::string_view name) {
    const doc::NoteDeviceType* type = doc::findNoteDeviceType("drum_sequencer");
    return type != nullptr ? type->param(name) : nullptr;
  }
  // DQ.1b: the spec page `page` edits for `role`, looked up once (the type table's specs live as long as the program).
  const doc::NoteParamSpec* pageSpec(Page page, int32_t role) const {
    if (role < 0 || role >= kDrumRoles) return nullptr;
    if (!specsReady_) {
      for (size_t pg = 0; pg < specs_.size(); ++pg)
        for (int32_t r = 0; r < kDrumRoles; ++r) specs_[pg][static_cast<size_t>(r)] = paramSpec(pageParam(static_cast<Page>(pg), r));
      specsReady_ = true;
    }
    return specs_[static_cast<size_t>(page)][static_cast<size_t>(role)];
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
    h = hmix(h, reinterpret_cast<uintptr_t>(pr->timeline.get()));  // the groove sections, the signatures
    if (const doc::NoteDeviceType* type = doc::noteDeviceTypeOf(*loc.device))
      for (const doc::NoteParamSpec& s : type->params) h = hmix(h, bitsOf(doc::noteDeviceValue(*loc.device, s)));
    doc_.key = h;
    return doc_;
  }
  double value(const PanelTarget& t, const doc::NoteParamSpec& spec) const {
    const doc::Device* d = docView(t).device;
    return d != nullptr ? doc::noteDeviceValue(*d, spec) : spec.def;
  }
  static std::string pageHelp(Page p) {
    switch (p) {
      case Page::Density: return "How much each drum plays, mixed: 0 none, 1 as the pattern makes it, up to 2. The Density knob scales them all.";
      case Page::Level: return "Each drum's loudness: its velocities scaled (1: as made).";
      case Page::Nudge: return "Each drum moved earlier (down) or later (up) in time, up to 50 ms.";
      case Page::Chance: return "The chance each of a drum's notes plays (the Seed decides which: the same every time).";
      case Page::Bars: return "The bars of the phrase each drum plays in: click a cell (bar 1 at the top) to switch it.";
      case Page::Follow: return "Which layers of the track's groove each drum follows: both, the bar layer or the beat layer.";
      case Page::Count: break;
    }
    return {};
  }
  // "Kick · density 1.00 · level 1.00 · nudge +0 ms · chance 1.00 · bars 1-4 · follows Bar" (empty: nothing selected).
  std::string selectionText(const PanelTarget* t) const {
    if (t == nullptr || selected_ < 0 || static_cast<size_t>(selected_) >= pat_.rows.size()) return {};
    const doc::DrumPatternRow& row = pat_.rows[static_cast<size_t>(selected_)];
    auto v = [&](Page p) {
      const doc::NoteParamSpec* s = pageSpec(p, row.role);
      return s != nullptr ? value(*t, *s) : 0.0;
    };
    const auto mask = static_cast<uint32_t>(std::lround(v(Page::Bars)));
    std::string bars;
    for (int32_t k = 0; k < cells(); ++k)
      if ((mask >> static_cast<uint32_t>(k) & 1u) != 0) bars += (bars.empty() ? "" : " ") + std::to_string(k + 1);
    if (bars.empty()) bars = "none";
    static constexpr std::array<std::string_view, 3> kFollow = {"Both", "Bar", "Beat"};  // lint-static-ok: constant
    char buf[200];
    std::snprintf(buf, sizeof buf, "%s \xC2\xB7 density %.2f \xC2\xB7 level %.2f \xC2\xB7 nudge %+.0f ms \xC2\xB7 chance %.2f \xC2\xB7 bars %s \xC2\xB7 follows %s",
                  row.name.c_str(), v(Page::Density), v(Page::Level), v(Page::Nudge), v(Page::Chance), bars.c_str(),
                  std::string(kFollow[static_cast<size_t>(std::clamp<long>(std::lround(v(Page::Follow)), 0, 2))]).c_str());
    return buf;
  }
  void paintColumns(ui::FacePainter& p, const ui::Theme& th, Rgba accent, Rgba ink, PanelTarget* target) {
    const Rect a = columns();
    p.roundedRect({a.x0 - 2.0f, a.y0 - 2.0f, a.x1 + 2.0f, a.y1 + 2.0f}, 3.0f, ui::mulAlpha(th.device.displayGrid, 0.25f));
    for (size_t i = 0; i < pat_.rows.size(); ++i) {
      const doc::DrumPatternRow& row = pat_.rows[i];
      const Rect c = column(i);
      const bool sel = static_cast<int32_t>(i) == selected_, hov = static_cast<int32_t>(i) == hoverCol_;
      const float cx = (c.x0 + c.x1) * 0.5f;
      p.text({cx, c.y0 + 4.5f}, shortName(row.name), 5.2f, sel ? accent : (hov ? th.face.hover : ink));
      const Rect tr = faderTrack(c);
      const doc::NoteParamSpec* spec = pageSpec(page_, row.role);
      if (spec == nullptr || target == nullptr) continue;
      const double v = value(*target, *spec);
      if (page_ == Page::Bars) {
        const auto mask = static_cast<uint32_t>(std::lround(v));
        const float h = (tr.y1 - tr.y0) / static_cast<float>(cells());
        for (int32_t k = 0; k < cells(); ++k) {
          const Rect cell{tr.x0, tr.y0 + h * static_cast<float>(k) + 0.6f, tr.x1, tr.y0 + h * static_cast<float>(k + 1) - 0.6f};
          const bool on = (mask >> static_cast<uint32_t>(k) & 1u) != 0;
          const bool here = k == pat_.bar;
          p.roundedRect(cell, 1.0f, on ? ui::mulAlpha(accent, here ? 0.95f : 0.6f) : ui::mulAlpha(ink, here ? 0.3f : 0.12f));
        }
        continue;
      }
      if (page_ == Page::Follow) {
        static constexpr std::array<std::string_view, 3> kWord = {"Both", "Bar", "Beat"};  // lint-static-ok: constant
        const float h = (tr.y1 - tr.y0) / 3.0f;
        const auto which = static_cast<int32_t>(std::lround(v));
        for (int32_t k = 0; k < 3; ++k) {
          const Rect cell{tr.x0, tr.y0 + h * static_cast<float>(k) + 1.0f, tr.x1, tr.y0 + h * static_cast<float>(k + 1) - 1.0f};
          const bool on = k == which;
          p.roundedRect(cell, 1.5f, on ? ui::mulAlpha(accent, 0.75f) : ui::mulAlpha(ink, 0.12f));
          p.text({cx, (cell.y0 + cell.y1) * 0.5f}, kWord[static_cast<size_t>(k)].substr(0, 2), 4.6f, on ? th.device.display : ink);
        }
        continue;
      }
      // a fader: the track, the neutral mark, the fill from the neutral value to the value, the handle
      const double f = std::clamp(doc::noteParamPosition(*spec, v), 0.0, 1.0);
      const double neutral = std::clamp(doc::noteParamPosition(*spec, spec->def), 0.0, 1.0);
      const float x0 = cx - 1.5f, x1 = cx + 1.5f;
      p.roundedRect({x0, tr.y0, x1, tr.y1}, 1.5f, ui::mulAlpha(ink, 0.18f));
      auto yOf = [&](double q) { return tr.y1 - static_cast<float>(q) * (tr.y1 - tr.y0); };
      const float yv = yOf(f), yn = yOf(neutral);
      p.roundedRect({x0, std::min(yv, yn), x1, std::max(yv, yn)}, 1.5f, ui::mulAlpha(accent, sel ? 0.95f : 0.75f));
      p.line({tr.x0 + 1.0f, yn}, {tr.x1 - 1.0f, yn}, 0.6f, ui::mulAlpha(ink, 0.45f));
      p.roundedRect({tr.x0 + 1.0f, yv - 1.6f, tr.x1 - 1.0f, yv + 1.6f}, 1.0f, std::abs(f - neutral) > 1e-6 ? accent : ink);
      char buf[16];
      if (page_ == Page::Nudge) std::snprintf(buf, sizeof buf, "%+.0f", v);
      else std::snprintf(buf, sizeof buf, "%.2f", v);
      p.text({cx, c.y1 - 4.0f}, buf, 4.6f, ui::mulAlpha(ink, 0.85f));
    }
    // the selected drum's values on one line, under the grid
    const Rect r = plot();
    const std::string line = selectionText(target);
    p.textAligned({4.0f, desc_.h - 5.5f}, line.empty() ? std::string("Click a drum's name for its values; a page tab to mix one of them") : line,
                  5.6f, line.empty() ? ui::mulAlpha(ink, 0.6f) : accent, 0.0f);
    (void)r;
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
    pat_ = b != nullptr && pr != nullptr ? doc::drumPattern(*pr, b->device, tick_, barNow(), 100.0f / 127.0f, t.tempoBpm())
                                         : doc::DrumPattern{};
    if (pat_.valid) shownBar_ = std::clamp(shownBar_, 0, pat_.phrase - 1);
    if (selected_ >= static_cast<int32_t>(pat_.rows.size())) selected_ = -1;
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
  Page page_ = Page::Density;   // DS.2 (view state)
  int32_t selected_ = -1;       // the selected row (−1: none)
  int32_t hoverTab_ = -1, hoverRow_ = -1, hoverCol_ = -1;
  int32_t drag_ = -1;           // the column a fader drag holds
  std::string dragParam_, dragLabel_;
  doc::DrumPattern pat_;
  uint64_t key_ = 0, computes_ = 0;
  mutable DocView doc_;            // DQ.1b
  mutable uint64_t resolves_ = 0;  // DQ.1b (tests): document resolutions
  mutable std::array<std::array<const doc::NoteParamSpec*, kDrumRoles>, static_cast<size_t>(Page::Count)> specs_{};
  mutable bool specsReady_ = false;
  Ticks tick_ = 0;
};

template <class T>
std::unique_ptr<Element> make(const doc::PanelElement& d) {
  return std::make_unique<T>(d);
}

}  // namespace

void registerDrumSeqElements(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                         float, float, ElementFactory)) {
  reg("drumpattern", "Drum Pattern View", DrumPatternView::kStyle, kPatternSlots, 400, 160, &make<DrumPatternView>);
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
int32_t drumPatternPage(const Element& e) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? v->page() : -1;
}
void drumPatternShow(Element& e, int32_t page, int32_t row) {
  if (auto* v = dynamic_cast<DrumPatternView*>(&e)) v->show(page, row);
}
int32_t drumPatternSelected(const Element& e) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? v->selectedRow() : -2;
}
std::optional<ui::Vec2> drumPatternTab(const Element& e, size_t page) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? std::optional<ui::Vec2>(v->tabCentre(page)) : std::nullopt;
}
std::optional<ui::Vec2> drumPatternFader(const Element& e, size_t row, float fraction) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? std::optional<ui::Vec2>(v->faderAt(row, fraction)) : std::nullopt;
}
std::optional<ui::Vec2> drumPatternBarCell(const Element& e, size_t row, int32_t bar) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? std::optional<ui::Vec2>(v->barCell(row, bar)) : std::nullopt;
}
std::optional<ui::Vec2> drumPatternRowName(const Element& e, size_t row) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? std::optional<ui::Vec2>(v->rowName(row)) : std::nullopt;
}
std::string drumPatternSelectionLine(const Element& e, const PanelTarget& t) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? v->selectedLine(t) : std::string();
}

}  // namespace test

}  // namespace pq::views::panel
