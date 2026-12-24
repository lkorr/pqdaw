#pragma once

// AF.5: tracks that play a render of themselves by themselves (docs/plans/AF.md), as the views show them: one state per
// track, told by the playback link when it changed (ProjectLink::tellRenders). ViewContext::renders() holds it; the icon in
// the track header and the mixer strip draws it (common/render_mark.h). A track frozen by hand has its own state
// (ViewContext::freezeStatus) and the same icon. UI thread.
#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "pq/document/ids.h"

namespace pq::views {

struct TrackRender {
  enum class State : uint8_t {
    None,       // nothing to say: it plays live
    Waiting,    // a render of it is due: others go first, or something holds them all
    Rendering,  // it is being rendered now, or loaded; it plays live
    Ready,      // the render is there; it plays live (the transport stands, or both sides are being compared)
    Playing,    // the render is what is heard
    Failed,     // `why`; it plays live
    Never,      // `why`: heavy, but it always plays live. No icon, only the title's tooltip
  };
  static constexpr uint8_t kUnknown = 255;  // a loop is rendered until two laps agree: how many that takes nobody knows
  State state = State::None;
  uint8_t percent = 0;  // Rendering
  std::string why;      // Failed, Never
  bool operator==(const TrackRender&) const = default;
};

class TrackRenders {
public:
  class Listener {
  public:
    virtual void rendersChanged() = 0;  // no listener comes or goes inside it
  protected:
    ~Listener() = default;
  };
  using States = std::vector<std::pair<uint32_t, TrackRender>>;  // by track id, ascending; a track without one: None

  void set(States s) {
    if (s == states_) return;
    states_ = std::move(s);
    tell();
  }
  const TrackRender& of(doc::TrackId track) const noexcept {
    static const TrackRender kNone;
    const auto it = std::lower_bound(states_.begin(), states_.end(), track.value, [](const auto& e, uint32_t id) { return e.first < id; });
    return it != states_.end() && it->first == track.value ? it->second : kNone;
  }
  // A frozen track's status changed (ViewContext::pollFreeze), or `set`.
  void tell() {
    for (size_t i = 0; i < listeners_.size(); ++i) listeners_[i]->rendersChanged();
  }
  void listen(Listener* l) { listeners_.push_back(l); }
  void drop(Listener* l) {
    std::erase(listeners_, l);
    release(l);
  }
  // How far a render is, nobody tells: an icon on screen that shows one under way asks (`refresh`), one icon for all of
  // them. It only reads: what is rendered does not depend on what is on screen (ProjectLink::pollSleep).
  void setRefresh(std::function<void()> f) { refresh_ = std::move(f); }
  void refresh(Listener* by) {
    if (driver_ == nullptr) driver_ = by;
    if (driver_ == by && refresh_) refresh_();
  }
  void release(Listener* l) noexcept {
    if (driver_ == l) driver_ = nullptr;
  }

private:
  States states_;
  std::vector<Listener*> listeners_;
  Listener* driver_ = nullptr;
  std::function<void()> refresh_;
};

}  // namespace pq::views
