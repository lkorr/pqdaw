#pragma once

// SV.1b: the type-in over a title, for a view that renames in place: a device frame's title bar (panel/block_frame.cpp,
// Device view) and a block in the circuit (project_patch/canvas.cpp). Enter and a focus that goes elsewhere (a click
// beside it) commit a text that is neither empty nor the old one, as every text field here; Esc leaves the name as it was.
//
// `host` owns the field as its child "rename" and calls place() from its arrange() and frame() from its onFrame(): the
// field goes at the frame after it ended, because it ends inside its own callback. UI thread only.

#include <functional>
#include <string>
#include <utility>

#include "pq/ui/controls.h"
#include "pq/ui/widget.h"

namespace pq::views {

class RenameField {
public:
  bool shown() const noexcept { return field_ != nullptr; }              // the field covers the title
  bool editing() const noexcept { return field_ != nullptr && !done_; }  // it still takes a name

  void begin(ui::Widget& host, std::string title, std::function<void(const std::string&)> commit) {
    if (field_ != nullptr) return;
    host_ = &host;
    commit_ = std::move(commit);
    title_ = std::move(title);
    field_ = &host.add<ui::TextEdit>("rename", title_);
    done_ = false;
    field_->buffer().selectAll();
    field_->onCommit = [this](const std::string&) { end(true); };
    field_->onCancel = [this] { end(false); };
    field_->onBlur = [this] { end(false); };  // (after onCommit when the text was changed)
    host.invalidateArrange();
    host.markDirty();
    if (ui::UiTree* t = host.tree()) {
      t->layoutNow();
      t->setFocus(field_, true);
    }
  }
  void place(ui::LayoutPass& pass, const ui::IRect& r) {
    if (field_ != nullptr) pass.place(*field_, r);
  }
  void end(bool commit) {
    if (!editing()) return;
    done_ = true;
    const std::string text = field_->text();
    host_->requestFrame();
    if (ui::UiTree* t = host_->tree(); t != nullptr && t->focus() == field_) {
      ui::Widget* back = host_;
      while (back != nullptr && !back->focusable()) back = back->parent();
      t->setFocus(back);
    }
    if (commit && !text.empty() && text != title_ && commit_) commit_(text);
  }
  void frame() {
    if (field_ == nullptr || !done_) return;
    (void)host_->removeChild(*field_);
    field_ = nullptr;
    done_ = false;
    commit_ = nullptr;
    host_->markDirty();
  }

private:
  ui::Widget* host_ = nullptr;
  ui::TextEdit* field_ = nullptr;
  bool done_ = false;
  std::string title_;
  std::function<void(const std::string&)> commit_;
};

}  // namespace pq::views
