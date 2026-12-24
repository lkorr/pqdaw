#pragma once

// VS.2: the Visualizer's window over a TestVisualizerPort, for its tests: Stage (a project, the port, the overlay layer, the
// real dispatch of a TestDriver) with the songs of visualizer_fixture.h.

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/visualizer.h"
#include "visualizer_fixture.h"

namespace pq::views::vtest {

using namespace pq::ui;
using visualizer::findVisualizer;
using visualizer::VisualizerWindow;

inline constexpr Ticks kBar = kTicksPerWhole;
inline constexpr double kBeatsPerBar = 4.0;

// Where the Visualizer's tools and their controls are, one by one: the window's own buttons stand in the strip's first row too.
inline std::vector<IRect> placesOf(const visualizer::ToolStrip& strip) {
  std::vector<IRect> out;
  for (size_t i = 0; i < strip.childCount(); ++i)
    if (const Widget& c = strip.child(i); c.visible() && !c.rect().empty()) out.push_back(c.rect());
  return out;
}

struct Stage {
  FakeTransport transport;
  ViewContext ctx{transport};
  TestVisualizerPort port;
  TestDriver d;
  Widget* from = nullptr;
  OverlayLayer* layer = nullptr;
  bool stereo = false;  // the window opens with the stereo image; else with the spectrogram alone, as its own tests want it

  // `prints`: the memory there is for them.
  explicit Stage(uint32_t w = 1280, uint32_t h = 640, float scale = 1.0f, size_t prints = dsp::PrintStore::Config{}.maxBytes) : port(dsp::PrintStore::Config{.maxBytes = prints}), d(w, h, scale) {
    ctx.newProject();
    std::vector<doc::TrackId> old;
    for (const doc::TrackPtr& t : ctx.doc()->tracks) old.push_back(t->id);
    for (const doc::TrackId t : old) REQUIRE(ctx.store().dispatch(doc::RemoveTrack{t}).ok());
    ctx.setVisualizerPort(&port);
    ViewPrefs p = ctx.viewPrefs();
    p.visualizerFollow = false;  // the names pick for themselves; with the arrangement: test_visualizer_follow.cpp
    p.visualizerFindRegion = true;  // a drag draws a loop, with Shift a box, as these tests want it; the brush: test_visualizer_find.cpp
    ctx.setViewPrefs(p);
    auto& root = d.setRoot<Widget>("root");
    root.setLayout(LayoutKind::Stack);
    from = &root.add<Widget>("app");
    layer = &root.add<OverlayLayer>("overlay");
    d.tree().layoutNow();
  }
  ~Stage() { d.tree().setRoot(std::make_unique<Widget>()); }

  doc::TrackId track(const std::string& name, uint32_t rgb, doc::TrackKind kind = doc::TrackKind::Midi, doc::TrackId parent = {}) {
    doc::Track t = doc::makeTrack(ctx.store().ids().track(), kind, name);
    t.colour = doc::Colour{rgb};
    const doc::TrackId id = t.id;
    REQUIRE(ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), parent}).ok());
    VisualizerSource s;
    s.source = static_cast<uint32_t>(port.list.size());
    s.track = id;
    s.parent = parent;
    s.name = name;
    s.rgb = rgb;
    s.group = kind == doc::TrackKind::Group;
    s.isReturn = kind == doc::TrackKind::Return;
    port.list.push_back(s);
    return id;
  }
  // The song of the pictures: 24 bars with an arrangement, the last ones never printed; the Lead's print is older than
  // its last edit but for four bars.
  void song() {
    const doc::TrackId drums = track("Drums", 0xEF7B7B, doc::TrackKind::Group);
    track("Kick", 0xEF7B7B, doc::TrackKind::Midi, drums);
    track("Snare", 0xEF7B7B, doc::TrackKind::Midi, drums);
    track("Hats", 0xEF7B7B, doc::TrackKind::Midi, drums);
    track("Bass", 0x4BB416);
    track("Pad", 0x8499F0);
    track("Keys", 0x18ADC4);
    track("Lead", 0xE0B32A);
    const doc::TrackId vox = track("Vocals", 0xE86CC4, doc::TrackKind::Group);
    track("Vocal", 0xE86CC4, doc::TrackKind::Midi, vox);
    track("Double", 0xE86CC4, doc::TrackKind::Midi, vox);
    track("Texture", 0xC4C4C4);
    track("Reverb", 0x9A8F7A, doc::TrackKind::Return);
    struct Part {
      const char* name;
      std::vector<std::pair<int, int>> bars;
    };
    const Part parts[] = {{"Drums", {{4, 12}, {13, 20}}}, {"Kick", {{4, 12}, {13, 20}}}, {"Snare", {{4, 12}, {13, 20}}}, {"Hats", {{4, 12}, {13, 20}}}, {"Bass", {{4, 12}, {14, 20}}},
                          {"Pad", {{0, 20}}}, {"Keys", {{2, 14}}}, {"Lead", {{8, 16}}}, {"Vocals", {{8, 20}}}, {"Vocal", {{8, 20}}}, {"Double", {{12, 20}}}, {"Texture", {{0, 4}, {10, 16}}}, {"Reverb", {{2, 20}}}};
    for (const Part& p : parts) {
      VisualizerSource& s = *port.byName(p.name);
      double at = 0.0;
      for (const auto& [a, b] : p.bars) {
        if (a * kBeatsPerBar > at) vtest::print(port.store, s.source, 1, p.name, at, a * kBeatsPerBar, false);
        vtest::print(port.store, s.source, 1, p.name, a * kBeatsPerBar, b * kBeatsPerBar);
        at = b * kBeatsPerBar;
      }
      if (at < 20 * kBeatsPerBar) vtest::print(port.store, s.source, 1, p.name, at, 20 * kBeatsPerBar, false);
    }
    VisualizerSource& lead = *port.byName("Lead");
    lead.revision = 2;
    vtest::print(port.store, lead.source, 2, "Lead", 12 * kBeatsPerBar, 16 * kBeatsPerBar);
    doc::LoopRegion loop;
    loop.start = 8 * kBar, loop.end = 16 * kBar, loop.enabled = true;
    REQUIRE(ctx.store().dispatch(doc::SetLoop{loop}).ok());
    ctx.setStartMarker(8 * kBar);
  }
  // `n` tracks of the same few instruments in other registers.
  void many(int n) {
    static constexpr const char* kNames[8] = {"Kick", "Hats", "Bass", "Pad", "Keys", "Lead", "Vocal", "Snare"};
    static constexpr uint32_t kColours[8] = {0xEF7B7B, 0xF0A35E, 0x4BB416, 0x8499F0, 0x18ADC4, 0xE0B32A, 0xE86CC4, 0xC4C4C4};
    for (int i = 0; i < n; ++i) {
      track(std::string(kNames[i % 8]) + (i < 8 ? "" : " 2"), kColours[i % 8]);
      vtest::print(port.store, static_cast<uint32_t>(i), 1, kNames[i % 8], 0.0, 64.0, true, i < 8 ? 0 : 23, i < 8 ? 1.0f : 0.4f);
    }
  }
  VisualizerWindow& open(FloatingWindow::Geometry g = {}) {
    if (g.w > 0.0f) {
      ViewPrefs p = ctx.viewPrefs();
      p.visualizerX = g.x, p.visualizerY = g.y, p.visualizerW = g.w, p.visualizerH = g.h;
      p.visualizerStereo = stereo;
      ctx.setViewPrefs(p);
    }
    toggleVisualizer(*from, ctx);
    VisualizerWindow* w = findVisualizer(*from);
    REQUIRE(w != nullptr);
    d.tree().layoutNow();
    return *w;
  }
  void bars(VisualizerWindow& w, double a, double b) {
    const double wide = static_cast<double>(w.print().plotRect().w) / static_cast<double>(d.tree().scale());
    w.print().setTimeView(a * static_cast<double>(kBar), wide / ((b - a) * static_cast<double>(kBar)));
  }
  Image picture() {
    Image img;
    for (int i = 0; i < 4; ++i) {  // (what is spread over frames)
      auto r = d.render();
      REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
      img = std::move(*r);
    }
    return img;
  }
  void save(const std::string& name) { REQUIRE(writePng("visualizer_" + name + ".png", picture()).ok()); }
};

inline Vec2 centre(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }

}  // namespace pq::views::vtest
