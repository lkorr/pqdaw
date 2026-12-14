#pragma once

// MX.16 (docs/plans/MX.md "MX.16"; pq/document/math_expr.h "MX.16"): the Math module's PROGRAM EDITOR — a bubble (a
// popup of the overlay layer) with the module's whole text in a multi-line field, opened from the equation box (its
// expand mark, a click on a box that shows a program, Ctrl+Enter while typing in the box).
//
//   field    ui::CodeEditor (pq/ui/code_editor.h: the monospace code font, line numbers, caret, selection, click / drag
//            / double click, the clipboard, Enter = a new line) with a highlighter of the Math grammar's numbers, names
//            and operators. UNDO is the bubble's own (the editor reports edits; Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z here: a
//            run of typed characters is one step).
//   commit   Ctrl+Enter, or a press outside the bubble: doc::parseMathScript — refused: the bubble stays, the reason
//            shown at the offending place (a CodeMark: underline, gutter marker, the message at the end of that line);
//            a program: doc::ops::setMathEquation through PanelTarget::run (ONE undo step) and the bubble closes. A
//            text that is the stored one: closes, no edit.
//   cancel   Esc: closes, nothing changes.
//   canvas   MX.24: the canvas under it keeps working while the bubble is open — Ctrl+wheel, a middle-button drag and
//            (unless the field has more lines than it shows: then it scrolls them) the wheel, over the bubble or anywhere
//            outside it, go to the widget it was opened from (`host`: the canvas pans and zooms as always); the bubble
//            keeps the focus, its text and caret, and follows its module: the equation element re-anchors it at every
//            paint (follow).
// The bubble holds the target and the group id only (the scene and the face are rebuilt by the edit). UI thread.

#include <cstdint>
#include <string>
#include <vector>

#include "pq/document/ids.h"
#include "pq/ui/code_editor.h"
#include "pq/ui/overlay.h"

namespace pq::views::panel {

class PanelTarget;

class MathProgramEditor final : public ui::CodeEditor {
public:
  // `stored`: the module's text now (a commit of that very program changes nothing); `text`: what the field opens on.
  // MX.18 `oneLine` (a single operation's round face has no box to type in): a small bubble (kLineWidth × kLineHeight)
  // in which Enter commits as Ctrl+Enter does (Shift+Enter: a new line — the bubble is the same editor).
  MathProgramEditor(PanelTarget& target, doc::DeviceId group, std::string text, std::string stored, bool oneLine = false);

  // The text as a program: the edit and the bubble closes (true: `this` is gone); refused: marked, false.
  bool commit();
  void cancel();  // closes (`this` is gone)
  const std::string& error() const noexcept { return error_; }
  size_t errorAt() const noexcept { return errorAt_; }
  bool canUndo() const noexcept { return !undo_.empty(); }

  bool onKey(const ui::KeyEvent& e) override;
  bool onPointer(const ui::PointerEvent& e) override;
  // BR.AJ: a middle drag on the bubble pans the canvas it opened from (the tree's pan, handed on); the keys stay here.
  bool panBegin(ui::Vec2 pos) override;
  void panBy(ui::Vec2 delta) override;
  void panEnd() override;
  void paintOver(ui::PaintContext& ctx) override;

  doc::DeviceId group() const noexcept { return group_; }
  // MX.24: where it opened from (its anchor's kind: the box or the round face's label) and the widget the canvas
  // gestures go to.
  enum class Anchor : uint8_t { Box, Label };
  Anchor anchor() const noexcept { return anchor_; }
  // Re-places the bubble at `anchor` (device px of `host`'s tree) when that moved.
  void follow(const ui::Widget& host, const ui::IRect& anchor);
  // An event the canvas gets instead (true: it went there).
  bool toCanvas(const ui::PointerEvent& e);
  void opened(ui::Widget* canvas, Anchor where, const ui::IRect& at) noexcept { canvas_ = canvas, anchor_ = where, at_ = at; }

  static constexpr float kWidth = 460.0f, kHeight = 220.0f;  // logical px
  static constexpr float kLineWidth = 260.0f, kLineHeight = 64.0f;  // MX.18: the one-line bubble
  bool oneLine() const noexcept { return oneLine_; }

private:
  struct Step {
    uint32_t offset = 0;
    std::string removed, inserted;
    bool typing = false;
  };
  void edited(uint32_t offset, uint32_t removed, std::string_view inserted, bool typing);
  void apply(const Step& s, bool forward);
  void close();
  // The field has more lines than it shows (the wheel scrolls them).
  bool scrolls() const noexcept { return static_cast<int64_t>(lineCount()) * lineHeight() > static_cast<int64_t>(rect().h); }

  PanelTarget* target_;
  doc::DeviceId group_;
  std::string stored_;  // the text it opened with
  std::string shadow_;  // the text before the edit being reported
  std::vector<Step> undo_, redo_;
  std::string error_;
  size_t errorAt_ = 0;
  bool oneLine_ = false;
  ui::Widget* canvas_ = nullptr;  // MX.24: the widget it opened from
  Anchor anchor_ = Anchor::Box;
  ui::IRect at_{};                // the anchor it is placed at (host tree, device px)
  bool panning_ = false;          // a middle-button drag pans the canvas (BR.AJ: panBegin took it on)
};

// Opens the editor on `host`'s overlay layer below `anchor` (a rect of host's tree, device px). Null: no layer.
// MX.24: `where` Label: over the round face's label (its top-left at the anchor's), else under the box.
MathProgramEditor* openMathProgramEditor(ui::Widget& host, const ui::IRect& anchor, PanelTarget& target, doc::DeviceId group,
                                         std::string text, std::string stored, bool oneLine = false,
                                         MathProgramEditor::Anchor where = MathProgramEditor::Anchor::Box);
// The open editor of `host`'s tree (the top popup), or null.
MathProgramEditor* mathProgramEditorOf(const ui::Widget& host);

}  // namespace pq::views::panel
