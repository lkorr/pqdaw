#pragma once

// VS.32: undo for what one does to SEE something: turning, moving and zooming a view, what it shows. Such a step is no edit: nothing
// is unsaved after it, the project's history knows nothing of it, and what can be redone there still can. While the view has the
// focus Ctrl+Z takes back whatever was done last, one of its steps or an edit, and Ctrl+Y brings it back; with the focus elsewhere
// both are the document's (ViewContext::undo). The order is that of DocumentStore::nextPlace: every step and every edit has its own
// place in it, so it holds as well when the document was edited, undone or redone from elsewhere in between.
//
// A view that wants it is a SteppingView: it says how it is, and goes to where it was. Its handlers know nothing of steps. What is
// one is seen from outside: what an input of the user made of the view.
//   from a press to its release                 one step, with what the wheel does to it meanwhile
//   a run of the wheel, a key that is held       one step (kRun, the same modifiers)
//   a double click                              one step, with what its first click did
//   what the view does by itself                none: a page, a glide (viewState() is where it goes), another size
//
// UI thread. It works only when there is an input or an edit: two states are made and compared.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/store.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views {

// How a view is, as far as steps go. Only the view knows what is in it.
class ViewState {
public:
  virtual ~ViewState() = default;
};
using ViewStatePtr = std::shared_ptr<const ViewState>;

class SteppingView {
public:
  virtual ViewStatePtr viewState() const = 0;
  // What the user did, for "Undo …", when it was like `from` before and is like `to` now. Empty: that is no step. `by`: the press, or the turn
  // of the wheel; null: a key, or not known.
  virtual std::string stepName(const ViewState& from, const ViewState& to, const ui::PointerEvent* by) const = 0;
  // Goes there. Only what differs between the two is meant: the rest may have changed since, and stays.
  virtual void goTo(const ViewState& from, const ViewState& to) = 0;
  virtual bool hasFocus() const = 0;
  virtual bool held() const = 0;  // the pointer is in the middle of something in it: nothing is taken back now

protected:
  ~SteppingView() = default;
};

class ViewSteps final : private ui::InputObserver {
public:
  static constexpr size_t kMost = 100;   // the oldest go
  static constexpr double kRun = 0.4;    // seconds between two notches of one run (ui::ValueControl::kWheelGestureSeconds)

  ViewSteps(ViewContext& ctx, SteppingView& view);
  ~ViewSteps();
  ViewSteps(const ViewSteps&) = delete;
  ViewSteps& operator=(const ViewSteps&) = delete;
  void watch(ui::UiTree& tree);  // … whose inputs; it outlives this

  // ---- ViewContext's ----
  const SteppingView& view() const noexcept { return view_; }
  bool undoes() const noexcept;  // the last thing done is one of these, not an edit
  bool redoes() const noexcept;
  std::string_view undoName() const noexcept { return steps_[cursor_ - 1].name; }  // if undoes()
  std::string_view redoName() const noexcept { return steps_[cursor_].name; }
  void undo();
  void redo();

  size_t size() const noexcept { return steps_.size(); }
  size_t cursor() const noexcept { return cursor_; }

private:
  struct Step {
    std::string name;
    ViewStatePtr from, to;
    uint64_t at = 0;  // DocumentStore::nextPlace, when it was last done or undone
  };
  struct Input {
    std::optional<ui::PointerEvent> pointer;  // none: a key
    bool repeat = false;
    const ui::PointerEvent* by() const noexcept { return pointer ? &*pointer : nullptr; }
    bool wheel() const noexcept { return pointer && pointer->type == ui::PointerType::Wheel; }
  };
  void onInput(const ui::PointerEvent* pointer, bool repeat) override;
  void onInputDone() override;
  bool did(const ViewStatePtr& from, const Input& by);  // false: nothing that is a step
  bool goesOn(const Input& by) const noexcept;  // … with the newest step
  void went();                                  // back or again, by a key or the menu: that is no step
  bool same(const ViewState& a, const ViewState& b) const { return view_.stepName(a, b, nullptr).empty(); }

  ViewContext& ctx_;
  SteppingView& view_;
  ui::UiTree* tree_ = nullptr;
  std::vector<Step> steps_;  // [0, cursor_): done
  size_t cursor_ = 0;
  ViewStatePtr from_, press_;    // before the input that is on its way; before the press whose release is to come
  Input by_, pressBy_;
  std::optional<Input> last_;    // the newest step's, while the next one may go on with it
  double lastAt_ = 0.0;
  ViewContext::Subscription sub_;
};

}  // namespace pq::views
