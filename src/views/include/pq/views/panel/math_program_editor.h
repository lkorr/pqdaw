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
// The bubble holds the target and the group id only (the scene and the face are rebuilt by the edit). UI thread.

#include <cstdint>
#include <string>
#include <vector>

#include "pq/document/ids.h"
#include "pq/ui/code_editor.h"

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
  void paintOver(ui::PaintContext& ctx) override;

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

  PanelTarget* target_;
  doc::DeviceId group_;
  std::string stored_;  // the text it opened with
  std::string shadow_;  // the text before the edit being reported
  std::vector<Step> undo_, redo_;
  std::string error_;
  size_t errorAt_ = 0;
  bool oneLine_ = false;
};

// Opens the editor on `host`'s overlay layer below `anchor` (a rect of host's tree, device px). Null: no layer.
MathProgramEditor* openMathProgramEditor(ui::Widget& host, const ui::IRect& anchor, PanelTarget& target, doc::DeviceId group,
                                         std::string text, std::string stored, bool oneLine = false);
// The open editor of `host`'s tree (the top popup), or null.
MathProgramEditor* mathProgramEditorOf(const ui::Widget& host);

}  // namespace pq::views::panel
