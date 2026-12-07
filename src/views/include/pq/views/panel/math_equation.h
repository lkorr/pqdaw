#pragma once

// MX.7: test access to the Math face's EQUATION element (math_element.cpp).

#include <optional>
#include <string>

#include "pq/views/panel/element.h"

namespace pq::views::panel::test {

struct EquationState {
  bool typing = false;   // the box is open
  std::string text;      // typing: the text typed so far
  std::string error;     // typing: the refused equation's message ("" none)
  size_t errorAt = 0;    // … and its byte offset in `text`
  std::string drawn;     // not typing: the text as last painted (the stored one, cut with an ellipsis when too long)
  float drawnPx = 0.0f;  // … and its size
};
// nullopt: not an equation element.
std::optional<EquationState> equationState(const Element& e);

}  // namespace pq::views::panel::test
