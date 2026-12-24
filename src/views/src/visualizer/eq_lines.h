#pragma once

// VS.4 / VS.4b: the EQ line tool: the still bands of the EQ that is painted on (pq/document/paint_eq.h: PaintTarget) as
// horizontal bands across the spectrogram, over the whole song. Bands that are there, the user's own too, change only when they
// are taken hold of.
//
//   click            a bell there, with the strip's strength and width; dragging on moves it
//   a line (±kGrab)  drag: its frequency (Shift: a tenth of the way); wheel: its width; right click or Delete: it goes; a
//                    click selects it (±kSlip: it does not move yet): the strip shows its strength and width, and changes them
//   Cut | Boost      turns the line that was picked up; a line just drawn keeps its sign and is let go: the button was
//                    pressed for the next one
//   the shape        (VS.42) a click draws that kind of filter: a shelf with the strip's strength, a High or Low Pass with its slope, a Band
//                    Pass with its width and slope. Another shape turns the line that was picked up into it; one just drawn is let go, as above.
//                    What is picked up shows its own kind, and does not change what is drawn next. Of a High Pass and a Low Pass there is
//                    one each (below): a click with the shape in hand moves the one there is. The wheel over them is their slope
//   Static | Dynamic (VS.11, modules_eq.h "DYNAMIC BAND")  turns the selected line, also one just drawn, and is what the next one
//                    is. A line that becomes dynamic for the first time, and one that is drawn, gets its Threshold from the
//                    sound under it (thresholdAt), while it is being placed too; from then on it is the user's.
//   Esc              while dragging: as if it had never been touched; else the selection goes, then the tool (the window's)
// Before the click: where a new line would go it is seen as it will be, its edges and a dashed middle, and the box beside the pointer
// says how much of whose sound it takes (says()): what is shown is what is painted on, and that may be the whole mix.
// One undo step per gesture (a run of the wheel over one line is one). While dragging every step is an edit of the
// document, so the sound follows; only the first one, a new band, costs a compile. It is the knobs that are turned, over the
// whole song: also while automation is recorded, nothing goes into a lane (ViewContext::NoTouch).
//
// Drawn: the one that is pointed at, selected or pulled; with `middles` the others' lines too, without their bands (what they do is
// in the picture: eq_marks.h). A band as high as it is wide (between the places where half its dB are left; a shelf or a cut to the picture's
// edge), blue where it takes away and amber where it adds, the stronger the more; a dynamic one with a dashed line, as strong
// as what it does at the moment (nowDb). Bands with automation are the brush's
// (VS.5) and are neither drawn, taken nor edited here (a knob turned by hand switches its automation off); nor is one that does nothing, at 0 dB (a new EQ from the menus has four) or switched off,
// unless it is the selected one: a click there draws a new line. The bands of the EQ's own panel are the same bands: what is done there is seen here.
//
// Other views of the same bands (the turned picture's handles, VS.10) go through select / begin / edit / end / remove: the
// target, the strip and the undo steps are looked after here.
//
// VS.35: a High-pass and a Low-pass come in from an end of the spectrum, with any tool in hand and in every view: pull / pullTo /
// letGo. There is one of each: the still one that is there already is taken hold of. Back at its end it is gone. The wheel over one is
// its slope (slope()), not its width. Where the end is in a view and what is written there is the view's (flat: edge_filter.h).
//
// UI thread.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <span>
#include <utility>
#include <vector>

#include "plot_tool.h"
#include "pq/document/paint_eq.h"
#include "pq/views/view_context.h"
#include "tool_strip.h"

namespace pq::views::visualizer {

class EqLines final : public PlotTool {
public:
  static constexpr float kGrab = 6.0f;           // logical px around a line that take hold of it
  static constexpr float kSlip = 4.0f;           // … a press on it may move before it is a drag
  static constexpr double kWidthPerNotch = 0.25;  // octaves of the width itself: four notches double it

  // `strip` outlives this.
  EqLines(ViewContext& ctx, ToolStrip& strip) : ctx_(ctx), strip_(strip) {}

  // What is painted on (an invalid track: nothing). A gesture that is going on ends.
  void setTarget(const doc::PaintTarget& t);
  const doc::PaintTarget& target() const noexcept { return target_; }
  // An edit made or took this EQ: from now on it is target().eq, whatever comes after it in the chain later.
  std::function<void(doc::DeviceId eq)> onEq;
  // VS.11: the Threshold with which a band of this kind acts at once on the sound that is printed (none: nothing is).
  std::function<std::optional<double>(double hz, double q, uint32_t type, double gainDb)> thresholdAt;
  // What a dynamic band does now, dB; moved(): it may be another number.
  std::function<float(doc::DeviceId band)> nowDb;
  void moved();
  const doc::PaintBand* band(doc::DeviceId id) const noexcept;  // nullptr: not in it (any more)
  const doc::PaintBand* selectedBand() const noexcept { return band(selected_); }
  // After every edit of the document. lost(): what is held is not in the EQ any more, and all that is done with it goes back, also where
  // another hand has it (the turned view's nodes and ends).
  void documentChanged();
  std::function<void()> lost;
  // The strip's controls were turned (ToolStrip::onSettings, while this tool is in hand).
  void settingsTurned(ToolStrip::Phase p);
  // … another shape was picked (ToolStrip::onShape).
  void shapePicked(uint32_t type);

  const std::optional<doc::PaintEq>& eq() const noexcept { return eq_; }
  doc::DeviceId selected() const noexcept { return selected_; }
  bool holding() const noexcept { return dragged_.valid() || open_ || pulling_; }  // a gesture is going on
  doc::DeviceId hovered() const noexcept { return hover_; }

  // ---- editing the target's bands ----
  // The strip shows its kind and that kind's controls, and turns them (invalid: none).
  void select(doc::DeviceId band);
  // One edit of the target's EQ, which it makes when there is none: a new band is selected. An undo step called `label`; inside
  // begin … end part of that one; with a `key`, part of the last one with the same. False: refused, the status line says why.
  bool edit(std::span<const doc::ops::PaintBandEdit> edits, const char* label, uint64_t key = 0);
  bool edit(const doc::ops::PaintBandEdit& e, const char* label, uint64_t key = 0) { return edit(std::span(&e, 1), label, key); }
  // A gesture: one undo step, end(false) leaves nothing of it. Begin: true too when it is open already.
  bool begin(const char* label);
  void end(bool keep);
  bool remove(doc::DeviceId band);

  // ---- VS.35: the two filters ----
  // Low: a High-pass, from the lowest frequency up. High: a Low-pass, from the highest one down.
  enum class End : uint8_t { Low, High };
  static constexpr double kPulledHz[2] = {40.0, 12000.0};  // [End]: a click without a drag brings it here
  static const char* nameOf(End e) noexcept;               // "High-pass", "Low-pass"
  static std::optional<End> endOf(const doc::PaintBand& b) noexcept;  // none: it is another kind
  static std::string filterText(const doc::PaintBand& b);  // "Low-pass  8.20 kHz  24 dB/oct"
  // The one that is there: still and switched on; the nearest to that end if there are more. Null: none.
  const doc::PaintBand* filterAt(End e) const noexcept;
  // Pressed on: it, or `band`, is taken hold of and selected; nothing is made yet. False: nothing can be drawn there (the status line
  // says why), or a gesture is going on.
  bool pull(End e, doc::DeviceId band = {});
  // Its cutoff now; the first one makes what is not there, the EQ too. Nothing: it is back at its end, and gone; another place brings it back.
  void pullTo(std::optional<double> hz);
  // One undo step of all since pull(); none if there is nothing to it. cancel(): as if it had never been touched.
  void letGo();
  std::optional<End> pulling() const noexcept { return pulling_; }
  // The wheel: a stage more or less for each notch, 12 dB per octave; a run is one undo step. False: it is no band with stages.
  bool slope(doc::DeviceId band, double notches);

  // For the flat picture. In hand: the strip has it, all of the lines are there; else only the filters'.
  bool inHand() const noexcept { return strip_.mode() == PlotMode::EqLine; }
  // The filter whose line is the nearest at y; in hand: of all lines (`other`: it is not a filter's).
  const doc::PaintBand* filterUnder(float y, const PlotMap& map, bool* other = nullptr) const noexcept;
  // The pointer has this filter, at x; `named`: what it is is written there.
  struct Hand {
    doc::DeviceId band;
    float x = 0.0f;
    bool named = false;
    friend bool operator==(const Hand&, const Hand&) noexcept = default;
  };
  void setHand(const Hand& h);
  void paintFilters(ui::PaintContext& ctx, const PlotMap& map);
  // What is drawn here is another picture, whether it is in hand or not.
  std::function<void()> onRedraw;

  bool pointer(const ui::PointerEvent& e, const PlotMap& map) override;
  void leave() override;
  bool cancel() override;
  bool placing() const override { return dragged_.valid(); }
  bool key(const ui::KeyEvent& e) override;
  void paint(ui::PaintContext& ctx, const PlotMap& map) override;
  void lines(const PlotMap& map, const std::function<void(const Line&)>& draw) const override;
  ui::Cursor cursorAt(ui::Vec2 p, const PlotMap& map) const override;
  Word says(ui::Vec2 p, const PlotMap& map) const override;
  std::optional<double> ghost() const noexcept { return ghost_; }  // where a click would put one, Hz

private:
  const doc::PaintBand* hit(float y, const PlotMap& map) const noexcept;
  bool shown(const doc::PaintBand& b) const noexcept;  // drawn, and there to be taken
  double does(const doc::PaintBand& b) const;          // dB: its gain, a dynamic one's now
  std::optional<double> threshold(uint32_t type, double hz, double q, double db) const;
  void hoverAt(ui::Vec2 p, const PlotMap& map);
  void paintBand(ui::PaintContext& ctx, const PlotMap& map, const doc::PaintBand& b, bool filled);
  void redraw() {
    if (damage) damage({});
    if (onRedraw) onRedraw();
  }
  // The line before the click: where half of a Bell's dB are left, device px; of another shape how far what it shows goes.
  std::pair<float, float> ghostEdges(const PlotMap& map) const noexcept;
  struct Sides {  // … of another shape: its lines, and where from each something goes: up on the screen (-1) or down
    uint32_t count = 0;
    float y[2] = {}, way[2] = {};
  };
  Sides ghostSides(const PlotMap& map) const noexcept;
  ui::IRect ghostRect(const PlotMap& map) const noexcept;   // device px, with its edges
  void setGhost(std::optional<double> hz, const PlotMap& map);
  void paintGhost(ui::PaintContext& ctx, const PlotMap& map) const;

  ViewContext& ctx_;
  ToolStrip& strip_;
  doc::PaintTarget target_;
  std::optional<doc::PaintEq> eq_;
  doc::DeviceId selected_, hover_;
  std::optional<double> ghost_;
  ui::IRect ghostAt_;         // as it was damaged last
  doc::DeviceId drawn_;       // this tool just made it, and it was not picked up since
  // The gesture: a press on a line, or a control of the strip.
  doc::DeviceId dragged_;     // valid: a press holds it
  bool placing_ = false;      // … and drew it
  float lastY_ = 0.0f;
  bool resting_ = false;      // it has not left the press yet (kSlip)
  double row_ = 0.0;          // where the drag has it
  bool open_ = false;         // the store's gesture is this tool's
  bool own_ = false;          // … and edit() is at it: it may put the EQ into another one, and says so only afterwards (target_)
  uint64_t wheelKey_ = 0;     // the run of the wheel: over this line, and nothing else since
  doc::DeviceId wheeled_;
  double wheelWidth_ = 0.0;
  PaintSettings seen_;        // what the strip showed when it was last looked at: what differs was turned
  // The dynamic lines as they were drawn last: where, and how strong.
  struct Drawn {
    doc::DeviceId band;
    ui::IRect at;
    uint8_t fill = 0;
  };
  std::vector<Drawn> dynamic_;
  // VS.35. The one that is pulled: the band as far as there is one, and whether it is gone again.
  std::optional<End> pulling_;
  doc::DeviceId held_;
  bool gone_ = false;
  double notches_ = 0.0;      // of the wheel, not a whole one yet
  uint32_t wheelStages_ = 0;  // what its last step made
  Hand hand_;
};

// Whose sound is painted on, in a sentence: the track's name, "Master" for the master's (no such track: empty).
std::string paintedName(const doc::Project& p, doc::TrackId t);

// The width in octaves between a bell's half-gain places, and its Q (a bell's do not depend on its gain). `stages`: of a Band Pass, which has as
// many in series: between the places where it is 3 dB down.
double widthOfQ(double q, uint32_t stages = 1) noexcept;
double qOfWidth(double octaves, uint32_t stages = 1) noexcept;
// The widest Band Pass of so many stages: the EQ's Q ends at 0.1.
double widestPass(uint32_t stages) noexcept;
std::string frequencyText(double hz);  // "820 Hz", "8.20 kHz", "12.0 kHz"

}  // namespace pq::views::visualizer
