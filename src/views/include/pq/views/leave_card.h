#pragma once

// SS.4: what is to become of a song with changes as another one is gone to: a card over the circuit, in the app's own look
// (docs/plans/SS.md section 2; closing a tab and quitting still ask in the system's box, FileDialogs::askSaveChanges).
//   Save and Go   Enter
//   Keep It Open  it stays in its tab, not saved, with its undo steps
//   Don't Save    its changes go: not now, but when the other song is there
//   (Esc)         nothing happens, one stays
// Left, Right and Tab move the light from button to button, Enter takes the one that has it. While it is open nothing else in the window takes a press or
// a key, but Space: the song goes on playing, and can be stopped. It appears where a song was just clicked, so the second press of a double
// click is no answer.
//
// UI thread only.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include "pq/ui/overlay.h"

namespace pq::views {

enum class LeaveChoice : uint8_t { Save, KeepOpen, Discard, Stay };

struct LeaveQuestion {
  std::string song, to;   // the names
  size_t recordings = 0;  // in an untitled project's folder: "Don't Save" moves them to the Recycle Bin
};

class LeaveCard final : public ui::Popover {
public:
  static constexpr float kWidth = 420.0f;  // logical px
  LeaveCard(const LeaveQuestion& q, std::function<void(LeaveChoice)> fn);

  bool onKey(const ui::KeyEvent& e) override;
  ui::InfoText info() const override;
  size_t lit() const noexcept { return lit_; }  // of the three buttons, the one Enter takes
  float height() const noexcept { return height_; }

private:
  friend LeaveCard& askLeave(ui::OverlayLayer& over, const ui::Widget& on, const LeaveQuestion& q, std::function<void(LeaveChoice)> fn);
  class Choice;
  void light(size_t i);
  void answer(LeaveChoice c);

  std::function<void(LeaveChoice)> fn_;  // empty: answered
  std::array<Choice*, 3> choices_{};
  ui::Label* foot_ = nullptr;
  size_t lit_ = 0;
  float height_ = 0.0f;
};

// Opens it in the middle of `on` (a widget of the layer's tree). `fn` hears one answer, once the card is closed; Stay also when anything else closes it.
LeaveCard& askLeave(ui::OverlayLayer& over, const ui::Widget& on, const LeaveQuestion& q, std::function<void(LeaveChoice)> fn);

}  // namespace pq::views
