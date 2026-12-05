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

TEST_CASE("PB.2 plugin list: copies of a plugin (same uid, or same vendor + name) are one item; the first copy stays") {
  doc::PluginRef second = ref("vst3", "A1", "Zeta Verb", "acme", false);
  second.path = "D:/Plugins/Zeta Verb.vst3";  // the same VST3 in another folder
  doc::PluginRef renamed = ref("vst3", "A1", "Zeta Verb 2", "acme", false);  // the same uid under another name
  const PluginList l = buildPluginList({
      ref("vst3", "A1", "Zeta Verb", "acme", false),
      second,
      ref("clap", "com.acme.zeta", "ZETA VERB", "ACME", false),
      ref("clap", "com.acme.zeta2", "Zeta Verb", "Acme", false),  // a second CLAP copy by name: dropped
      renamed,
  });
  REQUIRE(l.items.size() == 1);
  CHECK(l.items[0].vst3 == 0);
  CHECK(l.items[0].clap == 2);
  CHECK(l.items[0].preferred == 2);
  CHECK(samePlugin(l.refs[0], l.refs[1]));
  CHECK(samePlugin(l.refs[0], l.refs[2]));
  CHECK_FALSE(samePlugin(l.refs[0], ref("vst3", "Z9", "Zeta Verb", "acme", true)));  // an instrument of that name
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
