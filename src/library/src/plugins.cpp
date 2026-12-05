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

bool samePlugin(const doc::PluginRef& a, const doc::PluginRef& b) {
  if (a.format == b.format && !a.uid.empty() && a.uid == b.uid) return true;
  return doc::pluginRefIsInstrument(a) == doc::pluginRefIsInstrument(b) && compareFolded(a.vendor, b.vendor) == 0 &&
         compareFolded(a.name, b.name) == 0;
}

PluginList buildPluginList(std::vector<doc::PluginRef> refs) {
  PluginList out;
  out.refs = std::move(refs);
  // One pass over the refs sorted by (kind, folded vendor, folded name): a ref joins the item it is a copy of
  // (samePlugin: the last item, or an earlier one by uid), else starts one; a second copy in a format the item already
  // has is dropped from the list (the first one found stays).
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
  auto copyOf = [&](const PluginItem& it, const doc::PluginRef& r) {
    for (const int32_t x : {it.vst3, it.clap})
      if (x >= 0 && samePlugin(out.refs[static_cast<size_t>(x)], r)) return true;
    return false;
  };
  for (const Key& k : keys) {
    const doc::PluginRef& r = out.refs[k.ref];
    const bool clap = r.format == "clap";
    PluginItem* it = nullptr;
    if (!out.items.empty() && copyOf(out.items.back(), r)) it = &out.items.back();
    for (size_t i = 0; it == nullptr && i < out.items.size(); ++i) {  // the same uid under another name (rare)
      const int32_t x = clap ? out.items[i].clap : out.items[i].vst3;
      if (x >= 0 && !r.uid.empty() && out.refs[static_cast<size_t>(x)].uid == r.uid) it = &out.items[i];
    }
    if (it == nullptr) {
      out.items.push_back({r.name, r.vendor, k.instrument, -1, -1, -1});
      it = &out.items.back();
    }
    int32_t& slot = clap ? it->clap : it->vst3;
    if (slot < 0) slot = static_cast<int32_t>(k.ref);
  }
  for (PluginItem& it : out.items) it.preferred = it.clap >= 0 ? it.clap : it.vst3;  // PB.2: CLAP when it has one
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
