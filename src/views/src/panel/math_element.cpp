// MX.6 / MX.7 (docs/plans/MX.md "MX.6 / MX.7", "MX.7 Face"; pq/document/modules.h "the Math module";
// pq/document/math_expr.h): the EQUATION element ("equation") of the Math module's face — the module's equation as text
// in a box across the top of the face, typed in place.
//
//   binding  slot 0: a Data binding naming the Math group. The text shown is the element's own `text` style field (the
//            module's stored equation: doc::mathPanel writes it; the panel is rebuilt with every equation).
//   layout   the box is the top kBoxH units of the element; the line under it is where a refused equation's message
//            shows (only the box takes the pointer).
//   shown    not typing: the stored (canonical) text centred, as large as fits (kMaxPx down to kMinPx), then cut with
//            an ellipsis (the hover info then gives all of it) — fitted once per scale (the element lives as long as
//            its text), so a paint allocates nothing.
//            The no-equation state (MX.10): "?" and the reason (kMathReasonField) in small text. The fit is redone when
//            the text changes (the element outlives it: bug 2026-12-08_17-25-29).
//            typing: the whole text at one size as a text field (TI.1, pq/views/face_type_in.h: blinking caret bar,
//            selection, click / drag / double / triple click, undo); a text wider than the box scrolls to keep the caret
//            in view. A click that opens the box puts the caret where it lands when the box showed the stored text whole.
//   click    left: type a new equation in the box (the stored text to start from). Enter commits — doc::ops::
//            setMathEquation through PanelTarget::run, one undo step (the sides, the atoms and this panel rebuilt) —;
//            Esc cancels; losing the focus commits a text that parses and drops one that does not. A text that does not
//            parse changes nothing: the box stays open, the parser's message under it and the offending position
//            underlined in the text (a stub past the end when that is where something is missing).
//            right: the radial menu (pq/ui/radial_menu.h) of doc::mathTemplates by category; a pick WRITES that
//            equation (`fold(A, B)`), the same edit.
//            The commit and the pick touch only the target and the group id after the edit (the scene rebuilds inside
//            it: this element is gone by then).
//   program  MX.16 (docs/plans/MX.md "MX.16"): a stored text of several lines shows its LAST line (the output) after
//            an ellipsis, and the EXPAND MARK (three bars at the box's right end: always on a program, on a one-line
//            box while hovered or typing). A click on the mark — or anywhere on a box that shows a program —, and
//            Ctrl+Enter in the box (open or not), open the PROGRAM EDITOR bubble under the box with the whole text (the
//            typed one when the box was open): pq/views/panel/math_program_editor.h. Not on a delay's n.
//   delay    MX.15 (doc::kMathDelayField set: a delay module's n on its compact face): shows "n samples"; a click types n
//            alone and Enter writes `X[-n]` (X the field's letter) — the same edit; no radial menu.
// UI thread only.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "elements_internal.h"
#include "pq/document/edit_ops.h"
#include "pq/document/math_expr.h"
#include "pq/document/model.h"
#include "pq/document/modules.h"
#include "pq/ui/radial_menu.h"
#include "pq/views/face_type_in.h"
#include "pq/views/panel/math_equation.h"
#include "pq/views/panel/math_program_editor.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"group"};
constexpr StyleSpec kStyle[] = {{"text", StyleSpec::Type::Text, 0, ""}};

class Equation final : public Element {
public:
  using Element::Element;

  // ---- static layers: the box, its rim ----
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? ui::lerp(th.face.body, th.face.track, 0.5f) : th.face.frame;
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rgba white = ui::rgba(255, 255, 255);
    if (layer == 0) p.roundedRect(box(), kRadius, white);
    else outlineRect(p, box(), kRadius, 1.0f, white);
  }

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const Rect r = box();
    const bool open = typing_ || *open_;
    if (env.hovered || open) outlineRect(p, r, kRadius, 1.4f, open ? th.circuit.selected : th.face.hover);
    const bool prog = program();
    const float room = r.x1 - r.x0 - 2.0f * kPad - (prog ? kMarkW : 0.0f), cy = (r.y0 + r.y1) * 0.5f;
    {  // (where the box is on screen: the program editor opens under it)
      const ui::FaceTransform& ft = p.transform();
      boxDev_ = {ft.origin.x + r.x0 * ft.scale, ft.origin.y + r.y0 * ft.scale, ft.origin.x + r.x1 * ft.scale, ft.origin.y + r.y1 * ft.scale};
    }
    if (!delay() && (prog || env.hovered || typing_)) {  // MX.16: the expand mark
      const Rect m = mark();
      const Rgba c = prog ? th.face.value : ui::mulAlpha(th.face.ink, 0.7f);
      for (const float dy : {-3.0f, 0.0f, 3.0f}) p.line({m.x0 + 2.0f, cy + dy}, {m.x1 - 3.0f, cy + dy}, 1.0f, c);
    }
    if (!typing_) {
      fit(p, room);
      p.text({(r.x0 + r.x1 - (prog ? kMarkW : 0.0f)) * 0.5f, cy}, fitted_, fittedPx_, stored().empty() ? ui::mulAlpha(th.face.ink, 0.8f) : th.face.value);
      // TI.1: the layout of what is shown, so a click that opens the box puts the caret where it lands (only when it is
      // the stored text, whole, at the size typing then keeps).
      if (!cut_ && !stored().empty() && !delay() && !prog) text_.layout(p, fitted_, r, look(th));
      return;
    }
    // Typing (TI.1, FaceTypeIn): the text with its selection and blinking caret at one size, scrolled so the caret stays
    // in the box.
    text_.paint(p, th, r, look(th));
    if (!error_.empty()) {
      // The offending position underlined: the glyph at the error's offset, or a stub past the end when the text stops
      // short.
      const ui::FaceTransform& ft = p.transform();
      ui::DrawList& dl = p.drawList();
      const std::string_view sv(text_.text());
      const size_t at = std::min(sv.size(), errorAt_);
      size_t end = at;
      if (end < sv.size()) {
        ++end;
        while (end < sv.size() && (static_cast<unsigned char>(sv[end]) & 0xC0u) == 0x80u) ++end;
      }
      dl.pushClip({ft.origin.x + (r.x0 + 3.0f) * ft.scale, ft.origin.y + r.y0 * ft.scale, ft.origin.x + (r.x1 - 3.0f) * ft.scale,
                   ft.origin.y + r.y1 * ft.scale});
      const float x0 = text_.xAt(static_cast<uint32_t>(at));
      const float x1 = end > at ? text_.xAt(static_cast<uint32_t>(end)) : x0 + 5.0f;
      const float y = cy + 0.62f * typePx_;
      p.line({x0 - 0.5f, y}, {std::max(x1, x0 + 3.0f) + 0.5f, y}, 1.3f, th.code.errorText);
      dl.popClip();
      const float w = p.textWidth(error_, kErrorPx);
      const float px = w > room ? std::max(5.0f, kErrorPx * room / w) : kErrorPx;
      p.textAligned({r.x0 + kPad, (kBoxH + desc_.h) * 0.5f}, error_, px, th.code.errorText, 0.0f);
    }
  }
  // TI.1: the caret's blink while typing (the host repaints this element only).
  bool update(double now) override { return text_.blink(now, typing_); }
  double nextWake() const noexcept override { return text_.blinkDue(typing_); }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return kAnyChange; }

  // ---- interaction ----
  bool interactive() const noexcept override { return true; }
  bool hit(Vec2 l) const noexcept override { return l.x >= 0.0f && l.y >= 0.0f && l.x <= desc_.w && l.y <= kBoxH; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (typing_ && text_.pointer(e)) return true;  // TI.1: click / drag / double / triple click in the open box
    if (e.kind != FacePointer::Kind::Down) return false;
    if (e.button == ui::PointerButton::Left) {
      // MX.16: the expand mark, or a box that shows a program: the editor bubble with the whole text.
      if (!delay() && (program() || (e.local.x >= mark().x0 && !typing_))) {
        openEditor(t, std::string(stored().empty() ? desc_.text(doc::kMathLastField, "") : stored()), &e);
        return true;
      }
      if (!typing_) startTyping(typed(), delay() ? nullptr : &e);
      return true;
    }
    if (e.button != ui::PointerButton::Right || delay()) return false;
    const doc::Binding* b = binding();
    ui::Widget* host = t.menuHost();
    if (b == nullptr || host == nullptr) return true;
    typing_ = false;
    std::vector<ui::RadialItem> cats;
    std::string current;
    const std::span<const doc::MathTemplate> all = doc::mathTemplates();
    for (size_t i = 0; i < all.size(); ++i) {
      const doc::MathTemplate& m = all[i];
      if (cats.empty() || cats.back().label != m.category) cats.push_back(ui::RadialItem::category(std::string(m.category), {}));
      cats.back().children.push_back(ui::RadialItem::leaf(leafKey(all, i), std::string(m.equation), std::string(m.label), std::string(m.words)));
      if (current.empty() && m.equation == stored()) current = std::string(m.equation);
    }
    // The press in the host's device px: the menu's rings centre on it.
    const float rd = 12.0f * e.pxPerUnit;
    const ui::IRect anchor{static_cast<int32_t>(std::lround(e.device.x - rd)), static_cast<int32_t>(std::lround(e.device.y - rd)),
                           static_cast<int32_t>(std::lround(2.0f * rd)), static_cast<int32_t>(std::lround(2.0f * rd))};
    ui::RadialMenuOptions o;
    o.current = std::move(current);
    PanelTarget* target = &t;
    const doc::DeviceId group = b->device;
    o.onPick = [target, group](std::string_view key) {
      const std::span<const doc::MathTemplate> ts = doc::mathTemplates();
      for (size_t i = 0; i < ts.size(); ++i)
        if (leafKey(ts, i) == key) {
          (void)write(*target, group, std::string(ts[i].equation));
          return;
        }
    };
    // (The menu can outlive the element — a pick rebuilds the panel: its onClosed holds the flag, not the element.)
    o.onClosed = [open = open_] { *open = false; };
    *open_ = ui::openRadialMenu(*host, anchor, std::move(cats), std::move(o)) != nullptr;
    return true;
  }
  bool dragging() const noexcept override { return text_.selecting(); }  // (the host captures a selecting drag)
  bool wantsText() const noexcept override { return typing_; }
  bool onText(const ui::TextEvent& e, PanelTarget&) override {
    if (!typing_) return false;
    text_.insert(e.text());
    error_.clear();
    return true;
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    const bool ctrlEnter = e.down && !e.repeat && (e.mods & ui::mod::kChordMask) == ui::mod::kCtrl && e.key == ui::key::kReturn;
    if (!typing_) {
      if (ctrlEnter && !delay()) {  // MX.16
        openEditor(t, std::string(stored()));
        return true;
      }
      if (e.down && !e.repeat && (e.mods & ui::mod::kChordMask) == 0 && e.key == ui::key::kReturn) {
        if (program()) openEditor(t, std::string(stored()));
        else startTyping(typed());
        return true;
      }
      return false;
    }
    if (!e.down) return false;
    if (ctrlEnter && !delay()) {  // MX.16: on into the bubble with what was typed
      std::string text = text_.text();
      typing_ = false;
      openEditor(t, std::move(text));
      return true;
    }
    if (e.key == ui::key::kEscape) {
      typing_ = false;
      return true;
    }
    if (e.key == ui::key::kReturn) {
      commit(t, true);
      return true;
    }
    if (text_.key(e, FaceTypeIn::clipboardOf(t.menuHost()))) error_.clear();
    return true;  // the box holds the keys while typing
  }
  void focusLost(PanelTarget& t) override {
    if (typing_) commit(t, false);
  }
  ui::Cursor cursor() const noexcept override { return typing_ ? ui::Cursor::Text : ui::Cursor::Pointer; }
  void describe(const PanelTarget& /*t*/, std::string& title, std::string& body) const override {
    if (delay()) {
      title = "Delay";
      body = "How many samples back this delay reads (1 … 65536, at the module's rate). Click to type another: the "
             "equations around it follow.";
      return;
    }
    title = "Equation";
    body = "Click to type an equation: every letter is an input (A*(1-B), fold(A, B), if(A > B, C, 0)); pi, tau, e and phi are constants, sr and "
           "nyquist the module's sample rate and half of it. Enter sets it, Esc cancels. Several lines (name = ..., the last line the "
           "output): the bars at the right or Ctrl+Enter open the editor. Right-click: ready-made equations.";
    if (!typing_ && cut_) body = std::string(stored()) + "\n" + body;
    if (!typing_ && stored().empty()) {  // MX.10: why there is no equation now
      const std::string_view why = desc_.text(doc::kMathReasonField, "");
      if (!why.empty()) body = "No equation now: " + std::string(why) + ".\n" + body;
    }  // (the text does not fit the box: all of it here)
  }
  std::vector<float> stopsOf() const {
    std::vector<float> xs;
    const std::string& laid = text_.laidText();
    if (laid != (typing_ ? text_.text() : fitted_)) return xs;
    for (uint32_t i = 0; i <= laid.size(); ++i) xs.push_back(text_.xAt(i));
    return xs;
  }
  test::EquationState state() const {
    const ui::TextBuffer& b = text_.buffer();
    return {typing_, typing_ ? text_.text() : std::string(), typing_ ? error_ : std::string(), errorAt_, fitted_, fittedPx_,
            typing_ ? b.caret() : 0u, typing_ ? b.anchor() : 0u, typing_ && text_.caretShown(), stopsOf(),
            doc::mathScriptLineCount(stored()), mark()};
  }

private:
  static constexpr float kRadius = 5.0f, kBoxH = 26.0f, kPad = 6.0f;
  static constexpr float kMaxPx = 12.0f, kMinPx = 8.0f, kTypePx = 11.0f, kErrorPx = 7.0f, kReasonPx = 8.0f;
  static constexpr float kMarkW = 13.0f;  // MX.16: the expand mark's strip at the box's right end
  Rect box() const noexcept { return {0.5f, 0.5f, desc_.w - 0.5f, std::min(desc_.h, kBoxH) - 0.5f}; }
  Rect mark() const noexcept {
    const Rect r = box();
    return {r.x1 - kMarkW, r.y0, r.x1, r.y1};
  }
  // MX.16: the stored text is a program (several lines).
  bool program() const noexcept { return !delay() && stored().find('\n') != std::string_view::npos; }
  // The program editor under the box (as it was last painted), on `text`.
  void openEditor(PanelTarget& t, std::string text, const FacePointer* press = nullptr) {
    const doc::Binding* b = binding();
    ui::Widget* host = t.menuHost();
    if (b == nullptr || host == nullptr) return;
    typing_ = false;
    if (press != nullptr) {  // (the box where the press says it is: right also before a first paint)
      const float k = press->pxPerUnit;
      const Rect r = box();
      const Vec2 o{press->device.x - press->local.x * k, press->device.y - press->local.y * k};
      boxDev_ = {o.x + r.x0 * k, o.y + r.y0 * k, o.x + r.x1 * k, o.y + r.y1 * k};
    }
    const ui::IRect anchor{static_cast<int32_t>(std::floor(boxDev_.x0)), static_cast<int32_t>(std::floor(boxDev_.y0)),
                           static_cast<int32_t>(std::ceil(boxDev_.x1 - boxDev_.x0)), static_cast<int32_t>(std::ceil(boxDev_.y1 - boxDev_.y0))};
    (void)openMathProgramEditor(*host, anchor, t, b->device, std::move(text), std::string(stored()));
  }
  // A leaf's key in the radial menu: its equation; a later template with the same equation (ring mod is A * B, as × is)
  // gets its label in front, so keys stay unique.
  static std::string leafKey(std::span<const doc::MathTemplate> all, size_t i) {
    for (size_t k = 0; k < i; ++k)
      if (all[k].equation == all[i].equation) return std::string(all[i].label) + ": " + std::string(all[i].equation);
    return std::string(all[i].equation);
  }
  // The stored text as it is drawn while not typing: the largest size from kMaxPx down to kMinPx at which it fits `room`,
  // and at kMinPx cut at a glyph with an ellipsis. Once per scale, room and text (bug 2026-12-08_17-25-29: the element
  // outlives its text — a rewire passes through the no-equation state and back — so the text is part of the key).
  // MX.10's no-equation state: "?" and the reason (kMathReasonField) in small text, fitted as the error line is.
  void fit(const ui::FacePainter& p, float room) {
    const float scale = p.transform().scale;
    const std::string_view all = stored();
    const std::string_view reason = all.empty() ? desc_.text(doc::kMathReasonField, "") : std::string_view();
    if (fittedAt_ == scale && fittedRoom_ == room && fittedText_ == all && fittedReason_ == reason) return;
    fittedAt_ = scale, fittedRoom_ = room;
    fittedText_.assign(all);
    fittedReason_.assign(reason);
    // MX.16: a program shows its last line (the output) after an ellipsis.
    std::string lastLine;
    if (program()) lastLine = "\xE2\x80\xA6 " + std::string(doc::mathScriptLastLine(all));
    const std::string_view text = lastLine.empty() ? all : std::string_view(lastLine);
    cut_ = false;
    if (delay() && !text.empty()) {  // MX.15: "n samples" (once per text, like the rest of the fit)
      fitted_ = samples() + " samples";
      fittedPx_ = kMaxPx;
      while (fittedPx_ > kMinPx && p.textWidth(fitted_, fittedPx_) > room) fittedPx_ = std::max(kMinPx, fittedPx_ - 0.5f);
      return;
    }
    if (text.empty()) {
      fittedPx_ = kMaxPx;
      fitted_ = "?";
      if (reason.empty()) return;
      fitted_ = "? \xE2\x80\x94 ";  // ? — the reason
      fitted_ += reason;
      const float w = p.textWidth(fitted_, kReasonPx);
      fittedPx_ = w > room ? std::max(5.0f, kReasonPx * room / w) : kReasonPx;
      return;
    }
    fitted_.assign(text);
    fittedPx_ = kMaxPx;
    while (fittedPx_ > kMinPx && p.textWidth(fitted_, fittedPx_) > room) fittedPx_ = std::max(kMinPx, fittedPx_ - 0.5f);
    if (p.textWidth(fitted_, fittedPx_) <= room) return;
    cut_ = true;
    size_t n = text.size();
    while (n > 0) {
      --n;
      while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0u) == 0x80u) --n;
      size_t keep = n;
      while (keep > 0 && text[keep - 1] == ' ') --keep;
      fitted_.assign(text.substr(0, keep));
      fitted_ += "\xE2\x80\xA6";  // …
      if (p.textWidth(fitted_, fittedPx_) <= room) return;
    }
  }
  // TI.1: how the box's text is laid out (typing, and the closed box's text for an opening click).
  FaceTypeIn::Look look(const ui::Theme& th) const noexcept {
    FaceTypeIn::Look l;
    l.px = typing_ ? typePx_ : fittedPx_;
    l.ink = th.face.ink;
    l.align = 0.5f;
    l.pad = kPad;
    return l;
  }
  std::string_view stored() const noexcept { return desc_.text(doc::kMathEquationField, ""); }
  // MX.15: a delay module's n (kMathDelayField: its letter) — shown as "n samples", typed as n.
  bool delay() const noexcept { return !desc_.text(doc::kMathDelayField, "").empty(); }
  std::string samples() const {
    const std::optional<doc::MathExpr> e = doc::parseMathExpr(stored());
    if (!e || doc::mathDelayLetter(*e) < 0) return {};
    char b[16];
    std::snprintf(b, sizeof b, "%.0f", e->nodes[static_cast<size_t>(e->root)].number);
    return b;
  }
  std::string typed() const { return delay() ? samples() : std::string(stored()); }
  // `press` (TI.1): the click that opened it — the caret where it landed when the box showed the stored text whole (at
  // the size typing then keeps, so nothing moves), else after the text.
  void startTyping(std::string text, const FacePointer* press = nullptr) {
    const bool whole = !cut_ && !stored().empty() && fittedText_ == stored();
    typing_ = true;
    error_.clear();
    typePx_ = whole ? fittedPx_ : kTypePx;
    if (press != nullptr && whole) text_.startAt(std::move(text), *press);
    else text_.start(std::move(text));
  }
  // The edit (one undo step). The element is gone when it returns true (the panel was rebuilt).
  static bool write(PanelTarget& t, doc::DeviceId group, std::string text) {
    return t.run([group, text = std::move(text)](const doc::Project& p, doc::IdSource& ids) {
      return doc::ops::setMathEquation(p, ids, group, text);
    });
  }
  // Enter (`keepOpen`: a text that does not parse leaves the box open with the message) or focus loss.
  void commit(PanelTarget& t, bool keepOpen) {
    const doc::Binding* b = binding();
    doc::MathExprError err;
    // MX.15: a delay's n alone — written as X[-n]; anything but a whole number 1 … 65536 is refused here.
    std::string text = text_.text();
    if (delay()) {
      const std::string_view letter = desc_.text(doc::kMathDelayField, "");
      char* end = nullptr;
      const double n = std::strtod(text.c_str(), &end);
      const bool whole = end != text.c_str() && *end == 0 && n >= 1.0 && n <= doc::kMathMaxDelay && n == std::floor(n);
      if (!whole) {
        error_ = "a whole number of samples, 1 ... 65536";
        errorAt_ = 0;
        t.notice("Delay: " + error_);
        if (!keepOpen) typing_ = false;
        return;
      }
      text = std::string(letter) + "[-" + text + "]";
    }
    const std::optional<doc::MathScript> e = doc::parseMathScript(text, &err);  // (MX.16: one parser for one line or several)
    if (!e) {
      error_ = err.message + " (at " + std::to_string(err.offset + 1) + ")";
      errorAt_ = err.offset;
      t.notice("Equation: " + error_);
      if (!keepOpen) typing_ = false;
      return;
    }
    typing_ = false;
    if (b == nullptr || doc::mathScriptText(*e) == stored()) return;  // nothing to change
    (void)write(t, b->device, std::move(text));  // (`this` may be gone now)
  }

  bool typing_ = false;
  FaceTypeIn text_;
  std::string error_;
  size_t errorAt_ = 0;       // the error's byte offset in the typed text
  float typePx_ = kTypePx;   // typing: the text's size (the closed box's when it showed the text whole)
  std::string fitted_;       // not typing: the text drawn (fit)
  std::string fittedText_, fittedReason_;  // … for this stored text (and reason)
  float fittedPx_ = kMaxPx, fittedAt_ = 0.0f, fittedRoom_ = 0.0f;
  bool cut_ = false;         // fitted_ is cut short
  Rect boxDev_{};            // MX.16: the box in device px at the last paint
  std::shared_ptr<bool> open_ = std::make_shared<bool>(false);
};

std::unique_ptr<Element> makeEquation(const doc::PanelElement& d) { return std::make_unique<Equation>(d); }

}  // namespace

void registerMathElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                     float, float, ElementFactory)) {
  reg(doc::kMathEquationKind, "Equation", kStyle, kSlots, 284, 35, &makeEquation);
}

namespace test {
std::optional<EquationState> equationState(const Element& e) {
  const auto* q = dynamic_cast<const Equation*>(&e);
  if (q == nullptr) return std::nullopt;
  return q->state();
}
}  // namespace test

}  // namespace pq::views::panel
