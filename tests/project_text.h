#pragma once

// OPT H7: what serialize.h writes, with the blanks a person puts between things (`{"a": 1, "b": 2}`, two a level), for the
// tests that look for a piece of a file's text or change one. The reader takes both alike.

#include <string>
#include <string_view>

#include "pq/core/result.h"

namespace pq::test {

inline std::string spaced(const std::string& text) {
  std::string out;
  out.reserve(text.size() + text.size() / 3);
  bool inString = false;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    out += c;
    if (inString) {
      if (c == '\\' && i + 1 < text.size()) out += text[++i];
      else if (c == '"') inString = false;
    } else if (c == '"') {
      inString = true;
    } else if (c == '\n') {
      for (; i + 1 < text.size() && text[i + 1] == ' '; ++i) out += "  ";
    } else if ((c == ':' || c == ',') && i + 1 < text.size() && text[i + 1] != ' ' && text[i + 1] != '\n') {
      out += ' ';
    }
  }
  return out;
}

inline Result<std::string> spaced(Result<std::string> text) {
  if (text.ok()) *text = spaced(std::string(*text));
  return text;
}

}  // namespace pq::test
