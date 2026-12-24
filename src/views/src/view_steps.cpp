#include "pq/views/view_steps.h"

#include <algorithm>
#include <utility>

#include "pq/views/view_context.h"

namespace pq::views {

using namespace pq::ui;

ViewSteps::ViewSteps(ViewContext& ctx, SteppingView& view) : ctx_(ctx), view_(view) {
  ctx_.addSteps(*this);
  sub_ = ctx_.subscribe([this](const doc::StoreEvent& e) {
    if (e.kind != doc::StoreEventKind::Reset) return;
    steps_.clear();  // another project
    cursor_ = 0;
    last_.reset(), from_ = press_ = nullptr;
  });
}

ViewSteps::~ViewSteps() {
  ctx_.removeSteps(*this);
  if (tree_ != nullptr) tree_->removeInputObserver(this);
}

void ViewSteps::watch(UiTree& tree) {
  if (tree_ == &tree) return;
  if (tree_ != nullptr) tree_->removeInputObserver(this);
  tree_ = &tree;
  tree.addInputObserver(this);
}

// ---- what the user did -----------------------------------------------------------------------------------------------------

void ViewSteps::onInput(const PointerEvent* pointer, bool repeat) {
  if (press_ != nullptr && tree_->captured() == nullptr) {  // (the pointer was taken from it: its release never came)
    (void)did(std::exchange(press_, nullptr), pressBy_);
    last_.reset();
  }
  by_ = {pointer != nullptr ? std::optional(*pointer) : std::nullopt, repeat};
  from_ = view_.viewState();
  if (pointer != nullptr && pointer->type == PointerType::Down && press_ == nullptr) press_ = from_, pressBy_ = by_;
}

void ViewSteps::onInputDone() {
  const ViewStatePtr from = std::exchange(from_, nullptr);
  if (from == nullptr) return;  // (it is here since this input)
  if (press_ == nullptr) {
    (void)did(from, by_);
  } else if (tree_->captured() == nullptr) {
    if (!did(std::exchange(press_, nullptr), pressBy_)) last_.reset();  // (the second click of two goes on with the first, or with nothing)
  } else if ((!by_.pointer || by_.wheel()) && same(*press_, *from)) {
    // Under a hand that holds something else, a line or a brush, the wheel's zoom is a step of its own. Else it is a part of the drag.
    if (did(from, by_)) press_ = view_.viewState();
  }
}

bool ViewSteps::goesOn(const Input& by) const noexcept {
  if (!last_ || cursor_ == 0 || steps_[cursor_ - 1].at != ctx_.store().lastPlace()) return false;  // (something else was done since)
  if (by.wheel()) return last_->wheel() && by.pointer->mods == last_->pointer->mods && tree_->now() - lastAt_ < kRun;
  if (!by.pointer) return by.repeat && !last_->pointer;
  return last_->pointer && !last_->wheel() && by.pointer->button == last_->pointer->button && by.pointer->clickCount == last_->pointer->clickCount + 1;
}

bool ViewSteps::did(const ViewStatePtr& from, const Input& by) {
  const ViewStatePtr to = view_.viewState();
  std::string name = view_.stepName(*from, *to, by.by());
  if (name.empty()) return false;
  if (Step* s = goesOn(by) ? &steps_[cursor_ - 1] : nullptr; s != nullptr && (!by.wheel() || s->name == name)) {
    s->to = to;
    s->name = view_.stepName(*s->from, *to, by.by());
    if (s->name.empty()) steps_.resize(--cursor_);  // (there and back)
  } else {
    steps_.resize(cursor_);  // (what was undone of the view is over; the document's redo stays)
    if (steps_.size() == kMost) steps_.erase(steps_.begin());
    steps_.push_back({std::move(name), from, to, ctx_.store().nextPlace()});
    cursor_ = steps_.size();
    ctx_.stepMade();
  }
  last_ = by;
  lastAt_ = tree_->now();
  return true;
}

// ---- the way back ------------------------------------------------------------------------------------------------------------

bool ViewSteps::undoes() const noexcept { return cursor_ > 0 && steps_[cursor_ - 1].at > ctx_.store().undoPlace(); }

bool ViewSteps::redoes() const noexcept {
  return cursor_ < steps_.size() && steps_[cursor_].at > std::max(ctx_.store().redoPlace(), ctx_.store().newestEdit());
}

void ViewSteps::undo() {
  Step& s = steps_[--cursor_];
  s.at = ctx_.store().nextPlace();
  last_.reset();
  view_.goTo(*s.to, *s.from);
  went();
}

void ViewSteps::redo() {
  Step& s = steps_[cursor_++];
  s.at = ctx_.store().nextPlace();
  last_.reset();
  view_.goTo(*s.from, *s.to);
  went();
}

void ViewSteps::went() {
  for (ViewStatePtr* p : {&from_, &press_})
    if (*p != nullptr) *p = view_.viewState();
}

}  // namespace pq::views
