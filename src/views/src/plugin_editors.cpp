// VP.6: the plugin editors' Editor menu (pq/views/plugin_editors.h).

#include "pq/views/plugin_editors.h"

#include "pq/ui/overlay.h"
#include "pq/views/view_context.h"

namespace pq::views {

ui::MenuItem pluginEditorMenu(ViewContext& ctx, doc::DeviceId d) {
  PluginEditors* pe = ctx.pluginEditors();
  const doc::PluginEditorMode now = ctx.store().view().editorMode(d.value);
  std::vector<ui::MenuItem> items;
  const std::pair<const char*, doc::PluginEditorMode> modes[] = {
      {"Off", doc::PluginEditorMode::Off}, {"Window", doc::PluginEditorMode::Window}, {"In Node", doc::PluginEditorMode::Node}};
  const bool usable = pe != nullptr && pe->hasEditor(d);
  for (const auto& [label, m] : modes) {
    ui::MenuItem it = ui::MenuItem::item(label, [&ctx, d, m = m] {
      if (PluginEditors* e = ctx.pluginEditors()) e->setMode(d, m);
    });
    it.checked = now == m;
    it.enabled = usable;
    items.push_back(std::move(it));
  }
  items.push_back(ui::MenuItem::sep());
  const bool only = pe != nullptr && pe->windowOnly(d);
  ui::MenuItem w = ui::MenuItem::item("Always in a Window (this plugin)", [&ctx, d, only] {
    if (PluginEditors* e = ctx.pluginEditors()) e->setWindowOnly(d, !only);
  });
  w.checked = only;
  w.enabled = usable;
  items.push_back(std::move(w));
  return ui::MenuItem::sub("Editor", std::move(items));
}

doc::PluginEditorMode nextEditorMode(doc::PluginEditorMode m) noexcept {
  switch (m) {
    case doc::PluginEditorMode::Off: return doc::PluginEditorMode::Node;
    case doc::PluginEditorMode::Node: return doc::PluginEditorMode::Window;
    case doc::PluginEditorMode::Window: return doc::PluginEditorMode::Off;
  }
  return doc::PluginEditorMode::Off;
}

}  // namespace pq::views
