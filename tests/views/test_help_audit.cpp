// SW.U2 (docs/plans/UX.md "SW"): the hover-help audit. Every interactive element of every built-in module's panel (and of
// every group panel nested in one: the Wavetable Synth's tabs, the Sampler's sections, the Drum Sampler's pads …) says
// what it does in the info view: its body is more than the bare readout ("1.00 kHz. Drag …") a control without help
// gives. A new stock control without help (doc::controlHelp, the element's own "help" style field or its own describe)
// fails here, named as "<module key> › <kind> "<title>"".
#include <doctest/doctest.h>

#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_ops.h"
#include "pq/document/modules.h"
#include "pq/document/panel.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// Group `g`'s panel's interactive elements whose info body is empty or only the readout, keyed "<module> › <kind>
// "<title>"" (→ one example body).
void auditGroup(ViewContext& ctx, doc::DeviceId g, std::map<std::string, std::string>& missing, int& checked) {
  const doc::Device* gd = doc::findDevice(*ctx.doc(), g).device;
  if (gd == nullptr || gd->panel == nullptr || gd->panel->elements.empty()) return;
  const std::string where = gd->module.empty() ? "(" + gd->name + ")" : gd->module;
  TestDriver d(400, 300, 1.0f);
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g),
                                                   panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }));
  panel::GroupPanelFace* face = f.get();
  host = &d.setRoot<panel::PanelHost>("panel", std::move(f));
  d.tree().layoutNow();
  for (size_t i = 0; i < face->elementCount(); ++i) {
    const panel::Element& e = face->element(i);
    if (!e.interactive() || e.desc().kind == "embed") continue;  // (an embedded panel is audited as its own group)
    ++checked;
    std::string title, body;
    e.describe(face->target(), title, body);
    // Bare: no text, or the generic text (Element::describe: the value, its range, the gestures) with no help line
    // before it ("<help>. Now: <value> …") — an element with a describe of its own says more than that.
    bool bare = body.empty();
    if (!bare && e.binding() != nullptr && face->target().info(*e.binding()).valid) {
      std::string t0, base;
      e.Element::describe(face->target(), t0, base);
      bare = base.find(". Now: ") == std::string::npos && body.starts_with(base);
    }
    std::string key;  // (what doc::controlHelp is asked for)
    if (const doc::Binding* b = e.binding()) {
      const doc::Device* bd = doc::findDevice(*ctx.doc(), b->device).device;
      key = " [" + (b->name == "value" || b->name == doc::kActiveSetting ? (bd ? bd->name : std::string("?")) : b->name) + "]";
    }
    if (bare) missing.emplace(where + " › " + e.desc().kind + " \"" + title + "\"" + key, body);
  }
  d.tree().setRoot(std::make_unique<Widget>());
}

}  // namespace

TEST_CASE("SW.U2 help audit: every interactive element of every built-in module's panels says what it does") {
  std::map<std::string, std::string> missing;
  int checked = 0;
  for (const doc::ModuleInfo& m : doc::moduleInfos()) {
    CAPTURE(m.name);
    FakeTransport port;
    ViewContext ctx{port};
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    auto e = doc::ops::pasteBlocks(*st.current(), st.ids(), t->tracks.at(0), doc::moduleBlocks(m.kind));
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    for (const doc::DevicePtr& dv : doc::findTrackPtr(*ctx.doc(), t->tracks.at(0))->devices)
      if (dv && doc::isGroupDevice(*dv)) auditGroup(ctx, dv->id, missing, checked);
  }
  std::ostringstream s;
  for (const auto& [k, body] : missing) s << "\n  " << k << ": " << body.substr(0, 60);
  MESSAGE("interactive elements checked: " << checked);
  CHECK_MESSAGE(missing.empty(), missing.size() << " stock controls without help:" << s.str());
}
