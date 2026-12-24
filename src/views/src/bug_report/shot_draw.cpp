// SD.1: the drawing layer of the bug report (pq/views/bug_report/shot_draw.h).
#include "pq/views/bug_report/shot_draw.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <string>
#include <utility>

#include "../common/paint.h"
#include "pq/ui/renderer.h"
#include "pq/ui/theme.h"

namespace pq::views::bugreport {

using namespace pq::ui;

namespace {

constexpr float kEraserRadius = 8.0f;  // logical px
constexpr size_t kMaxUndo = 200;
struct ToolName {
  MarkTool tool;
  const char *id, *text, *tip;
  Key key;
};
constexpr ToolName kTools[] = {{MarkTool::Pen, "pen", "Pen", "Draw freely (P)", 'p'},
                               {MarkTool::Arrow, "arrow", "Arrow", "Arrow, the tip where you let go (A)", 'a'},
                               {MarkTool::Line, "line", "Line", "Straight line (L); Shift: at 45° steps", 'l'},
                               {MarkTool::Box, "box", "Box", "Box (B); Shift: a square", 'b'},
                               {MarkTool::Circle, "circle", "Circle", "Circle (C); Shift: a round one", 'c'},
                               {MarkTool::Eraser, "eraser", "Eraser", "Takes away the marks it touches (E)", 'e'}};

void drawMark(DrawList& dl, const Mark& m, Vec2 origin, float k) {
  const float r = std::max(0.5f, m.width * k * 0.5f);
  for (const auto& path : markPaths(m)) {
    Vec2 before{};
    for (size_t i = 0; i < path.size(); ++i) {
      const Vec2 p{origin.x + path[i].x * k, origin.y + path[i].y * k};
      if (i > 0) {
        const float dx = p.x - before.x, dy = p.y - before.y, len = std::hypot(dx, dy);
        if (len > 0.0f) {
          const float nx = -dy / len * r, ny = dx / len * r;
          const Vec2 quad[4] = {{before.x + nx, before.y + ny}, {p.x + nx, p.y + ny}, {p.x - nx, p.y - ny}, {before.x - nx, before.y - ny}};
          dl.addConvexPolyFilled(quad, m.color);
        }
      }
      dl.addCircleFilled(p, r, m.color);
      before = p;
    }
  }
}

}  // namespace

// ---- the bar ------------------------------------------------------------------------------------------------------

// The colours, then the widths.
class ShotDraw::Swatches final : public Control {
public:
  explicit Swatches(ShotDraw& d) : Control("style"), d_(d) {
    setCursor(Cursor::Pointer);
    setInfo("Colour and width", "The colour (1-8) and the width of what you draw next.");
  }
  static constexpr float kCell = 24.0f;
  static constexpr int kCount = static_cast<int>(std::size(kMarkColors) + std::size(kMarkWidths));
  IRect cell(int i) const {
    const IRect r = rect();
    const int32_t x0 = r.x + r.w * i / kCount, x1 = r.x + r.w * (i + 1) / kCount;
    return {x0, r.y, x1 - x0, r.h};
  }
  void paint(PaintContext& ctx) override {
    const Theme* th = ctx.res.theme;
    if (!th) return;
    const MarkStyle& s = d_.draft_.markStyle;
    for (int i = 0; i < kCount; ++i) {
      const IRect c = cell(i);
      const auto colors = static_cast<int>(std::size(kMarkColors));
      const Vec2 mid{static_cast<float>(c.x) + static_cast<float>(c.w) * 0.5f, static_cast<float>(c.y) + static_cast<float>(c.h) * 0.5f};
      const bool on = i < colors ? s.color == i : s.width == i - colors;
      if (on) paint::box(ctx.dl, c, ctx.scale.exact(3.0f), th->control.fill, th->accent.focus);
      if (i < colors) {
        ctx.dl.addCircleFilled(mid, ctx.scale.exact(8.0f), th->control.border);
        ctx.dl.addCircleFilled(mid, ctx.scale.exact(7.0f), kMarkColors[i].color);
      } else {
        ctx.dl.addCircleFilled(mid, ctx.scale.exact(kMarkWidths[i - colors]) * 0.5f + 0.5f, th->text.primary);
      }
    }
  }
  bool onPointer(const PointerEvent& e) override {
    if (e.type == PointerType::Down && e.button == PointerButton::Left) {
      for (int i = 0; i < kCount; ++i)
        if (cell(i).contains(e.pos)) {
          const auto colors = static_cast<int>(std::size(kMarkColors));
          if (i < colors) d_.setColor(static_cast<size_t>(i));
          else d_.setWidth(static_cast<size_t>(i - colors));
        }
    }
    return e.type != PointerType::Move && e.type != PointerType::Leave;
  }

private:
  ShotDraw& d_;
};

class ShotDraw::Bar final : public Widget {
public:
  explicit Bar(ShotDraw& d) : Widget("bar") {
    setLayout(LayoutKind::Custom);
    for (size_t i = 0; i < std::size(kTools); ++i) {
      const ToolName& t = kTools[i];
      tools[i] = &add<Toggle>(t.id, t.text);
      tools[i]->setInfo(t.text, t.tip);
      tools[i]->setTooltip(t.tip);
      tools[i]->onToggle = [&d, tool = t.tool](bool) { d.setTool(tool); };
    }
    swatches = &add<Swatches>(d);
    const auto button = [this](const char* id, const char* text, const char* tip, std::function<void()> run) {
      Button& b = add<Button>(id, text);
      b.setInfo(text, tip);
      b.setTooltip(tip);
      b.onClick = std::move(run);
      return &b;
    };
    undo = button("undo", "Undo", "Undo (Ctrl+Z)", [&d] { d.undo(); });
    redo = button("redo", "Redo", "Redo (Ctrl+Y)", [&d] { d.redo(); });
    clear = button("clear", "Clear", "Takes all marks off this shot", [&d] { d.clear(); });
    move = button("move", "Move bar", "Puts this bar at the other edge, to draw where it is now", [&d] { d.moveBar(); });
    done = button("done", "Done", "Back to the report (Esc)", [&d] { d.done_(); });
  }
  static constexpr float kToolW = 58.0f, kButtonW = 56.0f, kMoveW = 72.0f, kRow = 26.0f, kGap = 4.0f, kGroupGap = 14.0f, kPad = 8.0f;
  // The three groups in one row, or one below the other where the window is too narrow.
  static float toolsW() { return kToolW * static_cast<float>(std::size(kTools)) + kGap * static_cast<float>(std::size(kTools) - 1); }
  static float styleW() { return Swatches::kCell * static_cast<float>(Swatches::kCount); }
  static float actionsW() { return 4 * kButtonW + kMoveW + 4 * kGap; }
  static ISize size(const LayoutPass& pass, int32_t room) {
    const int32_t wide = pass.px(toolsW() + styleW() + actionsW() + 2 * kGroupGap + 2 * kPad);
    if (wide <= room) return {wide, pass.px(kRow + 2 * kPad)};
    return {std::min(room, pass.px(std::max({toolsW(), styleW(), actionsW()}) + 2 * kPad)), pass.px(3 * kRow + 2 * kGap + 2 * kPad)};
  }
  void arrange(LayoutPass& pass) override {
    const IRect r = rect();
    const int32_t pad = pass.px(kPad), row = pass.px(kRow), gap = pass.px(kGap);
    const bool one = r.h < 2 * row + 2 * pad;
    int32_t x = r.x + pad, y = r.y + pad;
    const auto next = [&] {
      if (one) x += pass.px(kGroupGap) - gap;
      else {
        x = r.x + pad;
        y += row + gap;
      }
    };
    const auto put = [&](Widget& w, float width) {
      const int32_t pw = pass.px(width);
      pass.place(w, {x, y, pw, row});
      x += pw + gap;
    };
    for (Toggle* t : tools) put(*t, kToolW);
    next();
    put(*swatches, styleW());
    next();
    put(*undo, kButtonW);
    put(*redo, kButtonW);
    put(*clear, kButtonW);
    put(*move, kMoveW);
    put(*done, kButtonW);
  }
  void paint(PaintContext& ctx) override {
    if (const Theme* th = ctx.res.theme) paint::box(ctx.dl, rect(), ctx.scale.exact(th->radius.panel), th->surface.panel, th->menu.border);
  }
  bool onPointer(const PointerEvent&) override { return true; }  // a press between the buttons draws nothing

  std::array<Toggle*, std::size(kTools)> tools{};
  Swatches* swatches = nullptr;
  Button *undo = nullptr, *redo = nullptr, *clear = nullptr, *move = nullptr, *done = nullptr;
};

// ---- the layer ----------------------------------------------------------------------------------------------------

ShotDraw::ShotDraw(Draft& draft, std::function<void()> done) : Control("draw"), draft_(draft), done_(std::move(done)) {
  setLayout(LayoutKind::Custom);
  setFocusable(true);
  setClipChildren(true);
  setCursor(Cursor::Crosshair);
  bar_ = &add<Bar>(*this);
  bar_->setCursor(Cursor::Arrow);
  setVisible(false);
}

ShotDraw::~ShotDraw() { freeTexture(); }

void ShotDraw::freeTexture() noexcept {
  if (pool_ && texture_ != 0) pool_->destroy(texture_);
  texture_ = 0;
  pool_.reset();
}

const Widget& ShotDraw::bar() const noexcept { return *bar_; }

Shot* ShotDraw::current() noexcept { return shot_ < draft_.shots.size() ? &draft_.shots[shot_] : nullptr; }

void ShotDraw::open(size_t shot) {
  shot_ = shot;
  undo_.clear();
  redo_.clear();
  freeTexture();
  setVisible(true);
  updateBar();
  invalidateArrange();
  if (tree()) tree()->setFocus(this);
  markDirty();
}

void ShotDraw::close() {
  endGesture(false);
  freeTexture();
  setVisible(false);
}

void ShotDraw::updateBar() {
  for (size_t i = 0; i < std::size(kTools); ++i) bar_->tools[i]->setOn(kTools[i].tool == tool());
  const Shot* s = current();
  bar_->undo->setEnabled(!undo_.empty());
  bar_->redo->setEnabled(!redo_.empty());
  bar_->clear->setEnabled(s != nullptr && !s->marks.empty());
  bar_->swatches->markDirty();
}

void ShotDraw::setTool(MarkTool t) {
  draft_.markStyle.tool = t;
  updateBar();
}
void ShotDraw::setColor(size_t index) {
  if (index < std::size(kMarkColors)) draft_.markStyle.color = static_cast<uint8_t>(index);
  if (tool() == MarkTool::Eraser) draft_.markStyle.tool = MarkTool::Pen;  // a colour is for drawing
  updateBar();
}
void ShotDraw::setWidth(size_t index) {
  if (index < std::size(kMarkWidths)) draft_.markStyle.width = static_cast<uint8_t>(index);
  updateBar();
}

void ShotDraw::remember() {
  if (undo_.size() >= kMaxUndo) undo_.erase(undo_.begin());
  undo_.push_back(current()->marks);
  redo_.clear();
}

void ShotDraw::undo() {
  Shot* s = current();
  if (s == nullptr || undo_.empty() || drawing_ || erasing_) return;
  redo_.push_back(std::exchange(s->marks, std::move(undo_.back())));
  undo_.pop_back();
  updateBar();
  markDirty();
}

void ShotDraw::redo() {
  Shot* s = current();
  if (s == nullptr || redo_.empty() || drawing_ || erasing_) return;
  undo_.push_back(std::exchange(s->marks, std::move(redo_.back())));
  redo_.pop_back();
  updateBar();
  markDirty();
}

void ShotDraw::clear() {
  Shot* s = current();
  if (s == nullptr || s->marks.empty() || drawing_ || erasing_) return;
  remember();
  s->marks.clear();
  updateBar();
  markDirty();
}

void ShotDraw::moveBar() {
  barBelow_ = !barBelow_;
  invalidateArrange();
  markDirty();
}

float ShotDraw::scale() const noexcept {
  if (shot_ >= draft_.shots.size()) return 1.0f;
  const Image& img = draft_.shots[shot_].image;
  if (img.width == 0 || img.height == 0 || rect().empty()) return 1.0f;
  return std::min({1.0f, static_cast<float>(rect().w) / static_cast<float>(img.width), static_cast<float>(rect().h) / static_cast<float>(img.height)});
}

IRect ShotDraw::pictureRect() const noexcept {
  if (shot_ >= draft_.shots.size()) return {};
  const Image& img = draft_.shots[shot_].image;
  const float k = scale();
  const auto w = static_cast<int32_t>(std::lround(static_cast<float>(img.width) * k)), h = static_cast<int32_t>(std::lround(static_cast<float>(img.height) * k));
  return {rect().x + (rect().w - w) / 2, rect().y + (rect().h - h) / 2, w, h};
}

Vec2 ShotDraw::toPicture(Vec2 p) const noexcept {
  if (shot_ >= draft_.shots.size()) return p;
  const Image& img = draft_.shots[shot_].image;
  const IRect r = pictureRect();
  const float k = scale();
  return {std::clamp((p.x - static_cast<float>(r.x)) / k, 0.0f, static_cast<float>(img.width)),
          std::clamp((p.y - static_cast<float>(r.y)) / k, 0.0f, static_cast<float>(img.height))};
}

void ShotDraw::arrange(LayoutPass& pass) {
  const IRect r = rect();
  const int32_t margin = pass.px(10.0f);
  const ISize s = Bar::size(pass, std::max(0, r.w - 2 * margin));
  pass.place(*bar_, {r.x + (r.w - s.w) / 2, barBelow_ ? r.bottom() - margin - s.h : r.y + margin, s.w, s.h});
}

void ShotDraw::paint(PaintContext& ctx) {
  ctx.dl.addRectFilled(rect().toRect(), rgba(0, 0, 0));
  const Shot* s = current();
  if (s == nullptr || s->image.width == 0) return;
  const IRect at = pictureRect();
  if (ctx.res.images != nullptr && (texture_ == 0 || pool_.get() != ctx.res.images)) {
    freeTexture();
    if (auto id = ctx.res.images->create(s->image.width, s->image.height, TextureFilter::Linear)) {
      texture_ = *id;
      pool_ = ctx.res.images->share();
      (void)pool_->update(texture_, {0, 0, s->image.width, s->image.height}, s->image.rgba);
    }
  }
  if (texture_ != 0) ctx.dl.addImage(texture_, at.toRect(), {0, 0}, {1, 1});
  const Vec2 origin{static_cast<float>(at.x), static_cast<float>(at.y)};
  const float k = scale();
  ctx.dl.pushClip(at.toRect());
  for (const Mark& m : s->marks) drawMark(ctx.dl, m, origin, k);
  if (drawing_) drawMark(ctx.dl, *drawing_, origin, k);
  ctx.dl.popClip();
}

void ShotDraw::erase(Vec2 at) {
  std::vector<Mark>& marks = current()->marks;
  const float r = (tree() ? tree()->uiScale().exact(kEraserRadius) : kEraserRadius) / scale();
  const auto touched = [&](const Mark& m) { return markTouched(m, at, r); };
  if (std::none_of(marks.begin(), marks.end(), touched)) return;
  if (!erased_) remember();
  erased_ = true;
  std::erase_if(marks, touched);
  updateBar();
  markDirty();
}

void ShotDraw::endGesture(bool keep) {
  if (drawing_) {
    Mark m = std::move(*drawing_);
    drawing_.reset();
    const float k = scale();
    // A shape needs a drag; a click with the pen is a dot.
    const bool drawn = m.tool == MarkTool::Pen || std::hypot(m.pts.back().x - m.pts.front().x, m.pts.back().y - m.pts.front().y) * k >= 3.0f;
    if (Shot* s = current(); keep && drawn && s != nullptr) {
      remember();
      s->marks.push_back(std::move(m));
    }
    updateBar();
    markDirty();
  }
  erasing_ = erased_ = false;
  bar_->setVisible(true);
}

bool ShotDraw::onPointer(const PointerEvent& e) {
  if (current() == nullptr) return true;
  const Vec2 p = toPicture(e.pos);
  if (e.type == PointerType::Down) {
    if (e.button != PointerButton::Left || drawing_ || erasing_) return true;
    if (tool() == MarkTool::Eraser) {
      erasing_ = true;
      erase(p);
      return true;
    }
    const MarkStyle& st = draft_.markStyle;
    const float width = tree() ? tree()->uiScale().exact(kMarkWidths[st.width]) : kMarkWidths[st.width];
    drawing_ = Mark{st.tool, kMarkColors[st.color].color, width / scale(), {p}};
    if (st.tool != MarkTool::Pen) drawing_->pts.push_back(p);
    markDirty();
    return true;
  }
  if (e.type == PointerType::Move && (drawing_ || erasing_)) {
    if (bar_->visible() && bar_->rect().contains(e.pos)) bar_->setVisible(false);
    if (erasing_) {
      erase(p);
      return true;
    }
    std::vector<Vec2>& pts = drawing_->pts;
    if (drawing_->tool == MarkTool::Pen) {
      if (std::hypot(p.x - pts.back().x, p.y - pts.back().y) * scale() < 1.5f) return true;
      pts.push_back(p);
    } else {
      pts.back() = (e.mods & mod::kShift) != 0 ? constrained(drawing_->tool, pts.front(), p) : p;
    }
    markDirty();
    return true;
  }
  if (e.type == PointerType::Up && e.button == PointerButton::Left) endGesture(true);
  return e.type != PointerType::Leave;
}

void ShotDraw::onCaptureLost() { endGesture(true); }

void ShotDraw::onInteractionCancelled() { endGesture(false); }

bool ShotDraw::onKey(const KeyEvent& e) {
  if (!e.down) return true;
  const Mods m = e.mods & mod::kChordMask;
  if (e.key == key::kEscape && (drawing_ || erasing_)) {  // the line in hand goes, the layer stays
    endGesture(false);
    return true;
  }
  if ((e.key == key::kEscape || e.key == key::kReturn) && m == mod::kNone) {
    if (!drawing_ && !erasing_) done_();
    return true;
  }
  if (e.key == 'z' && m == mod::kCtrl) undo();
  if ((e.key == 'y' && m == mod::kCtrl) || (e.key == 'z' && m == (mod::kCtrl | mod::kShift))) redo();
  if (m == mod::kNone && !drawing_ && !erasing_) {
    for (const ToolName& t : kTools)
      if (e.key == t.key) setTool(t.tool);
    if (e.key >= '1' && e.key < '1' + static_cast<Key>(std::size(kMarkColors))) setColor(static_cast<size_t>(e.key - '1'));
  }
  return true;  // nothing reaches the report or the DAW behind
}

}  // namespace pq::views::bugreport
