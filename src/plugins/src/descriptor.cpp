#include "pq/plugins/descriptor.h"

#include <algorithm>
#include <cctype>
#include <numeric>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "descriptor_json.h"

namespace pq::plugins {

using json = nlohmann::json;

std::string_view formatName(PluginFormat f) noexcept { return f == PluginFormat::Vst3 ? "vst3" : "clap"; }

std::string PluginDescriptor::key() const { return std::string(formatName(format)) + ":" + uid; }

std::vector<uint32_t> groupCopies(const std::vector<PluginDescriptor>& ds) {
  std::vector<uint32_t> parent(ds.size());
  std::iota(parent.begin(), parent.end(), 0u);
  const auto find = [&](uint32_t i) {
    while (parent[i] != i) i = parent[i] = parent[parent[i]];
    return i;
  };
  const auto unite = [&](uint32_t a, uint32_t b) {  // the smaller index is the root: the group's first copy
    a = find(a);
    b = find(b);
    if (a != b) parent[std::max(a, b)] = std::min(a, b);
  };
  std::unordered_map<std::string, uint32_t> byKey, byName;
  for (uint32_t i = 0; i < uint32_t(ds.size()); ++i) {
    const PluginDescriptor& d = ds[i];
    if (auto [it, fresh] = byKey.try_emplace(d.key(), i); !fresh) unite(it->second, i);
    if (d.name.empty()) continue;
    std::string folded = d.vendor + '\n' + d.name;
    for (char& c : folded) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (auto [it, fresh] = byName.try_emplace(std::move(folded), i); !fresh) unite(it->second, i);
  }
  for (uint32_t i = 0; i < uint32_t(parent.size()); ++i) parent[i] = find(i);
  return parent;
}

namespace detail {

json toJsonValue(const PluginDescriptor& d) {
  json params = json::array();
  for (const ParamInfo& p : d.params)
    params.push_back({{"id", p.id}, {"name", p.name}, {"default", p.defaultValue}, {"min", p.minValue},
                      {"max", p.maxValue}, {"steps", p.steps}, {"flags", p.flags}});
  return {{"format", formatName(d.format)}, {"uid", d.uid}, {"name", d.name}, {"vendor", d.vendor},
          {"version", d.version}, {"path", d.path},
          {"category", d.category == PluginCategory::Instrument ? "instrument" : "effect"},
          {"mainIn", d.mainIn}, {"mainOut", d.mainOut}, {"sidechainIn", d.sidechainIn}, {"noteIn", d.noteIn},
          {"hasEditor", d.hasEditor}, {"noteExpressionTuning", d.noteExpressionTuning},
          {"noteTuningVerified", d.noteTuningVerified}, {"latency", d.latency},
          {"tail", d.tail},
          {"params", std::move(params)}, {"windowEditor", d.windowEditor}};
}

bool fromJsonValue(const json& j, PluginDescriptor& d) {
  if (!j.is_object()) return false;
  const std::string fmt = j.value("format", "");
  if (fmt == "vst3") d.format = PluginFormat::Vst3;
  else if (fmt == "clap") d.format = PluginFormat::Clap;
  else return false;
  d.uid = j.value("uid", "");
  if (d.uid.empty()) return false;
  d.name = j.value("name", "");
  d.vendor = j.value("vendor", "");
  d.version = j.value("version", "");
  d.path = j.value("path", "");
  d.category = j.value("category", "") == "instrument" ? PluginCategory::Instrument : PluginCategory::Effect;
  d.mainIn = j.value("mainIn", 0u);
  d.mainOut = j.value("mainOut", 0u);
  d.sidechainIn = j.value("sidechainIn", 0u);
  d.noteIn = j.value("noteIn", 0u);
  d.hasEditor = j.value("hasEditor", false);
  d.noteExpressionTuning = j.value("noteExpressionTuning", false);
  d.noteTuningVerified = j.value("noteTuningVerified", false);  // VP.13a
  d.windowEditor = j.value("windowEditor", false);
  d.latency = j.value("latency", 0u);
  d.tail = j.value("tail", 0u);
  d.params.clear();
  if (auto it = j.find("params"); it != j.end() && it->is_array())
    for (const json& p : *it) {
      if (!p.is_object()) continue;
      ParamInfo pi;
      pi.id = p.value("id", 0u);
      pi.name = p.value("name", "");
      pi.defaultValue = p.value("default", 0.0);
      pi.minValue = p.value("min", 0.0);
      pi.maxValue = p.value("max", 1.0);
      pi.steps = p.value("steps", 0);
      pi.flags = p.value("flags", 0u);
      d.params.push_back(std::move(pi));
    }
  return true;
}

}  // namespace detail

std::string toJson(const std::vector<PluginDescriptor>& ds) {
  json a = json::array();
  for (const auto& d : ds) a.push_back(detail::toJsonValue(d));
  return a.dump();
}

Result<std::vector<PluginDescriptor>> descriptorsFromJson(std::string_view text) {
  const json j = json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_array()) return Error{ErrorCode::Parse, "plugin descriptors: not a JSON array"};
  std::vector<PluginDescriptor> out;
  for (const json& v : j) {
    PluginDescriptor d;
    if (!detail::fromJsonValue(v, d)) return Error{ErrorCode::Parse, "plugin descriptors: invalid entry"};
    out.push_back(std::move(d));
  }
  return out;
}

}  // namespace pq::plugins
