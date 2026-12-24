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
//   Static | Dynamic (VS.11, modules_eq.h "DYNAMIC BAND")  turns the selected line, also one just drawn, and is what the next one
//                    is. A line that becomes dynamic for the first time, and one that is drawn, gets its Threshold from the
//                    sound under it (thresholdAt), while it is being placed too; from then on it is the user's.
//   Esc              while dragging: as if it had never been touched; else the selection goes, then the tool (the window's)
// One undo step per gesture (a run of the wheel over one line is one). While dragging every step is an edit of the
// document, so the sound follows; only the first one, a new band, costs a compile. It is the knobs that are turned, over the
// whole song: also while automation is recorded, nothing goes into a lane (ViewContext::NoTouch).
//
// Drawn: a band as high as it is wide (between the places where half its dB are left; a shelf or a cut to the picture's
// edge), blue where it takes away and amber where it adds, the stronger the more; a dynamic one with a dashed line, as strong
// as what it does at the moment (nowDb). Bands with automation are the brush's
// (VS.5) and are neither drawn, taken nor edited here (a knob turned by hand switches its automation off); nor is one that does nothing, at 0 dB (a new EQ from the menus has four) or switched off,
// unless it is the selected one: a click there draws a new line. The bands of the EQ's own panel are the same bands: what is done there is seen here.
//
// Other views of the same bands (the turned picture's handles, VS.10) go through select / begin / edit / end / remove: the
// target, the strip and the undo steps are looked after here.
//
// UI thread.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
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
  const doc::PaintBand* selectedBand() const noexcept { return band(selected_); }
  // After every edit of the document.
  void documentChanged();
  // The strip's controls were turned (ToolStrip::onSettings, while this tool is in hand).
  void settingsTurned(ToolStrip::Phase p);

  const std::optional<doc::PaintEq>& eq() const noexcept { return eq_; }
  doc::DeviceId selected() const noexcept { return selected_; }
  bool holding() const noexcept { return dragged_.valid() || open_; }  // a gesture is going on
  doc::DeviceId hovered() const noexcept { return hover_; }

  // ---- editing the target's bands ----
  // The strip shows its strength and width, and turns them; the kinds without a gain have their strength off (invalid: none).
  void select(doc::DeviceId band);
  // One edit of the target's EQ, which it makes when there is none: a new band is selected. An undo step called `label`; inside
  // begin … end part of that one; with a `key`, part of the last one with the same. False: refused, the status line says why.
  bool edit(const doc::ops::PaintBandEdit& e, const char* label, uint64_t key = 0);
  // A gesture: one undo step, end(false) leaves nothing of it. Begin: true too when it is open already.
  bool begin(const char* label);
  void end(bool keep);
  bool remove(doc::DeviceId band);

  bool pointer(const ui::PointerEvent& e, const PlotMap& map) override;
  void leave() override;
  bool cancel() override;
  bool placing() const override { return dragged_.valid(); }
  bool key(const ui::KeyEvent& e) override;
  void paint(ui::PaintContext& ctx, const PlotMap& map) override;
  void lines(const PlotMap& map, const std::function<void(const Line&)>& draw) const override;
  ui::Cursor cursorAt(ui::Vec2 p, const PlotMap& map) const override;

private:
  const doc::PaintBand* band(doc::DeviceId id) const noexcept;
  const doc::PaintBand* hit(float y, const PlotMap& map) const noexcept;
  bool shown(const doc::PaintBand& b) const noexcept;  // drawn, and there to be taken
  double does(const doc::PaintBand& b) const;          // dB: its gain, a dynamic one's now
  std::optional<double> threshold(const doc::PaintBand* b, double hz, double q, double db) const;
  void hoverAt(ui::Vec2 p, const PlotMap& map);
  void redraw() { if (damage) damage({}); }

  ViewContext& ctx_;
  ToolStrip& strip_;
  doc::PaintTarget target_;
  std::optional<doc::PaintEq> eq_;
  doc::DeviceId selected_, hover_;
  doc::DeviceId drawn_;       // this tool just made it, and it was not picked up since
  // The gesture: a press on a line, or a control of the strip.
  doc::DeviceId dragged_;     // valid: a press holds it
  bool placing_ = false;      // … and drew it
  float lastY_ = 0.0f;
  bool resting_ = false;      // it has not left the press yet (kSlip)
  double row_ = 0.0;          // where the drag has it
  bool open_ = false;         // the store's gesture is this tool's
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
};

// The width in octaves between a bell's half-gain places, and its Q (a bell's do not depend on its gain).
double widthOfQ(double q) noexcept;
double qOfWidth(double octaves) noexcept;

}  // namespace pq::views::visualizer
