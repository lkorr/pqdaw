#pragma once

// SW-A-27: the text of a type-in a face draws itself (a panel knob / number, an arp step, the tempo slider's micro bar,
// a rich knob's value, the sampler's root and ratios, the Math module's equation box): a ui::TextBuffer, so Backspace
// keeps UTF-8 whole and the caret, Left / Right (Ctrl: by word), Home / End, Shift-selection, Delete and Ctrl+A / C /
// X / V work as in a text field. `accept`, when set, filters what is typed or pasted byte by byte (an ASCII field:
// anything else is dropped). Return / Esc / Tab stay the caller's. UI thread only.
//
// TI.1 (docs/plans/TI.md): it behaves as a real text field, the same for every face type-in —
//   paint     paint(): the text as typed (nothing inserted into it), the selection a filled highlight behind the glyphs
//             (the theme's text.selection, as ui::TextEdit), the caret a thin bar in the ink at its x. A text wider than
//             its box scrolls to keep the caret in view (clipped to the box). The caret blinks at
//             ui::kCaretBlinkSeconds and shows again on every key or click.
//   blink     the owner forwards its Element / Face update(now) and nextWake() to blink() / blinkDue() while it types:
//             the host's existing wake path repaints only the owner's live rects, only while it types (nothing at all
//             otherwise). The face asks its host for a pump after an input event (GroupPanelFace does it for elements).
//   pointer   pointer(): a press in the box last painted places the caret at the nearest glyph boundary (a click is
//             UTF-8 whole: the stops are the shaped run's clusters), Shift+press extends, a double-click selects a
//             word, a triple-click all; a drag extends the selection (the owner reports selecting() as dragging() so
//             its host captures the drag). A press outside the box is not the field's (the owner commits as before).
//             startAt(): a click that OPENS typing places the caret where clicked when the field last laid out the
//             same text where the owner shows it (layout(): the closed field's text), else at the end.
//   undo      Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z inside the session (ui::TextBuffer's history: a run of typing is one step);
//             start() begins a new history. Esc stays the owner's (it cancels the whole edit).

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "pq/ui/controls.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/widget.h"

namespace pq::ui {
struct Theme;
}

namespace pq::views {

struct FacePointer;  // pq/views/meta/meta_face.h

class FaceTypeIn {
public:
  using Accept = bool (*)(char c, std::string_view textSoFar);

  explicit FaceTypeIn(Accept accept = nullptr, uint32_t maxBytes = 1024) : accept_(accept) { buf_.maxBytes = maxBytes; }

  // Opens with `text`, the caret after it (a new undo history; the caret shown).
  void start(std::string text = {});
  void clear() { buf_.setText({}); }
  void selectAll() { buf_.selectAll(); }  // MX.24
  const std::string& text() const noexcept { return buf_.text(); }
  bool empty() const noexcept { return buf_.text().empty(); }
  uint32_t caret() const noexcept { return buf_.caret(); }
  const ui::TextBuffer& buffer() const noexcept { return buf_; }

  // Typed text (filtered by `accept`).
  void insert(std::string_view s) { put(s, false); }

  // An editing key (see above): true when it was one. `clipboard` null: copy / paste do nothing.
  bool key(const ui::KeyEvent& e, ui::Clipboard* clipboard);

  // ---- TI.1: painting ----
  struct Look {
    float px = 8.0f;          // the text's nominal size (world units)
    ui::Rgba ink = 0;         // the text and the caret
    float align = 0.5f;       // where a text narrower than the box sits: 0 left, 0.5 centred, 1 right
    float pad = 2.0f;         // the box's inner margin either side (a wider text scrolls within it)
    std::string_view prefix;  // drawn before the text, not part of it (a marker's "name: ")
  };
  // The text in `box` (element-local world units), its cap-height centre on the box's middle, with the selection and
  // the caret; the layout is kept for pointer().
  void paint(ui::FacePainter& p, const ui::Theme& th, const ui::Rect& box, const Look& look) const;
  // The layout only, of `shown` (the closed field's text, drawn by the owner the same way): for startAt().
  void layout(const ui::FacePainter& p, std::string_view shown, const ui::Rect& box, const Look& look) const;
  // x (element-local) of byte offset `byte` of the text in the last layout (its left edge past the end).
  float xAt(uint32_t byte) const noexcept;
  const std::string& laidText() const noexcept { return laid_; }  // the text of the last layout (tests)

  // ---- TI.1: the pointer ----
  // Down in the last painted box: the caret placed (clicks / Shift as above), true. Move while selecting: the selection
  // extends, true. Up while selecting: it ends, true. Anything else: false.
  bool pointer(const FacePointer& e);
  bool selecting() const noexcept { return selecting_; }
  bool inBox(float x, float y) const noexcept {
    return laidValid_ && x >= box_.x0 && x <= box_.x1 && y >= box_.y0 && y <= box_.y1;
  }
  // A click that opens typing on `text`: start(text), the caret where clicked when the last layout showed `text`, else
  // at the end. A drag may follow (selecting()).
  void startAt(std::string text, const FacePointer& e);

  // ---- TI.1: the blink (the owner's update / nextWake while `open`) ----
  bool blink(double now, bool open) noexcept;
  double blinkDue(bool open) const noexcept { return open ? due_ : std::numeric_limits<double>::infinity(); }
  bool caretShown() const noexcept { return caretOn_; }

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
  void put(std::string_view s, bool paste);
  void poke() noexcept {  // a key or click: the caret shown, the period restarted at the next blink()
    caretOn_ = true;
    due_ = 0.0;
  }
  uint32_t byteAt(float x) const noexcept;

  ui::TextBuffer buf_;
  Accept accept_ = nullptr;
  bool selecting_ = false;
  bool caretOn_ = true;
  double due_ = 0.0;  // the next blink (0: as soon as the host pumps)
  // The last layout (paint or layout()): the box, the text's left edge, the stops, which text they are of.
  mutable std::vector<ui::FacePainter::TextStop> stops_;
  mutable std::string laid_;
  mutable ui::Rect box_{0.0f, 0.0f, 0.0f, 0.0f};
  mutable float left_ = 0.0f, scroll_ = 0.0f;
  mutable bool laidValid_ = false;
};

}  // namespace pq::views
