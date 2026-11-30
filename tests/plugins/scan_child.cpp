// The plugin scanner child for tests (VP.3): the same entry pqdaw runs for `pqdaw --scan-plugin <path> --out <file>`
// (pq::plugins::scanChildMain), without linking the whole app into pq_tests_plugins' dependencies.

#include <windows.h>
#include <shellapi.h>

#include <string>
#include <string_view>

#include "pq/plugins/scanner.h"

namespace {
std::string utf8(const wchar_t* w) {
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  std::string s(size_t(n > 0 ? n - 1 : 0), '\0');
  if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  return s;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 5 || std::wstring_view(argv[1]) != L"--scan-plugin" || std::wstring_view(argv[3]) != L"--out") return 2;
  return pq::plugins::scanChildMain(utf8(argv[2]), utf8(argv[4]));
}
