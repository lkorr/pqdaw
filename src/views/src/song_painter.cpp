// SS.2: a song's circuit drawn without a window: song_picture.h.

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include "pq/document/plugin_devices.h"
#include "pq/document/serialize.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/renderer.h"
#include "pq/ui/scene_textures.h"
#include "pq/ui/widget.h"
#include "pq/views/als_import.h"
#include "pq/views/fake_transport.h"
#include "pq/views/plugin_editors.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/song_picture.h"
#include "pq/views/view_context.h"

namespace pq::views {

namespace {
constexpr uint32_t kDrawn = 100;  // px: a half whose longer side is that or more is drawn

// The plugins' editors, none of which is there: each device's block is as large as its editor.
class Plates final : public PluginEditors {
public:
  Plates(ViewContext& ctx, const SongPainter::Plugins& plugins) : ctx_(ctx), plugins_(plugins) { ctx_.setPluginEditors(this); }
  ~Plates() override { ctx_.setPluginEditors(nullptr); }
  bool plateOnly() const override { return true; }
  bool hasEditor(doc::DeviceId d) override { return size(d).has_value(); }
  std::optional<ui::Vec2> nodeSize(doc::DeviceId d) override {
    if (ctx_.store().view().editorMode(d.value) != doc::PluginEditorMode::Node) return std::nullopt;
    const std::optional<ui::Vec2> s = size(d);
    const doc::Device* dev = ctx_.findDevice(d).device;
    return s && dev != nullptr && dev->editorW > 0.0f && dev->editorH > 0.0f ? ui::Vec2{dev->editorW, dev->editorH} : s;
  }
  void setMode(doc::DeviceId, doc::PluginEditorMode) override {}
  bool windowOnly(doc::DeviceId) override { return false; }
  void setWindowOnly(doc::DeviceId, bool) override {}
  void setLayoutListener(const void*, std::function<void()>) override {}
  std::optional<Picture> picture(doc::DeviceId, ui::TexturePool&) override { return std::nullopt; }
  void setShown(doc::DeviceId, bool) override {}
  void setPlacement(doc::DeviceId, ui::Rect) override {}
  void setFrameListener(doc::DeviceId, const void*, std::function<void()>) override {}
  bool framePending(doc::DeviceId) override { return false; }
  bool pointer(doc::DeviceId, const Pointer&) override { return false; }
  ui::Cursor cursor(doc::DeviceId) override { return ui::Cursor::Arrow; }
  bool key(doc::DeviceId, const ui::KeyEvent&) override { return false; }
  bool text(doc::DeviceId, std::string_view) override { return false; }
  void focus(doc::DeviceId, bool) override {}
  void zoomSettled(doc::DeviceId, float) override {}
  ui::Vec2 resize(doc::DeviceId, ui::Vec2 world, bool) override { return world; }
  bool canResize(doc::DeviceId) override { return false; }

private:
  std::optional<ui::Vec2> size(doc::DeviceId d) const {
    const doc::DeviceLoc at = ctx_.findDevice(d);
    return at.device != nullptr && at.track != nullptr && doc::isPluginDevice(*at.device) && plugins_.editor ? plugins_.editor(*at.track, *at.device) : std::nullopt;
  }
  ViewContext& ctx_;
  const SongPainter::Plugins& plugins_;
};
}  // namespace

struct SongPainter::Impl {
  const doc::DeviceLibrary* devices = nullptr;
  SongLook look;
  ui::UiScale scale;
  std::unique_ptr<ui::GpuContext> gpu;
  std::unique_ptr<ui::Renderer> renderer;
  std::unique_ptr<ui::OffscreenTarget> target;
  ui::SceneTextures textures;
  ui::PaintResources res;
  SongPainter::Plugins plugins;
  ViewContext::PluginRefs catalog;
};

SongPainter::SongPainter(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
SongPainter::~SongPainter() = default;

Result<std::unique_ptr<SongPainter>> SongPainter::create(const doc::DeviceLibrary* devices, const SongLook& look, ui::UiScale scale, const ui::GpuOptions& gpu) {
  auto m = std::make_unique<Impl>();
  m->devices = devices, m->look = look, m->scale = scale;
  auto g = ui::GpuContext::create(gpu);
  if (!g) return std::move(g).error();
  m->gpu = std::move(*g);
  auto r = ui::Renderer::create(*m->gpu, ui::OffscreenTarget::kFormat, 1);
  if (!r) return std::move(r).error();
  m->renderer = std::move(*r);
  auto t = ui::createSceneTextures(*m->renderer, scale);
  if (!t) return std::move(t).error();
  m->textures = std::move(*t);
  if (!look.theme.empty() || look.parts.custom()) {
    auto theme = ui::loadThemeChoice(look.theme, look.parts);
    if (!theme) return std::move(theme).error();
    if (Status s = ui::setSceneTheme(m->textures, std::make_shared<const ui::Theme>(std::move(*theme))); !s) return std::move(s).error();
  }
  m->res = ui::paintResources(m->textures);
  return std::unique_ptr<SongPainter>(new SongPainter(std::move(m)));
}

void SongPainter::setPlugins(Plugins p) { impl_->plugins = std::move(p), impl_->catalog.reset(); }

Result<SongPainter::Drawn> SongPainter::draw(const std::string& path, uint32_t width, uint32_t height) {
  Impl& m = *impl_;
  if (width < 16 || height < 16 || std::max(width, height) > SongPictureHead::kMostSide) return Error{ErrorCode::InvalidArgument, "a picture of no size", {}};
  // Read and never written: what had to be repaired is said to nobody, and nothing is kept beside the file (ViewContext::openProject would).
  const bool set = isAlsPath(path);
  std::optional<doc::LoadedProject> song;
  if (!set) {
    std::vector<std::string> repairs;
    Result<doc::LoadedProject> loaded = doc::loadProject(path, {.fileName = {}, .repairs = &repairs});
    if (!loaded) return std::move(loaded).error();
    song = std::move(*loaded);
  }

  FakeTransport transport;
  ViewContext ctx(transport);
  ctx.setDeviceLibrary(m.devices);
  ViewPrefs prefs = ctx.viewPrefs();
  prefs.theme = m.look.theme, prefs.themeParts = m.look.parts, prefs.islandOrder = m.look.order;
  prefs.circuitLayout = doc::CircuitLayout::Islands;
  prefs.circuitMode = CircuitMode::InPlace;
  ctx.setViewPrefs(prefs);
  if (set) {
    if (m.catalog == nullptr) m.catalog = std::make_shared<const std::vector<doc::PluginRef>>(m.plugins.catalog ? m.plugins.catalog() : std::vector<doc::PluginRef>());
    ctx.setPluginCatalog([&m] { return m.catalog; });
    if (auto imported = importAbletonSet(ctx, path, true); !imported) return std::move(imported).error();
    // As the app does with plugins that are new (EditorHost::Config::openAdded).
    doc::forEachDevice(*ctx.doc(), [&](const doc::Device& d, const doc::Track& t) {
      if (doc::isPluginDevice(d) && m.plugins.editor && m.plugins.editor(t, d)) ctx.store().view().pluginEditors[d.id.value].mode = doc::PluginEditorMode::Node;
    });
  } else {
    ctx.openProject(path, std::move(*song), {});
  }
  ctx.setStatus({});

  Plates plates(ctx, m.plugins);
  ui::UiTree tree;
  const auto over = static_cast<uint32_t>(m.scale.px(64.0f));  // (for what stands over the canvas: its path bar)
  tree.setViewport(width, height + over, m.scale);
  tree.setResources(&m.res);
  auto& view = tree.emplaceRoot<project_patch::ProjectPatchView>(ctx);
  view.setCircuitLayout(doc::CircuitLayout::Islands);
  view.setShown(true, false);
  tree.layoutNow();
  double now = 0.0;
  tree.update(now);
  // The canvas as large as asked for.
  if (const ui::IRect r = view.canvas().rect(); r.h != static_cast<int32_t>(height)) {
    tree.setViewport(width, static_cast<uint32_t>(std::max(16, static_cast<int32_t>(height + over) + static_cast<int32_t>(height) - r.h)), m.scale);
    tree.layoutNow();
    tree.update(now);
  }
  Drawn out;
  ui::Rect island, all;
  view.canvas().setBare(true);
  if (!view.framePicture(island, all, out.head.outline)) return Error{ErrorCode::InvalidArgument, "nothing to draw", {}};

  // What the window would show after its first frames: curves worked out over several, a view that settles.
  const uint32_t dw = tree.root()->rect().w > 0 ? static_cast<uint32_t>(tree.root()->rect().w) : width, dh = static_cast<uint32_t>(std::max(1, tree.root()->rect().h));
  ui::DrawList dl;
  const auto frame = [&] {
    dl.reset(dw, dh);
    m.textures.text->beginFrame();
    tree.paint(dl, m.res, now);
  };
  for (int i = 0; i < 256 && (i == 0 || tree.needsFrame() || tree.nextWakeTime() <= now + 1.0); ++i) {
    frame();
    now = std::max(now + 1.0 / 60.0, std::min(tree.nextWakeTime(), now + 1.0));
    tree.update(now);
  }
  if (!view.framePicture(island, all, out.head.outline)) return Error{ErrorCode::InvalidArgument, "nothing to draw", {}};
  if (m.target == nullptr || m.target->width() != dw || m.target->height() != dh) {
    m.target.reset();
    auto t = ui::OffscreenTarget::create(*m.gpu, dw, dh);
    if (!t) return std::move(t).error();
    m.target = std::move(*t);
  }

  // The island, and as much round it as belongs to it.
  const ui::IRect cv = view.canvas().rect();
  const auto low = [](float v, int32_t least) { return std::max(least, static_cast<int32_t>(std::floor(v))); };
  const auto high = [](float v, int32_t most) { return std::min(most, static_cast<int32_t>(std::ceil(v))); };
  const int32_t x0 = low(all.x0, cv.x), y0 = low(all.y0, cv.y), x1 = high(all.x1, std::min(cv.right(), static_cast<int32_t>(dw))),
                y1 = high(all.y1, std::min(cv.bottom(), static_cast<int32_t>(dh)));
  if (x1 <= x0 || y1 <= y0) return Error{ErrorCode::InvalidArgument, "nothing to draw", {}};
  const auto even = [](int32_t n) { return (static_cast<uint32_t>(n) + SongPictureHead::kEven - 1) / SongPictureHead::kEven * SongPictureHead::kEven; };
  const uint32_t w = even(x1 - x0), h = even(y1 - y0);
  // What is on the canvas from px x, y on; clear where it ends.
  const auto take = [&](int32_t x, int32_t y, uint32_t iw, uint32_t ih) -> Result<ui::Image> {
    frame();
    if (Status s = m.target->draw(*m.renderer, dl, ui::Rgba{0}); !s) return std::move(s).error();
    auto whole = m.target->read();
    if (!whole) return std::move(whole).error();
    ui::Image img;
    img.width = iw, img.height = ih;
    img.rgba.resize(size_t{4} * iw * ih);
    const uint32_t cols = std::min(iw, static_cast<uint32_t>(std::min(cv.right(), static_cast<int32_t>(whole->width)) - x)),
                   rows = std::min(ih, static_cast<uint32_t>(std::min(cv.bottom(), static_cast<int32_t>(whole->height)) - y));
    for (uint32_t r = 0; r < rows; ++r) std::copy_n(whole->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y) + r), size_t{4} * cols, img.pixel(0, r));
    return img;
  };
  auto large = take(x0, y0, w, h);
  if (!large) return std::move(large).error();
  out.sizes.push_back(std::move(*large));
  out.sizes.push_back(halved(out.sizes.front()));
  // The smaller ones: from the canvas's corner on, the picture's corner in it.
  const circuit::CircuitCanvas::View full = view.canvas().view();
  const graph::Point2 corner = view.canvas().toWorld({static_cast<float>(x0), static_cast<float>(y0)});
  for (uint32_t k = 1; std::max(w, h) >> (k + 1) >= kDrawn; ++k) {
    const circuit::CircuitCanvas::View to{corner.x, corner.y, full.zoom / static_cast<double>(1u << k)};
    view.canvas().setView(to);
    if (std::fabs(view.canvas().view().zoom / to.zoom - 1.0) > 1e-6) break;  // (the canvas goes no further out: halves of the last one do)
    auto twice = take(cv.x, cv.y, w >> k, h >> k);
    if (!twice) return std::move(twice).error();
    out.sizes.push_back(halved(*twice));
  }
  const auto W = static_cast<float>(w), H = static_cast<float>(h);
  out.head.island = {std::clamp(island.x0 - static_cast<float>(x0), 0.0f, W), std::clamp(island.y0 - static_cast<float>(y0), 0.0f, H),
                     std::clamp(island.x1 - static_cast<float>(x0), 0.0f, W), std::clamp(island.y1 - static_cast<float>(y0), 0.0f, H)};
  out.head.look = m.look.text();
  out.head.canvas = static_cast<float>(width) / static_cast<float>(height);
  return out;
}

}  // namespace pq::views
