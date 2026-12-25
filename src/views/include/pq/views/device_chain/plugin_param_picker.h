#pragma once

// VP.7 (docs/plans/VP.md VP.7): the "+" picker of a plugin device — the title-bar button of its frame in the Device view
// opens it. SV.1b: and the circuit, from the block's menu (Parameters…), where a checked param is one of the block's
// PARAMETER STRIP (PluginParamList::Strip: SetPluginParamConfigured, what Configure and a gesture in the plugin's window
// do) — the way to a param by its name, and the only one for a plugin without a window. The text below is the Device
// view's list (Exposed); the two differ in what a check mark means and in nothing else.
// A popover listing the plugin's params (its description's order; hidden and read-only ones left out) with a
// search field (case-folded subsequence, as the browser's search scores names); a click on a row exposes the param
// (SetDeviceParam at its default value: it becomes a knob of the device's panel and a param of the lowered patch, one
// undo step) or un-exposes it (its value removed; a param that is automated, wired or mapped stays exposed and the
// status line says so). At most doc::kMaxExposedPluginParams are exposed.
//
//   ┌ Expose Parameters · pq_test_synth ┐
//   │ [ Search                        ] │
//   │ ☑ gain                            │
//   │ ☐ latency                         │
//   │ 1 of 2 exposed                    │
//   └───────────────────────────────────┘
//
// Cost: the shown rows are an index array rebuilt per keystroke / toggle; a paint draws the visible rows only. UI thread.

#include <cstdint>
#include <string>
#include <vector>

#include "pq/document/model.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/views/view_context.h"

namespace pq::views {

enum class PluginParamList : uint8_t {
  Exposed,  // doc::exposedPluginParams
  Strip,    // doc::pluginStripParams
};

class PluginParamPicker : public ui::Popover {
public:
  static constexpr float kWidth = 280.0f, kHeight = 340.0f, kRow = 18.0f;  // logical px
  PluginParamPicker(ViewContext& ctx, doc::DeviceId device, PluginParamList list = PluginParamList::Exposed);

  doc::DeviceId device() const noexcept { return device_; }
  PluginParamList list() const noexcept { return of_; }
  ui::TextEdit& search() const noexcept { return *search_; }
  void setQuery(std::string q);  // as typing in the field
  // The rows shown now (param ids, the plugin's order).
  const std::vector<uint32_t>& shown() const noexcept { return shown_; }
  bool exposed(uint32_t id) const noexcept;  // it is in the list (its check mark)
  // Exposes / un-exposes param `id` (a click on its row). False: refused (the status line says why).
  bool toggle(uint32_t id);
  // Device-px rect of shown row i (empty when scrolled out).
  ui::IRect rowRect(size_t i) const noexcept;
  const std::string& footerText() const noexcept;


private:
  friend class PickerList;
  void refresh();  // the exposed set and the shown rows again
  ViewContext& ctx_;
  doc::DeviceId device_;
  PluginParamList of_;
  ui::TextEdit* search_ = nullptr;
  ui::Widget* list_ = nullptr;
  ui::Label* footer_ = nullptr;
  std::string query_;
  std::vector<uint32_t> shown_, exposed_;
  doc::Snapshot seen_;  // the document refresh() read (another edit: read again)
};

// Opens the picker for plugin device `device` under `anchor` (device px) in `from`'s overlay layer. Null: no layer, or
// not a plugin device.
PluginParamPicker* openPluginParamPicker(ui::Widget& from, ui::IRect anchor, ViewContext& ctx, doc::DeviceId device,
                                         PluginParamList list = PluginParamList::Exposed);

}  // namespace pq::views
