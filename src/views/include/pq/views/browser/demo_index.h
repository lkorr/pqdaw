#pragma once

// T5.10: a browser index without a disk scan, for the view scenes, the goldens and the tests (view_scenes.cpp).

#include <cstdint>
#include <memory>
#include <string_view>

#include <vector>

#include "pq/document/model.h"
#include "pq/library/index.h"

namespace pq::views {

// T5.10: a browser index for scenes, goldens and tests (no disk scan): place 0 is a User Library rooted at
// `samplesDir` holding its real files beat.wav and vox.wav (tests/views/fixtures/audio/samples: probed, so the preview
// shows their waveforms) plus folders of listed-only files (Drums, Loops, Presets/Operator); place 1 a folder
// "Field Recordings". `extraFiles` > 0 adds that many listed-only samples in a "Generated" folder (the 200k-row tests).
std::shared_ptr<const library::Index> browserDemoIndex(std::string_view samplesDir, uint32_t extraFiles = 0);

// VP.7: a scanned-plugin catalog for scenes and tests (no plugin is loaded): pq_test_synth (an instrument, VST3 and
// CLAP; the CLAP takes a tuning expression), pq_test_fx (an effect, VST3 and CLAP) as the test plugins describe
// themselves (tests/plugins/pq_test_plugin_api.h: gain 1, latency 2, …), and Tape Echo (a VST3-only effect of another
// vendor).
std::vector<doc::PluginRef> demoPluginCatalog();

}  // namespace pq::views
