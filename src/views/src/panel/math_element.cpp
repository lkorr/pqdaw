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
//            Esc cancels; losing the focus commits a text that parses. A text that does not parse changes nothing: the box
//            stays open, the parser's message under it and the offending position underlined in the text (a stub past the
//            end when that is where something is missing). BR22.L: losing the focus then keeps it as a DRAFT
//            (PanelTarget::textDraft: it outlives this element), shown with its message in place of the stored text, which
//            goes on playing; a click goes on typing it, Esc (or any other edit of the equation) drops it.
//            right: the radial menu (pq/ui/radial_menu.h) of doc::mathTemplates by category; a pick WRITES that
//            equation (`fold(A, B)`), the same edit.
//            The commit and the pick touch only the target and the group id after the edit (the scene rebuilds inside
//            it: this element is gone by then).
//   program  MX.16 (docs/plans/MX.md "MX.16"): a stored text of several lines shows its OUTPUT line (MX.23: `y = …`, else the last) after
//            an ellipsis, and the EXPAND MARK (three bars at the box's right end: always on a program, on a one-line
//            box while hovered or typing). A click on the mark — or anywhere on a box that shows a program —, and
//            Ctrl+Enter in the box (open or not), open the PROGRAM EDITOR bubble under the box with the whole text (the
//            typed one when the box was open): pq/views/panel/math_program_editor.h.
//   op       MX.18 (doc::kMathOpField set: a single operation's round face): the glyph in the circle; a double-click or
//            Enter opens the one-line bubble; a single press is the block's. (A delay `X[-n]` is one: z⁻ⁿ, n typed with
//            its equation — MX.15's "n samples" box is gone.) MX.24: the element is the LABEL strip above the circle
//            (doc::kMathOpLabelH: the equation's text, small; hovered: underlined, a text cursor; a click opens the
//            one-line bubble over it) and the circle; Shift+click on the circle or a click on its CHEVRON (the circle's
//            bottom) sets the group's `mathOpen` (the full face). The full face of an opened operation
//            (doc::kMathCollapseField) has the COLLAPSE control at the box's left end: a click clears `mathOpen`.
//   bubble   MX.24: an open bubble of this module follows it at every paint (MathProgramEditor::follow), so the canvas
//            pans and zooms under it (math_program_editor.h "canvas").
//   focus    MX.24: focusText (a new module's box): typing starts with the stored text selected.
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
#include "pq/document/edit_modules.h"
#include "pq/document/modules_math.h"
#include "pq/document/math_expr.h"
#include "pq/document/model.h"
#include "pq/ui/radial_menu.h"
#include "pq/views/face_type_in.h"
#include "pq/views/panel/math_equation.h"
#include "pq/views/panel/math_program_editor.h"
#include "pq/views/view_context.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"group"};
constexpr StyleSpec kStyle[] = {{"text", StyleSpec::Type::Text, 0, ""}};

// A leaf's key in the radial menu: its equation; a later template with the same equation (ring mod is A * B, as × is)
// gets its label in front, so keys stay unique.
std::string leafKey(std::span<const doc::MathTemplate> all, size_t i) {
  for (size_t k = 0; k < i; ++k)
    if (all[k].equation == all[i].equation) return std::string(all[i].label) + ": " + std::string(all[i].equation);
  return std::string(all[i].equation);
}

class Equation final : public Element {
public:
  using Element::Element;

  // ---- static layers: the box, its rim (MX.18: none on the round face — the circle under it is the panel's shape) ----
  uint32_t staticLayerCount() const noexcept override { return op() ? 0 : 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? ui::lerp(th.face.body, th.face.track, 0.5f) : th.face.frame;
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rgba white = ui::rgba(255, 255, 255);
    if (layer == 0) p.roundedRect(box(), kRadius, white);
    else outlineRect(p, box(), kRadius, 1.0f, white);
  }

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    if (op()) {
      paintOp(p, env);
      return;
    }
    const ui::Theme& th = *env.theme;
    const Rect r = box();
    const bool open = typing_ || *open_;
    if (env.hovered || open) outlineRect(p, r, kRadius, 1.4f, open ? th.circuit.selected : th.face.hover);
    const bool prog = program(), coll = collapsible();
    const float room = r.x1 - r.x0 - 2.0f * kPad - (prog ? kMarkW : 0.0f) - (coll ? kMarkW : 0.0f), cy = (r.y0 + r.y1) * 0.5f;
    {  // (where the box is on screen: the program editor opens under it)
      const ui::FaceTransform& ft = p.transform();
      boxDev_ = {ft.origin.x + r.x0 * ft.scale, ft.origin.y + r.y0 * ft.scale, ft.origin.x + r.x1 * ft.scale, ft.origin.y + r.y1 * ft.scale};
    }
    follow(env);
    if (coll && !typing_) {  // MX.24: the collapse control — a chevron pointing up, back to the round face
      const Rect k = collapseRect();
      const Rgba c = overCollapse_ ? th.face.hover : ui::mulAlpha(th.face.ink, 0.75f);
      const float mx = (k.x0 + k.x1) * 0.5f;
      p.line({mx - 3.5f, cy + 1.8f}, {mx, cy - 1.8f}, 1.3f, c);
      p.line({mx, cy - 1.8f}, {mx + 3.5f, cy + 1.8f}, 1.3f, c);
    }
    if (prog || env.hovered || typing_) {  // MX.16: the expand mark
      const Rect m = mark();
      const Rgba c = prog ? th.face.value : ui::mulAlpha(th.face.ink, 0.7f);
      for (const float dy : {-3.0f, 0.0f, 3.0f}) p.line({m.x0 + 2.0f, cy + dy}, {m.x1 - 3.0f, cy + dy}, 1.0f, c);
    }
    syncDraft(env.target);
    if (!typing_) {
      fit(p, room);
      p.text({(r.x0 + r.x1 - (prog ? kMarkW : 0.0f) + (coll ? kMarkW : 0.0f)) * 0.5f, cy}, fitted_, fittedPx_,
             shown().empty() ? ui::mulAlpha(th.face.ink, 0.8f) : th.face.value);
      // TI.1: the layout of what is shown, so a click that opens the box puts the caret where it lands (only when it is
      // the stored text, whole, at the size typing then keeps).
      if ((!cut_ || draft_) && !shown().empty() && !prog) text_.layout(p, fitted_, r, look(th));
      if (draft_) paintError(p, th, r, room, std::string_view(fitted_), fittedPx_);
      return;
    }
    // Typing (TI.1, FaceTypeIn): the text with its selection and blinking caret at one size, scrolled so the caret stays
    // in the box.
    text_.paint(p, th, r, look(th));
    if (!error_.empty()) paintError(p, th, r, room, text_.text(), typePx_);
  }
  // TI.1: the caret's blink while typing (the host repaints this element only).
  bool update(double now) override { return text_.blink(now, typing_); }
  double nextWake() const noexcept override { return text_.blinkDue(typing_); }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  bool modulatedRects(std::vector<Rect>& /*out*/) override { return true; }  // (its text)
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return kAnyChange; }

  // ---- interaction ----
  bool interactive() const noexcept override { return true; }
  bool hit(Vec2 l) const noexcept override {
    if (op()) {  // MX.18: the circle (its rim is the jacks'); MX.24: and the label strip over it
      if (onLabel(l)) return true;
      const Vec2 c = opCentre();
      const float dx = l.x - c.x, dy = l.y - c.y, r = opDiameter() * 0.5f - 3.0f;
      return dx * dx + dy * dy <= r * r;
    }
    return l.x >= 0.0f && l.y >= 0.0f && l.x <= desc_.w && l.y <= kBoxH;
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (typing_ && text_.pointer(e)) return true;  // TI.1: click / drag / double / triple click in the open box
    if (e.kind == FacePointer::Kind::Move) {  // MX.24: the label's / chevron's hover
      const bool label = op() && onLabel(e.local), chev = op() && onChevron(e.local), coll = collapsible() && onCollapse(e.local);
      const bool changed = label != overLabel_ || chev != overChevron_ || coll != overCollapse_;
      overLabel_ = label, overChevron_ = chev, overCollapse_ = coll;
      return changed;
    }
    if (e.kind == FacePointer::Kind::Leave) {
      const bool changed = overLabel_ || overChevron_ || overCollapse_;
      overLabel_ = overChevron_ = overCollapse_ = false;
      return changed;
    }
    if (e.kind != FacePointer::Kind::Down) return false;
    if (e.button == ui::PointerButton::Left) {
      // MX.18: the round face — a press is the block's (select, drag); a double-click opens the one-line bubble.
      // MX.24: a click on the label opens it too (over the label); Shift+click or the chevron opens the full face.
      if (op()) {
        if (onLabel(e.local)) {
          openEditor(t, std::string(shown()), &e);
          return true;
        }
        if ((e.mods & ui::mod::kChordMask) == ui::mod::kShift || onChevron(e.local)) {
          (void)setOpen(t, true);  // (`this` may be gone)
          return true;
        }
        if (e.clicks < 2) return false;
        openEditor(t, std::string(stored()), &e);
        return true;
      }
      if (collapsible() && !typing_ && onCollapse(e.local)) {  // MX.24: back to the round face
        (void)setOpen(t, false);
        return true;
      }
      // MX.16: the expand mark, or a box that shows a program: the editor bubble with the whole text.
      if (program() || (e.local.x >= mark().x0 && !typing_)) {
        syncDraft(&t);
        openEditor(t, std::string(shown().empty() ? desc_.text(doc::kMathLastField, "") : shown()), &e);
        return true;
      }
      if (!typing_) resumeTyping(t, &e);
      return true;
    }
    // MX.22b (Q?-MX.18b-a): the round face's right-click is the block's — its menu, with "Equations…" for this radial.
    if (e.button != ui::PointerButton::Right || op()) return false;
    const doc::Binding* b = binding();
    ui::Widget* host = t.menuHost();
    if (b == nullptr || host == nullptr) return true;
    typing_ = false;
    // The press in the host's device px: the menu's rings centre on it.
    const float rd = 12.0f * e.pxPerUnit;
    const ui::IRect anchor{static_cast<int32_t>(std::lround(e.device.x - rd)), static_cast<int32_t>(std::lround(e.device.y - rd)),
                           static_cast<int32_t>(std::lround(2.0f * rd)), static_cast<int32_t>(std::lround(2.0f * rd))};
    PanelTarget* target = &t;
    const doc::DeviceId group = b->device;
    // (The menu can outlive the element — a pick rebuilds the panel: its onClosed holds the flag, not the element.)
    *open_ = openMathEquationRadial(
                 *host, anchor, stored(), [target, group](std::string text) { (void)write(*target, group, std::move(text)); },
                 [open = open_] { *open = false; }) != nullptr;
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
      if (ctrlEnter) {  // MX.16
        syncDraft(&t);
        openEditor(t, std::string(shown()));
        return true;
      }
      if (e.down && !e.repeat && (e.mods & ui::mod::kChordMask) == 0 && e.key == ui::key::kReturn) {
        if (program() || op()) openEditor(t, std::string(stored()));
        else resumeTyping(t);
        return true;
      }
      return false;
    }
    if (!e.down) return false;
    if (ctrlEnter) {  // MX.16: on into the bubble with what was typed
      std::string text = text_.text();
      typing_ = false;
      openEditor(t, std::move(text));
      return true;
    }
    if (e.key == ui::key::kEscape) {
      typing_ = false;
      if (const doc::Binding* b = binding()) t.setTextDraft(b->device, {});  // BR22.L: back to the last valid equation
      syncDraft(&t);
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
  bool pastPlate() const noexcept override { return op(); }  // MX.24: the label strip over the circle
  bool focusText(PanelTarget& /*t*/) override {  // MX.24: a new module's box: typing replaces the stored text
    if (op() || program()) return false;
    startTyping(std::string(stored()));
    text_.selectAll();
    return true;
  }
  ui::Cursor cursor() const noexcept override {
    if (typing_) return ui::Cursor::Text;
    if (op()) return overLabel_ ? ui::Cursor::Text : overChevron_ ? ui::Cursor::Pointer : ui::Cursor::Inherit;
    return ui::Cursor::Pointer;
  }
  void describe(const PanelTarget& /*t*/, std::string& title, std::string& body) const override {
    if (op()) {  // MX.18
      title = std::string(stored());
      body = "One operation. Click its text above the circle (or double-click the circle) to type another equation (Enter sets "
             "it): a longer one turns this into the full Math face, with its circuit inside. Shift+click or the chevron at the "
             "bottom: the full face (scopes, plot) for this one too. Right-click: the block menu; its Equations... opens the "
             "ready-made ones.";
      return;
    }
    title = "Equation";
    body = "Click to type an equation: a single letter is an input (A * (1 - B), fold(A, B), if(A > B, C, 0)); write * for every product "
           "(only a number may stand before a name: 2A); names are whole words, as typed (b1, gain); define your own "
           "constants (pi = 3.14159265); sr and nyquist are the module's sample rate and half of it; == compares. Enter sets it, Esc cancels. Several lines (name = ..., y = ... the "
           "output, else the last line): the bars at the right or Ctrl+Enter open the editor. Right-click: ready-made equations.";
    if (!typing_ && cut_) body = std::string(stored()) + "\n" + body;
    if (!typing_ && draft_)  // BR22.L
      body = "Not a valid equation yet: " + error_ + ". " + (stored().empty() ? std::string("Nothing") : "\"" + std::string(stored()) + "\"") +
             " still plays. Click to go on typing; Esc then returns to it.\n" + body;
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
    return {typing_, typing_ ? text_.text() : std::string(), typing_ || draft_ ? error_ : std::string(), errorAt_, fitted_, fittedPx_,
            typing_ ? b.caret() : 0u, typing_ ? b.anchor() : 0u, typing_ && text_.caretShown(), stopsOf(),
            doc::mathScriptLineCount(stored()), mark()};
  }

private:
  static constexpr float kRadius = 5.0f, kBoxH = 26.0f, kPad = 6.0f;
  static constexpr float kMaxPx = 12.0f, kMinPx = 8.0f, kTypePx = 11.0f, kErrorPx = 7.0f, kReasonPx = 8.0f;
  static constexpr float kMarkW = 13.0f;  // MX.16: the expand mark's strip at the box's right end
  Rect box() const noexcept {
    if (op()) return {0.0f, 0.0f, desc_.w, desc_.h};  // MX.18: the circle (where the bubble opens under)
    return {0.5f, 0.5f, desc_.w - 0.5f, std::min(desc_.h, kBoxH) - 0.5f};
  }
  // ---- MX.18 (docs/plans/MX.md "MX.18"; modules.h mathPanelOp): the ROUND FACE of a single operation ----
  // The glyph large in the circle's middle: + − × ÷ and the comparisons drawn as strokes (the same weight at every
  // size, whatever the font has), a function's name in capitals, a power as x with its exponent raised, a delay as z
  // with −n raised; a constant operand small beside it, on the side it is written on ("× 0.5", "1 −"); a function's
  // constants under its name. Idle that is all. Hovered: a ring, and the typed value of every input no cable reaches
  // beside its jack (the glyph steps back).
  bool op() const noexcept { return !desc_.text(doc::kMathOpField, "").empty(); }
  static std::string minusSigns(std::string_view s) {  // "-1, 1" → "−1, 1"
    std::string out;
    for (const char c : s) {
      if (c == '-') out += "\xE2\x88\x92";
      else out.push_back(c);
    }
    return out;
  }
  // The stroke glyph of `g` centred on c, half-size h; false: `g` is no stroke glyph (a word).
  static bool strokeGlyph(ui::FacePainter& p, std::string_view g, Vec2 c, float h, float w, Rgba col) {
    auto bar = [&](float dy, float k = 1.0f) { p.line({c.x - h * k, c.y + dy}, {c.x + h * k, c.y + dy}, w, col); };
    auto chevron = [&](float dir, float dy) {  // dir −1: <, +1: >
      const Vec2 tip{c.x - dir * -h * 0.85f, c.y + dy}, a{c.x + dir * -h * 0.85f, c.y + dy - h * 0.8f}, b{c.x + dir * -h * 0.85f, c.y + dy + h * 0.8f};
      const Vec2 pts[3] = {a, tip, b};
      p.polyline(pts, w, col);
    };
    if (g == "+") {
      bar(0.0f);
      p.line({c.x, c.y - h}, {c.x, c.y + h}, w, col);
    } else if (g == "-" || g == "neg") {
      bar(0.0f);
    } else if (g == "*") {
      const float d = h * 0.78f;
      p.line({c.x - d, c.y - d}, {c.x + d, c.y + d}, w, col);
      p.line({c.x - d, c.y + d}, {c.x + d, c.y - d}, w, col);
    } else if (g == "/") {
      bar(0.0f);
      p.disc({c.x, c.y - h * 0.62f}, w * 0.75f, col);
      p.disc({c.x, c.y + h * 0.62f}, w * 0.75f, col);
    } else if (g == "<") {
      chevron(-1.0f, 0.0f);
    } else if (g == ">") {
      chevron(1.0f, 0.0f);
    } else if (g == "<=") {
      chevron(-1.0f, -h * 0.22f);
      bar(h * 0.95f, 0.85f);
    } else if (g == ">=") {
      chevron(1.0f, -h * 0.22f);
      bar(h * 0.95f, 0.85f);
    } else if (g == "==") {
      bar(-h * 0.42f);
      bar(h * 0.42f);
    } else if (g == "!=") {
      bar(-h * 0.42f);
      bar(h * 0.42f);
      p.line({c.x - h * 0.4f, c.y + h}, {c.x + h * 0.4f, c.y - h}, w, col);
    } else {
      return false;
    }
    return true;
  }
  void paintOp(ui::FacePainter& p, const ElementEnv& env) {
    const ui::Theme& th = *env.theme;
    const Vec2 c = opCentre();
    const float rad = opDiameter() * 0.5f;
    {
      const ui::FaceTransform& ft = p.transform();
      const float top = doc::kMathOpLabelH;
      boxDev_ = {ft.origin.x, ft.origin.y + top * ft.scale, ft.origin.x + desc_.w * ft.scale, ft.origin.y + desc_.h * ft.scale};
      labelDev_ = {ft.origin.x, ft.origin.y, ft.origin.x + desc_.w * ft.scale, ft.origin.y + top * ft.scale};
    }
    follow(env);
    paintLabel(p, th);
    if (env.hovered || *open_) p.ring(c, rad - 0.6f, 1.5f, *open_ ? th.circuit.selected : th.face.hover);
    {  // MX.24: the chevron at the circle's bottom (the full face): faint, lit while the pointer is on it
      const Rect k = chevronRect();
      const Rgba col = overChevron_ ? th.face.hover : ui::mulAlpha(th.face.ink, env.hovered ? 0.6f : 0.32f);
      const float mx = (k.x0 + k.x1) * 0.5f, my = (k.y0 + k.y1) * 0.5f;
      p.line({mx - 3.0f, my - 1.4f}, {mx, my + 1.4f}, 1.2f, col);
      p.line({mx, my + 1.4f}, {mx + 3.0f, my - 1.4f}, 1.2f, col);
    }
    // Hovered: each unconnected input's typed value ("A 0.50") on its jack's row, in place of the glyph (a value on the
    // middle row would sit on it; the operation is in the tooltip meanwhile).
    const size_t n = desc_.bindings.size() > 1 ? desc_.bindings.size() - 1 : 0;
    if (env.hovered && !env.ghost && env.target != nullptr && n > 0) {
      char names[doc::kMathLetters] = {};
      size_t named = 0;
      if (const std::optional<doc::MathExpr> e = doc::parseMathExpr(stored()))
        for (uint32_t l = 0; l < doc::kMathLetters && named < n; ++l)
          if (e->uses(l)) names[named++] = static_cast<char>('A' + l);
      bool values = false;
      for (size_t i = 0; i < n; ++i) {
        const doc::Binding* b = binding(i + 1);
        if (b == nullptr || !b->bound() || env.target->driven(*b) || env.target->replaced(*b)) continue;
        const float y = c.y + (static_cast<float>(i) - (static_cast<float>(n) - 1.0f) * 0.5f) * doc::kMathOpPitch;
        std::string v = minusSigns(env.target->format(*b, env.target->position(*b)));
        if (i < named) v = std::string(1, names[i]) + " " + v;
        p.text({c.x + 1.5f, y}, v, std::min(7.0f, 7.0f * (2.0f * rad - 14.0f) / std::max(1.0f, p.textWidth(v, 7.0f))), th.face.ink);
        values = true;
      }
      if (values) return;
    }
    const Rgba ink = th.face.value;
    const Rgba small = ui::mulAlpha(th.face.value, 0.72f);  // (a constant operand: the glyph's colour, quieter)
    const std::string_view g = desc_.text(doc::kMathOpField, "");
    const std::string before = minusSigns(desc_.text(doc::kMathOpBeforeField, "")), after = minusSigns(desc_.text(doc::kMathOpAfterField, ""));
    const float room = 2.0f * rad - 11.0f;  // (between the jacks)
    auto fitPx = [&](std::string_view s, float px, float most, float least) {
      const float w = p.textWidth(s, px);
      return w > most ? std::max(least, px * most / w) : px;
    };
    if (g == "z" || g == "^") {  // a base with a raised exponent: z⁻ⁿ; x², xʸ, 2ˣ
      const std::string base = g == "z" ? "z" : before.empty() ? "x" : before;
      const std::string exp = g == "z" ? after : before.empty() ? (after.empty() ? std::string("y") : after) : std::string("x");
      const float epx = fitPx(exp, 8.5f, room * 0.5f, 5.0f), bpx = fitPx(base, 15.0f, room - p.textWidth(exp, epx) - 1.0f, 7.0f);
      const float bw = p.textWidth(base, bpx), ew = p.textWidth(exp, epx), x0 = c.x - (bw + 1.0f + ew) * 0.5f;
      p.textAligned({x0, c.y + 1.0f}, base, bpx, ink, 0.0f);
      p.textAligned({x0 + bw + 1.0f, c.y - bpx * 0.36f}, exp, epx, ink, 0.0f);
      return;
    }
    const bool stroke = g == "+" || g == "-" || g == "neg" || g == "*" || g == "/" || g == "<" || g == ">" || g == "<=" || g == ">=" || g == "==" || g == "!=";
    if (stroke) {
      // [before] glyph [after] on one line, centred; alone the glyph is larger.
      const bool bare = before.empty() && after.empty();
      const float h = bare ? 7.0f : 4.6f, gw = 2.0f * h, gap = 2.6f;
      const float most = std::max(4.0f, room - gw - gap);
      const float cpx = fitPx(before.empty() ? after : before, 8.5f, most, 5.0f);
      const float bw = before.empty() ? 0.0f : p.textWidth(before, cpx) + gap, aw = after.empty() ? 0.0f : p.textWidth(after, cpx) + gap;
      const float x0 = c.x - (bw + gw + aw) * 0.5f;
      if (!before.empty()) p.textAligned({x0, c.y}, before, cpx, small, 0.0f);
      (void)strokeGlyph(p, g, {x0 + bw + h, c.y}, h, bare ? 2.0f : 1.6f, ink);
      if (!after.empty()) p.textAligned({x0 + bw + gw + gap, c.y}, after, cpx, small, 0.0f);
      return;
    }
    // A word: the function's name in capitals; its constants small under it.
    std::string name(g);
    for (char& ch : name) ch = static_cast<char>(ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch);
    std::string consts = before;
    if (!after.empty()) consts += consts.empty() ? after : ", " + after;
    const float npx = fitPx(name, 10.5f, room - 6.0f, 6.0f);  // (a word clear of the jacks)
    if (consts.empty()) {
      p.text(c, name, npx, ink);
      return;
    }
    p.text({c.x, c.y - 4.0f}, name, npx, ink);
    p.text({c.x, c.y + 6.0f}, consts, fitPx(consts, 7.5f, room - 4.0f, 4.5f), small);
  }
  Rect mark() const noexcept {
    const Rect r = box();
    return {r.x1 - kMarkW, r.y0, r.x1, r.y1};
  }
  // ---- MX.24 ----
  float opDiameter() const noexcept { return std::max(1.0f, desc_.h - doc::kMathOpLabelH); }
  Vec2 opCentre() const noexcept { return {desc_.w * 0.5f, doc::kMathOpLabelH + opDiameter() * 0.5f}; }
  bool onLabel(Vec2 l) const noexcept { return l.x >= 0.0f && l.x <= desc_.w && l.y >= 0.0f && l.y < doc::kMathOpLabelH; }
  Rect chevronRect() const noexcept {
    const Vec2 c = opCentre();
    const float r = opDiameter() * 0.5f;
    return {c.x - 6.0f, c.y + r - 9.0f, c.x + 6.0f, c.y + r - 2.0f};
  }
  bool onChevron(Vec2 l) const noexcept {
    const Rect k = chevronRect();
    return l.x >= k.x0 && l.x <= k.x1 && l.y >= k.y0 && l.y <= k.y1;
  }
  bool collapsible() const noexcept { return !op() && !desc_.text(doc::kMathCollapseField, "").empty(); }
  Rect collapseRect() const noexcept {
    const Rect r = box();
    return {r.x0, r.y0, r.x0 + kMarkW, r.y1};
  }
  bool onCollapse(Vec2 l) const noexcept {
    const Rect k = collapseRect();
    return l.x >= k.x0 && l.x <= k.x1 && l.y >= k.y0 && l.y <= k.y1;
  }
  // The group's `mathOpen` (one undo step; the face is rebuilt: `this` is gone when it returns true).
  static bool setOpenOf(PanelTarget& t, doc::DeviceId group, bool open) {
    return t.run([group, open](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setMathOpen(p, ids, group, open); });
  }
  bool setOpen(PanelTarget& t, bool open) {
    const doc::Binding* b = binding();
    return b != nullptr && setOpenOf(t, b->device, open);
  }
  // The label: the stored text, × and − for * and -, as large as fits the strip (7 down to 4.5), else cut.
  void paintLabel(ui::FacePainter& p, const ui::Theme& th) {
    const float scale = p.transform().scale;
    if (labelAt_ != scale || labelText_ != stored()) {
      labelAt_ = scale;
      labelText_.assign(stored());
      label_.clear();
      for (const char ch : labelText_) {
        if (ch == '*') label_ += "\xC3\x97";
        else if (ch == '-') label_ += "\xE2\x88\x92";
        else label_.push_back(ch);
      }
      const float room = desc_.w - 2.0f;
      labelPx_ = 7.0f;
      while (labelPx_ > 4.5f && p.textWidth(label_, labelPx_) > room) labelPx_ -= 0.25f;
      while (label_.size() > 1 && p.textWidth(label_, labelPx_) > room) {
        size_t n = label_.size() - 1;
        while (n > 0 && (static_cast<unsigned char>(label_[n]) & 0xC0u) == 0x80u) --n;
        if (label_.size() >= 3 && label_.compare(n, std::string::npos, "\xE2\x80\xA6") == 0) {  // drop the char before …
          size_t m = n == 0 ? 0 : n - 1;
          while (m > 0 && (static_cast<unsigned char>(label_[m]) & 0xC0u) == 0x80u) --m;
          label_.erase(m, n - m);
        } else {
          label_.resize(n);
          label_ += "\xE2\x80\xA6";
        }
      }
    }
    const Vec2 at{desc_.w * 0.5f, doc::kMathOpLabelH * 0.5f};
    const Rgba ink = overLabel_ || *open_ ? th.face.value : ui::mulAlpha(th.face.value, 0.85f);
    p.text(at, label_, labelPx_, ink);
    if (overLabel_) {  // clearly editable: underlined while hovered
      const float w = p.textWidth(label_, labelPx_);
      p.line({at.x - w * 0.5f, at.y + labelPx_ * 0.62f}, {at.x + w * 0.5f, at.y + labelPx_ * 0.62f}, 0.8f, th.face.value);
    }
  }
  // An open bubble of this module re-anchored to where it is painted now (the canvas moved under it).
  void follow(const ElementEnv& env) {
    if (env.target == nullptr || env.ghost) return;
    ui::Widget* host = env.target->menuHost();
    const doc::Binding* b = binding();
    if (host == nullptr || b == nullptr) return;
    MathProgramEditor* ed = mathProgramEditorOf(*host);
    if (ed == nullptr || ed->group() != b->device) return;
    const Rect r = ed->anchor() == MathProgramEditor::Anchor::Label ? labelDev_ : boxDev_;
    ed->follow(*host, {static_cast<int32_t>(std::floor(r.x0)), static_cast<int32_t>(std::floor(r.y0)),
                       static_cast<int32_t>(std::ceil(r.x1 - r.x0)), static_cast<int32_t>(std::ceil(r.y1 - r.y0))});
  }
  // ---- BR22.L: the draft ----
  // What the box shows while not typing: the draft, else the stored text.
  std::string_view shown() const noexcept { return draft_ ? std::string_view(draftText_) : stored(); }
  // Takes the group's draft over (one typed over another equation than the stored one is out of date).
  void syncDraft(const PanelTarget* t) {
    if (t == nullptr) return;
    const doc::Binding* b = binding();
    const TextDraft* d = b != nullptr ? t->textDraft(b->device) : nullptr;
    const bool on = d != nullptr && d->stored == stored();
    if (on == draft_ && (!on || d->text == draftText_)) return;
    draft_ = on;
    draftText_ = on ? d->text : std::string();
    if (typing_) return;  // (the typed text has its own message)
    error_.clear();
    if (on) (void)valid(draftText_);
  }
  // `text` parses (else its message and place).
  std::optional<doc::MathScript> valid(std::string_view text) {
    doc::MathExprError err;
    std::optional<doc::MathScript> e = doc::parseMathScript(text, &err);  // (MX.16: one parser for one line or several)
    if (e) return e;
    error_ = err.message + " (at " + std::to_string(err.offset + 1) + ")";
    errorAt_ = err.offset;
    return e;
  }
  // Typing on: the draft with its message, else the stored text.
  void resumeTyping(PanelTarget& t, const FacePointer* press = nullptr) {
    syncDraft(&t);
    std::string error = draft_ ? error_ : std::string();
    startTyping(std::string(shown()), press);
    error_ = std::move(error);
  }
  // The offending position underlined in the text as laid out: the glyph at the error's offset, or a stub past the end
  // when the text stops short; the message under the box.
  void paintError(ui::FacePainter& p, const ui::Theme& th, const Rect& r, float room, std::string_view sv, float textPx) const {
    const ui::FaceTransform& ft = p.transform();
    ui::DrawList& dl = p.drawList();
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
    const float y = (r.y0 + r.y1) * 0.5f + 0.62f * textPx;
    p.line({x0 - 0.5f, y}, {std::max(x1, x0 + 3.0f) + 0.5f, y}, 1.3f, th.code.errorText);
    dl.popClip();
    const float w = p.textWidth(error_, kErrorPx);
    const float px = w > room ? std::max(5.0f, kErrorPx * room / w) : kErrorPx;
    p.textAligned({r.x0 + kPad, (kBoxH + desc_.h) * 0.5f}, error_, px, th.code.errorText, 0.0f);
  }
  // MX.16: the stored text is a program (several lines).
  bool program() const noexcept { return stored().find('\n') != std::string_view::npos; }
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
      labelDev_ = {o.x, o.y, o.x + desc_.w * k, o.y + doc::kMathOpLabelH * k};
    }
    // MX.24: a round face's bubble opens over its label; a box's under the box.
    const Rect a = op() ? labelDev_ : boxDev_;
    const ui::IRect anchor{static_cast<int32_t>(std::floor(a.x0)), static_cast<int32_t>(std::floor(a.y0)),
                           static_cast<int32_t>(std::ceil(a.x1 - a.x0)), static_cast<int32_t>(std::ceil(a.y1 - a.y0))};
    (void)openMathProgramEditor(*host, anchor, t, b->device, std::move(text), std::string(stored()), op(),
                                op() ? MathProgramEditor::Anchor::Label : MathProgramEditor::Anchor::Box);
  }
  // The stored text as it is drawn while not typing: the largest size from kMaxPx down to kMinPx at which it fits `room`,
  // and at kMinPx cut at a glyph with an ellipsis. Once per scale, room and text (bug 2026-12-08_17-25-29: the element
  // outlives its text — a rewire passes through the no-equation state and back — so the text is part of the key).
  // MX.10's no-equation state: "?" and the reason (kMathReasonField) in small text, fitted as the error line is.
  void fit(const ui::FacePainter& p, float room) {
    const float scale = p.transform().scale;
    const std::string_view all = shown();
    const std::string_view reason = all.empty() ? desc_.text(doc::kMathReasonField, "") : std::string_view();
    if (fittedAt_ == scale && fittedRoom_ == room && fittedText_ == all && fittedReason_ == reason) return;
    fittedAt_ = scale, fittedRoom_ = room;
    fittedText_.assign(all);
    fittedReason_.assign(reason);
    // MX.16: a program shows its last line (the output) after an ellipsis.
    std::string lastLine;
    if (program()) lastLine = "\xE2\x80\xA6 " + std::string(doc::mathScriptOutputLine(all));
    const std::string_view text = lastLine.empty() ? all : std::string_view(lastLine);
    cut_ = false;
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
  // `press` (TI.1): the click that opened it — the caret where it landed when the box showed the stored text whole (at
  // the size typing then keeps, so nothing moves), else after the text.
  void startTyping(std::string text, const FacePointer* press = nullptr) {
    const bool whole = !cut_ && !text.empty() && fittedText_ == text;
    typing_ = true;
    error_.clear();
    typePx_ = whole ? fittedPx_ : kTypePx;
    if (press != nullptr && whole) text_.startAt(std::move(text), *press);
    else text_.start(std::move(text));
  }
  // The edit (one undo step). The element is gone when it returns true (the panel was rebuilt).
  static bool write(PanelTarget& t, doc::DeviceId group, std::string text) {
    t.setTextDraft(group, {});  // BR22.L
    return t.run([group, text = std::move(text)](const doc::Project& p, doc::IdSource& ids) {
      return doc::ops::setMathEquation(p, ids, group, text);
    });
  }
  // Enter (`keepOpen`: a text that does not parse leaves the box open with the message) or focus loss (it is kept as the
  // draft; an emptied box is no text to keep).
  void commit(PanelTarget& t, bool keepOpen) {
    const doc::Binding* b = binding();
    std::string text = text_.text();
    const std::optional<doc::MathScript> e = valid(text);
    if (!e) {
      if (keepOpen) {
        t.notice("Equation: " + error_);
        return;
      }
      typing_ = false;
      if (b != nullptr) t.setTextDraft(b->device, {text.find_first_not_of(' ') == std::string::npos ? std::string() : text, std::string(stored())});
      syncDraft(&t);
      if (draft_) t.notice("Equation: " + error_ + "; " + (stored().empty() ? std::string("nothing") : "\"" + std::string(stored()) + "\"") + " still plays");
      return;
    }
    typing_ = false;
    if (b != nullptr) t.setTextDraft(b->device, {});
    syncDraft(&t);
    if (b == nullptr || doc::mathScriptText(*e) == stored()) return;  // nothing to change
    (void)write(t, b->device, std::move(text));  // (`this` may be gone now)
  }

  bool typing_ = false;
  FaceTypeIn text_;
  std::string error_;
  size_t errorAt_ = 0;       // the error's byte offset in the typed text (or the draft)
  bool draft_ = false;       // BR22.L: a text that does not parse is kept (its message in error_ while not typing)
  std::string draftText_;
  float typePx_ = kTypePx;   // typing: the text's size (the closed box's when it showed the text whole)
  std::string fitted_;       // not typing: the text drawn (fit)
  std::string fittedText_, fittedReason_;  // … for this stored text (and reason)
  float fittedPx_ = kMaxPx, fittedAt_ = 0.0f, fittedRoom_ = 0.0f;
  bool cut_ = false;         // fitted_ is cut short
  Rect boxDev_{};            // MX.16: the box in device px at the last paint (MX.18: the circle)
  Rect labelDev_{};          // MX.24: the round face's label strip in device px at the last paint
  bool overLabel_ = false, overChevron_ = false, overCollapse_ = false;  // MX.24: the pointer's hover
  std::string label_, labelText_;  // MX.24: the label as drawn, for this stored text
  float labelPx_ = 7.0f, labelAt_ = 0.0f;
  std::shared_ptr<bool> open_ = std::make_shared<bool>(false);
};

std::unique_ptr<Element> makeEquation(const doc::PanelElement& d) { return std::make_unique<Equation>(d); }

}  // namespace

ui::RadialMenu* openMathEquationRadial(ui::Widget& host, const ui::IRect& anchor, std::string_view current,
                                       std::function<void(std::string)> write, std::function<void()> onClosed) {
  std::vector<ui::RadialItem> cats;
  ui::RadialMenuOptions o;
  const std::span<const doc::MathTemplate> all = doc::mathTemplates();
  for (size_t i = 0; i < all.size(); ++i) {
    const doc::MathTemplate& m = all[i];
    if (cats.empty() || cats.back().label != m.category) cats.push_back(ui::RadialItem::category(std::string(m.category), {}));
    cats.back().children.push_back(ui::RadialItem::leaf(leafKey(all, i), std::string(m.equation), std::string(m.label), std::string(m.words)));
    if (o.current.empty() && m.equation == current) o.current = std::string(m.equation);
  }
  o.onPick = [write = std::move(write)](std::string_view key) {
    const std::span<const doc::MathTemplate> ts = doc::mathTemplates();
    for (size_t i = 0; i < ts.size(); ++i)
      if (leafKey(ts, i) == key) {
        write(std::string(ts[i].equation));
        return;
      }
  };
  o.onClosed = std::move(onClosed);
  return ui::openRadialMenu(host, anchor, std::move(cats), std::move(o));
}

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
