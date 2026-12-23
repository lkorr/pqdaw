#pragma once

// The browser's Plugins category (VP.7; docs/plans/VP.md VP.7): the scanned VST3 / CLAP plugins as a virtual place of
// the library. No file of the index is a plugin (the scanner's cache is the source: the app's ViewContext::pluginCatalog),
// so the list is built here from the catalog's descriptions and searched with the index's fuzzy scorer.
//
//   items     one per plugin: a plugin found in both formats (same vendor, name and kind, case-folded) is ONE item with
//             both refs (PB.2: the catalog already holds one copy per format: the app drops the others by
//             plugins::groupCopies; a second ref in a format an item has is ignored); sorted instruments first, then by
//             vendor, then by name (case-folded).
//   format    an item's default format: CLAP when it has one (PB.2: its per-note tuning expression), else VST3; the
//             browser's format tags and context menu offer the other one.
//   search    a fuzzy subsequence score (search.h fuzzyScore) of the query against the name, else (lower) the vendor;
//             best first, ties in list order.
//
// Not RT code; plain data, any thread.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/model.h"

namespace pq::library {

struct PluginItem {
  std::string name, vendor;  // as scanned ("" vendor: shown as kUnknownVendor)
  bool instrument = false;    // doc::pluginRefIsInstrument
  int32_t vst3 = -1, clap = -1;  // indices into PluginList::refs (−1: not in that format)
  bool both() const noexcept { return vst3 >= 0 && clap >= 0; }
  int32_t preferred = -1;     // the default format's ref (the header comment)
};

inline constexpr std::string_view kUnknownVendor = "Unknown vendor";

struct PluginList {
  std::shared_ptr<const std::vector<doc::PluginRef>> list;  // the scan's own (never copied: over 100,000 parameters)
  std::span<const doc::PluginRef> refs;                     // *list
  std::vector<PluginItem> items;  // the header comment's order
  const doc::PluginRef& preferredRef(const PluginItem& it) const { return refs[static_cast<size_t>(it.preferred)]; }
  // The item holding the ref with this format and uid, or −1.
  int32_t itemOf(std::string_view format, std::string_view uid) const noexcept;
};

PluginList buildPluginList(std::shared_ptr<const std::vector<doc::PluginRef>> refs);
PluginList buildPluginList(std::vector<doc::PluginRef> refs);

// Items matching `query` (spaces ignored, case-folded; empty: none), best first.
std::vector<uint32_t> searchPlugins(const PluginList& list, std::string_view query);

}  // namespace pq::library
