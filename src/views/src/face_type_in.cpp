// TI.1: views::FaceTypeIn's painting, pointer and blink (pq/views/face_type_in.h).

#include "pq/views/face_type_in.h"

#include <algorithm>
#include <cmath>

#include "pq/ui/theme.h"
#include "pq/views/meta/meta_face.h"

namespace pq::views {

void FaceTypeIn::start(std::string text) {
  buf_.setText(std::move(text));
  selecting_ = false;
  scroll_ = 0.0f;
  poke();
}

void FaceTypeIn::put(std::string_view s, bool paste) {
  poke();
  if (accept_ == nullptr) {
    if (paste) buf_.paste(s);
    else buf_.insert(s);
    return;
  }
  std::string ok;
  std::string so = buf_.text().substr(0, buf_.selBegin());
  for (const char c : s)
    if (accept_(c, so)) {
      ok.push_back(c);
      so.push_back(c);
    }
  if (ok.empty()) return;  // a refused character leaves the selection alone
  if (paste) buf_.paste(ok);
  else buf_.insert(ok);
}

bool FaceTypeIn::key(const ui::KeyEvent& e, ui::Clipboard* clipboard) {
  if (!e.down) return false;
  const ui::Mods m = e.mods & ui::mod::kChordMask;
  if (e.key == 'v' && m == ui::mod::kCtrl) {  // through the filter
    if (clipboard != nullptr) put(clipboard->text(), true);
    return true;
  }
  if (e.key == ui::key::kBackspace || e.key == ui::key::kDelete) {  // Shift held from a capital still deletes
    if (m & (ui::mod::kAlt | ui::mod::kSuper)) return false;
    poke();
    if (e.key == ui::key::kBackspace) buf_.backspace((m & ui::mod::kCtrl) != 0);
    else buf_.del((m & ui::mod::kCtrl) != 0);
    return true;
  }
  NoClipboard none;
  bool changed = false;
  const bool used = buf_.handleKey(e, clipboard != nullptr ? *clipboard : none, changed);
  if (used) poke();
  return used;
}

void FaceTypeIn::layout(const ui::FacePainter& p, std::string_view shown, const ui::Rect& box, const Look& look) const {
  const float room = std::max(0.0f, box.x1 - box.x0 - 2.0f * look.pad);
  const float pre = look.prefix.empty() ? 0.0f : p.textWidth(look.prefix, look.px);
  const float total = pre + p.textStops(shown, look.px, stops_);
  if (total <= room) {
    scroll_ = 0.0f;
    left_ = box.x0 + look.pad + (room - total) * look.align + pre;
  } else {
    // Wider than the box: scrolled so the caret stays in view (a margin at the left while there is text before it).
    const uint32_t caret = shown == buf_.text() ? buf_.caret() : static_cast<uint32_t>(shown.size());
    float cx = pre;
    for (const ui::FacePainter::TextStop& s : stops_)
      if (s.byte <= caret) cx = pre + s.x;
    scroll_ = std::clamp(scroll_, std::max(0.0f, cx - room), std::max(0.0f, cx - std::min(6.0f, room * 0.25f)));
    scroll_ = std::clamp(scroll_, 0.0f, total - room);
    left_ = box.x0 + look.pad - scroll_ + pre;
  }
  box_ = box;
  laidValid_ = true;
  laid_.assign(shown);
}

float FaceTypeIn::xAt(uint32_t byte) const noexcept {
  float x = 0.0f;
  for (const ui::FacePainter::TextStop& s : stops_) {
    if (s.byte > byte) break;
    x = s.x;
  }
  return left_ + x;
}

void FaceTypeIn::paint(ui::FacePainter& p, const ui::Theme& th, const ui::Rect& box, const Look& look) const {
  const std::string& t = buf_.text();
  layout(p, t, box, look);
  const float cy = (box.y0 + box.y1) * 0.5f;
  const float room = std::max(0.0f, box.x1 - box.x0 - 2.0f * look.pad);
  const float pre = look.prefix.empty() ? 0.0f : p.textWidth(look.prefix, look.px);
  const bool clip = pre + (stops_.empty() ? 0.0f : stops_.back().x) > room;
  const ui::FaceTransform& ft = p.transform();
  ui::DrawList& dl = p.drawList();
  if (clip) {
    const float in = std::min(look.pad * 0.5f, 3.0f);
    dl.pushClip({ft.origin.x + (box.x0 + in) * ft.scale, ft.origin.y + box.y0 * ft.scale, ft.origin.x + (box.x1 - in) * ft.scale,
                 ft.origin.y + box.y1 * ft.scale});
  }
  // The selection and the caret span the text's line: ±0.62 em about its cap-height centre, inside the box.
  const float h = 0.62f * look.px;
  const float y0 = std::max(box.y0 + 0.5f, cy - h), y1 = std::min(box.y1 - 0.5f, cy + h);
  if (!p.ghost() && buf_.hasSelection()) {
    const float a = xAt(buf_.selBegin()), b = xAt(buf_.selEnd());
    const ui::Vec2 d0 = ft.map({a, y0}), d1 = ft.map({b, y1});
    dl.addRectFilled({std::round(d0.x), d0.y, std::round(d1.x), d1.y}, p.colour(th.text.selection));
  }
  if (!look.prefix.empty()) p.textAligned({left_ - pre, cy}, look.prefix, look.px, look.ink, 0.0f);
  if (!t.empty()) p.textAligned({left_, cy}, t, look.px, look.ink, 0.0f);
  if (!p.ghost() && caretOn_) {
    // A bar ≈ 1.2 px wide at 1x, on whole device px (crisp at every zoom).
    const ui::Vec2 d0 = ft.map({xAt(buf_.caret()), y0}), d1 = ft.map({0.0f, y1});
    const float w = std::max(1.0f, std::round(1.2f * std::min(ft.scale, 2.0f)));
    const float x = std::round(d0.x - w * 0.5f);
    dl.addRectFilled({x, d0.y, x + w, d1.y}, p.colour(look.ink));
  }
  if (clip) dl.popClip();
}

uint32_t FaceTypeIn::byteAt(float x) const noexcept {
  // The nearest stop (ties to the earlier one), as TextRun::hitTest.
  uint32_t best = static_cast<uint32_t>(buf_.text().size());
  float bestD = std::numeric_limits<float>::infinity();
  for (const ui::FacePainter::TextStop& s : stops_) {
    const float d = std::abs(left_ + s.x - x);
    if (d < bestD) {
      bestD = d;
      best = s.byte;
    }
  }
  return best;
}

bool FaceTypeIn::pointer(const FacePointer& e) {
  using K = FacePointer::Kind;
  switch (e.kind) {
    case K::Down:
      if (e.button != ui::PointerButton::Left || !inBox(e.local.x, e.local.y)) return false;
      poke();
      buf_.click(byteAt(e.local.x), e.clicks, (e.mods & ui::mod::kShift) != 0);
      selecting_ = e.clicks < 2;  // (a double / triple click's selection stays as it is)
      return true;
    case K::Move:
      if (!selecting_) return false;
      poke();
      buf_.setCaret(byteAt(e.local.x), true);
      return true;
    case K::Up:
      if (!selecting_) return false;
      selecting_ = false;
      return true;
    default: return false;
  }
}

void FaceTypeIn::startAt(std::string text, const FacePointer& e) {
  const bool place = laidValid_ && laid_ == text && inBox(e.local.x, e.local.y);
  start(std::move(text));
  if (!place) return;
  buf_.click(byteAt(e.local.x), e.clicks, (e.mods & ui::mod::kShift) != 0);
  selecting_ = e.clicks < 2;
}

bool FaceTypeIn::blink(double now, bool open) noexcept {
  if (!open) {
    caretOn_ = true;
    due_ = 0.0;
    selecting_ = false;
    return false;
  }
  if (due_ <= 0.0) {  // shown since the last key or click: the period starts now
    due_ = now + ui::kCaretBlinkSeconds;
    return false;
  }
  if (now < due_) return false;
  caretOn_ = !caretOn_;
  due_ = now + ui::kCaretBlinkSeconds;
  return true;
}

}  // namespace pq::views
