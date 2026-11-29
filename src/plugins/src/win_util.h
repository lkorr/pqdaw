#pragma once

#include <string>
#include <string_view>

namespace pq::plugins::detail {

std::wstring widen(std::string_view utf8);
std::string narrow(std::wstring_view w);

}  // namespace pq::plugins::detail
