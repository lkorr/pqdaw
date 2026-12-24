#include "pq/views/shell/shell.h"
#include "pq/views/menu_help.h"

#include "pq/ui/theme.h"
#include "pq/views/macro/macro_mode.h"
#include "shell_widgets.h"

namespace pq::views {

using namespace pq::ui;
using shell::SlotHost;

namespace {

// MM.2: while MIDI Map mode is on or a MIDI Learn waits, the tree's key listener: Esc is theirs (ViewContext::
// cancelMidiMapping) ahead of the focused view (a canvas's Esc deselects); every other key goes on to the listener it
// stands in for (the computer keyboard or macro mode).
class MidiMapKeys final : public KeyListener {
public:
  explicit MidiMapKeys(ViewContext& ctx) : ctx_(ctx) {}
  KeyListener* next = nullptr;
  bool onTreeKey(const KeyEvent& e) override {
    if (e.down && e.key == key::kEscape && (e.mods & mod::kChordMask) == 0 && ctx_.cancelMidiMapping()) return true;
    return next != nullptr && next->onTreeKey(e);
  }

private:
  ViewContext& ctx_;
};

// T6.4, T8.1, MM.2: the tree's key listener — macro mode while it is on, else the computer keyboard; MidiMapKeys in
// front of that one while MIDI Map mode or a learn is on.
void syncKeyListener(UiTree& tree, ViewContext& ctx, MidiMapKeys& mapKeys) {
  KeyListener* base = ctx.macro().on() ? static_cast<KeyListener*>(&ctx.macro()) : &ctx.computerKeyboard();
  mapKeys.next = base;
  KeyListener* want = ctx.midiMapMode() || ctx.learningOnce() ? static_cast<KeyListener*>(&mapKeys) : base;
  if (tree.keyListener() != want) tree.setKeyListener(want);
}

// The window background: the dark gaps between the panels.
class Backdrop : public Widget {
public:
  Backdrop() = default;
  void paint(PaintContext& ctx) override {
    if (const Theme* th = ctx.res.theme) ctx.dl.addRectFilled(rect().toRect(), th->surface.background);
  }
};

}  // namespace

struct Shell::Impl {
  ViewContext::Subscription layoutSub;
  SlotHost* trackArea = nullptr;
  SlotHost* mixer = nullptr;
  SlotHost* patch = nullptr;  // T4.13
  SlotHost* browser = nullptr;
  SlotHost* tunings = nullptr;
  Widget* bottom = nullptr;
  shell::DetailView* detail = nullptr;
  shell::InfoView* info = nullptr;
  shell::StatusBar* status = nullptr;
  shell::ControlBar* controlBar = nullptr;
  Widget* cables = nullptr;
  std::unique_ptr<MidiMapKeys> mapKeys;  // MM.2
};

Shell::Shell(UiTree& tree, ViewContext& ctx) : tree_(tree), ctx_(ctx), impl_(std::make_unique<Impl>()) {}

Shell::~Shell() {
  if (tree_.keyListener() == &ctx_.computerKeyboard() || tree_.keyListener() == &ctx_.macro() ||
      tree_.keyListener() == impl_->mapKeys.get()) {  // T6.4, T8.1, MM.2
    ctx_.computerKeyboard().releaseAll();
    tree_.setKeyListener(nullptr);
  }
  tree_.removeObserver(&ctx_.macro());
  tree_.setNotice({});
}

Result<std::unique_ptr<Shell>> Shell::create(UiTree& tree, ViewContext& ctx, const ShellOptions& options) {
  std::unique_ptr<Shell> s(new Shell(tree, ctx));
  Impl& m = *s->impl_;
  tree.setMenuHelp(&menuHelp);  // SW.U3: the stock menu entries' hover help
  tree.setNotice([&ctx](std::string text) { ctx.setStatus(std::move(text)); });

  // T3.x-fix-look: the panels (browser, track area, info, detail) sit on the window colour with Live's gutters between
  // them (theme metric size.gutter, 6 px sampled from Live 12) instead of butting together; the splitter handles are the
  // gutters (transparent: the backdrop shows through).
  const PaintResources* res = tree.resources();
  const float gut = res && res->theme ? res->theme->size.gutter : 6.0f;
  const auto g = static_cast<int16_t>(gut);
  auto& root = tree.emplaceRoot<Backdrop>();
  auto& main = root.add<Widget>("main");
  main.setLayout(LayoutKind::Column);
  main.setGap(0);
  main.add<shell::MenuBar>(ctx);
  m.controlBar = &main.add<shell::ControlBar>(ctx);

  auto& panels = main.add<Widget>();  // unnamed (transparent in widget paths): the gutter around the panels
  panels.setLayout(LayoutKind::Column);
  panels.setPadding({g, g, g, 0});
  panels.setHeight(Length::flex(1));
  auto& body = panels.add<Splitter>("body", Splitter::Axis::Vertical, kDetailHeight, Splitter::Anchor::Second);
  body.setHeight(Length::flex(1));
  body.setLimits(80, kUnbounded, 80);
  body.setHandleThickness(g);
  auto& top = body.add<Widget>("top");
  top.setLayout(LayoutKind::Row);
  top.setGap(g);
  m.browser = &top.add<SlotHost>("browser", SlotHost::Fill::Panel, "Browser");
  m.browser->setWidth(Length::fixed(220));
  m.tunings = &top.add<SlotHost>("tunings", SlotHost::Fill::Panel, "Tunings");
  m.tunings->setWidth(Length::fixed(236));
  m.tunings->setClipChildren(true);
  m.trackArea = &top.add<SlotHost>("track-area", SlotHost::Fill::Lane);
  m.trackArea->setWidth(Length::flex(1));
  m.trackArea->setClipChildren(true);
  m.mixer = &m.trackArea->add<SlotHost>("mixer", SlotHost::Fill::Panel);
  m.mixer->setVisible(false);
  m.patch = &m.trackArea->add<SlotHost>("patch", SlotHost::Fill::Panel);  // T4.13: the project patch view
  m.patch->setVisible(false);

  auto& bottom = body.add<Splitter>("bottom", Splitter::Axis::Horizontal, 200.0f, Splitter::Anchor::First);
  bottom.setLimits(120, 480, 200);
  bottom.setHandleThickness(g);
  m.bottom = &bottom;
  m.info = &bottom.add<shell::InfoView>(ctx);
  m.detail = &bottom.add<shell::DetailView>(ctx);
  m.detail->setClipChildren(true);

  auto& below = main.add<Widget>();  // the gutter under the panels, above the status bar
  below.setHeight(Length::fixed(gut));
  below.setHittable(false);
  m.status = &main.add<shell::StatusBar>(ctx);
  // T4.7: the cable layer's host, over the panels and under the overlay; it lets the pointer through.
  m.cables = &root.add<Widget>("cables");
  m.cables->setHittable(false);
  s->overlay_ = &root.add<OverlayLayer>("overlay");

  Impl* impl = &m;
  auto applyLayout = [impl, &ctx] {
    impl->bottom->setVisible(ctx.detailVisible());
    impl->browser->setVisible(ctx.browserVisible());
    impl->tunings->setVisible(ctx.tuningsVisible());
  };
  applyLayout();
  tree.setReadoutRate(static_cast<double>(ctx.viewPrefs().readoutHz));  // OP.2
  m.mapKeys = std::make_unique<MidiMapKeys>(ctx);
  m.layoutSub = ctx.observe([applyLayout, &tree, &ctx, keys = m.mapKeys.get()](uint32_t what) {
    if (what & view_change::kLayout) applyLayout();
    if (what & view_change::kPrefs) tree.setReadoutRate(static_cast<double>(ctx.viewPrefs().readoutHz));  // OP.2: live
    // T8.1: macro mode takes the computer keyboard's place as the tree's key listener while it is on.
    if (what & (view_change::kMacro | view_change::kMidiMap)) syncKeyListener(tree, ctx, *keys);
  });

  if (options.installContent) installDefaultContent(*s);

  Status bound = options.keymap ? ctx.applyKeymap(*options.keymap) : ctx.applyDefaultKeymap();
  if (!bound) return std::move(bound).error();
  tree.setKeymap(&ctx.actions(), &ctx.keymap());
  syncKeyListener(tree, ctx, *m.mapKeys);  // T6.4, T8.1, MM.2
  tree.addObserver(&ctx.macro());  // T8.1: a click on empty space in the roll puts the macro cursor there
  m.info->attachTo(tree);
  m.status->attachTo(tree);  // FD.13: the info line
  tree.layoutNow();
  return s;
}

Widget& Shell::slot(ShellSlot s) const noexcept {
  switch (s) {
    case ShellSlot::TrackArea: return *impl_->trackArea;
    case ShellSlot::Mixer: return *impl_->mixer;
    case ShellSlot::ClipDetail: return impl_->detail->clip();
    case ShellSlot::DeviceDetail: return impl_->detail->device();
    case ShellSlot::Browser: return *impl_->browser;
    case ShellSlot::Tunings: return *impl_->tunings;
    case ShellSlot::Cables: return *impl_->cables;
    case ShellSlot::Patch: return *impl_->patch;
  }
  return *impl_->trackArea;
}

void Shell::cancelInteraction() {
  tree_.cancelInteraction();
  // Whatever still holds a document gesture open (a controller whose widget had no capture) is cancelled too: undo
  // must not stay disabled behind an abandoned drag.
  if (ctx_.store().inGesture()) (void)ctx_.store().cancelGesture();
}

const std::string& Shell::infoTitle() const noexcept { return impl_->info->title(); }
const std::string& Shell::cpuText() const noexcept { return impl_->controlBar->cpuText(); }
const std::string& Shell::infoBody() const noexcept { return impl_->info->body(); }
const std::string& Shell::positionText() const noexcept { return impl_->controlBar->positionText(); }

}  // namespace pq::views
