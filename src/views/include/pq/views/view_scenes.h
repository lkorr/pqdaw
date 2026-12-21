#pragma once

// Named view scenes for `pqdaw --screenshot <scene> <out.png> --project <dir>` and the views goldens (T3.7). A view
// scene is the real shell (pq/views/shell/shell.h) over a project, optionally set up further (a view zoomed, a clip
// opened): the same code the window runs, rendered headless. Later view tasks add their scenes to the table in
// view_scenes.cpp (one entry each).

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

#include "pq/core/result.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/ui_scale.h"
#include "pq/ui/widget.h"
#include "pq/views/note_preview.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
#include "pq/views/waveforms.h"

namespace pq::views {

bool isViewScene(std::string_view scene) noexcept;
// Logical size used when --size is not given (and by the goldens).
void viewSceneDefaultSize(std::string_view scene, uint32_t& width, uint32_t& height) noexcept;

// AP.8b (review L14): the note-device renderer the scenes that show note-device output use (the app's
// app::notePreviewSource: the real offline render); such a scene fails without one. Process-wide; set before
// building scenes (pqdaw --screenshot, the app's golden tests).
void setSceneNotePreviewSource(NotePreviewFn fn);
// SX.4: the clip renderer every scene's waveform cache gets (the app's app::sceneClipWaveSource: time-stretch clips drawn
// from their render, as in the app; none: from their source). Process-wide, as above.
void setSceneClipWaveSource(ClipWaveFn fn);

// T4.2: scenes over a patch file (`circuit`, `circuit-svf`, `circuit-svf-core`): the circuit viewer on that file.
bool isPatchScene(std::string_view scene) noexcept;

// Builds `scene` into `tree` over `ctx` (the project already loaded): the shell plus the scene's setup. The tree must
// have its viewport and resources. `patchFile`: the .pqp of a patch scene.
Result<std::unique_ptr<Shell>> buildViewScene(std::string_view scene, ui::UiTree& tree, ViewContext& ctx,
                                              std::string_view patchFile = {});

// Headless render: a fresh ViewContext (FakeTransport, stopped) with `projectDir` loaded (empty: a new default
// project), the scene built at width×height logical px and UI scale `scale`, painted once and read back. The status
// line is cleared after loading so goldens do not depend on its wording. For a patch scene `projectDir` is the .pqp
// file to show (no project is loaded).
// `devices` (T4.1, optional): the device library the scene's context uses (the device view's catalog).
// TH.1: `theme` (a pq/ui/theme.h preset id; empty: the default) is chosen through ViewPrefs::theme, as Preferences does:
// before the scene is built (themeFirst), or after it was built and painted once in the default theme (the user's
// path: a switch must reach everything already on screen).
struct SceneTheme {
  std::string_view id;
  bool themeFirst = false;
  ui::ThemeParts parts{};  // BR20.E: parts chosen over the preset
};
Result<ui::Image> renderViewScene(std::string_view scene, std::string_view projectDir, uint32_t width, uint32_t height,
                                  ui::UiScale scale = {}, const ui::GpuOptions& options = {},
                                  const doc::DeviceLibrary* devices = nullptr, SceneTheme theme = {});

}  // namespace pq::views
