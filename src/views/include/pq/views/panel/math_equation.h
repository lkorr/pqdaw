#pragma once

// MX.7: test access to the Math face's EQUATION element (math_element.cpp).

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "pq/views/panel/element.h"

namespace pq::ui {
class RadialMenu;
}

namespace pq::views::panel {

// MX.7 / MX.22b: the radial menu of ready-made equations (doc::mathTemplates by category), centred on `anchor` (device
// px in `host`'s tree), opened to `current` when it is one of them; a pick calls `write` with that equation after the
// menu closed (the caller's edit: one undo step), `onClosed` whenever it closes. The equation box's right-click opens it,
// and the block menu's "Equations…" (every Math module: the round face's right-click is the block's).
ui::RadialMenu* openMathEquationRadial(ui::Widget& host, const ui::IRect& anchor, std::string_view current,
                                       std::function<void(std::string)> write, std::function<void()> onClosed = {});

}  // namespace pq::views::panel

namespace pq::views::panel::test {

struct EquationState {
  bool typing = false;   // the box is open
  std::string text;      // typing: the text typed so far
  std::string error;     // typing: the refused equation's message ("" none)
  size_t errorAt = 0;    // … and its byte offset in `text`
  std::string drawn;     // not typing: the text as last painted (the stored one, cut with an ellipsis when too long)
  float drawnPx = 0.0f;  // … and its size
  uint32_t caret = 0;    // TI.1 typing: the caret's byte offset in `text`
  uint32_t anchor = 0;   // … the selection's other end (== caret: none)
  bool caretShown = false;  // … the caret's bar drawn now (the blink's phase)
  // TI.1: the element-local x of every byte offset 0 … n of the text the box last laid out (the typed text, or the
  // closed box's text when it shows the stored one whole), for clicks at a glyph boundary; empty: none laid out.
  std::vector<float> stops;
  // MX.16: the stored text's lines (1: an equation; more: a program — the box shows its output line) and the expand
  // mark's rect (element-local; a click there opens the program editor, pq/views/panel/math_program_editor.h).
  size_t lines = 0;
  ui::Rect mark{};
};
// nullopt: not an equation element.
std::optional<EquationState> equationState(const Element& e);

}  // namespace pq::views::panel::test
