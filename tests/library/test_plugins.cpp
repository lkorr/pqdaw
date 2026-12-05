// VP.7: the browser's Plugins category (pq/library/plugins.h): one item per plugin across formats, the order, the
// default format, search.
#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "pq/library/plugins.h"

using namespace pq;
using namespace pq::library;

namespace {
doc::PluginRef ref(std::string format, std::string uid, std::string name, std::string vendor, bool instrument,
                   bool tuning = false) {
  doc::PluginRef r;
  r.format = std::move(format);
  r.uid = std::move(uid);
  r.name = std::move(name);
  r.vendor = std::move(vendor);
  r.mainIn = instrument ? 0 : 2;
  r.mainOut = 2;
  r.noteIn = instrument ? 1 : 0;
  r.noteTuning = tuning;
  r.noteTuningVerified = tuning;  // VP.13a: the default format follows the verified tuning
  return r;
}
}  // namespace

TEST_CASE("VP.7 plugin list: both formats merge into one item; instruments first, then vendor, then name") {
  const PluginList l = buildPluginList({
      ref("vst3", "A1", "Zeta Verb", "acme", false),
      ref("clap", "com.acme.zeta", "zeta verb", "Acme", false),  // case-folded: the same plugin
      ref("vst3", "S1", "Synth", "Beta", true),
      ref("clap", "com.beta.synth", "Synth", "Beta", true, true),  // a tuning expression: CLAP is its default
      ref("vst3", "E1", "Echo", "", false),                        // no vendor
      ref("clap", "com.beta.fx", "Synth", "Beta", false),          // an effect of the same name: another item
  });
  REQUIRE(l.items.size() == 4);
  CHECK(l.items[0].name == "Synth");
  CHECK(l.items[0].instrument);
  REQUIRE(l.items[0].both());
  CHECK(l.items[0].preferred == l.items[0].clap);
  CHECK(l.items[1].name == "Echo");  // "" vendor sorts first among the effects
  CHECK(l.items[1].vst3 >= 0);
  CHECK(l.items[1].clap < 0);
  CHECK(l.items[1].preferred == l.items[1].vst3);
  CHECK(l.items[2].name == "Zeta Verb");  // acme < beta
  REQUIRE(l.items[2].both());
  CHECK(l.items[2].preferred == l.items[2].clap);  // PB.2: CLAP whenever there is one
  CHECK(l.items[3].name == "Synth");
  CHECK_FALSE(l.items[3].instrument);
  CHECK(l.itemOf("clap", "com.acme.zeta") == 2);
  CHECK(l.itemOf("vst3", "nope") == -1);
}

TEST_CASE("PB.2 plugin list: a second ref in a format the plugin already has is ignored (the first stays)") {
  const PluginList l = buildPluginList({
      ref("vst3", "A1", "Zeta Verb", "acme", false),
      ref("vst3", "A2", "ZETA VERB", "Acme", false),
      ref("clap", "com.acme.zeta", "Zeta Verb", "ACME", false),
  });
  REQUIRE(l.items.size() == 1);
  CHECK(l.items[0].vst3 == 0);
  CHECK(l.items[0].clap == 2);
  CHECK(l.items[0].preferred == 2);
}

TEST_CASE("VP.7 plugin list: search scores names, then vendors, best first") {
  const PluginList l = buildPluginList({
      ref("vst3", "1", "Tape Echo", "Echo Works", false),
      ref("vst3", "2", "Pro-Q", "FabFilter", false),
      ref("vst3", "3", "Echoboy", "Soundtoys", false),
  });
  const std::vector<uint32_t> echo = searchPlugins(l, "echo");
  REQUIRE(echo.size() == 2);
  CHECK(l.items[echo[0]].name == "Echoboy");  // the name starts with it
  CHECK(l.items[echo[1]].name == "Tape Echo");
  const std::vector<uint32_t> fab = searchPlugins(l, "fab filter");  // the vendor (spaces ignored)
  REQUIRE(fab.size() == 1);
  CHECK(l.items[fab[0]].name == "Pro-Q");
  CHECK(searchPlugins(l, "").empty());
  CHECK(searchPlugins(l, "xyz").empty());
}
