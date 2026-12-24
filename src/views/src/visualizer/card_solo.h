#pragma once

// VS.19: a solo in the hands of the highlight's card (highlight_readout.h): its S buttons, to hear one after another who
// is in there. It is a way of listening and no edit (ViewContext::listen): no step in the history, nothing to undo or to save.
//
//   a press    as the mixer's button: this one alone, Ctrl: with the others, the lit one: off. With the last one the card soloed,
//              what the project has soloed is again.
//   end()      the highlight is gone: what the project has soloed is again.
//   elsewhere  whoever changes a solo by an edit (the mixer) has it: then it is the project's, and end() leaves it alone.
//
// While on(), the pictures go by before(), or by now() if the user wants to see it too (ViewPrefs::visualizerSoloShows). UI thread.

#include <optional>
#include <vector>

#include "pq/document/ids.h"
#include "pq/views/view_context.h"

namespace pq::views::visualizer {

class CardSolo {
public:
  using Tracks = std::vector<doc::TrackId>;  // in the project's order
  explicit CardSolo(ViewContext& ctx);

  void press(doc::TrackId track, bool additive);
  void end() { ctx_.listen(std::nullopt); }
  // Every event of the document, before anybody who shows it asks for the rest of this. True: something else is soloed.
  bool heard();
  // Others are listened to (view_change::kKeyboard). False, too, while an edit that ended it is on its way: heard() comes.
  bool listened() { return doc_ == ctx_.doc() && heard(); }

  // Something else is heard than what the project has soloed (before()).
  bool on() const noexcept { return now_ != before_; }
  const Tracks& now() const noexcept { return now_; }
  const Tracks& before() const noexcept { return before_; }
  bool soloed(doc::TrackId t) const noexcept;  // now, by whomever
  bool made(doc::TrackId t) const noexcept;    // … by the card

private:
  ViewContext& ctx_;
  doc::Snapshot doc_;  // … of the last event
  Tracks now_, before_;
};

}  // namespace pq::views::visualizer
