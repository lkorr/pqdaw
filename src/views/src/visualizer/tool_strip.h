#pragma once

// VS.4 / VS.4b: the strip over the spectrogram that says what the pointer does there, and to which EQ:
//
//   [Find] [EQ Line] [EQ Brush]  [EQ · Drums  ≈ ▾]  ( Static | Dynamic )  ( Cut | Boost )  Strength ─●── −12.0 dB  Width 0.50 oct
//                                                                                                  Size 40 px  Softness 100 %
//                                                                                  … when Dynamic:  Threshold −24.0 dB  [Itself ▾]
//
//   Find       the plain pointer and the highlight (VS.3)
//   EQ Line    a cut or a boost over the whole song (eq_lines.h, VS.4)
//   EQ Brush   painted where and when it is wanted (VS.5)
//   the EQ     whose bands these are: a click lists the others there and a new one (onEq). ≈: what the picture shows of an
//              edit is an estimate until it is played. Always there, whichever tool is in hand.
//   Static | Dynamic   for a line and a stroke alike (VS.11). Dynamic: the strength is the most it does, done while the sound there
//              is over Threshold. That is set from the sound under it when it is drawn; it and what is listened to (itself,
//              or another track) are the selected line's, and off while there is none.
// Where the picture is a mix that has no chain of its own the EQ tools are off and their info text says why (setRefusal); one
// that was in hand is put away. Only the controls the tool in hand has are there.
//
// Narrow: the controls lose their names, then go into a row under the tools; what Dynamic adds takes their names, then a row of its
// own. Which of them depends on the width, on what is offered and on Dynamic, never on what is selected else. Find has no
// controls and no rows for them: in a narrow window the picture under the strip moves by one when an EQ tool is picked up.
//
// UI thread.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "pq/ui/controls.h"

namespace pq::views::visualizer {

enum class PlotMode : uint8_t { Find, EqLine, EqBrush };

// What the strip's controls say. One set for both EQ tools; each uses what it needs.
struct PaintSettings {
  static constexpr double kMinDb = 0.5, kMaxDb = 24.0;            // the EQ's Gain ends at ±24
  static constexpr double kMinWidth = 0.04, kMaxWidth = 5.0;      // octaves
  static constexpr double kMinSize = 4.0, kMaxSize = 200.0;       // logical px
  static constexpr double kMinThreshold = -80.0;                  // dB, the band's
  bool dynamic = false;    // only above a threshold (VS.11)
  double threshold = -30.0;  // … of the line that is selected
  bool boost = false;
  double strength = 12.0;  // dB
  double width = 0.5;      // a line's, in octaves, between the two places where half its dB are left
  double size = 28.0;      // the brush's radius
  double softness = 1.0;   // the brush's: 0 … 1
  double db() const noexcept { return boost ? strength : -strength; }
  friend bool operator==(const PaintSettings&, const PaintSettings&) = default;
};

// The EQ in the strip: its name, and a click for the others. The same for what a dynamic line listens to.
class EqChip final : public ui::Control {
public:
  struct Text {
    std::string name;       // "EQ · Drums"
    std::string info;       // which one it is, in a sentence, and what about it is to be known
    bool estimate = false;  // what the picture shows of an edit is one
    bool live = true;       // it is switched on
    friend bool operator==(const Text&, const Text&) = default;
  };
  explicit EqChip(std::string name, std::string title = "EQ") : Control(std::move(name)), title_(std::move(title)) { setFocusable(false); }
  std::function<void(ui::Vec2)> onOpen;  // the menu goes there
  const Text& text() const noexcept { return text_; }
  void set(Text t);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::Cursor cursorAt(ui::Vec2) const override { return ui::Cursor::Pointer; }

private:
  std::string title_;
  Text text_;
};

class ToolStrip final : public ui::Widget {
public:
  static constexpr float kH = 22.0f;  // logical px, a row
  ToolStrip();
  // device px. Under another tool than Find as many rows as its controls need, whatever is selected, and one more where Threshold does
  // not fit beside them, once it is needed: Dynamic is chosen, or something dynamic is there to be picked up. Only a button of the
  // strip, or another track, takes that row away again: the picture never moves under a pointer that picks something up in it.
  // Static | Dynamic and what is before them stay where they are.
  int32_t heightFor(int32_t width, float scale) const noexcept;

  PlotMode mode() const noexcept { return mode_; }
  std::function<void(PlotMode)> onMode;  // also when a refusal puts a tool away
  void setMode(PlotMode m);
  // Why the EQ tools cannot be used ("": they can).
  void setRefusal(std::string why);
  // A tool that is not there (yet) has no button; nor have Static | Dynamic.
  void setOffered(PlotMode m, bool on);
  void setDynamicOffered(bool on);
  // Whether the EQ that is painted on has something dynamic. `other`: it is another track's than before.
  void setDynamicThere(bool on, bool other);
  // What is selected is of a kind that has no gain (a low cut): Strength and Cut | Boost are off.
  void setHasGain(bool on);
  // Something dynamic is selected: its Threshold can be set. What it listens to; none: that is not to be chosen (a stroke's: its
  // band may have others).
  void setAnswers(bool threshold, std::optional<EqChip::Text> source);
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

  void arrange(ui::LayoutPass& pass) override;

private:
  struct Fit {
    bool below = false;  // the controls are under the tools, in a row of their own
    bool named = true;   // the controls have their names, the strength its slider
    bool less = false;   // … up to Static | Dynamic: what is after them makes room for Threshold
    bool own = false;    // Threshold has a row of its own
    int rows() const noexcept { return 1 + below + own; }
  };
  Fit fitOf(float width) const noexcept;  // logical px
  void show();
  void fitRoom();  // the row for Threshold as it is needed now, also away
  bool needsRoom() const noexcept { return dynamicOffered_ && (settings_.dynamic || dynamicThere_); }
  void wire(ui::ValueControl& c, double PaintSettings::*field, double perUnit);
  void turn(Phase p);
  PlotMode mode_ = PlotMode::Find;
  PaintSettings settings_;
  std::string refusal_;
  bool offered_[3] = {true, true, true};
  bool dynamicOffered_ = false, dynamicThere_ = false, roomForDynamic_ = false;
  bool hasGain_ = true, answers_ = false, listens_ = false;
  ui::Toggle* tools_[3] = {};
  EqChip* eq_ = nullptr;
  ui::Toggle *static_ = nullptr, *dynamic_ = nullptr;
  ui::Toggle* cut_ = nullptr;
  ui::Toggle* boost_ = nullptr;
  ui::Fader* strength_ = nullptr;
  ui::Label *strengthName_ = nullptr, *strengthText_ = nullptr, *widthName_ = nullptr, *sizeName_ = nullptr, *softnessName_ = nullptr;
  ui::DragBox* strengthBox_ = nullptr;  // the strength where there is no room for the slider
  ui::DragBox *width_ = nullptr, *size_ = nullptr, *softness_ = nullptr;
  ui::Label *thresholdName_ = nullptr, *thresholdShort_ = nullptr;
  ui::DragBox* threshold_ = nullptr;
  EqChip* listensTo_ = nullptr;
};

}  // namespace pq::views::visualizer
