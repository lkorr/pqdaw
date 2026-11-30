#pragma once

// SW-A-27: the text of a type-in a face draws itself (a panel knob / number, an arp step, the tempo slider's micro bar,
// a rich knob's value, the sampler's root and ratios): a ui::TextBuffer, so Backspace keeps UTF-8 whole and the caret,
// Left / Right, Home / End, Shift-selection, Delete and Ctrl+A / C / X / V work as in a text field. `accept`, when set,
// filters what is typed or pasted byte by byte (an ASCII field: anything else is dropped). Return / Esc / Tab stay the
// caller's. UI thread only.

#include <string>
#include <string_view>

#include "pq/ui/controls.h"
#include "pq/ui/widget.h"

namespace pq::views {

class FaceTypeIn {
public:
  using Accept = bool (*)(char c, std::string_view textSoFar);

  explicit FaceTypeIn(Accept accept = nullptr, uint32_t maxBytes = 1024) : accept_(accept) { buf_.maxBytes = maxBytes; }

  // Opens with `text`, the caret after it.
  void start(std::string text = {}) { buf_.setText(std::move(text)); }
  void clear() { buf_.setText({}); }
  const std::string& text() const noexcept { return buf_.text(); }
  bool empty() const noexcept { return buf_.text().empty(); }
  uint32_t caret() const noexcept { return buf_.caret(); }

  // Typed or pasted text (filtered by `accept`).
  void insert(std::string_view s) {
    if (accept_ == nullptr) {
      buf_.insert(s);
      return;
    }
    std::string ok;
    std::string so = buf_.text().substr(0, buf_.selBegin());
    for (const char c : s)
      if (accept_(c, so)) {
        ok.push_back(c);
        so.push_back(c);
      }
    if (!ok.empty()) buf_.insert(ok);  // a refused character leaves the selection alone
  }

  // An editing key (see above): true when it was one. `clipboard` null: copy / paste do nothing.
  bool key(const ui::KeyEvent& e, ui::Clipboard* clipboard) {
    if (!e.down) return false;
    const ui::Mods m = e.mods & ui::mod::kChordMask;
    if (e.key == 'v' && m == ui::mod::kCtrl) {  // through the filter
      if (clipboard != nullptr) insert(clipboard->text());
      return true;
    }
    if (e.key == ui::key::kBackspace || e.key == ui::key::kDelete) {  // Shift held from a capital still deletes
      if (m & (ui::mod::kAlt | ui::mod::kSuper)) return false;
      if (e.key == ui::key::kBackspace) buf_.backspace((m & ui::mod::kCtrl) != 0);
      else buf_.del((m & ui::mod::kCtrl) != 0);
      return true;
    }
    NoClipboard none;
    bool changed = false;
    return buf_.handleKey(e, clipboard != nullptr ? *clipboard : none, changed);
  }

  // The text with a bar at the caret, for painting.
  std::string shown() const {
    const std::string& t = buf_.text();
    std::string s;
    s.reserve(t.size() + 1);
    s.append(t, 0, buf_.caret());
    s.push_back('|');
    s.append(t, buf_.caret());
    return s;
  }

  // The clipboard of the tree `w` is in (null without one).
  static ui::Clipboard* clipboardOf(ui::Widget* w) {
    ui::UiTree* t = w != nullptr ? w->tree() : nullptr;
    return t != nullptr ? &t->clipboard() : nullptr;
  }

private:
  class NoClipboard final : public ui::Clipboard {
  public:
    std::string text() override { return {}; }
    void setText(std::string_view) override {}
  };
  ui::TextBuffer buf_;
  Accept accept_ = nullptr;
};

}  // namespace pq::views
