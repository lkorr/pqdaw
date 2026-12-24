#pragma once

// BR17.A2 (ticket 2026-12-17_22-03-02): Space / Shift+Space play and stop while a popover that previews on the document is
// open (ui::RadialMenuOptions::keyHook): the preview is applied, so it is what plays.
#include <functional>

#include "pq/ui/actions.h"
#include "pq/ui/input.h"
#include "pq/views/view_context.h"

namespace pq::views {

inline std::function<bool(const ui::KeyEvent&)> transportKeys(ViewContext& ctx) {
  return [&ctx](const ui::KeyEvent& e) {
    if (e.key != ui::key::kSpace || e.repeat || (e.mods & (ui::mod::kCtrl | ui::mod::kAlt | ui::mod::kSuper)) != 0) return false;
    const ui::ActionIndex a = ctx.actions().find((e.mods & ui::mod::kShift) ? "transport.continue" : "transport.playStop");
    return a != ui::kNoAction && ctx.actions().invoke(a);
  };
}

}  // namespace pq::views
