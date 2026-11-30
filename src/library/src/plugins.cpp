// VP.7: the browser's Plugins category (pq/library/plugins.h).

#include "pq/library/plugins.h"

#include <algorithm>
#include <tuple>

#include "pq/document/plugin_devices.h"
#include "pq/library/index.h"
#include "pq/library/search.h"

namespace pq::library {

namespace {

std::string folded(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = foldChar(c);
  return out;
}

}  // namespace

int32_t PluginList::itemOf(std::string_view format, std::string_view uid) const noexcept {
  for (size_t i = 0; i < items.size(); ++i)
    for (const int32_t r : {items[i].vst3, items[i].clap})
      if (r >= 0 && refs[static_cast<size_t>(r)].format == format && refs[static_cast<size_t>(r)].uid == uid)
        return static_cast<int32_t>(i);
  return -1;
}

PluginList buildPluginList(std::vector<doc::PluginRef> refs) {
  PluginList out;
  out.refs = std::move(refs);
  // Merge by (kind, folded vendor, folded name): one pass over the refs sorted by that key.
  struct Key {
    bool instrument;
    std::string vendor, name;
    uint32_t ref;
  };
  std::vector<Key> keys;
  keys.reserve(out.refs.size());
  for (uint32_t i = 0; i < out.refs.size(); ++i) {
    const doc::PluginRef& r = out.refs[i];
    keys.push_back({doc::pluginRefIsInstrument(r), folded(r.vendor), folded(r.name), i});
  }
  std::stable_sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) {
    return std::tie(b.instrument, a.vendor, a.name) < std::tie(a.instrument, b.vendor, b.name);  // instruments first
  });
  for (const Key& k : keys) {
    const doc::PluginRef& r = out.refs[k.ref];
    const bool clap = r.format == "clap";
    PluginItem* it = out.items.empty() ? nullptr : &out.items.back();
    const bool same = it != nullptr && it->instrument == k.instrument && folded(it->vendor) == k.vendor &&
                      folded(it->name) == k.name && (clap ? it->clap < 0 : it->vst3 < 0);
    if (!same) {
      out.items.push_back({r.name, r.vendor, k.instrument, -1, -1, -1});
      it = &out.items.back();
    }
    (clap ? it->clap : it->vst3) = static_cast<int32_t>(k.ref);
  }
  for (PluginItem& it : out.items) {
    if (it.both()) it.preferred = out.refs[static_cast<size_t>(it.clap)].noteTuningVerified ? it.clap : it.vst3;
    else it.preferred = it.vst3 >= 0 ? it.vst3 : it.clap;
  }
  return out;
}

std::vector<uint32_t> searchPlugins(const PluginList& list, std::string_view query) {
  std::string term;
  for (char c : query)
    if (c != ' ') term += foldChar(c);
  std::vector<uint32_t> out;
  if (term.empty()) return out;
  const uint64_t need = charMask(term);
  std::vector<std::pair<int32_t, uint32_t>> scored;
  std::vector<int32_t> scratch;
  for (uint32_t i = 0; i < list.items.size(); ++i) {
    const PluginItem& it = list.items[i];
    int32_t best = kNoMatch;
    if ((need & ~charMask(folded(it.name))) == 0) best = fuzzyScore(term, it.name, scratch);
    if (best == kNoMatch && (need & ~charMask(folded(it.vendor))) == 0) {
      const int32_t v = fuzzyScore(term, it.vendor, scratch);
      if (v != kNoMatch) best = v - kScoreNameStart;  // a vendor match ranks below a name match
    }
    if (best != kNoMatch) scored.emplace_back(best, i);
  }
  std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  out.reserve(scored.size());
  for (const auto& [s, i] : scored) out.push_back(i);
  return out;
}

}  // namespace pq::library
