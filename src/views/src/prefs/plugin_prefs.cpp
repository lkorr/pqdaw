// VP.7: Preferences → Plugins (pq/views/prefs/plugin_prefs.h; the window in audio_prefs.h).

#include <algorithm>
#include <cmath>
#include <functional>

#include "../common/paint.h"
#include "form.h"
#include "pq/ui/theme.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/views/prefs/plugin_prefs.h"

namespace pq::views {

using namespace pq::ui;
using namespace form;

namespace {

// One list of the tab: a sunken box of rows (a primary text, a secondary one after it, an optional action at the right:
// a "Retry" button or a check box), a click selects (and runs the action under the pointer), the wheel scrolls. Paints
// the visible rows only.
class PrefsRowList final : public Control {
public:
  static constexpr float kRow = 18.0f;
  enum class Action : uint8_t { None, Button, Check };
  struct Row {
    std::string text, sub;
    Action action = Action::None;
    bool checked = false;
    bool dim = false;  // not selectable (a standard folder)
  };
  PrefsRowList(std::string name, int32_t rows, std::string empty) : Control(std::move(name)), empty_(std::move(empty)) {
    setHeight(Length::fixed(kRow * static_cast<float>(rows) + 2.0f));
  }
  std::vector<Row> rows;
  std::string actionLabel = "Retry";
  int32_t selected = -1;
  int32_t scroll = 0;
  std::function<void()> onSelect;
  std::function<void(int32_t)> onAction;

  int32_t visibleRows() const noexcept {
    const float s = tree() ? tree()->scale() : 1.0f;
    return std::max(1, static_cast<int32_t>((static_cast<float>(rect().h) - 2.0f) / (kRow * s)));
  }
  IRect rowRect(int32_t i) const noexcept {
    const int32_t k = i - scroll;
    if (k < 0 || k >= visibleRows() || i >= static_cast<int32_t>(rows.size())) return {};
    const float s = tree() ? tree()->scale() : 1.0f;
    const auto h = static_cast<int32_t>(std::lround(kRow * s));
    return {rect().x + 1, rect().y + 1 + k * h, rect().w - 2, h};
  }
  IRect actionRect(int32_t i) const noexcept {
    const IRect r = rowRect(i);
    if (r.empty() || rows[static_cast<size_t>(i)].action == Action::None) return {};
    const float s = tree() ? tree()->scale() : 1.0f;
    const bool button = rows[static_cast<size_t>(i)].action == Action::Button;
    const auto w = static_cast<int32_t>(std::lround((button ? 48.0f : 12.0f) * s));
    const auto h = static_cast<int32_t>(std::lround((button ? 14.0f : 12.0f) * s));
    const auto right = r.right() - static_cast<int32_t>(std::lround((button ? 4.0f : 40.0f) * s));
    return {right - w, r.y + (r.h - h) / 2, w, h};
  }

  void paint(PaintContext& ctx) override {
    const Theme* th = ctx.res.theme;
    const ThemeFonts* f = ctx.res.uiFonts;
    if (!th) return;
    paint::box(ctx.dl, rect(), 0.0f, th->surface.sunken, th->surface.divider);
    if (!f) return;
    const int32_t pad = ctx.scale.px(6.0f);
    if (rows.empty()) {
      const auto h = ctx.scale.px(kRow);
      paint::text(ctx, f->small, {rect().x + 1, rect().y + 1, rect().w - 2, h}, empty_, th->text.disabled, TextAlign::Left, pad, pad);
      return;
    }
    for (int32_t i = scroll; i < static_cast<int32_t>(rows.size()); ++i) {
      const IRect r = rowRect(i);
      if (r.empty()) break;
      const Row& row = rows[static_cast<size_t>(i)];
      const bool sel = i == selected;
      if (sel) ctx.dl.addRectFilled(r.toRect(), th->selection.fill);
      const IRect a = actionRect(i);
      const int32_t textRight = a.w > 0 ? a.x - pad : r.right();
      const Rgba main = sel ? th->selection.text : row.dim ? th->text.secondary : th->text.primary;
      const int32_t mainW = ctx.res.text ? ctx.res.text->measure(f->small, row.text) : ctx.scale.px(6.5f * static_cast<float>(row.text.size()));
      paint::text(ctx, f->small, {r.x, r.y, textRight - r.x, r.h}, row.text, main, TextAlign::Left, pad, pad);
      if (!row.sub.empty()) {
        const int32_t x = r.x + pad + mainW + ctx.scale.px(10.0f);
        if (x < textRight)
          paint::text(ctx, f->small, {x, r.y, textRight - x, r.h}, row.sub, sel ? th->selection.text : th->text.secondary,
                      TextAlign::Left, 0, pad);
      }
      if (row.action == Action::Button) {
        paint::box(ctx.dl, a, ctx.scale.exact(2.0f), th->control.fill, th->control.border);
        paint::text(ctx, f->small, a, actionLabel, th->text.primary, TextAlign::Center, 0, 0);
      } else if (row.action == Action::Check) {
        paint::box(ctx.dl, a, ctx.scale.exact(2.0f), row.checked ? th->accent.activator : th->field.fill, th->field.border);
      }
    }
  }
  bool onPointer(const PointerEvent& e) override {
    if (e.type == PointerType::Wheel) {
      const int32_t maxScroll = std::max(0, static_cast<int32_t>(rows.size()) - visibleRows());
      scroll = std::clamp(scroll - static_cast<int32_t>(std::lround(e.wheel.y * 3.0f)), 0, maxScroll);
      markDirty();
      return true;
    }
    if (e.type != PointerType::Down) return e.type == PointerType::Up;
    for (int32_t i = scroll; i < static_cast<int32_t>(rows.size()); ++i) {
      const IRect r = rowRect(i);
      if (r.empty()) break;
      if (!r.contains(e.pos)) continue;
      if (const IRect a = actionRect(i); a.w > 0 && a.contains(e.pos) && e.button == PointerButton::Left) {
        if (onAction) onAction(i);
        return true;
      }
      selected = rows[static_cast<size_t>(i)].dim ? -1 : i;
      markDirty();
      if (onSelect) onSelect();
      return true;
    }
    selected = -1;
    markDirty();
    if (onSelect) onSelect();
    return true;
  }

private:
  std::string empty_;
};

PrefsRowList& list(Widget* w) { return *static_cast<PrefsRowList*>(w); }

}  // namespace

void PreferencesWindow::buildPluginsTab(Widget& body) {
  PluginScanPort& port = *ctx_->pluginScanPort();
  auto& page = body.add<Widget>("plugins");
  pluginsPage_ = &page;
  page.setLayout(LayoutKind::Column);
  page.setGap(5);
  page.setVisible(false);

  section(page, "folders-section", "Folders");
  {
    auto& l = page.add<PrefsRowList>("folders", 4, "");
    pluginFolders_ = &l;
    l.setInfo("Plugin Folders", "Where VST3 and CLAP plugins are looked for (each folder and everything below it). The "
                                "standard folders are always scanned; Rescan finds what a change brings.");
    l.onSelect = [this] { updatePlugins(true); };
  }
  {
    auto& r = page.add<Widget>("folder-buttons");
    r.setLayout(LayoutKind::Row);
    r.setHeight(Length::fixed(kRowHeight));
    r.setGap(8);
    pluginAdd_ = &r.add<Button>("add", "Add Folder\xE2\x80\xA6");
    pluginAdd_->setWidth(Length::fixed(104));
    pluginAdd_->setInfo("Add Folder", "Adds a folder to scan for plugins. Rescan to find the plugins in it.");
    pluginAdd_->onClick = [this] {
      if (FileDialogs* d = ctx_->fileDialogs())
        d->chooseFolder([c = ctx_](std::string folder) {
          if (folder.empty()) return;
          PluginScanPort* p = c->pluginScanPort();
          if (p == nullptr) return;
          PluginScanState s = p->state();
          for (const std::string& f : s.folders)
            if (f == folder) return;
          s.folders.push_back(std::move(folder));
          p->setFolders(std::move(s.folders));
        });
    };
    pluginRemove_ = &r.add<Button>("remove", "Remove");
    pluginRemove_->setWidth(Length::fixed(72));
    pluginRemove_->setInfo("Remove", "Stops scanning the selected folder (Rescan forgets its plugins; files stay on disk).");
    pluginRemove_->onClick = [this, &port] {
      const int32_t sel = list(pluginFolders_).selected - static_cast<int32_t>(pluginsShown_.defaultFolders.size());
      if (sel < 0 || static_cast<size_t>(sel) >= pluginsShown_.folders.size()) return;
      std::vector<std::string> f = pluginsShown_.folders;
      f.erase(f.begin() + sel);
      list(pluginFolders_).selected = -1;
      port.setFolders(std::move(f));
      updatePlugins(true);
    };
    pluginRescan_ = &r.add<Button>("rescan", "Rescan");
    pluginRescan_->setWidth(Length::fixed(72));
    pluginRescan_->setInfo("Rescan", "Scans the folders again in the background: new and changed plugin files are "
                                     "loaded one by one in a separate process (a plugin that crashes cannot take pqdaw "
                                     "down); unchanged ones come from the cache.");
    pluginRescan_->onClick = [this, &port] {
      port.rescan();
      updatePlugins(true);
    };
    pluginStatus_ = &r.add<Label>("status", "", FontRoleId::Small, TextTone::Secondary);
  }

  section(page, "failed-section", "Failed");
  {
    auto& l = page.add<PrefsRowList>("failed", 3, "No plugin file failed to load.");
    pluginFailed_ = &l;
    l.setInfo("Failed Plugins", "Plugin files that crashed, hung or refused to load while being scanned, with the "
                                "reason. Retry scans that file again (after an update of the plugin, say).");
    l.onAction = [this, &port](int32_t i) {
      if (i < 0 || static_cast<size_t>(i) >= pluginsShown_.failed.size()) return;
      port.retry(pluginsShown_.failed[static_cast<size_t>(i)].path);
      updatePlugins(true);
    };
  }

  {
    auto& w = page.add<Widget>("plugins-section");
    w.setLayout(LayoutKind::Column);
    w.setHeight(Length::fixed(21));
    w.setGap(0);
    auto& t = w.add<Widget>("titles");
    t.setLayout(LayoutKind::Row);
    t.setHeight(Length::fixed(20));
    t.add<Label>("title", "Plugins", FontRoleId::BodyStrong, TextTone::Primary);
    t.add<Label>("window", "Always in a Window", FontRoleId::Small, TextTone::Secondary, TextAlign::Right);
    w.add<Divider>();
  }
  {
    auto& l = page.add<PrefsRowList>("list", 7, "No plugins found yet: add a folder and Rescan.");
    pluginList_ = &l;
    l.setInfo("Plugins", "Every plugin the scan found. Always in a Window: its editor opens in a window of its own, "
                         "never inside its block in the circuit (for editors that do not draw there).");
    l.onAction = [this, &port](int32_t i) {
      if (i < 0 || static_cast<size_t>(i) >= pluginsShown_.plugins.size()) return;
      const PluginScanPlugin& p = pluginsShown_.plugins[static_cast<size_t>(i)];
      port.setWindowEditor(p.key, !p.windowEditor);
      updatePlugins(true);
    };
  }
  updatePlugins(true);
}

IRect PreferencesWindow::pluginListRow(const Widget& l, int32_t i) { return static_cast<const PrefsRowList&>(l).rowRect(i); }
IRect PreferencesWindow::pluginListAction(const Widget& l, int32_t i) { return static_cast<const PrefsRowList&>(l).actionRect(i); }

const std::string& PreferencesWindow::pluginScanText() const {
  static const std::string kNone;
  return pluginStatus_ ? pluginStatus_->text() : kNone;
}

void PreferencesWindow::updatePlugins(bool force) {
  if (!pluginsPage_ || !ctx_ || !ctx_->pluginScanPort()) return;
  PluginScanPort& port = *ctx_->pluginScanPort();
  const bool scanning = port.scanning();
  uint32_t done = 0, total = 0;
  port.progress(done, total);
  std::string status;
  if (scanning) status = total > 0 ? "Scanning " + std::to_string(done) + " / " + std::to_string(total) + "\xE2\x80\xA6" : "Scanning\xE2\x80\xA6";
  else status = std::to_string(pluginsShown_.plugins.size()) + (pluginsShown_.plugins.size() == 1 ? " plugin" : " plugins");
  const uint64_t rev = port.revision();
  if (force || rev != pluginsRev_ || scanning != pluginsScanning_) {
    pluginsRev_ = rev;
    pluginsScanning_ = scanning;
    pluginsShown_ = port.state();
    if (!scanning)
      status = std::to_string(pluginsShown_.plugins.size()) + (pluginsShown_.plugins.size() == 1 ? " plugin" : " plugins") +
               (pluginsShown_.failed.empty() ? std::string() : ", " + std::to_string(pluginsShown_.failed.size()) + " failed");
    PrefsRowList& folders = list(pluginFolders_);
    folders.rows.clear();
    for (const std::string& f : pluginsShown_.defaultFolders) folders.rows.push_back({f, "standard", PrefsRowList::Action::None, false, true});
    for (const std::string& f : pluginsShown_.folders) folders.rows.push_back({f, "", PrefsRowList::Action::None, false, false});
    if (folders.selected >= static_cast<int32_t>(folders.rows.size())) folders.selected = -1;
    folders.markDirty();
    PrefsRowList& failed = list(pluginFailed_);
    failed.rows.clear();
    for (const PluginScanFile& f : pluginsShown_.failed) {
      const size_t slash = f.path.find_last_of("\\/");
      failed.rows.push_back({slash == std::string::npos ? f.path : f.path.substr(slash + 1),
                             (f.timedOut ? "timed out" : "failed") + (f.reason.empty() ? std::string() : ": " + f.reason),
                             PrefsRowList::Action::Button, false, false});
    }
    failed.markDirty();
    PrefsRowList& plugins = list(pluginList_);
    plugins.rows.clear();
    for (const PluginScanPlugin& p : pluginsShown_.plugins)
      plugins.rows.push_back({p.name, (p.format == "clap" ? std::string("CLAP") : std::string("VST3")) +
                                          (p.vendor.empty() ? std::string() : " \xC2\xB7 " + p.vendor),
                              p.hasEditor ? PrefsRowList::Action::Check : PrefsRowList::Action::None, p.windowEditor, false});
    plugins.markDirty();
  } else if (!scanning) {
    status = pluginStatus_->text();  // unchanged
  }
  const int32_t userSel = list(pluginFolders_).selected - static_cast<int32_t>(pluginsShown_.defaultFolders.size());
  pluginRemove_->setEnabled(userSel >= 0);
  pluginRescan_->setEnabled(!scanning);
  if (pluginStatus_->text() != status) pluginStatus_->setText(status);
}

}  // namespace pq::views
