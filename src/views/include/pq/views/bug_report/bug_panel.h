#pragma once

// The bug report panel (T5.x-bugreport): a modal over the whole window, opened by F12 after the shot was taken (the app:
// src/app/src/bug_reporter.cpp). The app keeps running behind it (the transport is not stopped).
//
//   ┌ Bug report ────────────────────────────────────────── [Bugs][Suggestions]  [Close] ┐
//   │ [All tags ▾]          │ New bug report · 2 shots                                    │
//   │ ┌───┐ + New report    │ ┌──────────┐┌──────────┐                                   │
//   │ ├───┤ first line …    │ │ shot 1  ×││ shot 2  ×│                                   │
//   │ │img│ 2026-10-31 … ui │ └──────────┘└──────────┘                                   │
//   │ └───┘ …               │ ┌ description ─────────────────────────────────────────┐  │
//   │                       │ │                                                       │  │
//   │                       │ └───────────────────────────────────────────────────────┘  │
//   │                       │ (ui)(arrangement)(piano-roll)…  [new tag      ]            │
//   │                       │ [Attach project] [Only “4 Audio”] 3.0 MB + 5 recordings    │
//   │                       │                          [Discard] [Add another] [Submit]  │
//   └────────────────────────────────────────────────────────────────────────────────────┘
//
// Left: the open tickets (bug_report.h listTickets: folders directly in bug_reports/, newest first; with the switch on
// Suggestions, bug_reports/suggestions/), each by its first shot and the first line of its text, filterable by tag,
// under a "new report" row. Picking a ticket loads its text and tags; Submit then appends the new shots to it. The ×
// on a hovered ticket closes it (bug_report.h closeTicket: the folder moves to closed/, nothing is deleted).
// Right: the shots of this report (each removable with its ×; a picked ticket's own shots shown first, dimmed, never
// removable), the description (focused on open), tag chips (click toggles; a new tag is typed into the field and
// remembered in bug_reports/tags.txt), "attach project", beside it (BR26) the switch that leaves out all but the tracks the
// user was on, with the size of what goes into the report, and the buttons.
//
// A click on a new shot opens it for drawing (SD.1, shot_draw.h).
//
// Keys: Esc closes keeping the draft (F12 / Shift+F12 bring it back), Ctrl+Enter submits, Ctrl+D dictates. The panel
// swallows every other key so the DAW's shortcuts do not fire behind it.
//
// Dictation (DC.1): with a `dictate` hook a row over the description has the Dictate button (red while the microphone is
// on), its level and a line of what is going on. The app runs it (pq/speech/dictation.h) and hands the words to
// insertDictated, which puts them at the caret; words recognised anew with what followed take the place of the old ones
// (DC.2, putSaid).
//
// Thumbnails: the draft's shots are downscaled once; tickets' first shots are decoded on a loader thread when the app
// gave a poster (else synchronously: tests, scenes) and drawn from the renderer's tile atlas as three additive colour
// planes (one coverage tile; no colour texture API needed), or as a coarse mosaic without a GPU. Nothing runs while
// the panel is closed; while it is open there are no timers.

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "pq/core/result.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "pq/views/bug_report/bug_report.h"
#include "pq/views/view_context.h"

namespace pq::ui {
class CodeEditor;
}

namespace pq::views::bugreport {

struct DictationView {
  enum class State : uint8_t { Off, Starting, Listening, Finishing };  // Finishing: the last words are written down
  State state = State::Off;
  float levelDb = -120.0f;
  bool speaking = false;
  std::string note;  // the microphone, "writing", why it stopped
};

struct PanelHooks {
  std::function<void()> submit;      // the app validates and writes the draft, then clears and closes
  std::function<void()> addAnother;  // the panel hides; the next F12 adds a shot to this draft
  std::function<void()> discard;     // the draft is dropped
  std::function<void()> close;       // Esc / Close: the panel hides, the draft is kept
  std::function<void(bool on)> dictate;  // DC.1: the microphone on / off; unset: no Dictate button
  ViewContext::UiPoster post;        // set: tickets' thumbnails decode on a loader thread
  // Defaults: listTickets(root, suggestions), closeTicket(dir) and loadThumbnail(png, w, h).
  std::function<std::vector<Ticket>(bool suggestions)> tickets;
  std::function<Result<std::filesystem::path>(const std::filesystem::path& dir)> closeTicket;
  std::function<Result<ui::Image>(const std::filesystem::path& png, uint32_t maxW, uint32_t maxH)> thumbnail;
};

class TicketList;
class ShotStrip;
class ShotDraw;
class TagChips;
class MicLevel;

class BugReportPanel : public ui::Control {
public:
  BugReportPanel(Draft& draft, std::filesystem::path root, PanelHooks hooks);
  ~BugReportPanel() override;

  Draft& draft() noexcept { return draft_; }
  const std::filesystem::path& root() const noexcept { return root_; }
  // Re-reads the ticket list and the known tags (on open and when the switch changes).
  void refresh();
  // Picks ticket `index` of the shown (filtered) list; -1 = the "new report" row.
  void selectTicket(int index);
  int selectedTicket() const noexcept { return selected_; }
  const std::vector<Ticket>& tickets() const noexcept { return shownTickets_; }
  // Closes ticket `index` of the shown list (moved to closed/; picked: back to the new report first) and re-lists.
  void closeTicket(int index);
  void setSuggestions(bool on);
  bool suggestions() const noexcept { return draft_.suggestion; }
  void setTagFilter(std::string tag);  // "" = all
  void toggleTag(const std::string& tag);
  bool addTag(std::string_view typed);  // normalised; selected and offered from now on
  const std::vector<std::string>& knownTagList() const noexcept { return knownTags_; }
  // The draft's shots changed (a shot was added while the panel was hidden): thumbnails and labels follow.
  void shotsChanged();
  void removeShot(size_t index);
  // SD.1: draws on shot `index`, over the whole window; back to the panel, the thumbnail with the marks.
  void openDrawing(size_t index);
  void closeDrawing();
  ShotDraw& drawing() const noexcept { return *draw_; }
  // A line under the buttons (validation errors, "writing…").
  void setMessage(std::string text);
  const std::string& message() const noexcept { return message_; }
  void focusDescription();
  void showDictation(const DictationView& v);
  const DictationView& dictation() const noexcept { return dictation_; }
  // At the caret, behind a selection, or in the place of the words that came last (`last`, which the app keeps).
  void insertDictated(std::string_view said, bool replacesLast, Said& last);
  ui::CodeEditor& description() const noexcept { return *description_; }
  ui::Toggle& attachToggle() const noexcept { return *attach_; }
  ui::Toggle& onlyToggle() const noexcept { return *only_; }  // BR26 (hidden: the draft has nothing to choose)
  std::string attachedText() const;  // "3.0 MB + 5 recordings, 58.0 MB"; "": no project goes with the report

  // The thumbnail of a ticket's picture (null while loading or when it failed).
  const ui::Image* ticketThumb(const std::filesystem::path& png);
  void thumbsArrived();

  ui::IRect cardRect() const noexcept { return card_; }
  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  bool onKey(const ui::KeyEvent& e) override;

  static constexpr float kCardWidth = 1040.0f, kCardHeight = 660.0f;  // logical px (smaller windows: the window - 48)

private:
  friend class TicketList;
  friend class ShotStrip;
  friend class TagChips;
  void updateLabels();
  struct Loader;

  Draft& draft_;
  std::filesystem::path root_;
  PanelHooks hooks_;
  std::vector<Ticket> allTickets_, shownTickets_;
  std::vector<std::string> knownTags_;
  std::string filter_;
  int selected_ = -1;
  std::string newText_;  // the new report's text and tags while a ticket is picked
  std::vector<std::string> newTags_;
  std::string message_;
  ui::IRect card_{};
  ui::Label *title_ = nullptr, *target_ = nullptr, *messageLabel_ = nullptr;
  ui::Toggle *bugs_ = nullptr, *suggest_ = nullptr, *attach_ = nullptr, *only_ = nullptr;
  ui::Toggle* dictate_ = nullptr;  // these three only with the hook
  MicLevel* micLevel_ = nullptr;
  ui::Label* dictationNote_ = nullptr;
  DictationView dictation_;
  ui::Button *close_ = nullptr, *discard_ = nullptr, *another_ = nullptr, *submit_ = nullptr;
  ui::Dropdown* filterChooser_ = nullptr;
  ui::TextEdit* tagEntry_ = nullptr;
  ui::CodeEditor* description_ = nullptr;
  TicketList* list_ = nullptr;
  ShotStrip* strip_ = nullptr;
  TagChips* chips_ = nullptr;
  ShotDraw* draw_ = nullptr;  // the last child: over everything else
  std::unique_ptr<Loader> loader_;
  std::shared_ptr<BugReportPanel*> alive_;
};

// Opens the panel over `layer` (one at a time: an open one is returned as it is) with the description focused.
BugReportPanel* openBugReportPanel(ui::OverlayLayer& layer, Draft& draft, std::filesystem::path root, PanelHooks hooks);
// The open panel of `w`'s tree, if any.
BugReportPanel* findBugReportPanel(const ui::Widget& w);

}  // namespace pq::views::bugreport
