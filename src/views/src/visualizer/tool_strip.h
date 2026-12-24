#pragma once

// VS.4 / VS.4b: the strip over the spectrogram that says what the pointer does there, and to which EQ:
//
//   ( Find | EQ Line | EQ Brush )  [■ Drums EQ  ≈ ▾]                                   (the window's: EQ Marks, Flat | 3D | Front)
//   ( Static | Dynamic )  [~ Bell ▾]  ( Cut | Boost )  Strength ─●── −12.0 dB  Width 0.50 oct
//                                     ( Cut | Boost | Erase )                                      Size 40 px  Softness 100 %
//                                                                                  … when Dynamic:  Threshold −24.0 dB  [No sidechain ▾]
//                         [~ Low Pass ▾]  Slope 24 dB/oct                          … a shape without a gain
//   … or, with Find in hand:  ( Brush | Region )  Size 24 px
//
//   Find       the plain pointer and the highlight (VS.3), drawn with a brush of its own size or as a region (VS.39). In the stereo image
//              it is that whatever is in hand here.
//   EQ Line    a cut or a boost over the whole song (eq_lines.h, VS.4)
//   EQ Brush   painted where and when it is wanted (VS.5). Its strength is "Per pass" (VS.16) while no stroke is selected
//              Erase (VS.41): the brush takes away what was painted, static and dynamic alike; its strength is then how much of it with each
//              pass, in percent
//   the EQ     whose bands these are: a click lists the others there and a new one (onEq). ≈: what the picture shows of an
//              edit is an estimate until it is played. Always there, whichever tool is in hand.
//   Static | Dynamic   for a line and a stroke alike (VS.11). Dynamic: the strength is the most it does, done while the sound there
//              is over Threshold. That is set from the sound under it when it is drawn; it and the sidechain (another track's
//              sound that is listened to instead) are the selected line's. While there is none they are off and say what a
//              new one gets: Auto, No sidechain.
//   the shape          which kind of filter is drawn, for both EQ tools (VS.42, shape_chip.h), and the kind of the line or stroke that is
//              selected. The controls are that kind's: a High or Low Pass has its Slope, a Band Pass its Width too, a shelf its strength.
//              Drawn with the brush none of them has a size: the line is the filter's movement. Nor are they dynamic there.
// Where the picture is a mix that has no chain of its own the EQ tools are off and their info text says why (setRefusal); one
// that was in hand is put away. Only the controls the tool in hand has are there.
//
// The controls are beside the tools where all of them fit with their names, else in a row under them, still with their names; what
// Dynamic adds comes after them, or has a row of its own. Where that is tight the shape is its curve alone and the rest stands closer; without
// names, the strength without its slider, only in a window too narrow for that row, and in the narrowest the EQ Brush's Size and Softness begin
// one more. Which of them depends on the width, on what is offered and
// on Dynamic, never on the shape or on what is selected: a Bell's take the most room. Find's take a
// row of their own only where they do not fit either: the picture under the strip can move by one when an EQ tool is picked up, no
// button does.
//
// UI thread.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "pq/ui/controls.h"
#include "shape_chip.h"

namespace pq::views::visualizer {

enum class PlotMode : uint8_t { Find, EqLine, EqBrush };

// What the strip's controls say. One set for both EQ tools; each uses what it needs.
struct PaintSettings {
  static constexpr double kMinDb = 0.1, kMaxDb = 24.0;            // the EQ's Gain ends at ±24
  static constexpr double kPerPassDb = 1.0;                       // the brush's strength at first
  static constexpr double kMinWidth = 0.04, kMaxWidth = 5.0;      // octaves
  static constexpr double kMinSize = 4.0, kMaxSize = 200.0;       // logical px
  static constexpr double kMinThreshold = -80.0;                  // dB, the band's
  static constexpr double kMinRub = 0.1;
  static constexpr double kStageDb = 12.0, kMaxSlope = 768.0;     // VS.42: dB per octave: a stage of the EQ's, all it has
  static constexpr double kMinRange = 0.25, kMaxRange = 8.0;      // octaves
  uint32_t shape = kBell;  // VS.42: what is drawn next, one of kShapes
  double slope = 24.0;     // … of one without a gain, dB per octave; of a Band Pass on either side
  double range = 2.0;      // … a Band Pass', in octaves
  bool dynamic = false;    // only above a threshold (VS.11)
  double threshold = -30.0;  // … of the line that is selected
  bool boost = false;
  double strength = 6.0;   // dB: a line's, a selected stroke's; of the brush what one pass gives
  double width = 0.5;      // a line's, in octaves, between the two places where half its dB are left
  double size = 28.0;      // the brush's radius
  double softness = 1.0;   // the brush's: 0 … 1
  bool erase = false;      // VS.41: the brush is an eraser …
  double rub = 1.0;        // … that takes this share of what is there with each pass
  double db() const noexcept { return boost ? strength : -strength; }
  uint32_t stages() const noexcept { return static_cast<uint32_t>(std::max(1.0, std::round(slope / kStageDb))); }
  friend bool operator==(const PaintSettings&, const PaintSettings&) = default;
};

// How Find draws a highlight (highlight_tool.h). Its own, whatever the EQ brush's size is.
struct FindSettings {
  bool region = false;  // a loop, or a box with Shift; else a brush
  double size = 24.0;   // its radius, logical px, whole ones: PaintSettings::kMinSize … kMaxSize
  friend bool operator==(const FindSettings&, const FindSettings&) = default;
};

// The EQ in the strip: its name, and a click for the others. The same for the sidechain of a dynamic line.
// A colour that is named beside it is seen on every theme: a thin edge where it hardly differs from `ground`.
void paintSwatchEdge(ui::PaintContext& ctx, const ui::IRect& swatch, ui::Rgba colour, ui::Rgba ground);

class EqChip final : public ui::Control {
public:
  struct Text {
    std::string name;       // "EQ", "new EQ"
    std::string info;       // which one it is, in a sentence, and what about it is to be known
    bool estimate = false;  // what the picture shows of an edit is one
    bool live = true;       // it is switched on
    std::string track = {};  // whose it is, before the name: what is cut short last
    ui::Rgba colour = 0;    // … with its colour (0: none, the master's)
    friend bool operator==(const Text&, const Text&) = default;
  };
  explicit EqChip(std::string name, std::string title = "EQ") : Control(std::move(name)), title_(std::move(title)) { setFocusable(false); }
  std::function<void(ui::Vec2)> onOpen;  // the menu goes there
  const Text& text() const noexcept { return text_; }
  void set(Text t);
  void setQuiet(bool on);  // nothing that is in hand is about it
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::Cursor cursorAt(ui::Vec2) const override { return ui::Cursor::Pointer; }

private:
  std::string title_;
  Text text_;
  bool quiet_ = false;
};

class ToolStrip final : public ui::Widget {
public:
  static constexpr float kH = 22.0f;  // logical px, a row
  ToolStrip();
  static float least() noexcept;  // logical px: the tools and the EQ, in the first row
  // device px. As many rows as the tool's controls need, whatever is selected, and one more where an EQ tool's Threshold does
  // not fit beside them, once it is needed: Dynamic is chosen, or something dynamic is there to be picked up. Only a button of the
  // strip, or another track, takes that row away again: the picture never moves under a pointer that picks something up in it.
  // Static | Dynamic and what is before them stay where they are.
  int32_t heightFor(int32_t width, float scale) const noexcept;
  // The right end of its first row, logical px, is somebody else's.
  void keepFree(float width) noexcept { free_ = width; }

  PlotMode mode() const noexcept { return mode_; }
  std::function<void(PlotMode)> onMode;  // also when a refusal puts a tool away
  void setMode(PlotMode m);
  // Why the EQ tools cannot be used ("": they can).
  void setRefusal(std::string why);
  // The same for one of them alone: it is off, the other one is not.
  void setRefusal(PlotMode m, std::string why);
  // VS.13: what is to be known besides, at the end of the EQ tools' info texts ("": nothing).
  void setHint(std::string hint);
  // A tool that is not there (yet) has no button; nor have Static | Dynamic.
  void setOffered(PlotMode m, bool on);
  void setDynamicOffered(bool on);
  // Whether the EQ that is painted on has something dynamic. `other`: it is another track's than before.
  void setDynamicThere(bool on, bool other);
  // VS.42: the kind of what is selected (nothing is: what is drawn next): the shape says it, and the controls are that kind's.
  void setKind(std::optional<uint32_t> type);
  uint32_t kind() const noexcept { return kind_.value_or(settings_.shape); }
  // The user picked a shape (settings().shape has it): what is drawn next. Whether it is what is selected too is the tool's business.
  std::function<void(uint32_t)> onShape;
  // VS.16: the strength is what one pass of the brush gives, not all that the selected one does: it is named so, and its slider has most
  // of its way for the small ones.
  void setPerPass(bool on);
  // Something dynamic is selected: its Threshold can be set, `sidechain` says what it listens to, and `choose`: that can be picked
  // here (not a stroke's: its band may have others). Without: nothing is, and both say what the next one gets.
  void setAnswers(bool threshold, std::optional<EqChip::Text> sidechain = {}, bool choose = false);
  static constexpr const char* kNoSidechain = "No sidechain";
  std::function<void(ui::Vec2)> onListensTo;  // it was clicked: the menu goes there
  // The EQ that is painted on (none: nothing is named).
  void setEq(std::optional<EqChip::Text> eq);
  const EqChip& eq() const noexcept { return *eq_; }
  std::function<void(ui::Vec2)> onEq;  // it was clicked: the menu goes there

  const PaintSettings& settings() const noexcept { return settings_; }
  // From the tool (what it has picked up); no callback.
  void setSettings(const PaintSettings& s);
  // The user turns a control: Begin, any number of Change, End or Cancel. A button is all of it at once.
  enum class Phase : uint8_t { Begin, Change, End, Cancel };
  std::function<void(Phase)> onSettings;

  const FindSettings& finding() const noexcept { return find_; }
  void setFind(const FindSettings& f);  // no callback
  std::function<void(Phase)> onFind;    // the same for Find's controls

  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;

private:
  struct Fit {
    bool wide = true;    // the EQ has room for its name
    bool below = false;  // the controls are under the tools, in a row of their own
    uint8_t size = 0;    // 0: with their names, the strength with its slider; 1: the same, closer; 2: the numbers alone
    bool own = false;    // Threshold has a row of its own
    bool split = false;  // … that begins with the brush's Size and Softness: not even the numbers alone fit beside each other
    bool named() const noexcept { return size < 2; }
    int rows() const noexcept { return 1 + below + (own || split); }
  };
  Fit fitOf(float width) const noexcept;  // logical px; of the EQ tool in hand
  bool findBelow(float width) const noexcept;
  void show();
  void fitRoom();  // the row for Threshold as it is needed now, also away
  bool needsRoom() const noexcept { return dynamicOffered_ && (settings_.dynamic || dynamicThere_); }
  void wire(ui::ValueControl& c, double PaintSettings::*field, double perUnit);
  void turn(Phase p);
  PlotMode mode_ = PlotMode::Find;
  PaintSettings settings_;
  std::string refusal_, own_[3], hint_;
  const std::string& whyNot(size_t i) const noexcept { return refusal_.empty() ? own_[i] : refusal_; }
  bool offered_[3] = {true, true, true};
  bool erasing() const noexcept { return mode_ == PlotMode::EqBrush && settings_.erase; }
  bool dynamicOffered_ = false, dynamicThere_ = false, roomForDynamic_ = false;
  float free_ = 0.0f;
  bool answers_ = false, listens_ = false, perPass_ = false;
  std::optional<uint32_t> kind_;
  ui::Toggle* tools_[3] = {};
  EqChip* eq_ = nullptr;
  ui::Toggle *static_ = nullptr, *dynamic_ = nullptr;
  ui::Toggle* cut_ = nullptr;
  ui::Toggle* boost_ = nullptr;
  ui::Toggle* erase_ = nullptr;
  ui::Fader *strength_ = nullptr, *pass_ = nullptr;  // pass_: in its place while the strength is a pass's
  ui::Fader* rub_ = nullptr;                         // … and the eraser's
  ui::DragBox* rubBox_ = nullptr;
  ui::Label *strengthName_ = nullptr, *strengthText_ = nullptr, *widthName_ = nullptr, *sizeName_ = nullptr, *softnessName_ = nullptr;
  ui::DragBox* strengthBox_ = nullptr;  // the strength where there is no room for the slider
  ui::DragBox *width_ = nullptr, *size_ = nullptr, *softness_ = nullptr;
  ShapeChip* shape_ = nullptr;
  ui::Label* slopeName_ = nullptr;
  ui::DragBox *slope_ = nullptr, *range_ = nullptr;  // range_: in width_'s place for a Band Pass
  ui::Label *thresholdName_ = nullptr, *thresholdShort_ = nullptr;
  ui::DragBox* threshold_ = nullptr;
  EqChip* listensTo_ = nullptr;
  FindSettings find_;
  ui::Toggle *findBrush_ = nullptr, *findRegion_ = nullptr;
  ui::Label* findSizeName_ = nullptr;
  ui::DragBox* findSize_ = nullptr;
};

}  // namespace pq::views::visualizer
