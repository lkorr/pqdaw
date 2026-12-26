// SS.2: the plugins' editor sizes from run to run: pq/app/editor_sizes.h.

#include "pq/app/editor_sizes.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>

#include <nlohmann/json.hpp>

#include "pq/core/file_io.h"

namespace pq::app {

namespace {
constexpr float kLeast = 16.0f, kMost = 16384.0f;
constexpr size_t kMostKept = 4096;
bool sane(ui::Vec2 v) { return v.x >= kLeast && v.y >= kLeast && v.x <= kMost && v.y <= kMost; }
}  // namespace

EditorSizes::EditorSizes(std::filesystem::path file) : file_(std::move(file)) {
  if (file_.empty()) return;
  std::ifstream in(file_, std::ios::binary);
  if (!in) return;
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
  if (!j.is_object()) return;
  for (const auto& [key, v] : j.items())
    if (v.is_array() && v.size() == 2 && v[0].is_number() && v[1].is_number() && sizes_.size() < kMostKept)
      if (const ui::Vec2 s{v[0].get<float>(), v[1].get<float>()}; sane(s)) sizes_[key] = s;
}

std::optional<ui::Vec2> EditorSizes::of(const std::string& key) const {
  const auto it = sizes_.find(key);
  return it != sizes_.end() ? std::optional(it->second) : std::nullopt;
}

void EditorSizes::opened(const std::string& key, ui::Vec2 size) {
  if (key.empty() || !sane(size)) return;
  if (const auto was = sizes_.find(key); was != sizes_.end() && std::fabs(was->second.x - size.x) < 1.0f && std::fabs(was->second.y - size.y) < 1.0f) return;
  if (sizes_.size() >= kMostKept && !sizes_.contains(key)) return;
  sizes_[key] = size;
  if (file_.empty()) return;
  nlohmann::json j = nlohmann::json::object();
  for (const auto& [k, v] : sizes_) j[k] = {v.x, v.y};
  const std::string text = j.dump(1, ' ', false, nlohmann::json::error_handler_t::replace);
  std::error_code ec;
  std::filesystem::create_directories(file_.parent_path(), ec);
  if (const Status s = writeFileAtomic(file_, text.data(), text.size()); !s.ok()) std::fprintf(stderr, "pqdaw: the editors' sizes: %s\n", s.error().message.c_str());
}

}  // namespace pq::app
