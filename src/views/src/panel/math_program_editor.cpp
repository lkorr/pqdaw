// MX.16: the Math module's program editor (pq/views/panel/math_program_editor.h).

#include "pq/views/panel/math_program_editor.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include "pq/document/edit_modules.h"
#include "pq/document/math_expr.h"
#include "pq/ui/input.h"
#include "pq/ui/overlay.h"
#include "pq/views/panel/element.h"
#include "pq/views/view_context.h"

namespace pq::views::panel {

namespace {

// Numbers, names (functions, constants, variables) and operators of one line (no state across lines).
uint32_t highlightMathLine(std::string_view line, uint32_t /*state*/, std::vector<ui::CodeSpan>& out) {
  auto isName = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
  for (uint32_t i = 0; i < line.size();) {
    const char c = line[i];
    if (std::isdigit(static_cast<unsigned char>(c)) != 0 || (c == '.' && i + 1 < line.size() && std::isdigit(static_cast<unsigned char>(line[i + 1])) != 0)) {
      uint32_t j = i;
      while (j < line.size() && (std::isdigit(static_cast<unsigned char>(line[j])) != 0 || line[j] == '.')) ++j;
      out.push_back({i, j, ui::CodeStyle::Number});
      i = j;
    } else if (std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_') {
      uint32_t j = i;
      while (j < line.size() && isName(line[j])) ++j;
      const bool call = j < line.size() && line[j] == '(';
      out.push_back({i, j, call ? ui::CodeStyle::Keyword : j - i > 1 ? ui::CodeStyle::Name : ui::CodeStyle::Text});
      i = j;
    } else if (c == ' ' || c == '\t') {
      ++i;
    } else {
      out.push_back({i, i + 1, ui::CodeStyle::Punctuation});
      ++i;
    }
  }
  return 0;
}

}  // namespace

MathProgramEditor::MathProgramEditor(PanelTarget& target, doc::DeviceId group, std::string text, std::string stored, bool oneLine)
    : ui::CodeEditor("math-program"), target_(&target), group_(group), stored_(std::move(stored)), shadow_(text), oneLine_(oneLine) {
  setSize(ui::Length::fixed(oneLine ? kLineWidth : kWidth), ui::Length::fixed(oneLine ? kLineHeight : kHeight));
  setHighlighter(highlightMathLine);
  const uint32_t end = static_cast<uint32_t>(text.size());
  setText(std::move(text), end);
  onEdit = [this](uint32_t offset, uint32_t removed, std::string_view inserted, bool typing) { edited(offset, removed, inserted, typing); };
}

void MathProgramEditor::edited(uint32_t offset, uint32_t removed, std::string_view inserted, bool typing) {
  Step s;
  s.offset = offset;
  s.removed = shadow_.substr(offset, removed);
  s.inserted.assign(inserted);
  s.typing = typing;
  shadow_ = text();
  redo_.clear();
  // A run of typed characters on one line (each right after the last) is one step, with the selection its first replaced.
  if (typing && removed == 0 && !undo_.empty() && !undo_.back().inserted.empty() && undo_.back().inserted.back() != '\n' &&
      undo_.back().offset + undo_.back().inserted.size() == offset && inserted != "\n")
    undo_.back().inserted += s.inserted;
  else
    undo_.push_back(std::move(s));
  if (!error_.empty()) {  // (the mark belonged to the text before the edit)
    error_.clear();
    setMarks({});
  }
}

void MathProgramEditor::apply(const Step& s, bool forward) {
  const std::string& gone = forward ? s.removed : s.inserted;
  const std::string& put = forward ? s.inserted : s.removed;
  replace(s.offset, static_cast<uint32_t>(gone.size()), put, s.offset + static_cast<uint32_t>(put.size()));
  shadow_ = text();
  error_.clear();
  setMarks({});
}

bool MathProgramEditor::onKey(const ui::KeyEvent& e) {
  if (!e.down) return false;
  const ui::Mods m = e.mods & ui::mod::kChordMask;
  const bool ctrl = (m & ui::mod::kCtrl) != 0, shift = (m & ui::mod::kShift) != 0;
  if (e.key == ui::key::kEscape) {
    cancel();
    return true;
  }
  if (e.key == ui::key::kReturn && (ctrl || (oneLine_ && !shift))) {  // MX.18: the one-line bubble: Enter
    (void)commit();
    return true;
  }
  if (ctrl && (e.key == 'z' || e.key == 'Z' || e.key == 'y' || e.key == 'Y')) {
    const bool redo = e.key == 'y' || e.key == 'Y' || shift;
    std::vector<Step>& from = redo ? redo_ : undo_;
    if (!from.empty()) {
      Step s = std::move(from.back());
      from.pop_back();
      apply(s, redo);
      (redo ? undo_ : redo_).push_back(std::move(s));
    }
    return true;
  }
  (void)ui::CodeEditor::onKey(e);
  return true;  // the bubble holds the keys (none reaches the canvas under it)
}

bool MathProgramEditor::toCanvas(const ui::PointerEvent& e) {
  if (canvas_ == nullptr) return false;
  const bool ctrl = (e.mods & ui::mod::kChordMask & ui::mod::kCtrl) != 0;
  bool go = false;
  switch (e.type) {
    case ui::PointerType::Wheel: {
      // (over the field: its own scroll while it has more lines than it shows, unless Ctrl zooms the canvas)
      const ui::IRect r = rect();
      const bool over = e.pos.x >= static_cast<float>(r.x) && e.pos.y >= static_cast<float>(r.y) && e.pos.x < static_cast<float>(r.right()) &&
                        e.pos.y < static_cast<float>(r.bottom());
      go = ctrl || !over || !scrolls();
      break;
    }
    default: break;  // (BR.AJ: a middle drag is the tree's pan: panBegin)
  }
  if (!go) return false;
  ui::Widget* keep = tree() != nullptr ? tree()->focus() : nullptr;
  (void)canvas_->onPointer(e);
  if (keep != nullptr && tree() != nullptr && tree()->focus() != keep) tree()->setFocus(keep);  // (the bubble keeps the keys)
  return true;
}

bool MathProgramEditor::onPointer(const ui::PointerEvent& e) {
  if (e.type == ui::PointerType::Down && e.button == ui::PointerButton::Middle) return false;  // BR.AJ: panBegin
  if (toCanvas(e)) return true;
  return ui::CodeEditor::onPointer(e);
}

bool MathProgramEditor::panBegin(ui::Vec2 pos) {
  if (canvas_ == nullptr) return false;
  ui::Widget* keep = tree() != nullptr ? tree()->focus() : nullptr;
  panning_ = canvas_->panBegin(pos);
  if (keep != nullptr && tree() != nullptr && tree()->focus() != keep) tree()->setFocus(keep);  // (the bubble keeps the keys)
  return panning_;
}

void MathProgramEditor::panBy(ui::Vec2 d) {
  if (panning_ && canvas_ != nullptr) canvas_->panBy(d);
}

void MathProgramEditor::panEnd() {
  if (std::exchange(panning_, false) && canvas_ != nullptr) canvas_->panEnd();
}

void MathProgramEditor::follow(const ui::Widget& host, const ui::IRect& anchor) {
  if (anchor.x == at_.x && anchor.y == at_.y && anchor.w == at_.w && anchor.h == at_.h) return;
  ui::OverlayLayer* layer = ui::OverlayLayer::of(*this);
  if (layer == nullptr) return;
  at_ = anchor;
  (void)layer->move(*this, ui::OverlayLayer::anchorRect(host, anchor), anchor_ == Anchor::Label ? ui::Placement::AtPoint : ui::Placement::Below);
  markDirty();  // (the next frame lays it out where it now belongs)
}

void MathProgramEditor::paintOver(ui::PaintContext& ctx) {
  ui::CodeEditor::paintOver(ctx);
  if (ctx.res.theme == nullptr) return;  // the bubble's rim (the field has none of its own)
  const ui::IRect r = rect();
  const float w = std::max(1.0f, std::round(ctx.scale.factor));
  ctx.dl.addRectStroke({static_cast<float>(r.x), static_cast<float>(r.y), static_cast<float>(r.right()), static_cast<float>(r.bottom())},
                       ctx.res.theme->circuit.selected, w);
}

void MathProgramEditor::close() {
  if (ui::OverlayLayer* layer = ui::OverlayLayer::of(*this)) layer->close(*this);
}

void MathProgramEditor::cancel() {
  target_->setTextDraft(group_, {});  // BR22.L: Esc is back to the last valid text
  close();
}

bool MathProgramEditor::commit() {
  doc::MathExprError err;
  const std::optional<doc::MathScript> s = doc::parseMathScript(text(), &err);
  if (!s) {
    error_ = err.message;
    errorAt_ = err.offset;
    const uint32_t at = static_cast<uint32_t>(std::min(err.offset, text().size()));
    ui::CodeMark mark;
    mark.begin = at;
    mark.end = at;
    mark.message = err.message;
    setMarks({mark});
    reveal(at);
    target_->notice("Equation: " + err.message);
    return false;
  }
  PanelTarget* const target = target_;
  const doc::DeviceId group = group_;
  const bool same = doc::mathScriptText(*s) == stored_;
  std::string text = this->text();
  target->setTextDraft(group, {});  // BR22.L
  close();  // (`this` is gone)
  if (!same)
    (void)target->run([group, text = std::move(text)](const doc::Project& p, doc::IdSource& ids) {
      return doc::ops::setMathEquation(p, ids, group, text);
    });
  return true;
}

MathProgramEditor* openMathProgramEditor(ui::Widget& host, const ui::IRect& anchor, PanelTarget& target, doc::DeviceId group,
                                         std::string text, std::string stored, bool oneLine, MathProgramEditor::Anchor where) {
  ui::OverlayLayer* layer = ui::OverlayLayer::of(host);
  if (layer == nullptr) return nullptr;
  auto editor = std::make_unique<MathProgramEditor>(target, group, std::move(text), std::move(stored), oneLine);
  MathProgramEditor* const raw = editor.get();
  raw->opened(&host, where, anchor);
  ui::OverlayOptions o;
  o.anchor = ui::OverlayLayer::anchorRect(host, anchor);
  o.placement = where == MathProgramEditor::Anchor::Label ? ui::Placement::AtPoint : ui::Placement::Below;
  // (a press outside commits: the handler takes the press, so the layer's own dismiss does not run and a refused text
  // keeps the bubble open. MX.24: the canvas gestures — the wheel, a middle-button drag — go to the canvas.)
  o.onOutsidePointer = [raw](const ui::PointerEvent& e) {
    // BR.AJ: a middle press out here pans the canvas too (the tree's pan, on the bubble: it hands it on).
    if (e.type == ui::PointerType::Down && e.button == ui::PointerButton::Middle)
      return raw->tree() != nullptr && raw->tree()->beginPan(*raw, e.pos);
    if (raw->toCanvas(e)) return true;
    if (e.type != ui::PointerType::Down) return false;
    (void)raw->commit();
    return true;
  };
  return static_cast<MathProgramEditor*>(&layer->open(std::move(editor), std::move(o)));
}

MathProgramEditor* mathProgramEditorOf(const ui::Widget& host) {
  ui::OverlayLayer* layer = ui::OverlayLayer::of(host);
  return layer != nullptr ? dynamic_cast<MathProgramEditor*>(layer->top()) : nullptr;
}

}  // namespace pq::views::panel
