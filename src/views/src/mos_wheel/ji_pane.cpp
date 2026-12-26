// TW.2b: the just intonation pane. See ji_pane.h.

#include "ji_pane.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <span>
#include <string_view>

#include "../common/paint.h"
#include "circle_paint.h"
#include "pq/tuning/scala.h"
#include "pq/ui/lines.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "tuning_ring.h"

namespace pq::views {

using namespace pq::ui;
namespace tu = pq::tuning;

namespace {

// Logical px.
constexpr float kRowH = 20.0f;
constexpr float kTreeTop = 14.0f, kTreeFoot = 40.0f;  // under the tree: the denominator, then what the dots mean
constexpr float kLegendY = 10.0f;                     // from the bottom
constexpr float kTreeSide = 48.0f;                    // beside the outermost overtones: their numbers
constexpr float kLeafR = 3.5f, kPickedR = 5.0f, kLeafHitR = 10.0f;
constexpr float kLeafLabelH = 12.0f, kLeafLabelGap = 9.0f;
constexpr float kListRowH = 17.0f, kListWide = 164.0f, kListNarrow = 130.0f;

constexpr int32_t kPrimeDenominators[] = {5, 7, 11, 13, 17, 19, 23, 29, 31};
constexpr int32_t kPrimeLimits[] = {0, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31};  // of the chooser; 0: any
constexpr int32_t kFifthsReach = 39;                                         // to either side of 1/1 (JiFifths)

bool overlaps(const Rect& a, const Rect& b) noexcept { return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1; }
bool empty(const Rect& r) noexcept { return !(r.x1 > r.x0); }

// The scale as the pane's line writes it, 1/1 first and the equave left out; nullopt: a pitch of it is no ratio, or its equave
// is not above 1/1.
std::optional<tu::JiRatios> ratiosOf(const tu::ScalaScale& s) {
  if (s.pitches.empty() || s.pitches.size() > tu::kMaxJiRatios) return std::nullopt;
  for (const tu::ScalaPitch& p : s.pitches)
    if (p.kind != tu::ScalaPitch::Kind::Ratio) return std::nullopt;
  if (!(s.pitches.back().ratio > tu::Rational{1})) return std::nullopt;
  tu::JiRatios r;
  r.equave = s.pitches.back().ratio;
  r.text = "1/1";
  for (size_t i = 0; i + 1 < s.pitches.size(); ++i) r.text += " " + ratioText(s.pitches[i].ratio);
  return r;
}

}  // namespace

std::string equalDistanceText(const tu::JiPrimodal& p) {
  if (p.notes == tu::JiPrimodal::kAllNotes) return {};
  double farthest = 0.0;
  for (const tu::JiLeaf& l : tu::primodalLeaves(p))
    if (l.rung >= 0) farthest = std::max(farthest, std::fabs(l.cents - l.rung * 1200.0 / p.notes));
  char buf[64];
  std::snprintf(buf, sizeof buf, "at most %.0f \xC2\xA2 from equal", farthest);
  return buf;
}

// --- the notes -----------------------------------------------------------------------------------------------------

JiField::JiField(std::string name) : Widget(std::move(name)) { setClipChildren(true); }

void JiField::changed() {
  placed_ = false;
  const bool told = hoverTold_ >= 0;
  hoverTold_ = -1;
  hover_ = -1;  // (another note is there now: the next move of the pointer finds it)
  highlight_ = -1;
  pending_ = 0;
  infoChanged();
  markDirty();
  if (told && onHover) onHover(-1);
}

void JiField::showText(std::string text) {
  if (shows_ == Shows::Text && text == text_) return;
  shows_ = Shows::Text;
  text_ = std::move(text);
  items_.clear();
  changed();
}

void JiField::showTree(const tu::JiPrimodal& p) {
  if (shows_ == Shows::Tree && p == primodal_) return;
  shows_ = Shows::Tree;
  primodal_ = p;
  items_.clear();
  int32_t degree = 0;
  for (const tu::JiLeaf& l : tu::primodalLeaves(p)) {
    Item i;
    i.cents = l.cents;
    i.degree = l.picked ? degree++ : -1;  // (ascending, each overtone once: the scale's own order)
    i.h = l.h;
    i.prime = l.prime;
    i.pinned = l.pinned;
    i.allowed = l.picked || p.primeLimit == 0 || l.prime <= p.primeLimit;
    i.label = std::to_string(l.h);
    items_.push_back(std::move(i));
  }
  changed();
}

void JiField::showList(const tu::ScalaScale& scale) {
  if (shows_ == Shows::List && scale == scale_) return;
  shows_ = Shows::List;
  scale_ = scale;
  items_.clear();
  items_.reserve(std::max<size_t>(1, scale.pitches.size()));
  for (size_t d = 0; d < std::max<size_t>(1, scale.pitches.size()); ++d) {
    Item i;
    i.degree = static_cast<int32_t>(d);
    std::optional<tu::Rational> ratio = tu::Rational{1};
    if (d > 0) {
      const tu::ScalaPitch& p = scale.pitches[d - 1];
      i.cents = p.cents;
      ratio = p.kind == tu::ScalaPitch::Kind::Ratio ? std::optional<tu::Rational>(p.ratio) : std::nullopt;
    }
    i.size = centsText(i.cents);
    if (ratio) {
      i.label = shortRatio(*ratio);
      i.ratio = ratioText(*ratio);
      i.name = justIntervalName(*ratio);
    }
    items_.push_back(std::move(i));
  }
  changed();
}

int32_t JiField::itemOfOvertone(int32_t h) const noexcept {
  for (size_t i = 0; i < items_.size(); ++i)
    if (items_[i].h == h && shows_ == Shows::Tree) return static_cast<int32_t>(i);
  return -1;
}

bool JiField::lit(int32_t item) const noexcept {
  const Item& i = items_[static_cast<size_t>(item)];
  return item == hover_ || (i.degree >= 0 && i.degree == highlight_);
}

// Overtones by pitch from the bottom to the top (the octave), alternately left and right, the farther out the larger their
// largest prime (the banyan of the user's lattice project). The numbers of the notes in the scale are placed first; one that
// would touch another or a dot goes to the dot's other side, or is left out (pointing at the dot shows it).
void JiField::placeLeaves() const {
  const PaintResources* res = tree() != nullptr ? tree()->resources() : nullptr;
  const bool text = res != nullptr && res->text != nullptr && res->uiFonts != nullptr;
  const FontId font = text ? res->uiFonts->small : kNoFont;
  if (placed_ && placedFor_ == rect() && placedFont_ == font) return;
  placed_ = true;
  placedFor_ = rect();
  placedFont_ = font;
  leaves_.assign(items_.size(), Leaf{});
  const UiScale s(tree() != nullptr ? tree()->scale() : 1.0f);
  const IRect r = rect();
  const float cx = static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w);
  const float y0 = static_cast<float>(r.bottom()) - s.exact(kTreeFoot);
  const float tall = std::max(1.0f, y0 - static_cast<float>(r.y) - s.exact(kTreeTop));
  const float reach = std::max(1.0f, 0.5f * static_cast<float>(r.w) - s.exact(kTreeSide));
  std::vector<int32_t> primes;
  for (const Item& i : items_)
    if (i.prime > 1) primes.push_back(i.prime);
  std::sort(primes.begin(), primes.end());
  primes.erase(std::unique(primes.begin(), primes.end()), primes.end());
  for (size_t i = 0; i < items_.size(); ++i) {
    const Item& it = items_[i];
    Leaf& l = leaves_[i];
    l.right = i % 2 == 1;
    l.dot = {cx, y0 - static_cast<float>(it.cents / 1200.0) * tall};
    if (i == 0) continue;  // the denominator itself stands on the trunk
    const auto rank = static_cast<float>(std::lower_bound(primes.begin(), primes.end(), it.prime) - primes.begin() + 1);
    const float x = rank / static_cast<float>(std::max<size_t>(1, primes.size())) * reach;
    l.dot.x = cx + (l.right ? x : -x);
  }
  const float pr = s.exact(kPickedR + 1.0f), lh = s.exact(kLeafLabelH), gap = s.exact(kLeafLabelGap);
  const auto fits = [&](size_t self, const Rect& box) {
    if (box.x0 < static_cast<float>(r.x) || box.x1 > static_cast<float>(r.right())) return false;
    for (size_t k = 0; k < leaves_.size(); ++k) {
      const Leaf& o = leaves_[k];
      if (k == self) continue;
      if (!empty(o.label) && overlaps(box, o.label)) return false;
      if (overlaps(box, Rect{o.dot.x - pr, o.dot.y - pr, o.dot.x + pr, o.dot.y + pr})) return false;
    }
    return true;
  };
  for (const bool picked : {true, false})
    for (size_t i = 1; i < items_.size(); ++i) {
      if ((items_[i].degree >= 0) != picked) continue;
      Leaf& l = leaves_[i];
      const float w = text ? static_cast<float>(res->text->measure(font, items_[i].label)) : s.exact(7.0f) * static_cast<float>(items_[i].label.size());
      for (const bool right : {l.right, !l.right}) {
        const float x0 = right ? l.dot.x + gap : l.dot.x - gap - w;
        const Rect box{x0, l.dot.y - 0.5f * lh, x0 + w, l.dot.y + 0.5f * lh};
        if (!fits(i, box)) continue;
        l.label = box;
        break;
      }
    }
}

JiField::ListLayout JiField::listLayout() const {
  const UiScale s(tree() != nullptr ? tree()->scale() : 1.0f);
  const IRect r = rect();
  const auto n = static_cast<int32_t>(items_.size());
  ListLayout l;
  l.rowH = std::max(1, s.px(kListRowH));
  l.rows = std::max(1, r.h / l.rowH);
  const int32_t needed = std::max(1, (n + l.rows - 1) / l.rows);
  const int32_t wide = std::max(1, r.w / std::max(1, s.px(kListWide)));
  l.columns = needed <= wide ? needed : std::min(needed, std::max(1, r.w / std::max(1, s.px(kListNarrow))));
  l.columnW = r.w / l.columns;
  l.shown = std::min(n, l.rows * l.columns);
  if (l.shown < n) l.shown = std::max(0, l.shown - 1);
  return l;
}

Vec2 JiField::dotPos(int32_t item) const {
  if (shows_ != Shows::Tree || item < 0 || static_cast<size_t>(item) >= items_.size()) return {};
  placeLeaves();
  return leaves_[static_cast<size_t>(item)].dot;
}

IRect JiField::rowRect(int32_t item) const {
  if (shows_ != Shows::List || item < 0) return {};
  const ListLayout l = listLayout();
  if (item >= l.shown) return {};
  return {rect().x + item / l.rows * l.columnW, rect().y + item % l.rows * l.rowH, l.columnW, l.rowH};
}

std::vector<Rect> JiField::labelRects() const {
  std::vector<Rect> out;
  if (shows_ != Shows::Tree) return out;
  placeLeaves();
  for (const Leaf& l : leaves_)
    if (!empty(l.label)) out.push_back(l.label);
  return out;
}

int32_t JiField::itemAt(Vec2 p) const {
  if (!rect().contains(p)) return -1;
  if (shows_ == Shows::List) {
    const ListLayout l = listLayout();
    const int32_t column = (static_cast<int32_t>(p.x) - rect().x) / std::max(1, l.columnW), line = (static_cast<int32_t>(p.y) - rect().y) / l.rowH;
    const int32_t i = column * l.rows + line;
    return column < l.columns && line < l.rows && i < l.shown ? i : -1;
  }
  if (shows_ != Shows::Tree) return -1;
  placeLeaves();
  const float reach = UiScale(tree() != nullptr ? tree()->scale() : 1.0f).exact(kLeafHitR);
  float best = reach * reach;
  int32_t found = -1;
  for (size_t i = 0; i < leaves_.size(); ++i) {
    const float dx = p.x - leaves_[i].dot.x, dy = p.y - leaves_[i].dot.y;
    if (const float d = dx * dx + dy * dy; d < best) {
      best = d;
      found = static_cast<int32_t>(i);
    }
  }
  if (found >= 0) return found;
  for (size_t i = 0; i < leaves_.size(); ++i)
    if (const Rect& b = leaves_[i].label; !empty(b) && p.x >= b.x0 && p.x < b.x1 && p.y >= b.y0 && p.y < b.y1) return static_cast<int32_t>(i);
  return -1;
}

// --- the notes: painting -------------------------------------------------------------------------------------------

void JiField::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  const IRect clip = intersect(rect(), ctx.clip);
  if (clip.empty()) return;
  ++paints_;
  ctx.dl.pushClip(clip.toRect());
  ctx.dl.addRectFilled(clip.toRect(), th->mosCircle.background);
  switch (shows_) {
    case Shows::Tree: paintTree(ctx); break;
    case Shows::List: paintList(ctx); break;
    case Shows::Text:
      if (ctx.res.uiFonts != nullptr) (void)paint::text(ctx, ctx.res.uiFonts->small, rect(), text_, th->mosCircle.dimText, TextAlign::Center, 8, 8);
      break;
  }
  ctx.dl.popClip();
}

void JiField::paintTree(PaintContext& ctx) {
  const Theme::MosCircle& T = ctx.res.theme->mosCircle;
  DrawList& dl = ctx.dl;
  const UiScale s = ctx.scale;
  const IRect r = rect();
  placeLeaves();
  if (leaves_.empty()) return;
  const bool text = ctx.res.text != nullptr && ctx.res.uiFonts != nullptr;
  const circle_paint::Text tx{dl, text ? ctx.res.text : nullptr};
  const FontId fSmall = text ? ctx.res.uiFonts->small : kNoFont, fStrong = text ? ctx.res.uiFonts->bodyStrong : kNoFont;
  const Vec2 foot = leaves_.front().dot;
  const float top = static_cast<float>(r.y) + s.exact(kTreeTop), tall = foot.y - top;

  // The equal steps that the overtones stand for.
  for (int32_t j = 0; j <= primodal_.notes && primodal_.notes != tu::JiPrimodal::kAllNotes; ++j)
    dl.addHLine(static_cast<float>(r.x) + s.exact(8.0f), static_cast<float>(r.right()) - s.exact(8.0f),
                foot.y - tall * static_cast<float>(j) / static_cast<float>(primodal_.notes), setAlpha(T.ring, 0.5f));
  // Branches, each leaving the trunk a little below its overtone.
  for (size_t i = 1; i < leaves_.size(); ++i) {
    const Item& it = items_[i];
    const Vec2 p = leaves_[i].dot;
    const float dx = p.x - foot.x, from = std::min(foot.y, p.y + s.exact(12.0f)), bend = std::min(foot.y, p.y + s.exact(10.0f));
    constexpr int kPoints = 9;
    Vec2 pts[kPoints];
    for (int k = 0; k < kPoints; ++k) {
      const float t = static_cast<float>(k) / static_cast<float>(kPoints - 1), u = 1.0f - t;
      pts[k] = {foot.x + 2.0f * u * t * 0.4f * dx + t * t * dx, u * u * from + 2.0f * u * t * bend + t * t * p.y};
    }
    smoothPolyline(dl, pts, kPoints, setAlpha(T.spoke, it.degree >= 0 ? 0.7f : it.allowed ? 0.25f : 0.12f), s.exact(it.degree >= 0 ? 1.5f : 1.0f));
  }
  dl.addVLine(foot.x, top, foot.y, T.spoke, s.exact(2.0f));

  const auto mark = [&](Vec2 p, bool in, bool pinned, float grow, Rgba ink) {
    if (in) dl.addCircleFilled(p, s.exact(kPickedR + grow), ink);
    else {
      dl.addCircleFilled(p, s.exact(kLeafR + grow), T.background);
      dl.addCircleStroke(p, s.exact(kLeafR + grow), ink, s.exact(1.2f));
    }
    if (pinned) dl.addCircleStroke(p, s.exact(kPickedR + 3.0f + grow), T.ji, s.exact(1.5f));
  };
  for (size_t i = 0; i < leaves_.size(); ++i) {
    const Item& it = items_[i];
    const bool on = lit(static_cast<int32_t>(i)), pending = pending_ != 0 && it.h == pending_;
    const Rgba ink = i == 0 ? T.tonic : on || pending || it.degree >= 0 ? T.dot : setAlpha(T.dimText, it.allowed ? 1.0f : 0.4f);
    mark(leaves_[i].dot, it.degree >= 0, pending ? !it.pinned : it.pinned, on ? 1.5f : 0.0f, ink);
  }
  if (text) {
    // On a plate: the branches of others pass behind the numbers.
    const auto number = [&](const Item& it, const Rect& b, Rgba ink) {
      dl.addRectFilled(Rect{b.x0 - 1.0f, b.y0, b.x1 + 1.0f, b.y1}, setAlpha(T.background, 0.85f));
      (void)tx.centred(fSmall, it.label, 0.5f * (b.x0 + b.x1), 0.5f * (b.y0 + b.y1), ink);
    };
    for (size_t i = 1; i < leaves_.size(); ++i)
      if (!empty(leaves_[i].label) && !lit(static_cast<int32_t>(i)))
        number(items_[i], leaves_[i].label, items_[i].degree >= 0 ? T.degreeText : setAlpha(T.dimText, items_[i].allowed ? 0.8f : 0.4f));
    for (size_t i = 1; i < leaves_.size(); ++i) {  // what is pointed at last: over the others where it had no room
      if (!lit(static_cast<int32_t>(i))) continue;
      Rect b = leaves_[i].label;
      if (empty(b)) {
        const float w = static_cast<float>(ctx.res.text->measure(fSmall, items_[i].label)), gap = s.exact(kLeafLabelGap), h = s.exact(kLeafLabelH);
        const float x0 = leaves_[i].right ? leaves_[i].dot.x + gap : leaves_[i].dot.x - gap - w;
        b = {x0, leaves_[i].dot.y - 0.5f * h, x0 + w, leaves_[i].dot.y + 0.5f * h};
      }
      number(items_[i], b, T.dot);
    }
    (void)tx.centred(fStrong, "/" + items_.front().label, foot.x, foot.y + s.exact(15.0f), T.tonic);
    // What the dots mean.
    const bool pins = primodal_.notes != tu::JiPrimodal::kAllNotes;
    const float y = static_cast<float>(r.bottom()) - s.exact(kLegendY);
    float x = static_cast<float>(r.x) + s.exact(14.0f);
    const auto legend = [&](std::string_view what, bool in, bool pinned) {
      mark({x, y}, in, pinned, 0.0f, in ? T.dot : T.dimText);
      x += s.exact(12.0f);
      x += tx.left(fSmall, what, x, y, T.dimText) + s.exact(18.0f);
    };
    legend("in the scale", true, false);
    legend("not in it", false, false);
    if (pins) legend("pinned", true, true);
  }
}

void JiField::paintList(PaintContext& ctx) {
  const Theme::MosCircle& T = ctx.res.theme->mosCircle;
  const ThemeFonts* f = ctx.res.uiFonts;
  if (f == nullptr || ctx.res.text == nullptr) return;
  const UiScale s = ctx.scale;
  const ListLayout l = listLayout();
  const int32_t pad = s.px(6.0f);
  const bool wide = l.columnW >= s.px(kListWide);
  const int32_t numberW = wide ? s.px(26.0f) : 0, sizeW = s.px(54.0f), left = l.columnW - 2 * pad - numberW - sizeW;
  const int32_t ratioW = left >= s.px(200.0f) ? s.px(110.0f) : left - pad;
  for (int32_t i = 0; i < l.shown; ++i) {
    const IRect r = rowRect(i);
    if (intersect(r, ctx.clip).empty()) continue;
    const Item& it = items_[static_cast<size_t>(i)];
    const bool on = lit(i);
    if (on) ctx.dl.addRectFilled(r.toRect(), T.button);
    int32_t x = r.x + pad;
    if (wide) {
      char number[16];
      const int n = std::snprintf(number, sizeof number, "%d", i);
      (void)paint::text(ctx, f->numeric, {x, r.y, numberW - pad, r.h}, std::string_view(number, static_cast<size_t>(std::max(0, n))), T.dimText, TextAlign::Right);
      x += numberW;
    }
    (void)paint::text(ctx, f->small, {x, r.y, ratioW, r.h}, it.label, i == 0 ? T.tonic : on ? T.dot : T.degreeText, TextAlign::Left);
    x += ratioW;
    (void)paint::text(ctx, f->numeric, {x, r.y, sizeW, r.h}, it.size, T.degreeText, TextAlign::Right);
    x += sizeW + 2 * pad;
    if (const int32_t w = r.right() - pad - x; w >= s.px(60.0f)) (void)paint::text(ctx, f->small, {x, r.y, w, r.h}, it.name, T.dimText, TextAlign::Left);
  }
  if (const auto n = static_cast<int32_t>(items_.size()); l.shown < n) {
    char more[32];
    const int len = std::snprintf(more, sizeof more, "and %d more", n - l.shown);
    const IRect r{rect().x + l.shown / l.rows * l.columnW, rect().y + l.shown % l.rows * l.rowH, l.columnW, l.rowH};
    (void)paint::text(ctx, f->small, r, std::string_view(more, static_cast<size_t>(std::max(0, len))), T.dimText, TextAlign::Left, pad, pad);
  }
}

// --- the notes: pointer --------------------------------------------------------------------------------------------

void JiField::damageItem(int32_t item) {
  if (item < 0 || static_cast<size_t>(item) >= items_.size() || tree() == nullptr) return;
  if (shows_ == Shows::List) {
    tree()->damagePart(*this, rowRect(item));
    return;
  }
  if (shows_ != Shows::Tree) return;
  const UiScale s(tree()->scale());
  const Vec2 p = dotPos(item);
  const int32_t rx = s.px(48.0f), ry = s.px(12.0f);  // its number on either side
  const auto x = static_cast<int32_t>(std::floor(p.x)), y = static_cast<int32_t>(std::floor(p.y));
  tree()->damagePart(*this, intersect(IRect{x - rx, y - ry, 2 * rx + 1, 2 * ry + 1}, rect()));
}

void JiField::setHover(int32_t item) {
  if (item == hover_) return;
  damageItem(hover_);
  damageItem(item);
  hover_ = item;
  infoChanged();
  const int32_t now = item >= 0 ? items_[static_cast<size_t>(item)].degree : -1;
  if (now == hoverTold_) return;
  hoverTold_ = now;
  if (onHover) onHover(now);
}

void JiField::setHighlight(int32_t degree) {
  if (degree == highlight_) return;
  const auto damage = [this](int32_t d) {
    if (d < 0) return;
    for (size_t i = 0; i < items_.size(); ++i)
      if (items_[i].degree == d) damageItem(static_cast<int32_t>(i));
  };
  damage(highlight_);
  damage(degree);
  highlight_ = degree;
}

void JiField::setPending(int32_t h) {
  if (h == pending_) return;
  damageItem(itemOfOvertone(pending_));
  damageItem(itemOfOvertone(h));
  pending_ = h;
}

bool JiField::onPointer(const PointerEvent& e) {
  switch (e.type) {
    case PointerType::Move: setHover(itemAt(e.pos)); return hover_ >= 0;
    case PointerType::Down: {
      if (e.button != PointerButton::Left) return false;
      const int32_t i = itemAt(e.pos);
      if (i < 0) return false;
      setHover(i);
      if (e.clickCount <= 2 && onPress) {
        const Item pressed = items_[static_cast<size_t>(i)];  // (the press may change them)
        onPress(pressed, e.clickCount == 2);
      }
      return true;
    }
    case PointerType::Up: return e.button == PointerButton::Left && captured();
    default: return false;
  }
}

void JiField::onHoverChanged(bool hovered) {
  if (!hovered) setHover(-1);
}

Cursor JiField::cursorAt(Vec2 pos) const { return itemAt(pos) >= 0 ? Cursor::Pointer : Cursor::Inherit; }

InfoText JiField::info() const {
  if (hover_ < 0 || static_cast<size_t>(hover_) >= items_.size()) return {};
  const Item& i = items_[static_cast<size_t>(hover_)];
  if (shows_ == Shows::List) return {i.ratio.empty() ? "Note " + std::to_string(i.degree) : i.ratio, (i.name.empty() ? i.size : i.size + ", " + i.name) + ". Click to hear it."};
  const tu::Rational r(i.h, primodal_.denominator);
  std::string body = centsText(i.cents);
  if (const std::string name = justIntervalName(r); !name.empty()) body += ", " + name;
  body += i.pinned ? ". Pinned: always in the scale." : i.degree >= 0 ? ". In the scale." : ". Not in the scale.";
  if (i.h != primodal_.denominator) {
    if (primodal_.notes != tu::JiPrimodal::kAllNotes) body += i.pinned ? " Click to free it," : " Click to pin it to the equal step it is nearest to,";
    body += " Double-click to make it the denominator.";
  }
  const std::string h = std::to_string(i.h) + "/" + std::to_string(primodal_.denominator), reduced = ratioText(r);
  return {h == reduced ? h : h + " = " + reduced, body};
}

// --- the pane ------------------------------------------------------------------------------------------------------

JiPane::JiPane(std::string name) : Widget(std::move(name)) {
  setLayout(LayoutKind::Column);
  setGap(6);
  setClipChildren(true);
  using K = tu::JiKind;

  Widget& kinds = row("kind", std::nullopt);
  kinds_ = choices(kinds, "kinds", 0.0f,
                   {{static_cast<int32_t>(K::Harmonics), "Harmonics"},
                    {static_cast<int32_t>(K::Primodal), "Primodal"},
                    {static_cast<int32_t>(K::Fifths), "Fifths"},
                    {static_cast<int32_t>(K::FiveLimit), "5-limit"},
                    {static_cast<int32_t>(K::Diamond), "Diamond"},
                    {static_cast<int32_t>(K::Ratios), "Ratios"}},
                   "Just Intonation",
                   "How the scale is made. Harmonics: a stretch of the harmonic series. Primodal: the overtones over one number, within an "
                   "octave. Fifths: a chain of 3/2 (Pythagorean). 5-limit: the classic major, minor and twelve-note scales. Diamond: every "
                   "ratio of odd numbers up to a limit. Ratios: what you type below. Each keeps its settings.",
                   [this](int32_t k) { edit([k](tu::JiRecipe& r) { r.kind = static_cast<K>(k); }); });

  // Harmonics.
  Widget& harmonics = row("harmonics", K::Harmonics);
  caption(harmonics, "from", 30.0f);
  from_ = &number(harmonics, "from", 46.0f, "First Harmonic", "The lowest harmonic, which is 1/1.");
  caption(harmonics, "to", 16.0f);
  to_ = &number(harmonics, "to", 46.0f, "Last Harmonic", "The highest harmonic, at most 128 above the first. Double-click: an octave above the first.");
  over_ = choices(harmonics, "side", 48.0f, {{0, "Over"}, {1, "Under"}}, "Over or Under",
                  "Over: the harmonics above the first one (h/a). Under: the same numbers as a subharmonic series (a/h).", [this](int32_t v) {
                    edit([v](tu::JiRecipe& r) { r.harmonics.under = v == 1; });
                  });
  caption(harmonics, "repeats at", 62.0f);
  repeat_ = choices(harmonics, "repeat", 56.0f, {{0, "2/1"}, {1, ""}}, "Repeats At",
                    "2/1: every harmonic is brought into one octave. The other: the harmonics as they stand, repeating at the last one over the "
                    "first.",
                    [this](int32_t v) {
                      edit([this, v](tu::JiRecipe& r) {
                        r.harmonics.repeatAtSpan = v == 1;
                        fitHarmonics(r.harmonics);
                      });
                    });
  bind(*from_, [this](tu::JiRecipe& r, int32_t v) {
    r.harmonics.from = v;
    fitHarmonics(r.harmonics);
  });
  bind(*to_, [this](tu::JiRecipe& r, int32_t v) {
    toWanted_ = v;
    fitHarmonics(r.harmonics);
  });

  // Primodal.
  Widget& over = row("over", K::Primodal);
  caption(over, "denominator", 74.0f);
  denominator_ = &number(over, "denominator", 52.0f, "Denominator", "The overtone that is 1/1. The scale is made of the overtones from it up to its octave.");
  {
    std::vector<std::pair<int32_t, std::string>> values;
    for (const int32_t p : kPrimeDenominators) values.emplace_back(p, std::to_string(p));
    primes_ = choices(over, "primes", 28.0f, std::move(values), "Prime Denominators", "Primodal scales are named after their prime denominator: /17, /19, /23.",
                      [this](int32_t p) { edit([p](tu::JiRecipe& r) { tu::setDenominator(r.primodal, p); }); });
  }
  bind(*denominator_, [](tu::JiRecipe& r, int32_t v) { tu::setDenominator(r.primodal, v); });
  Widget& notes = row("notes", K::Primodal);
  caption(notes, "notes", 34.0f);
  all_ = &notes.add<Toggle>("all", "All", ToggleStyle::Accent);
  all_->setSize(Length::fixed(36.0f), Length::fixed(kRowH));
  all_->setFocusable(false);
  all_->setInfo("All Overtones", "Every overtone of the octave (denominators up to 128). Off: as many as the number says, nearest to equal steps.");
  all_->onToggle = [this](bool on) {
    if (syncing_) return;
    edit([this, on](tu::JiRecipe& r) { tu::setNotes(r.primodal, on ? tu::JiPrimodal::kAllNotes : count_); });
  };
  notes_ = &number(notes, "count", 46.0f, "Number of Notes", "The octave is divided into this many equal steps, and each takes the overtone nearest to it.");
  setRange(*notes_, tu::JiPrimodal::kMinNotes, tu::JiPrimodal::kMaxNotes, 12);
  bind(*notes_, [this](tu::JiRecipe& r, int32_t v) {
    count_ = v;
    tu::setNotes(r.primodal, v);
  });
  caption(notes, "primes up to", 76.0f);
  {
    std::vector<std::string> items;
    for (const int32_t p : kPrimeLimits) items.push_back(p == 0 ? "any" : std::to_string(p));
    limit_ = &notes.add<Dropdown>("limit", std::move(items));
  }
  limit_->setSize(Length::fixed(60.0f), Length::fixed(kRowH));
  limit_->setInfo("Prime Limit", "Leaves out the overtones with a larger prime factor. A pinned one stays.");
  limit_->onChange = [this](int32_t i) {
    if (syncing_ || i < 0 || static_cast<size_t>(i) >= std::size(kPrimeLimits)) return;
    const int32_t p = kPrimeLimits[static_cast<size_t>(i)];
    edit([p](tu::JiRecipe& r) { r.primodal.primeLimit = p; });
  };

  // Fifths.
  Widget& fifths = row("fifths", K::Fifths);
  caption(fifths, "notes", 34.0f);
  fifths_ = &number(fifths, "count", 46.0f, "Number of Notes", "How many notes the chain of fifths has: 5 pentatonic, 7 diatonic, 12 chromatic.");
  setRange(*fifths_, 1, tu::JiFifths::kMaxNotes, 7);
  caption(fifths, "of them below 1/1", 108.0f);
  below_ = &number(fifths, "below", 46.0f, "Fifths Below", "How many of the notes are fifths down from 1/1 (4/3, 16/9 ...). It chooses the mode.");
  bind(*fifths_, [this](tu::JiRecipe& r, int32_t v) {
    r.fifths.notes = v;
    fitFifths(r.fifths);
  });
  bind(*below_, [this](tu::JiRecipe& r, int32_t v) {
    belowWanted_ = v;
    fitFifths(r.fifths);
  });

  // 5-limit, diamond, ratios.
  using Five = tu::JiFiveLimit;
  five_ = choices(row("five-limit", K::FiveLimit), "which", 76.0f,
                  {{static_cast<int32_t>(Five::Major7), "7, major"}, {static_cast<int32_t>(Five::Minor7), "7, minor"}, {static_cast<int32_t>(Five::Chromatic12), "12 notes"}},
                  "5-limit Scales", "Seven notes in major or minor, or the twelve-note scale, from the primes 2, 3 and 5.",
                  [this](int32_t v) { edit([v](tu::JiRecipe& r) { r.fiveLimit = static_cast<Five>(v); }); });
  Widget& diamond = row("diamond", K::Diamond);
  caption(diamond, "odd limit", 56.0f);
  odd_ = choices(diamond, "limit", 34.0f, {{5, "5"}, {7, "7"}, {9, "9"}, {11, "11"}, {13, "13"}}, "Odd Limit",
                 "Every ratio of two odd numbers up to this one, within an octave: 7, 13, 19, 29 or 41 notes.",
                 [this](int32_t v) { edit([v](tu::JiRecipe& r) { r.oddLimit = v; }); });
  Widget& ratios = row("ratios", K::Ratios);
  caption(ratios, "repeats at", 62.0f);
  equave_ = &ratios.add<TextEdit>("equave");
  equave_->setSize(Length::fixed(56.0f), Length::fixed(kRowH));
  equave_->selectAllOnClick = true;
  equave_->setInfo("Repeats At", "The interval the scale repeats at: 2/1, or for example 3/1. The ratios are brought below it.");
  equave_->onCommit = [this](const std::string& t) { typeEquave(t); };

  field_ = &add<JiField>("field");
  field_->setHeight(Length::flex(1));
  field_->onHover = [this](int32_t degree) {
    if (onHover) onHover(degree);
  };
  field_->onPress = [this](const JiField::Item& item, bool twice) {
    const bool overtones = field_->showsTree();
    if (twice && overtones) {
      if (pin_ == item.h) {  // the click before was this one's first
        pin_ = 0;
        cancelTimer(pinTimer_);
        pinTimer_ = 0;
        field_->setPending(0);
      }
      const int32_t h = item.h;
      if (h != recipe_.primodal.denominator) edit([h](tu::JiRecipe& r) { tu::setDenominator(r.primodal, h); });
      return;
    }
    flush();
    int32_t degree = item.degree;
    if (overtones)
      if (const int32_t i = field_->itemOfOvertone(item.h); i >= 0) degree = field_->items()[static_cast<size_t>(i)].degree;
    if (onHear) onHear(item.cents, degree);
    if (!overtones || item.h == recipe_.primodal.denominator || recipe_.primodal.notes == tu::JiPrimodal::kAllNotes) return;
    pin_ = item.h;
    field_->setPending(pin_);
    pinTimer_ = requestTimer(kPinSeconds);
    if (pinTimer_ == 0) flush();
  };

  text_ = &add<TextEdit>("text");
  text_->setHeight(Length::fixed(kRowH));
  text_->buffer().maxBytes = 16384;
  text_->setPlaceholder("1/1 9/8 5/4 4/3 3/2");
  text_->setInfo("Ratios", "The scale as ratios. Edit them and press Enter: ratios such as 5/4 3/2, or a chord such as 4:5:6:7, whose first "
                           "number is 1/1.");
  text_->onCommit = [this](const std::string& t) { typeRatios(t); };
  hint_ = &add<Label>("hint", "", FontRoleId::Small, TextTone::Secondary);
  hint_->setHeight(Length::fixed(16.0f));
  error_ = &add<Label>("error", "", FontRoleId::Small, TextTone::Primary);
  error_->setHeight(Length::fixed(16.0f));
  sync();
}

Widget& JiPane::row(const char* name, std::optional<tu::JiKind> kind) {
  Widget& r = add<Widget>(name);
  r.setLayout(LayoutKind::Row);
  r.setHeight(Length::fixed(kRowH));
  r.setGap(6);
  r.setAlign(Align::Start, Align::Center);
  if (kind) rows_[static_cast<size_t>(*kind)].push_back(&r);
  return r;
}

Label& JiPane::caption(Widget& in, const char* text, float width) {
  auto& l = in.add<Label>("", text, FontRoleId::Small, TextTone::Secondary);
  l.setWidth(Length::fixed(width));
  return l;
}

DragBox& JiPane::number(Widget& in, const char* name, float width, const char* title, const char* help) {
  auto& b = in.add<DragBox>(name, ValueSpec{});
  b.setSize(Length::fixed(width), Length::fixed(kRowH));
  b.setInfo(title, std::string(help) + " Drag up or down, or type a number.");
  return b;
}

// `each`: the width of one; 0: they share the row.
JiPane::Group JiPane::choices(Widget& in, const char* name, float each, std::vector<std::pair<int32_t, std::string>> values, const char* title,
                              const char* help, std::function<void(int32_t)> choose) {
  Widget& box = in.add<Choices>(name);
  box.setLayout(LayoutKind::Row);
  box.setHeight(Length::fixed(kRowH));
  box.setWidth(each > 0.0f ? Length::fixed(each * static_cast<float>(values.size())) : Length::flex(1));
  Group g;
  for (auto& [value, text] : values) {
    auto& t = box.add<Toggle>(std::to_string(value), text, ToggleStyle::Choice, false);
    t.setSize(Length::flex(1), Length::fixed(kRowH));
    t.setFocusable(false);
    t.setInfo(title, help);
    t.onToggle = [this, choose, v = value](bool) {
      if (!syncing_) choose(v);
    };
    g.emplace_back(value, &t);
  }
  return g;
}

void JiPane::bind(DragBox& box, std::function<void(tu::JiRecipe&, int32_t)> set) {
  box.onChange = [this, set = std::move(set)](double v) {
    if (syncing_) return;
    edit([&set, v](tu::JiRecipe& r) { set(r, static_cast<int32_t>(std::lround(v))); }, MosGesture::Live);
  };
  box.onGestureEnd = [this] { endGesture(); };
  box.onGestureCancel = [this] { cancelGesture(); };
}

void JiPane::setRange(DragBox& box, int32_t min, int32_t max, int32_t def) {
  const ValueSpec& now = box.spec();
  if (now.step == 1.0 && now.min == min && now.max == max && now.def == def) return;
  ValueSpec s;
  s.min = min;
  s.max = max;
  s.def = def;
  s.step = s.keyStep = 1.0;
  s.decimals = 0;
  s.dragPixels = 4.0 * std::max(1, max - min);  // a step every 4 px
  box.setSpec(std::move(s));
}

void JiPane::light(const Group& g, int32_t value) {
  for (const auto& [v, t] : g) t->setOn(v == value);
}

// --- the pane: changes ---------------------------------------------------------------------------------------------

void JiPane::edit(const std::function<void(tu::JiRecipe&)>& change, MosGesture g) {
  flush();
  tu::JiRecipe next = recipe_;
  if (kind_) next.kind = *kind_;
  change(next);
  (void)apply(std::move(next), g);
}

bool JiPane::apply(tu::JiRecipe next, MosGesture g, bool typed) {
  if (kind_ && next == recipe_) {
    setError({});
    sync();
    return true;
  }
  Result<tu::ScalaScale> made = tu::generateJi(next);
  if (!made) {
    if (!typed) sync();  // (a typed line stays, to be corrected)
    setError(made.error().message);
    return false;
  }
  if (g == MosGesture::Live) live_ = true;
  doc::ScaleDef def;
  def.scale = *made;
  def.recipe = next;
  applying_ = true;
  const bool taken = !onChange || onChange(std::move(def), g);
  applying_ = false;
  if (taken) {
    kind_ = next.kind;
    recipe_ = std::move(next);
    scale_ = std::move(*made);
    if (g == MosGesture::Commit) keepWanted();
  }
  setError({});
  sync();
  return taken;
}

bool JiPane::choose(const tu::JiRecipe& recipe) {
  flush();
  return apply(recipe, MosGesture::Commit);
}

void JiPane::endGesture() {
  keepWanted();
  if (!live_) return;
  live_ = false;
  if (!onChange || !kind_ || !scale_) return;
  doc::ScaleDef def;
  def.scale = *scale_;
  def.recipe = recipe_;
  applying_ = true;
  (void)onChange(std::move(def), MosGesture::Commit);
  applying_ = false;
}

void JiPane::cancelGesture() {
  setError({});
  if (live_) {
    live_ = false;
    if (onChange) (void)onChange({}, MosGesture::Cancel);  // → setTuning
  }
  keepWanted();
}

void JiPane::flush() {
  if (pin_ == 0) return;
  const int32_t h = std::exchange(pin_, 0);
  if (pinTimer_ != 0) cancelTimer(pinTimer_);
  pinTimer_ = 0;
  field_->setPending(0);
  edit([h](tu::JiRecipe& r) { (void)tu::togglePin(r.primodal, h); });
}

void JiPane::onTimer(uint32_t id) {
  if (id == pinTimer_) flush();
}

void JiPane::typeRatios(const std::string& text) {
  if (syncing_ || (text == line_ && kind_ != tu::JiKind::Ratios)) return;  // (Enter in the line of another kind: nothing was edited)
  flush();
  if (text.find_first_not_of(" \t") == std::string::npos) {  // emptied: as it was
    setError({});
    sync();
    return;
  }
  tu::JiRecipe next = recipe_;
  next.kind = tu::JiKind::Ratios;
  next.ratios.text = text;
  if (kind_ != tu::JiKind::Ratios) {  // the line of another kind goes on repeating where it did
    const bool ratio = scale_ && !scale_->pitches.empty() && scale_->pitches.back().kind == tu::ScalaPitch::Kind::Ratio &&
                       scale_->pitches.back().ratio > tu::Rational{1};
    next.ratios.equave = ratio ? scale_->pitches.back().ratio : tu::Rational{2};
  }
  (void)apply(std::move(next), MosGesture::Commit, true);
}

void JiPane::typeEquave(const std::string& text) {
  if (syncing_) return;
  flush();
  const Result<std::vector<tu::Rational>> r = tu::parseRatioList(text);
  if (!r || r->size() != 1) {
    setError(r ? std::string("one ratio, such as 2/1") : r.error().message);
    return;
  }
  tu::JiRecipe next = recipe_;
  next.kind = tu::JiKind::Ratios;
  next.ratios.equave = r->front();
  (void)apply(std::move(next), MosGesture::Commit, true);
}

void JiPane::fitHarmonics(tu::JiHarmonics& h) const {
  h.to = std::clamp(toWanted_, h.from + (h.repeatAtSpan ? 1 : 0), h.from + tu::JiHarmonics::kMaxSpan);
}

void JiPane::fitFifths(tu::JiFifths& f) const {
  f.below = std::clamp(belowWanted_, std::max(0, f.notes - 1 - kFifthsReach), std::min(f.notes - 1, kFifthsReach));
}

void JiPane::keepWanted() {
  toWanted_ = recipe_.harmonics.to;
  belowWanted_ = recipe_.fifths.below;
}

// --- the pane: showing ---------------------------------------------------------------------------------------------

void JiPane::setTuning(const doc::TuningDef& def) {
  if (applying_) return;
  std::optional<tu::JiKind> kind;
  tu::JiRecipe recipe = recipe_;
  std::optional<tu::ScalaScale> scale;
  if (const doc::ScaleDef* s = def.scale()) {
    scale = s->scale;
    if (s->recipe) {
      recipe = *s->recipe;
      kind = recipe.kind;
    } else if (std::optional<tu::JiRatios> typed = ratiosOf(s->scale)) {
      recipe.ratios = std::move(*typed);
      recipe.kind = tu::JiKind::Ratios;
      kind = recipe.kind;
    }
  }
  if (kind == kind_ && recipe == recipe_ && scale == scale_) return;
  if (pin_ != 0) {  // it was meant for the tuning that is gone
    pin_ = 0;
    if (pinTimer_ != 0) cancelTimer(pinTimer_);
    pinTimer_ = 0;
  }
  kind_ = kind;
  recipe_ = std::move(recipe);
  scale_ = std::move(scale);
  keepWanted();
  setError({});
  sync();
}

void JiPane::setError(std::string text) {
  error_->setVisible(!text.empty());
  hint_->setVisible(text.empty());
  error_->setInfo(text.empty() ? "" : "No Such Scale", text);
  error_->setText(std::move(text));
}

void JiPane::sync() {
  if (syncing_) return;
  syncing_ = true;
  light(kinds_, kind_ ? static_cast<int32_t>(*kind_) : -1);
  for (size_t k = 0; k < rows_.size(); ++k)
    for (Widget* r : rows_[k]) r->setVisible(kind_ && static_cast<size_t>(*kind_) == k);

  const tu::JiHarmonics& h = recipe_.harmonics;
  const int32_t least = h.from + (h.repeatAtSpan ? 1 : 0), most = h.from + tu::JiHarmonics::kMaxSpan;
  setRange(*from_, 1, tu::JiHarmonics::kMaxFrom, 8);
  setRange(*to_, least, most, std::clamp(2 * h.from, least, most));
  from_->setValue(h.from);
  to_->setValue(h.to);
  light(over_, h.under ? 1 : 0);
  light(repeat_, h.repeatAtSpan ? 1 : 0);
  repeat_.back().second->setText(std::to_string(h.to) + "/" + std::to_string(h.from));

  const tu::JiPrimodal& p = recipe_.primodal;
  const bool all = p.notes == tu::JiPrimodal::kAllNotes;
  if (!all) count_ = p.notes;
  setRange(*denominator_, tu::JiPrimodal::kMinDenominator, all ? tu::JiPrimodal::kMaxDenominatorAll : tu::JiPrimodal::kMaxDenominator, 17);
  denominator_->setValue(p.denominator);
  light(primes_, p.denominator);
  all_->setOn(all);
  notes_->setValue(count_);
  int32_t limit = 0;
  for (size_t i = 1; i < std::size(kPrimeLimits); ++i)
    if (p.primeLimit >= kPrimeLimits[i]) limit = static_cast<int32_t>(i);
  limit_->setIndex(limit);

  const tu::JiFifths& f = recipe_.fifths;
  const int32_t fewest = std::max(0, f.notes - 1 - kFifthsReach), highest = std::min(f.notes - 1, kFifthsReach);
  fifths_->setValue(f.notes);
  setRange(*below_, fewest, highest, std::clamp(1, fewest, highest));
  below_->setValue(f.below);

  light(five_, static_cast<int32_t>(recipe_.fiveLimit));
  light(odd_, recipe_.oddLimit);
  if (const std::string e = ratioText(recipe_.ratios.equave); equave_->text() != e) equave_->setText(e);

  // The notes and the line.
  if (kind_ == tu::JiKind::Primodal) field_->showTree(p);
  else if (scale_) field_->showList(*scale_);
  else field_->showText("Choose a kind of scale above, or type ratios below");
  std::string line;
  if (kind_ == tu::JiKind::Ratios) {
    line = recipe_.ratios.text;
  } else if (scale_) {
    if (std::optional<tu::JiRatios> r = ratiosOf(*scale_)) line = std::move(r->text);
  }
  if (text_->text() != line) text_->setText(line);
  line_ = std::move(line);

  std::string hint;
  if (!kind_) {
    hint = scale_ ? "Not all of its pitches are ratios. Choose a kind above for a new scale." : "The tuning stays as it is until then.";
  } else if (*kind_ == tu::JiKind::Primodal) {
    if (all) {
      hint = "Double-click an overtone to make it the denominator.";
    } else {
      hint = equalDistanceText(p);
      hint.front() = 'A';
      hint += ". Click an overtone: pin. Double-click: denominator.";
    }
  } else if (*kind_ == tu::JiKind::Ratios) {
    hint = "Ratios such as 5/4 3/2, or a chord such as 4:5:6:7. Enter applies them.";
  } else {
    hint = "Edit the line to go on from these ratios.";
  }
  hint_->setText(std::move(hint));
  syncing_ = false;
}

InfoText JiPane::info() const {
  return {"Just Intonation", "Makes a scale of exact ratios: a stretch of the harmonic series, a primodal set, or one of the simple classics. "
                             "Every change is heard at once and is one undo step per drag or click. Click a note to hear it."};
}

}  // namespace pq::views
