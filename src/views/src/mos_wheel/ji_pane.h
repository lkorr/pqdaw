#pragma once

// TW.2b (docs/plans/TW.md 4): the just intonation pane, which the MOS wheel's window shows in the chart's place: six kinds of
// scale (tuning::JiRecipe), the settings of the chosen one, its notes (JiField: the overtones of a primodal set as a tree,
// anything else as a list) and the scale as a line of text, which can be edited.
//
//   - It shows a tuning (setTuning) and offers new ones (onChange); it knows no document. Opened on a tuning it did not make
//     it changes nothing until something in it is used: a scale of ratios opens as Ratios, any other with no kind chosen.
//   - Every step of a number box is a Live change, its release the Commit, Esc the Cancel; a chip, a pin and a typed line are one
//     Commit each. What cannot be made (tuning::generateJi's errors) says why under the line and leaves the scale as it is.
//   - The settings of every kind stay while the pane is open, and in the tuning's recipe.
//   - Overtones: a click sounds one and pins it to its step (or frees it), a double-click makes it the denominator. The pin
//     waits kPinSeconds for the second click, so that a double-click is one change.
//
// UI thread only.

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pq/document/model.h"
#include "pq/tuning/ji_generate.h"
#include "pq/ui/controls.h"
#include "pq/ui/widget.h"
#include "pq/views/mos_wheel/mos_chart.h"

namespace pq::views {

// "at most 34 ¢ from equal": how far the notes of a primodal set are from the equal steps they stand for; empty for all of them.
std::string equalDistanceText(const tuning::JiPrimodal& p);

// The notes: a tree of overtones or a list. A hover repaints only the notes it lights.
class JiField : public ui::Widget {
public:
  explicit JiField(std::string name = "field");

  // Each repaints only when it shows something else than before.
  void showTree(const tuning::JiPrimodal& p);
  void showList(const tuning::ScalaScale& scale);
  void showText(std::string text);  // nothing to show, and why

  struct Item {
    double cents = 0.0;
    int32_t degree = -1;  // in the scale; −1: an overtone that is not in it
    int32_t h = 0;        // tree: the overtone
    int32_t prime = 1;
    bool pinned = false, allowed = true;
    std::string label;       // "27", "27/16", "3^12/2^19"
    std::string ratio;       // list: in full
    std::string size, name;  // "905.9 ¢", "Pythagorean major sixth"
  };
  const std::vector<Item>& items() const noexcept { return items_; }
  bool showsTree() const noexcept { return shows_ == Shows::Tree; }

  std::function<void(const Item& item, bool twice)> onPress;  // a click, or the second one of a double-click
  std::function<void(int32_t degree)> onHover;                // the note of the scale under the pointer (−1: none)
  void setHighlight(int32_t degree);                          // lit from outside; −1: none
  void setPending(int32_t h);                                 // the overtone whose pin is about to change; 0: none

  // Device px, from the last layout: the dot of an overtone, the row of a listed note ({} when there is no room for it).
  ui::Vec2 dotPos(int32_t item) const;
  ui::IRect rowRect(int32_t item) const;
  int32_t itemAt(ui::Vec2 p) const;
  int32_t itemOfOvertone(int32_t h) const noexcept;  // −1: none
  std::vector<ui::Rect> labelRects() const;          // the overtones' numbers as drawn (tests)
  uint64_t paints() const noexcept { return paints_; }

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onHoverChanged(bool hovered) override;
  ui::InfoText info() const override;
  ui::Cursor cursorAt(ui::Vec2 pos) const override;

private:
  enum class Shows : uint8_t { Text, Tree, List };
  struct Leaf {
    ui::Vec2 dot{};
    ui::Rect label{};  // empty: no room for it
    bool right = false;
  };
  struct ListLayout {
    int32_t rows = 1, columns = 1, columnW = 0, rowH = 1;
    int32_t shown = 0;  // items with a row; the cell after them says how many have none
  };

  void changed();
  void placeLeaves() const;
  ListLayout listLayout() const;
  void paintTree(ui::PaintContext& ctx);
  void paintList(ui::PaintContext& ctx);
  bool lit(int32_t item) const noexcept;
  void damageItem(int32_t item);
  void setHover(int32_t item);

  Shows shows_ = Shows::Text;
  std::string text_;
  tuning::JiPrimodal primodal_;
  tuning::ScalaScale scale_;
  std::vector<Item> items_;
  int32_t hover_ = -1;       // an item
  int32_t hoverTold_ = -1;   // the degree onHover was last called with
  int32_t highlight_ = -1;   // a degree
  int32_t pending_ = 0;      // an overtone

  mutable std::vector<Leaf> leaves_;  // per item, placed when the set, the size or the font changed
  mutable bool placed_ = false;
  mutable ui::IRect placedFor_{};
  mutable ui::FontId placedFont_ = ui::kNoFont;
  uint64_t paints_ = 0;
};

class JiPane : public ui::Widget {
public:
  static constexpr double kPinSeconds = 0.25;

  explicit JiPane(std::string name = "ji");

  // A new scale. False: it was refused (the pane goes back to what it showed). Cancel: the drag is undone, `def` is empty, and
  // setTuning follows.
  std::function<bool(doc::ScaleDef def, MosGesture g)> onChange;
  std::function<void(double cents, int32_t degree)> onHear;  // a clicked note; degree −1: not in the scale
  std::function<void(int32_t degree)> onHover;

  void setTuning(const doc::TuningDef& def);
  void setHighlight(int32_t degree) { field_->setHighlight(degree); }
  // As choosing the kind and its settings by hand: one Commit. False: no such scale, or refused.
  bool choose(const tuning::JiRecipe& recipe);
  void flush();  // a click that still waits for its double-click counts now
  bool dragging() const noexcept { return live_; }

  const std::optional<tuning::JiKind>& kind() const noexcept { return kind_; }  // nullopt: none of them made this tuning
  const tuning::JiRecipe& recipe() const noexcept { return recipe_; }
  JiField& field() const noexcept { return *field_; }
  const std::string& error() const noexcept { return error_->text(); }

  void onTimer(uint32_t id) override;
  ui::InfoText info() const override;

private:
  static constexpr size_t kKinds = 6;
  using Group = std::vector<std::pair<int32_t, ui::Toggle*>>;  // side by side, one of them on: its value

  ui::Widget& row(const char* name, std::optional<tuning::JiKind> kind);
  ui::Label& caption(ui::Widget& in, const char* text, float width);
  ui::DragBox& number(ui::Widget& in, const char* name, float width, const char* title, const char* help);
  Group choices(ui::Widget& in, const char* name, float each, std::vector<std::pair<int32_t, std::string>> values, const char* title,
                const char* help, std::function<void(int32_t)> choose);
  void bind(ui::DragBox& box, std::function<void(tuning::JiRecipe&, int32_t)> set);
  static void setRange(ui::DragBox& box, int32_t min, int32_t max, int32_t def);
  static void light(const Group& g, int32_t value);

  void edit(const std::function<void(tuning::JiRecipe&)>& change, MosGesture g = MosGesture::Commit);
  bool apply(tuning::JiRecipe next, MosGesture g, bool typed = false);
  void endGesture();
  void cancelGesture();
  void typeRatios(const std::string& text);
  void typeEquave(const std::string& text);
  void fitHarmonics(tuning::JiHarmonics& h) const;
  void fitFifths(tuning::JiFifths& f) const;
  void keepWanted();
  void setError(std::string text);
  void sync();  // every control shows recipe_, kind_, scale_

  tuning::JiRecipe recipe_;
  std::optional<tuning::JiKind> kind_;
  std::optional<tuning::ScalaScale> scale_;  // the tuning, when it is a scale
  int32_t toWanted_ = 16, belowWanted_ = 1;  // as last set: a drag of the other number moves them only for as long as it must
  int32_t count_ = 12;                       // the number of notes to go back to from All

  Group kinds_, over_, repeat_, primes_, five_, odd_;
  std::array<std::vector<ui::Widget*>, kKinds> rows_;
  ui::DragBox* from_ = nullptr;
  ui::DragBox* to_ = nullptr;
  ui::DragBox* denominator_ = nullptr;
  ui::DragBox* notes_ = nullptr;
  ui::DragBox* fifths_ = nullptr;
  ui::DragBox* below_ = nullptr;
  ui::Toggle* all_ = nullptr;
  ui::Dropdown* limit_ = nullptr;
  ui::TextEdit* equave_ = nullptr;
  ui::TextEdit* text_ = nullptr;
  JiField* field_ = nullptr;
  ui::Label* hint_ = nullptr;
  ui::Label* error_ = nullptr;

  std::string line_;       // what the scale's line showed last
  bool live_ = false;      // a Live change was offered and no Commit or Cancel since
  bool applying_ = false;  // onChange runs: setTuning is this pane's own change
  bool syncing_ = false;   // the controls are being set: what they report is no edit
  int32_t pin_ = 0;        // the overtone that was clicked, until pinTimer_
  uint32_t pinTimer_ = 0;
};

}  // namespace pq::views
