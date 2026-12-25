// PS.1: a module's preset list, its stepping and its save field: pq/views/browser/preset_menu.h.

#include "pq/views/browser/preset_menu.h"

#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <system_error>
#include <utility>

#include "pq/core/file_io.h"
#include "pq/document/devices.h"
#include "pq/document/module_presets.h"
#include "pq/document/modules.h"
#include "pq/document/note_devices.h"
#include "pq/document/panel.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/store.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/view_context.h"

namespace pq::views {

namespace {

// What the open list has put in place: a store gesture that holds one swap, from the project as the list found it.
struct Trying {
  ViewContext& ctx;
  doc::DeviceId device;
  std::string label;               // the device's name, for the status line
  std::vector<std::string> paths;  // by menu item ("" no preset)
  std::vector<std::string> names;
  bool steps = true;  // false: the arrows only move (a plugin's sound is its instance's, no undo of the project brings it back)
  ui::Menu* menu = nullptr;
  int32_t at = -1;    // the item in place, inside the gesture
  bool kept = false;
  std::string also;

  void putBack() {
    if (at >= 0) (void)ctx.store().cancelGesture();
    at = -1;
    also.clear();
  }
  void tryItem(int32_t i) {
    if (!steps || i < 0 || static_cast<size_t>(i) >= paths.size() || paths[static_cast<size_t>(i)].empty() || i == at) return;
    // (from what was there each time: a cable one preset has no place for is there again for the next)
    putBack();
    if (!ctx.store().beginGesture("Hot-Swap Preset")) return;
    if (Status s = hotSwapDevice(ctx, device, paths[static_cast<size_t>(i)], &also); !s) {
      (void)ctx.store().cancelGesture();
      also.clear();
      ctx.setStatus("Hot-Swap: " + s.error().message);
      return;
    }
    at = i;
    ctx.setStatus(label + " \xE2\x86\x90 " + names[static_cast<size_t>(i)] + ": Enter keeps it, Esc puts back what was there");
  }
  void closed() {
    if (at < 0) return;
    if (menu != nullptr && menu->chosen() == at) {
      (void)ctx.store().commitGesture();
      kept = true;
      at = -1;
    } else {
      putBack();
      ctx.setStatus(std::string());
    }
  }
  void choose(int32_t i) {
    const std::string& name = names[static_cast<size_t>(i)];
    if (!kept) {
      const doc::PresetState* now = ctx.library().preset(device);
      const bool factory = factoryPresetOf(paths[static_cast<size_t>(i)]) != nullptr || !catalogPatchOf(paths[static_cast<size_t>(i)]).empty();
      if (steps && now != nullptr && !now->modified && now->factory == factory && now->name == name) return;  // it is that already
      if (Status s = hotSwapDevice(ctx, device, paths[static_cast<size_t>(i)], &also); !s) return ctx.setStatus("Hot-Swap: " + s.error().message);
    }
    ctx.setStatus(label + " \xE2\x86\x90 " + name + (also.empty() ? std::string() : ". " + also));
  }
};

std::string stateText(const doc::PresetState& s) { return s.modified ? s.name + "*" : s.name; }

ui::MenuItem heading(std::string text) {
  ui::MenuItem m = ui::MenuItem::item(std::move(text));
  m.enabled = false;
  return m;
}

ui::MenuItem withInfo(ui::MenuItem m, const char* info) {
  m.info = info;
  return m;
}
constexpr const char* kSaveInfo = "Saves the settings to your User Library under a name (asks before replacing one).";
constexpr const char* kDefaultInfo = "Every new one starts with these settings.";
constexpr const char* kBrowserInfo = "Lists the presets in the browser: selecting one there swaps it in place.";

ui::IRect pointAnchor(ui::Widget& host, ui::Vec2 at) {
  return ui::OverlayLayer::anchorRect(host, {static_cast<int32_t>(std::lround(at.x)), static_cast<int32_t>(std::lround(at.y)), 0, 0});
}

}  // namespace

bool hasPresets(const ViewContext& ctx, doc::DeviceId device) {
  const doc::Device* d = ctx.findDevice(device).device;
  if (d == nullptr) return false;
  if (doc::isGroupDevice(*d)) return doc::findModule(d->module) != nullptr;
  return doc::isMetaDevice(*d) || doc::isPluginDevice(*d) || doc::isNoteDevice(*d);
}

std::string presetSlotText(ViewContext& ctx, doc::DeviceId device) {
  const doc::GroupMixIndex* index = ctx.groupMixes();
  const doc::Device* d = index != nullptr ? index->find(device).device : nullptr;
  if (d == nullptr || !doc::isGroupDevice(*d) || d->module.empty()) return {};
  const doc::PresetState* s = ctx.library().preset(device);
  return s != nullptr ? stateText(*s) : std::string("Presets");
}

ui::Menu* openPresetMenu(ViewContext& ctx, ui::Widget& host, ui::Vec2 at, doc::DeviceId device) {
  ui::OverlayLayer* layer = ui::OverlayLayer::of(host);
  if (layer == nullptr || !hasPresets(ctx, device)) return nullptr;
  const doc::Device* d = ctx.findDevice(device).device;
  const std::string item = presetItemOf(ctx, device), of = presetDeviceName(ctx, device);
  auto t = std::make_shared<Trying>(Trying{ctx, device, d->name.empty() ? of : d->name, {}, {}});
  t->steps = !doc::isPluginDevice(*d);
  std::optional<doc::PresetState> now;
  if (const doc::PresetState* s = ctx.library().preset(device)) now = *s;

  std::vector<ui::MenuItem> items;
  int32_t current = -1;
  const auto add = [&](ui::MenuItem m, std::string path = {}, std::string name = {}) {
    items.push_back(std::move(m));
    t->paths.push_back(std::move(path));
    t->names.push_back(std::move(name));
  };
  const auto preset = [&](const std::string& name, std::string path, std::string info, bool factory) {
    const auto i = static_cast<int32_t>(items.size());
    const bool is = now && now->name == name && now->factory == factory;
    ui::MenuItem m = ui::MenuItem::item(is && now->modified ? name + " (modified)" : name, [t, i] { t->choose(i); });
    m.checked = is;
    m.info = std::move(info);
    if (is) current = i;
    add(std::move(m), std::move(path), name);
  };
  // (a note device's default is its type's own: nothing here builds one)
  if (!doc::isNoteDevice(*d)) preset("Default", catalogItemPath(item), "A new " + of + "'s settings (your default preset's, when you saved one).", true);
  bool any = false;
  if (item.starts_with(doc::kModuleItemPrefix))
    for (const doc::FactoryPreset& f : doc::factoryPresets()) {
      if (std::string_view(item).substr(doc::kModuleItemPrefix.size()) != f.module) continue;
      if (!std::exchange(any, true)) add(ui::MenuItem::sep()), add(heading("Built-in"));
      preset(f.name, factoryPresetPath(f), f.description, true);
    }
  any = false;
  for (const Library::UserPreset& u : ctx.library().userPresets(item, of)) {
    if (!std::exchange(any, true)) add(ui::MenuItem::sep()), add(heading("Yours"));
    preset(u.name, u.path, "Your preset " + u.path, false);
  }
  add(ui::MenuItem::sep());
  ui::Widget* from = &host;  // (the canvas or the window the list was opened from: it outlives its popups)
  add(withInfo(ui::MenuItem::item("Save Preset\xE2\x80\xA6", [&ctx, from, at, device] { (void)openSavePreset(ctx, *from, at, device); }), kSaveInfo));
  if (hasDefaultPreset(ctx, device))
    add(withInfo(ui::MenuItem::item("Save as Default Preset", [&ctx, device] { (void)saveDefaultPreset(ctx, device); }), kDefaultInfo));
  add(withInfo(ui::MenuItem::item("Show in Browser", [&ctx, device] { (void)showPresetsInBrowser(ctx, device); }), kBrowserInfo));

  auto menu = std::make_unique<ui::Menu>(std::move(items), layer->uniqueName("preset-menu"));
  ui::Menu* m = menu.get();
  t->menu = m;
  m->setOnKeyStep([t](int32_t i) { t->tryItem(i); });
  ui::OverlayOptions o;
  o.anchor = pointAnchor(host, at);
  o.placement = ui::Placement::AtPoint;
  o.onClosed = [t] { t->closed(); };
  layer->open(std::move(menu), std::move(o));
  if (current >= 0) m->setHighlighted(current);
  return m;
}

std::vector<ui::MenuItem> presetMenuItems(ViewContext& ctx, ui::Widget& host, ui::Vec2 at, doc::DeviceId device) {
  std::vector<ui::MenuItem> out;
  if (!hasPresets(ctx, device)) return out;
  ui::Widget* from = &host;
  const doc::PresetState* s = ctx.library().preset(device);
  out.push_back(ui::MenuItem::item(s != nullptr ? "Presets (" + stateText(*s) + ")\xE2\x80\xA6" : std::string("Presets\xE2\x80\xA6"),
                                   [&ctx, from, at, device] { (void)openPresetMenu(ctx, *from, at, device); }));
  out.back().info = "The built-in presets and yours, swapped in place: Up / Down to hear them, Enter keeps one, Esc puts back what was there.";
  out.push_back(withInfo(ui::MenuItem::item("Save Preset\xE2\x80\xA6", [&ctx, from, at, device] { (void)openSavePreset(ctx, *from, at, device); }), kSaveInfo));
  if (hasDefaultPreset(ctx, device))
    out.push_back(withInfo(ui::MenuItem::item("Save as Default Preset", [&ctx, device] { (void)saveDefaultPreset(ctx, device); }), kDefaultInfo));
  out.push_back(withInfo(ui::MenuItem::item("Show Presets in Browser", [&ctx, device] { (void)showPresetsInBrowser(ctx, device); }), kBrowserInfo));
  return out;
}

ui::TextEdit* openSavePreset(ViewContext& ctx, ui::Widget& host, ui::Vec2 at, doc::DeviceId device) {
  ui::OverlayLayer* layer = ui::OverlayLayer::of(host);
  if (layer == nullptr || !hasPresets(ctx, device)) return nullptr;
  if (ctx.library().userLibrary().empty()) {
    ctx.setStatus("Save Preset: no User Library folder");
    return nullptr;
  }
  auto pop = std::make_unique<ui::Popover>(layer->uniqueName("save-preset"));
  ui::Popover* p = pop.get();
  pop->setSize(ui::Length::fixed(260), ui::Length::fixed(88));
  pop->setInfo("Save Preset", "Type a name and press Enter: the settings are saved to your User Library. A preset of yours with that name "
                              "is replaced only after a second Enter. Esc closes without saving.");
  ui::Label* title = &pop->add<ui::Label>("title", "Save preset as", ui::FontRoleId::Small, ui::TextTone::Secondary);
  title->setHeight(ui::Length::fixed(16));
  const doc::PresetState* s = ctx.library().preset(device);
  auto& edit = pop->add<ui::TextEdit>("name", s != nullptr ? s->name : presetDeviceName(ctx, device));
  edit.setHeight(ui::Length::fixed(20));
  auto& button = pop->add<ui::Button>("save", "Save");
  button.setHeight(ui::Length::fixed(20));
  ui::TextEdit* e = &edit;
  ui::Button* b = &button;
  auto asked = std::make_shared<std::string>();  // the file that may be replaced: the one the title said is there
  // (Enter and the button only: a field that loses the focus commits its text, and a click elsewhere must not save)
  const auto save = [&ctx, device, layer, p, e, b, title, asked] {
    const std::string name = e->text();
    if (name.find_first_not_of(' ') == std::string::npos) {
      ctx.setStatus("Save Preset: type a name");
      return;
    }
    const std::string path = presetSavePath(ctx, device, name);
    std::error_code ec;
    if (path.empty()) {
      ctx.setStatus("Save Preset: the device is gone");
    } else if (std::filesystem::exists(pathFromUtf8(path), ec) && *asked != path) {
      *asked = path;
      title->setText("\"" + name + "\" exists: Enter replaces it");
      b->setText("Replace");
      return;
    } else {
      std::string also;
      auto r = saveDevicePreset(ctx, device, false, &also, name);
      ctx.setStatus(r ? "Preset saved: " + *r + (also.empty() ? std::string() : ". " + also) : "Save Preset: " + r.error().message);
    }
    if (layer->isOpen(*p)) layer->close(*p);
  };
  edit.onEnter = save;
  button.onClick = save;
  edit.onChange = [title, b, asked](const std::string&) {
    if (asked->empty()) return;
    asked->clear();
    title->setText("Save preset as");
    b->setText("Save");
  };
  edit.onCancel = [layer, p] {
    if (layer->isOpen(*p)) layer->close(*p);
  };
  ui::OverlayOptions o;
  o.anchor = pointAnchor(host, at);
  o.placement = ui::Placement::AtPoint;
  layer->open(std::move(pop), std::move(o));
  if (ui::UiTree* tree = layer->tree()) {
    tree->layoutNow();
    tree->setFocus(e);
    e->buffer().selectAll();
  }
  return e;
}

bool saveDefaultPreset(ViewContext& ctx, doc::DeviceId device) {
  return savePresetWithStatus(ctx, device, true);
}

bool showPresetsInBrowser(ViewContext& ctx, doc::DeviceId device) {
  return hasPresets(ctx, device) && hotSwapPresets(ctx, device);
}

}  // namespace pq::views
